// tests/test_net_http.c —— HTTPS 封装的主机测试（esp_http_client 行为桩）。
//
// 覆盖的不是 TLS 本身（那只能在真机上验证），而是封装层的四条出口：
// 成功、截断、非 2xx、传输失败，以及"每条路径都必须销毁客户端"。
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "demo_http_client_stub.h"
#include "net_http.h"

static void set_scenario(int status, const char *body, size_t body_len) {
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = status;
    sc.body = body;
    sc.body_len = body_len;
    sc.fetch_headers_result = (int64_t)body_len;
    sc.read_error_after = -1;
    sc.chunk_size = 0;
    sc.content_type = "application/json; charset=utf-8";
    demo_http_client_set_scenario(&sc);
}

static void test_success_streams_the_body_in_chunks(void) {
    demo_http_client_reset();
    set_scenario(200, "hello world", 11);

    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.body = "hello world";
    sc.body_len = 11;
    sc.fetch_headers_result = 11;
    sc.read_error_after = -1;
    sc.chunk_size = 3; // 强制多轮读取
    sc.content_type = "application/json";
    demo_http_client_set_scenario(&sc);

    char body[32];
    size_t len = 0;
    assert(net_http_get("https://example.test/x", body, sizeof body, &len, 1000) ==
           HTTP_RESULT_OK);
    assert(len == 11);
    assert(strcmp(body, "hello world") == 0);
    assert(demo_http_client_init_count() == 1);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_oversized_body_is_truncated_and_flagged(void) {
    demo_http_client_reset();
    set_scenario(200, "0123456789", 10);

    char body[4]; // 只能放 3 字节内容
    size_t len = 0;
    assert(net_http_get("https://example.test/x", body, sizeof body, &len, 1000) ==
           HTTP_RESULT_TRUNCATED);
    assert(len == 3);
    assert(strcmp(body, "012") == 0);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_non_2xx_is_reported_even_with_a_body(void) {
    demo_http_client_reset();
    set_scenario(404, "not found", 9);

    char body[32];
    size_t len = 0;
    assert(net_http_get("https://example.test/x", body, sizeof body, &len, 1000) ==
           HTTP_RESULT_HTTP_STATUS);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_empty_2xx_body_is_ok(void) {
    demo_http_client_reset();
    set_scenario(204, NULL, 0);

    char body[8];
    size_t len = 123;
    assert(net_http_get("https://example.test/x", body, sizeof body, &len, 1000) ==
           HTTP_RESULT_OK);
    assert(len == 0);
    assert(body[0] == '\0');
}

static void test_open_timeout_is_distinguished(void) {
    demo_http_client_reset();
    set_scenario(200, "x", 1);
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.fetch_headers_result = 0;
    sc.read_error_after = -1;
    sc.open_error = ESP_ERR_TIMEOUT;
    demo_http_client_set_scenario(&sc);

    char body[8];
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_TIMEOUT);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_open_failure_is_transport(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.open_error = ESP_FAIL;
    sc.fetch_headers_result = 0;
    sc.read_error_after = -1;
    demo_http_client_set_scenario(&sc);

    char body[8];
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_TRANSPORT);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_header_failure_is_transport(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.fetch_headers_result = -1;
    sc.read_error_after = -1;
    demo_http_client_set_scenario(&sc);

    char body[8];
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_TRANSPORT);
    // 取头失败也必须关掉连接并销毁客户端。
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_read_error_discards_the_partial_body(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.body = "partial";
    sc.body_len = 7;
    sc.fetch_headers_result = 7;
    sc.read_error_after = 1; // 先读一块，然后断开
    sc.chunk_size = 2;
    demo_http_client_set_scenario(&sc);

    char body[32];
    size_t len = 99;
    assert(net_http_get("https://example.test/x", body, sizeof body, &len, 1000) ==
           HTTP_RESULT_TRANSPORT);
    assert(len == 0); // 半截内容不能被当成完整响应
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_content_type_guards_successful_responses(void) {
    demo_http_client_scenario_t sc;
    char body[64];

    // 200 + text/html：门户页伪装成正常响应，必须按内容类型拒掉。
    demo_http_client_reset();
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.body = "<html>login</html>";
    sc.body_len = 18;
    sc.fetch_headers_result = 18;
    sc.read_error_after = -1;
    sc.content_type = "text/html; charset=utf-8";
    demo_http_client_set_scenario(&sc);
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_CONTENT_TYPE);

    // 大小写与参数都不影响判断。
    demo_http_client_reset();
    sc.content_type = "Application/JSON; charset=utf-8";
    demo_http_client_set_scenario(&sc);
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_OK);

    // 服务器没发 Content-Type：不猜，交给 JSON 解析。
    demo_http_client_reset();
    sc.content_type = NULL;
    demo_http_client_set_scenario(&sc);
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_OK);

    // 非 2xx 仍然先报状态码：那比"内容类型不对"更具体。
    demo_http_client_reset();
    sc.status_code = 500;
    sc.content_type = "text/html";
    demo_http_client_set_scenario(&sc);
    assert(net_http_get("https://example.test/x", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_HTTP_STATUS);

    // 截断也先报截断。
    demo_http_client_reset();
    sc.status_code = 200;
    sc.content_type = "text/html";
    demo_http_client_set_scenario(&sc);
    assert(net_http_get("https://example.test/x", body, 4, NULL, 1000) ==
           HTTP_RESULT_TRUNCATED);
}

static void test_invalid_arguments_do_not_touch_the_network(void) {
    demo_http_client_reset();

    char body[8];
    size_t len = 99;
    assert(net_http_get(NULL, body, sizeof body, &len, 1000) == HTTP_RESULT_TRANSPORT);
    assert(len == 0);
    assert(net_http_get("https://example.test/x", NULL, 8, &len, 1000) ==
           HTTP_RESULT_TRANSPORT);
    assert(net_http_get("https://example.test/x", body, 0, &len, 1000) ==
           HTTP_RESULT_TRANSPORT);
    assert(demo_http_client_init_count() == 0);
    assert(demo_http_client_cleanup_count() == 0);
}


// ---- net_http_get_ex：请求头与状态码 ----

static void test_ex_weather_shape_sets_no_authorization(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[32];
    size_t len = 0;
    int status = 0;
    const net_http_request_t req = {
        .url = "https://example.test/weather",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(len == 2);
    assert(status == 200);
    // 天气路径不得带认证头。
    assert(demo_http_client_header_times("Authorization") == 0);
    assert(demo_http_client_header_times("authorization") == 0);
    // UA 仍然被设置。
    assert(demo_http_client_header_times("User-Agent") == 1);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_usage_shape_sets_authorization_exactly_once(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[32];
    size_t len = 0;
    int status = 0;
    const net_http_header_t headers[] = {
        {"Authorization", "Bearer EXAMPLE-NOT-A-REAL-TOKEN"},
        {"Accept", "application/json"},
    };
    const net_http_request_t req = {
        .url = "https://developer.example.test/radeon/api/v1/usage",
        .headers = headers,
        .header_count = sizeof headers / sizeof headers[0],
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 0, // 走默认预算
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(demo_http_client_header_times("Authorization") == 1);
    assert(demo_http_client_header_times("Accept") == 1);
    assert(demo_http_client_header_overflow() == 0);
    assert(status == 200);
    assert(demo_http_client_cleanup_count() == 1);
}

// ---- net_http_get_ex：退出分支 ----
// 与 wrapper 路径共用的是同一份尾部实现，这里把 _ex 自己的参数校验、
// 状态码与出口各钉一遍。

static void test_ex_invalid_arguments_zero_the_length(void) {
    demo_http_client_reset();

    char body[4];
    size_t len = 123;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = 0, // 非法：缓冲区容量必须大于 0
        .body_len = &len,
        .status_out = NULL,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRANSPORT);
    assert(len == 0); // 契约：非成功结果 *body_len 必为 0
    assert(demo_http_client_init_count() == 0); // 没碰网络
    assert(demo_http_client_cleanup_count() == 0);
}

static void test_ex_null_headers_with_count_are_rejected(void) {
    demo_http_client_reset();

    char body[8];
    size_t len = 123;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 2, // headers 与计数必须成对
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = NULL,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRANSPORT);
    assert(len == 0);
    assert(demo_http_client_init_count() == 0);
}

static void test_ex_non_2xx_reports_status_and_body(void) {
    demo_http_client_reset();
    set_scenario(401, "nope", 4);

    char body[8];
    size_t len = 0;
    int status = 0;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_HTTP_STATUS);
    assert(status == 401); // 非 2xx 状态码要能拿到：key 被拒（401）与 429/502 同理
    assert(len == 4);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_open_timeout_is_distinguished(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.fetch_headers_result = 0;
    sc.read_error_after = -1;
    sc.open_error = ESP_ERR_TIMEOUT;
    demo_http_client_set_scenario(&sc);

    char body[8];
    size_t len = 7;
    int status = 12345; // 哨兵：没拿到响应头，状态码不得被写
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TIMEOUT);
    assert(status == 12345);
    assert(len == 0);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_open_failure_is_transport(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.open_error = ESP_FAIL;
    sc.fetch_headers_result = 0;
    sc.read_error_after = -1;
    demo_http_client_set_scenario(&sc);

    char body[8];
    int status = 12345;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = NULL,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRANSPORT);
    assert(status == 12345); // 打开失败时状态码不得被写
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_header_fetch_failure_is_transport(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.fetch_headers_result = -1; // fetch_headers 失败：响应头都还没拿到
    sc.read_error_after = -1;
    demo_http_client_set_scenario(&sc);

    char body[8];
    int status = 12345;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = NULL,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRANSPORT);
    assert(status == 12345);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_read_error_keeps_status_and_zero_length(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.body = "{}";
    sc.body_len = 2;
    sc.fetch_headers_result = 2;
    sc.read_error_after = 0; // 第一次读就失败
    sc.content_type = "application/json";
    demo_http_client_set_scenario(&sc);

    char body[8];
    size_t len = 9;
    int status = 0;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRANSPORT);
    assert(len == 0); // 连接中途断开：内容不可信，长度按 0 交出
    assert(status == 200); // 但状态码已经读到了，要如实交出去
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_content_type_guard_still_applies(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.body = "<html>ok</html>";
    sc.body_len = 15;
    sc.fetch_headers_result = 15;
    sc.read_error_after = -1;
    sc.content_type = "text/html";
    demo_http_client_set_scenario(&sc);

    char body[32];
    int status = 0;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = NULL,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_CONTENT_TYPE); // 200 + 门户页
    assert(status == 200);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_empty_value_header_is_skipped(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[8];
    const net_http_header_t headers[] = {
        {"Accept", ""}, // 空串值：拼错了哪一段，直接跳过
    };
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = headers,
        .header_count = sizeof headers / sizeof headers[0],
        .body = body,
        .body_cap = sizeof body,
        .body_len = NULL,
        .status_out = NULL,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(demo_http_client_header_times("Accept") == 0); // 没被发出去
    assert(demo_http_client_header_times("User-Agent") == 1);
}

static void test_ex_oversized_body_is_truncated_and_flagged(void) {
    demo_http_client_reset();
    set_scenario(200, "0123456789", 10);

    char body[4]; // 只能放 3 字节内容
    size_t len = 0;
    int status = 0;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRUNCATED);
    assert(len == 3);
    assert(status == 200); // 截断：状态码已知，如实交出
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_empty_2xx_body_is_ok(void) {
    demo_http_client_reset();
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 204;
    sc.body = NULL;
    sc.body_len = 0;
    sc.fetch_headers_result = 0;
    sc.read_error_after = -1;
    demo_http_client_set_scenario(&sc);

    char body[8];
    size_t len_unused = 123;
    int status = 0;
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len_unused,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(len_unused == 0);
    assert(status == 204);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_ex_caller_user_agent_replaces_default(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[8];
    const net_http_header_t headers[] = {
        {"User-Agent", "Custom-Agent/2.0"},
    };
    const net_http_request_t req = {
        .url = "https://example.test/x",
        .headers = headers,
        .header_count = sizeof headers / sizeof headers[0],
        .body = body,
        .body_cap = sizeof body,
        .body_len = NULL,
        .status_out = NULL,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(demo_http_client_header_times("User-Agent") == 1); // 同名覆盖，不是追加
    assert(strcmp(demo_http_client_header_value(0), "Custom-Agent/2.0") == 0);
    assert(demo_http_client_header_overflow() == 0);
}


// ---- P6：方法与请求体 ----
//
// 管控面是第一个需要 POST + 请求体的调用方。桩记录方法与已发送的字节，因此
// "套餐调用恰好一次 POST、请求体就是 {}" 可以被逐字节断言，而不是靠抓包。

static void test_default_request_is_get_with_no_body(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[8];
    size_t len = 0;
    const net_http_request_t req = {
        .url = "https://example.test/weather",
        .headers = NULL,
        .header_count = 0,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = NULL,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(strcmp(demo_http_client_method_name(), "GET") == 0);
    assert(demo_http_client_open_write_len() == 0);
    assert(demo_http_client_write_calls() == 0);
    assert(demo_http_client_request_body_len() == 0);
    assert(demo_http_client_body_overflow() == 0);
}

// 既有薄包装（天气链路）也必须仍是 GET：新增字段不能改变旧行为。
static void test_thin_wrapper_stays_get(void) {
    demo_http_client_reset();
    set_scenario(200, "x", 1);

    char body[8];
    assert(net_http_get("https://example.test/weather", body, sizeof body, NULL, 1000) ==
           HTTP_RESULT_OK);
    assert(strcmp(demo_http_client_method_name(), "GET") == 0);
    assert(demo_http_client_write_calls() == 0);
}

static void test_post_sends_the_exact_body(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[32];
    size_t len = 0;
    int status = 0;
    const net_http_request_t req = {
        .url = "https://ark.example.test/?Action=GetAFPUsage&Version=2024-01-01",
        .headers = NULL,
        .header_count = 0,
        .method = "POST",
        .req_body = "{}",
        .req_body_len = 2,
        .body = body,
        .body_cap = sizeof body,
        .body_len = &len,
        .status_out = &status,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(strcmp(demo_http_client_method_name(), "POST") == 0);
    assert(demo_http_client_open_write_len() == 2);
    assert(demo_http_client_write_calls() == 1);
    assert(demo_http_client_request_body_len() == 2);
    assert(strcmp(demo_http_client_request_body(), "{}") == 0);
    assert(status == 200);
}

// 版本号/环境参数常带 JSON 体里的引号与逗号：桩必须原样记录，不能被当成 C 串截断。
static void test_post_body_is_copied_byte_for_byte(void) {
    static const char REQUEST[] = "{\"plan\":\"AgentPlan\"}";
    demo_http_client_reset();
    set_scenario(200, "{}", 2);

    char body[8];
    const net_http_request_t req = {
        .url = "https://billing.example.test/",
        .headers = NULL,
        .header_count = 0,
        .method = "POST",
        .req_body = REQUEST,
        .req_body_len = sizeof REQUEST - 1,
        .body = body,
        .body_cap = sizeof body,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_OK);
    assert(demo_http_client_request_body_len() == sizeof REQUEST - 1);
    assert(strcmp(demo_http_client_request_body(), REQUEST) == 0);
}

static void test_post_write_failure_is_transport(void) {
    demo_http_client_reset();
    set_scenario(200, "{}", 2);
    demo_http_client_scenario_t sc;
    memset(&sc, 0, sizeof sc);
    sc.status_code = 200;
    sc.fetch_headers_result = 2;
    sc.read_error_after = -1;
    sc.write_error = ESP_FAIL;
    demo_http_client_set_scenario(&sc);

    char body[8];
    const net_http_request_t req = {
        .url = "https://ark.example.test/",
        .headers = NULL,
        .header_count = 0,
        .method = "POST",
        .req_body = "{}",
        .req_body_len = 2,
        .body = body,
        .body_cap = sizeof body,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&req) == HTTP_RESULT_TRANSPORT);
    assert(demo_http_client_cleanup_count() == 1);
}

static void test_method_and_body_contract_is_enforced(void) {
    demo_http_client_reset();

    char body[8];

    // 未知方法：不透传给服务端，直接按非法参数拒绝。
    const net_http_request_t put = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .method = "PUT",
        .body = body,
        .body_cap = sizeof body,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&put) == HTTP_RESULT_TRANSPORT);

    // GET 带请求体：拒绝，而不是发出一个畸形请求。
    const net_http_request_t get_with_body = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .method = "GET",
        .req_body = "{}",
        .req_body_len = 2,
        .body = body,
        .body_cap = sizeof body,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&get_with_body) == HTTP_RESULT_TRANSPORT);

    // 有长度却没指针：调用方 bug，不能静默补齐成空体。
    const net_http_request_t missing_body = {
        .url = "https://example.test/x",
        .headers = NULL,
        .header_count = 0,
        .method = "POST",
        .req_body = NULL,
        .req_body_len = 2,
        .body = body,
        .body_cap = sizeof body,
        .timeout_ms = 1000,
    };
    assert(net_http_get_ex(&missing_body) == HTTP_RESULT_TRANSPORT);

    // 非法参数一个 socket 都不该开。
    assert(demo_http_client_init_count() == 0);
    assert(demo_http_client_cleanup_count() == 0);
}

int main(void) {
    test_success_streams_the_body_in_chunks();
    test_oversized_body_is_truncated_and_flagged();
    test_non_2xx_is_reported_even_with_a_body();
    test_empty_2xx_body_is_ok();
    test_open_timeout_is_distinguished();
    test_open_failure_is_transport();
    test_header_failure_is_transport();
    test_read_error_discards_the_partial_body();
    test_content_type_guards_successful_responses();
    test_invalid_arguments_do_not_touch_the_network();
    test_ex_weather_shape_sets_no_authorization();
    test_ex_usage_shape_sets_authorization_exactly_once();
    test_ex_invalid_arguments_zero_the_length();
    test_ex_null_headers_with_count_are_rejected();
    test_ex_non_2xx_reports_status_and_body();
    test_ex_open_timeout_is_distinguished();
    test_ex_open_failure_is_transport();
    test_ex_header_fetch_failure_is_transport();
    test_ex_read_error_keeps_status_and_zero_length();
    test_ex_content_type_guard_still_applies();
    test_ex_empty_value_header_is_skipped();
    test_ex_caller_user_agent_replaces_default();
    test_ex_oversized_body_is_truncated_and_flagged();
    test_ex_empty_2xx_body_is_ok();
    test_default_request_is_get_with_no_body();
    test_thin_wrapper_stays_get();
    test_post_sends_the_exact_body();
    test_post_body_is_copied_byte_for_byte();
    test_post_write_failure_is_transport();
    test_method_and_body_contract_is_enforced();
    puts("net http tests: PASS");
    return 0;
}
