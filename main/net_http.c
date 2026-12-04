// main/net_http.c —— HTTPS GET 的实现。契约见 net_http.h。
#include "net_http.h"

#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_http_client.h"

// 栈上读取块。128 B 足以让 TLS 记录层高效工作，又不会在 6 KB 任务栈里占太多。
#define NET_HTTP_CHUNK 128

// Content-Type 只需要判断"是不是 JSON"，64 B 足以装下常见值。
#define NET_HTTP_CT_MAX 64

typedef struct {
    char content_type[NET_HTTP_CT_MAX];
    bool present; // 服务器是否真的发了 Content-Type
} http_header_probe_t;

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

// 大小写不敏感的 contains。不用 strcasestr：那是 GNU 扩展，主机与固件的
// feature 宏不同，声明并不可靠。
static bool contains_ci(const char *haystack, const char *needle) {
    if (haystack == NULL || needle == NULL || needle[0] == '\0') {
        return false;
    }

    for (const char *h = haystack; *h != '\0'; h++) {
        const char *a = h;
        const char *b = needle;
        while (*a != '\0' && *b != '\0' && ascii_lower(*a) == ascii_lower(*b)) {
            a++;
            b++;
        }
        if (*b == '\0') {
            return true;
        }
    }
    return false;
}

static bool key_equals_ci(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0' && ascii_lower(*a) == ascii_lower(*b)) {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void copy_text(char *dst, size_t cap, const char *src) {
    if (cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t n = 0;
    while (n + 1 < cap && src[n] != '\0') {
        n++;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

// esp_http_client 的头读取接口在不同 IDF 版本里签名变过，事件回调则是稳定的：
// HTTP_EVENT_ON_HEADER 把 key/value 交给我们，复制一份即可。
static esp_err_t on_http_event(esp_http_client_event_t *evt) {
    if (evt == NULL || evt->event_id != HTTP_EVENT_ON_HEADER) {
        return ESP_OK;
    }

    http_header_probe_t *probe = evt->user_data;
    if (probe == NULL || evt->header_key == NULL || evt->header_value == NULL) {
        return ESP_OK;
    }
    if (!key_equals_ci(evt->header_key, "Content-Type")) {
        return ESP_OK;
    }

    copy_text(probe->content_type, sizeof probe->content_type, evt->header_value);
    probe->present = true;
    return ESP_OK;
}

// 把调用方给出的一个请求头交给客户端。键为空/值为空（含空串）说明上层拼错了，
// 这一条直接跳过而不是让它变成一个 "Authorization: (null)" 的怪请求。
static void apply_header(esp_http_client_handle_t client, const net_http_header_t *h) {
    if (h == NULL || h->name == NULL || h->name[0] == '\0' || h->value == NULL ||
        h->value[0] == '\0') {
        return;
    }
    (void)esp_http_client_set_header(client, h->name, h->value);
}

http_result_t net_http_get_ex(const net_http_request_t *req) {
    if (req == NULL) {
        return HTTP_RESULT_TRANSPORT;
    }
    // 契约：只要 req 能 deref，任何非成功结果都把 *body_len 置 0——
    // 调用方不必在失败路径里猜缓冲区里是不是残留了上一轮的数据。
    if (req->body_len != NULL) {
        *req->body_len = 0;
    }
    if (req->url == NULL || req->body == NULL || req->body_cap == 0) {
        return HTTP_RESULT_TRANSPORT;
    }
    // 头指针与计数必须成对：给了 NULL 却报 N 个，是调用方的错。
    if (req->headers == NULL && req->header_count != 0) {
        return HTTP_RESULT_TRANSPORT;
    }

    // 方法只接受 GET / POST。空串与 NULL 都按 GET 处理（既有调用方一个都没改），
    // 其余方法名直接拒绝——这里不做"未知方法透传"，那只会把错误推给服务端。
    bool is_post = false;
    if (req->method != NULL && req->method[0] != '\0') {
        if (strcmp(req->method, "GET") == 0) {
            is_post = false;
        } else if (strcmp(req->method, "POST") == 0) {
            is_post = true;
        } else {
            return HTTP_RESULT_TRANSPORT;
        }
    }
    // 请求体只能跟随 POST。req_body 与 req_body_len 必须一致：给了字节数却没给
    // 指针，或给了指针却漏了长度，都是调用方的 bug，不能静默补齐。
    if (req->req_body == NULL && req->req_body_len != 0) {
        return HTTP_RESULT_TRANSPORT;
    }
    if (req->req_body != NULL && req->req_body_len != 0 && !is_post) {
        return HTTP_RESULT_TRANSPORT;
    }
    if (req->req_body_len > (size_t)INT32_MAX) {
        return HTTP_RESULT_TRANSPORT;
    }

    const uint32_t timeout_ms =
        req->timeout_ms != 0 ? req->timeout_ms : (uint32_t)NET_HTTP_TIMEOUT_MS;
    // 头文件声明 uint32_t，config.timeout_ms 是 int。先夹到 INT32_MAX，避免回绕。
    const int idf_timeout_ms =
        timeout_ms > (uint32_t)INT32_MAX ? INT32_MAX : (int)timeout_ms;

    http_header_probe_t probe = {0};
    const esp_http_client_config_t config = {
        .url = req->url,
        .method = is_post ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = idf_timeout_ms,
        // 证书 bundle 做完整校验（链 + 域名 + 有效期）。有效期依赖 SNTP 已同步：
        // 时间不可信时调用方根本不该走到这里。
        .crt_bundle_attach = esp_crt_bundle_attach,
        // 接收缓冲 512 B 足够（响应头很短，响应体由调用方的静态缓冲承接）。
        .buffer_size = 512,
        // 发送缓冲必须装下 P6 的整套已签名请求头：Authorization 一项就约 250 B，
        // 再加 X-Date、X-Content-Sha256、Content-Type、UA 与客户端自加的 Host/Accept。
        // 512 B 在设备上实测触发 "Buffer length is small to fit all the headers"：
        // IDF 会分块续写所以请求仍成功，但每次请求都打一条 ERROR 日志。1024 B 让它
        // 一次写完，代价只是请求期间多 512 B 堆。
        .buffer_size_tx = 1024,
        .keep_alive_enable = false,
        .event_handler = on_http_event,
        .user_data = &probe,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return HTTP_RESULT_TRANSPORT;
    }
    (void)esp_http_client_set_header(client, "User-Agent", NET_HTTP_USER_AGENT);
    for (size_t i = 0; i < req->header_count; i++) {
        apply_header(client, &req->headers[i]);
    }

    esp_err_t err = esp_http_client_open(client, is_post ? (int)req->req_body_len : 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return err == ESP_ERR_TIMEOUT ? HTTP_RESULT_TIMEOUT : HTTP_RESULT_TRANSPORT;
    }

    // 请求体按调用方给的长度一次写完。写少了或写失败都说明这次请求的签名字节
    // 与线上字节不一致（POST 的签名覆盖请求体），必须按传输失败处理，
    // 不能让服务端给出一个"签名不匹配"的误导性错误。
    if (is_post && req->req_body_len > 0) {
        const int written =
            esp_http_client_write(client, req->req_body, (int)req->req_body_len);
        if (written < 0 || (size_t)written != req->req_body_len) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return HTTP_RESULT_TRANSPORT;
        }
    }

    int64_t content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return HTTP_RESULT_TRANSPORT;
    }

    const int status = esp_http_client_get_status_code(client);
    // 读到了响应头：状态码已知。非 2xx 也要交出去，调用方正是靠它区分
    // 401 / 429 / 502。
    if (req->status_out != NULL) {
        *req->status_out = status;
    }

    http_body_t buffer;
    http_body_init(&buffer, req->body, req->body_cap);

    http_result_t result = HTTP_RESULT_TRANSPORT;
    bool read_ok = true;
    for (;;) {
        char chunk[NET_HTTP_CHUNK];
        int n = esp_http_client_read(client, chunk, (int)sizeof chunk);
        if (n < 0) {
            read_ok = false; // 连接中途断开：内容不可信
            break;
        }
        if (n == 0) {
            break; // 对端关闭 / 内容读完
        }
        http_body_write(&buffer, chunk, (size_t)n);
    }

    if (read_ok) {
        (void)http_body_finish(&buffer);
        if (req->body_len != NULL) {
            *req->body_len = http_body_len(&buffer);
        }
        result = http_result_from_status(status, http_body_truncated(&buffer));
        // 门户页 / 错误页经常以 200 + text/html 返回。只有"本应成功"的响应才升级
        // 成 CONTENT_TYPE；非 2xx 仍报状态码，截断也仍报截断（那是更具体的原因）。
        if (result == HTTP_RESULT_OK && !req->allow_non_json && probe.present &&
            !contains_ci(probe.content_type, "json")) {
            result = HTTP_RESULT_CONTENT_TYPE;
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

http_result_t net_http_get(const char *url, char *body, size_t body_cap, size_t *body_len,
                           uint32_t timeout_ms) {
    // 先清零再转发：原实现在参数非法时也会把 *body_len 置 0，必须保住这条契约。
    if (body_len != NULL) {
        *body_len = 0;
    }
    const net_http_request_t req = {
        .url = url,
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = body_cap,
        .body_len = body_len,
        .status_out = NULL, // 天气路径不关心状态码
        .timeout_ms = timeout_ms,
    };
    return net_http_get_ex(&req);
}
