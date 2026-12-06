// main/volc_sign.c —— 火山引擎 V4 请求签名的实现。契约见 volc_sign.h。
//
// 签名算法在官方《API 签名》文档里有逐字节的示例（2026-12-03 读取）。本文件把
// 其中 GET 示例的规范请求哈希与最终签名原样搬进了主机测试，作为已知答案测试，
// 因此这里的 SHA-256/HMAC 实现是否正确不靠"看起来像"，而靠公开样例比对。
#include "volc_sign.h"

#include <stdio.h>
#include <string.h>

// ---- SHA-256 ----
//
// 纯 C 实现（FIPS 180-4）。不用 mbedTLS 的理由见头文件：主机测试要能直接链接本
// 翻译单元。上下文是定长结构，不分配堆内存。
static const uint32_t SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static const uint32_t SHA256_H0[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
};

typedef struct {
    uint32_t state[8];
    uint64_t total; // 已喂入的字节数（补位要用它）
    uint8_t  buf[64];
    size_t   fill;
} sha256_ctx_t;

static uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static uint32_t load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static void store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void sha256_compress(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (size_t i = 0; i < 16; i++) {
        w[i] = load_be32(&block[i * 4]);
    }
    for (size_t i = 16; i < 64; i++) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (size_t i = 0; i < 64; i++) {
        const uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = h + s1 + ch + SHA256_K[i] + w[i];
        const uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

static void sha256_init(sha256_ctx_t *ctx) {
    memcpy(ctx->state, SHA256_H0, sizeof ctx->state);
    ctx->total = 0;
    ctx->fill = 0;
}

static void sha256_feed_block(sha256_ctx_t *ctx, const uint8_t *block) {
    sha256_compress(ctx->state, block);
}

static void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    if (data == NULL || len == 0) {
        return;
    }
    ctx->total += (uint64_t)len;
    size_t offset = 0;
    if (ctx->fill > 0) {
        const size_t take = 64 - ctx->fill;
        const size_t n = len < take ? len : take;
        memcpy(ctx->buf + ctx->fill, data, n);
        ctx->fill += n;
        offset += n;
        if (ctx->fill == 64) {
            sha256_feed_block(ctx, ctx->buf);
            ctx->fill = 0;
        }
    }
    while (len - offset >= 64) {
        sha256_feed_block(ctx, &data[offset]);
        offset += 64;
    }
    if (offset < len) {
        ctx->fill = len - offset;
        memcpy(ctx->buf, &data[offset], ctx->fill);
    }
}

static void sha256_final(sha256_ctx_t *ctx, uint8_t out[VOLC_SHA256_LEN]) {
    const uint64_t bit_len = ctx->total * 8u;
    ctx->buf[ctx->fill++] = 0x80;
    if (ctx->fill > 56) {
        memset(ctx->buf + ctx->fill, 0, 64 - ctx->fill);
        sha256_feed_block(ctx, ctx->buf);
        ctx->fill = 0;
    }
    memset(ctx->buf + ctx->fill, 0, 56 - ctx->fill);
    store_be32(&ctx->buf[56], (uint32_t)(bit_len >> 32));
    store_be32(&ctx->buf[60], (uint32_t)bit_len);
    sha256_feed_block(ctx, ctx->buf);
    // ctx 之后不再使用，fill 不复位也无所谓。
    for (size_t i = 0; i < 8; i++) {
        store_be32(&out[i * 4], ctx->state[i]);
    }
}

void volc_sha256(const uint8_t *data, size_t len, uint8_t out[VOLC_SHA256_LEN]) {
    if (out == NULL) {
        return;
    }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}

void volc_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t data_len,
                     uint8_t out[VOLC_SHA256_LEN]) {
    uint8_t k[64];
    uint8_t pad[64];
    uint8_t inner[VOLC_SHA256_LEN];

    if (out == NULL) {
        return;
    }

    // 超过块长的 key 先 SHA-256 压到 32 字节，再用零补齐到 64 字节。
    memset(k, 0, sizeof k);
    if (key != NULL && key_len > 64) {
        volc_sha256(key, key_len, k);
    } else if (key != NULL && key_len > 0) {
        memcpy(k, key, key_len);
    }

    // 内层：SHA256(K ^ ipad || data)。分两段喂入，不拼接、不分配。
    for (size_t i = 0; i < 64; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x36u);
    }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, pad, 64);
    sha256_update(&ctx, data, data_len);
    sha256_final(&ctx, inner);

    // 外层：SHA256(K ^ opad || inner)。
    for (size_t i = 0; i < 64; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x5cu);
    }
    sha256_init(&ctx);
    sha256_update(&ctx, pad, 64);
    sha256_update(&ctx, inner, sizeof inner);
    sha256_final(&ctx, out);
}

bool volc_hex_encode(const uint8_t *data, size_t len, char *out, size_t cap) {
    static const char HEX[] = "0123456789abcdef";

    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (data == NULL) {
        len = 0;
    }
    if (cap < len * 2u + 1u) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = HEX[(data[i] >> 4) & 0x0fu];
        out[i * 2 + 1] = HEX[data[i] & 0x0fu];
    }
    out[len * 2] = '\0';
    return true;
}

// ---- X-Date ----

// 公历转换：epoch 天数 → 年月日（Howard Hinnant 的 civil_from_days 算法）。
// 不用 gmtime：主机与固件的时区/locale 处理不同，而签名要求严格 UTC。
static void civil_from_days(int64_t z, int *year, unsigned *month, unsigned *day) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = (int64_t)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    *year = (int)(y + (m <= 2));
    *month = m;
    *day = d;
}

bool volc_format_x_date(int64_t epoch_seconds, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (epoch_seconds < VOLC_X_DATE_MIN_EPOCH || epoch_seconds >= VOLC_X_DATE_MAX_EPOCH) {
        return false;
    }
    if (cap < 17) {
        return false;
    }

    const int64_t days = epoch_seconds / 86400;
    const int64_t secs_of_day = epoch_seconds % 86400;
    int year = 0;
    unsigned month = 0, day = 0;
    civil_from_days(days, &year, &month, &day);

    const unsigned hour = (unsigned)(secs_of_day / 3600);
    const unsigned minute = (unsigned)((secs_of_day / 60) % 60);
    const unsigned second = (unsigned)(secs_of_day % 60);

    // 手写定宽格式：签名要求严格 16 字节，snprintf 的 locale/溢出行为在 newlib 上
    // 不值得依赖。
    char text[VOLC_X_DATE_LEN];
    size_t n = 0;
    text[n++] = (char)('0' + (year / 1000) % 10);
    text[n++] = (char)('0' + (year / 100) % 10);
    text[n++] = (char)('0' + (year / 10) % 10);
    text[n++] = (char)('0' + year % 10);
    text[n++] = (char)('0' + (int)(month / 10) % 10);
    text[n++] = (char)('0' + (int)month % 10);
    text[n++] = (char)('0' + (int)(day / 10) % 10);
    text[n++] = (char)('0' + (int)day % 10);
    text[n++] = 'T';
    text[n++] = (char)('0' + (int)(hour / 10) % 10);
    text[n++] = (char)('0' + (int)hour % 10);
    text[n++] = (char)('0' + (int)(minute / 10) % 10);
    text[n++] = (char)('0' + (int)minute % 10);
    text[n++] = (char)('0' + (int)(second / 10) % 10);
    text[n++] = (char)('0' + (int)second % 10);
    text[n++] = 'Z';
    text[n] = '\0';
    memcpy(buf, text, n + 1);
    return true;
}

// 16 字符的 YYYYMMDDTHHMMSSZ 是否是合法形状。调用方给的 X-Date 只在测试里出现，
// 但它和 now_epoch 走同一套校验，避免测试夹具与设备路径行为分叉。
static bool x_date_is_valid(const char *text) {
    if (text == NULL || strlen(text) != 16) {
        return false;
    }
    for (size_t i = 0; i < 8; i++) {
        if (text[i] < '0' || text[i] > '9') return false;
    }
    if (text[8] != 'T') return false;
    for (size_t i = 9; i < 15; i++) {
        if (text[i] < '0' || text[i] > '9') return false;
    }
    return text[15] == 'Z';
}

// ---- 规范请求 ----

// 有界字符串拼接器。任何一次溢出都把 ok 置 false，调用方最后一并检查，
// 避免每处 snprintf 都写一遍返回值判断。
typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    bool   ok;
} sb_t;

static void sb_puts(sb_t *sb, const char *text) {
    if (!sb->ok) return;
    if (text == NULL) {
        sb->ok = false;
        return;
    }
    const size_t n = strlen(text);
    if (sb->len + n >= sb->cap) {
        sb->ok = false;
        return;
    }
    memcpy(sb->buf + sb->len, text, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_putc(sb_t *sb, char c) {
    if (!sb->ok) return;
    if (sb->len + 1 >= sb->cap) {
        sb->ok = false;
        return;
    }
    sb->buf[sb->len++] = c;
    sb->buf[sb->len] = '\0';
}

// 规范请求的长度上界：方法 8 + 路径 128 + 查询 128 + 请求头（host 64 + x-date 24 +
// 摘要 64 + content-type 23 + 标签 60）+ 已签名头 64 + 载荷摘要 64 + 换行 10。
// 取 768 留足余量；溢出按非法输入 fail-closed。
#define VOLC_CANONICAL_MAX 768
#define VOLC_STRING_TO_SIGN_MAX 256
#define VOLC_HOST_MAX 64
#define VOLC_PATH_MAX 128
#define VOLC_QUERY_MAX 128
#define VOLC_SERVICE_MAX 16
#define VOLC_REGION_MAX 16
#define VOLC_AK_MAX 64
#define VOLC_SK_MAX 128

static bool field_len_ok(const char *s, size_t max_len) {
    if (s == NULL) return false;
    return strlen(s) < max_len;
}

bool volc_sign_build(const volc_sign_input_t *in, volc_sign_output_t *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof *out);
    if (in == NULL) {
        return false;
    }

    // 输入形状检查。所有字段都是定长/有界，超长直接拒绝而不是截断：
    // 截断后签出来的名与真实请求对不上，服务端只会回一个误导性的签名错误。
    const bool is_post = in->kind == VOLC_SIGN_POST;
    if (in->kind != VOLC_SIGN_GET && in->kind != VOLC_SIGN_POST) {
        return false;
    }
    if (!field_len_ok(in->host, VOLC_HOST_MAX) || !field_len_ok(in->path, VOLC_PATH_MAX) ||
        !field_len_ok(in->query, VOLC_QUERY_MAX) ||
        !field_len_ok(in->service, VOLC_SERVICE_MAX) ||
        !field_len_ok(in->region, VOLC_REGION_MAX) ||
        !field_len_ok(in->access_key, VOLC_AK_MAX) ||
        !field_len_ok(in->secret_key, VOLC_SK_MAX)) {
        return false;
    }
    if (!is_post && in->body != NULL && in->body[0] != '\0') {
        return false; // GET 不带请求体
    }
    if (is_post && in->body == NULL) {
        return false; // POST 必须给出请求体（签名覆盖它）
    }

    // X-Date：调用方给了就校验形状，否则按 epoch 格式化。
    if (in->x_date != NULL) {
        if (!x_date_is_valid(in->x_date)) {
            return false;
        }
        // x_date 已校验为 16 字符；只复制它自己的长度，不能按目标缓冲大小复制，
        // 否则会读过源字符串的结尾。
        memcpy(out->x_date, in->x_date, strlen(in->x_date) + 1);
    } else if (!volc_format_x_date(in->now_epoch, out->x_date, sizeof out->x_date)) {
        return false;
    }

    // 请求体摘要。GET 是空串的 SHA-256（e3b0c442…），服务端也按空体计算。
    {
        uint8_t digest[VOLC_SHA256_LEN];
        const char *body = is_post ? in->body : "";
        const size_t body_len = is_post ? strlen(body) : 0;
        volc_sha256((const uint8_t *)body, body_len, digest);
        if (!volc_hex_encode(digest, VOLC_SHA256_LEN, out->content_sha256,
                             sizeof out->content_sha256)) {
            return false;
        }
    }

    // 已签名头：GET 是 host;x-date；POST 追加 content-type 与 x-content-sha256。
    // 顺序按名称 ASCII 升序，与 CanonicalHeaders 一致（官方要求两者顺序对应）。
    if (is_post) {
        memcpy(out->signed_headers, "content-type;host;x-content-sha256;x-date",
               sizeof "content-type;host;x-content-sha256;x-date");
    } else {
        memcpy(out->signed_headers, "host;x-date", sizeof "host;x-date");
    }

    // 规范请求。规范请求头块每一行以 '\n' 结尾，块本身再以 '\n' 结束，
    // 因此它与已签名头清单之间会有一个空行——官方示例就是这个形状。
    char canonical[VOLC_CANONICAL_MAX];
    sb_t sb = {.buf = canonical, .cap = sizeof canonical, .len = 0, .ok = true};
    sb.buf[0] = '\0';
    sb_puts(&sb, is_post ? "POST" : "GET");
    sb_putc(&sb, '\n');
    sb_puts(&sb, in->path);
    sb_putc(&sb, '\n');
    sb_puts(&sb, in->query);
    sb_putc(&sb, '\n');
    if (is_post) {
        sb_puts(&sb, "content-type:application/json\n");
    }
    sb_puts(&sb, "host:");
    sb_puts(&sb, in->host);
    sb_putc(&sb, '\n');
    if (is_post) {
        sb_puts(&sb, "x-content-sha256:");
        sb_puts(&sb, out->content_sha256);
        sb_putc(&sb, '\n');
    }
    sb_puts(&sb, "x-date:");
    sb_puts(&sb, out->x_date);
    sb_putc(&sb, '\n');
    sb_putc(&sb, '\n');
    sb_puts(&sb, out->signed_headers);
    sb_putc(&sb, '\n');
    sb_puts(&sb, out->content_sha256);
    if (!sb.ok) {
        return false;
    }

    // 规范请求的摘要。测试拿它比对官方文档里的样例。
    {
        uint8_t digest[VOLC_SHA256_LEN];
        volc_sha256((const uint8_t *)canonical, sb.len, digest);
        if (!volc_hex_encode(digest, VOLC_SHA256_LEN, out->canonical_sha256,
                             sizeof out->canonical_sha256)) {
            return false;
        }
    }

    // 凭证范围：YYYYMMDD/区域/服务/request。日期只是 X-Date 的前 8 位。
    char date8[9];
    memcpy(date8, out->x_date, 8);
    date8[8] = '\0';

    char scope[64];
    {
        sb_t sc = {.buf = scope, .cap = sizeof scope, .len = 0, .ok = true};
        sc.buf[0] = '\0';
        sb_puts(&sc, date8);
        sb_putc(&sc, '/');
        sb_puts(&sc, in->region);
        sb_putc(&sc, '/');
        sb_puts(&sc, in->service);
        sb_puts(&sc, "/request");
        if (!sc.ok) return false;
    }

    // 待签字符串 = 算法 \n X-Date \n 凭证范围 \n 规范请求摘要。
    char to_sign[VOLC_STRING_TO_SIGN_MAX];
    {
        sb_t ts = {.buf = to_sign, .cap = sizeof to_sign, .len = 0, .ok = true};
        ts.buf[0] = '\0';
        sb_puts(&ts, "HMAC-SHA256");
        sb_putc(&ts, '\n');
        sb_puts(&ts, out->x_date);
        sb_putc(&ts, '\n');
        sb_puts(&ts, scope);
        sb_putc(&ts, '\n');
        sb_puts(&ts, out->canonical_sha256);
        if (!ts.ok) return false;
    }

    // 签名密钥链。每一层都用上一层的原始二进制摘要作 key（官方 SDK 示例如此）。
    uint8_t k_date[VOLC_SHA256_LEN], k_region[VOLC_SHA256_LEN];
    uint8_t k_service[VOLC_SHA256_LEN], k_signing[VOLC_SHA256_LEN];
    volc_hmac_sha256((const uint8_t *)in->secret_key, strlen(in->secret_key),
                     (const uint8_t *)date8, 8, k_date);
    volc_hmac_sha256(k_date, sizeof k_date, (const uint8_t *)in->region,
                     strlen(in->region), k_region);
    volc_hmac_sha256(k_region, sizeof k_region, (const uint8_t *)in->service,
                     strlen(in->service), k_service);
    volc_hmac_sha256(k_service, sizeof k_service, (const uint8_t *)"request", 7, k_signing);

    {
        uint8_t signature[VOLC_SHA256_LEN];
        volc_hmac_sha256(k_signing, sizeof k_signing, (const uint8_t *)to_sign,
                         strlen(to_sign), signature);
        if (!volc_hex_encode(signature, VOLC_SHA256_LEN, out->signature,
                             sizeof out->signature)) {
            return false;
        }
    }

    // Authorization 头。凭据只出现在这里，本文件不打印任何内容。
    {
        const size_t needed = strlen("HMAC-SHA256 Credential=, SignedHeaders=, Signature=") +
                              strlen(in->access_key) + strlen(scope) +
                              strlen(out->signed_headers) + strlen(out->signature) + 1;
        if (needed > sizeof out->authorization) {
            return false;
        }
        const int written = snprintf(out->authorization, sizeof out->authorization,
                                     "HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s",
                                     in->access_key, scope, out->signed_headers,
                                     out->signature);
        if (written < 0 || (size_t)written >= sizeof out->authorization) {
            return false;
        }
    }
    return true;
}
