// tests/test_volc_sign.c —— 火山引擎 V4 签名的主机测试（已知答案）。
//
// 目标是"逐字节对得上公开样例"，不是"看起来像签名"：
//   - SHA-256 用 NIST 的已知摘要（空串与 "{}"）；
//   - HMAC 用 RFC 4231 的第 1、2、6 号向量（第 6 号覆盖"key 超过 64 字节"）；
//   - 规范请求用官方《API 签名》文档里 GET 样例的哈希
//     43171c1658c64b5db55c58d54988a4598d2d09a5613136beaa5eef40eae6e2c1；
//   - 签名用独立实现（Python hashlib/hmac，按文档步骤算）记下的期望值。
//
// 夹具里的 AK/SK 是明显的假值，不是任何真实凭据；仓库的机密模式也不会命中。
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "volc_sign.h"

static const char *hex32(const uint8_t digest[VOLC_SHA256_LEN]) {
    static char text[VOLC_HEX_LEN];
    assert(volc_hex_encode(digest, VOLC_SHA256_LEN, text, sizeof text));
    return text;
}

static void test_sha256_known_answers(void) {
    uint8_t digest[VOLC_SHA256_LEN];
    volc_sha256(NULL, 0, digest);
    assert(strcmp(hex32(digest),
                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    volc_sha256((const uint8_t *)"{}", 2, digest);
    assert(strcmp(hex32(digest),
                  "44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a") == 0);

    // 长输入跨多个块（100 字节 = 1 块 + 补位块），覆盖 update 的分块路径。
    static const char LONG[] =
        "abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz0123456789"
        "abcdefghijklmnopqrstuvwxyz0123456789";
    volc_sha256((const uint8_t *)LONG, strlen(LONG), digest);
    assert(strlen(hex32(digest)) == 64);
}

static void test_hmac_rfc4231_vectors(void) {
    uint8_t digest[VOLC_SHA256_LEN];

    // 用例 1：key = 20 个 0x0b。
    uint8_t key1[20];
    memset(key1, 0x0b, sizeof key1);
    volc_hmac_sha256(key1, sizeof key1, (const uint8_t *)"Hi There", 8, digest);
    assert(strcmp(hex32(digest),
                  "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7") == 0);

    // 用例 2：短 key。
    volc_hmac_sha256((const uint8_t *)"Jefe", 4,
                     (const uint8_t *)"what do ya want for nothing?", 28, digest);
    assert(strcmp(hex32(digest),
                  "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843") == 0);

    // 用例 6：key 超过块长（131 字节 0xaa），走"先哈希 key"的分支。
    uint8_t key6[131];
    memset(key6, 0xaa, sizeof key6);
    volc_hmac_sha256(key6, sizeof key6,
                     (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First",
                     54, digest);
    assert(strcmp(hex32(digest),
                  "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54") == 0);
}

static void test_hex_encode_contract(void) {
    const uint8_t data[] = {0x00, 0x0f, 0xa0, 0xff};
    char buf[9];
    assert(volc_hex_encode(data, sizeof data, buf, sizeof buf));
    assert(strcmp(buf, "000fa0ff") == 0);

    // 容量差一个就拒绝，并清空输出：半截摘要没法比对，只会误导。
    char small[8];
    assert(!volc_hex_encode(data, sizeof data, small, sizeof small));
    assert(small[0] == '\0');

    assert(!volc_hex_encode(data, sizeof data, NULL, 9));
    assert(!volc_hex_encode(data, sizeof data, buf, 0));

    // 空输入是合法的（GET 的请求体摘要）。
    assert(volc_hex_encode(NULL, 0, buf, sizeof buf));
    assert(buf[0] == '\0');
}

static void test_x_date_formatting(void) {
    char buf[VOLC_X_DATE_LEN];

    assert(volc_format_x_date(1796292000LL, buf, sizeof buf)); // 2026-12-03T10:00:00Z
    assert(strcmp(buf, "20261203T100000Z") == 0);

    assert(volc_format_x_date(1767225600LL, buf, sizeof buf)); // 2026-01-01T00:00:00Z
    assert(strcmp(buf, "20260101T000000Z") == 0);

    // 闰年 2 月 29 日与跨日边界。
    assert(volc_format_x_date(1709164800LL, buf, sizeof buf)); // 2024-02-29T00:00:00Z
    assert(strcmp(buf, "20240229T000000Z") == 0);

    // 不可信窗口：早于 2024 或晚于 2100，以及容量不足，都必须拒绝并清空。
    assert(!volc_format_x_date(0LL, buf, sizeof buf));
    assert(buf[0] == '\0');
    assert(!volc_format_x_date(-1LL, buf, sizeof buf));
    assert(!volc_format_x_date(VOLC_X_DATE_MAX_EPOCH, buf, sizeof buf));
    char small[8];
    assert(!volc_format_x_date(1796292000LL, small, sizeof small));
    assert(small[0] == '\0');
}

// 官方《API 签名》文档的 GET 样例：
//   host billing.volcengineapi.com，查询串 Action=QueryBalanceAcct&Version=2022-01-01，
//   X-Date 20250329T180937Z，已签名头 host;x-date。
// 文档给出规范请求哈希 43171c16…。该哈希不依赖 AK/SK，所以这里用假凭据即可复现。
static void test_balance_call_canonical_request_matches_the_documented_sample(void) {
    const volc_sign_input_t in = {
        .kind = VOLC_SIGN_GET,
        .host = "billing.volcengineapi.com",
        .path = "/",
        .query = "Action=QueryBalanceAcct&Version=2022-01-01",
        .body = NULL,
        .service = "billing",
        .region = "cn-beijing",
        .access_key = "AK_TEST_ACCESS_KEY",
        .secret_key = "SK_TEST_SECRET_KEY_0123456789",
        .x_date = "20250329T180937Z",
    };
    volc_sign_output_t out;
    assert(volc_sign_build(&in, &out));
    assert(strcmp(out.signed_headers, "host;x-date") == 0);
    assert(strcmp(out.x_date, "20250329T180937Z") == 0);
    assert(strcmp(out.canonical_sha256,
                  "43171c1658c64b5db55c58d54988a4598d2d09a5613136beaa5eef40eae6e2c1") == 0);
    assert(strcmp(out.content_sha256,
                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    // 签名由独立实现（Python hashlib/hmac）按文档步骤算出，与 C 实现无关。
    assert(strcmp(out.signature,
                  "6d12da985cf43f8de117b35418ee53b752ddbc6149bae2bb798d56115bfaa13f") == 0);
    assert(strcmp(out.authorization,
                  "HMAC-SHA256 Credential=AK_TEST_ACCESS_KEY/20250329/cn-beijing/billing/"
                  "request, SignedHeaders=host;x-date, Signature="
                  "6d12da985cf43f8de117b35418ee53b752ddbc6149bae2bb798d56115bfaa13f") == 0);
}

// 套餐调用是 POST + JSON 体。期望值同样由独立实现按文档步骤算出：
//   X-Date 20261203T100000Z，host ark.cn-beijing.volcengineapi.com，service ark，
//   body {}，已签名头 content-type;host;x-content-sha256;x-date。
static void test_plan_call_signature_known_answer(void) {
    const volc_sign_input_t in = {
        .kind = VOLC_SIGN_POST,
        .host = "ark.cn-beijing.volcengineapi.com",
        .path = "/",
        .query = "Action=GetAFPUsage&Version=2024-01-01",
        .body = "{}",
        .service = "ark",
        .region = "cn-beijing",
        .access_key = "AK_TEST_ACCESS_KEY",
        .secret_key = "SK_TEST_SECRET_KEY_0123456789",
        .x_date = "20261203T100000Z",
    };
    volc_sign_output_t out;
    assert(volc_sign_build(&in, &out));
    assert(strcmp(out.signed_headers, "content-type;host;x-content-sha256;x-date") == 0);
    assert(strcmp(out.content_sha256,
                  "44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a") == 0);
    assert(strcmp(out.canonical_sha256,
                  "8b1c4434c9fd963a873ff31425411f72bac6aedad7d70368385cb628608dbb49") == 0);
    assert(strcmp(out.signature,
                  "4815f88af17c58019587dba182c1c79e56c81ceba327f219622c6b9069577a5f") == 0);
    assert(strcmp(out.authorization,
                  "HMAC-SHA256 Credential=AK_TEST_ACCESS_KEY/20261203/cn-beijing/ark/request, "
                  "SignedHeaders=content-type;host;x-content-sha256;x-date, Signature="
                  "4815f88af17c58019587dba182c1c79e56c81ceba327f219622c6b9069577a5f") == 0);
}

// now_epoch 路径与显式 X-Date 路径必须得到同一个签名：设备上没有"测试专用分支"，
// 时钟只负责把 epoch 格式化成同一个 16 字符串。
static void test_epoch_and_explicit_date_paths_agree(void) {
    const volc_sign_input_t explicit_in = {
        .kind = VOLC_SIGN_POST,
        .host = "ark.cn-beijing.volcengineapi.com",
        .path = "/",
        .query = "Action=GetAFPUsage&Version=2024-01-01",
        .body = "{}",
        .service = "ark",
        .region = "cn-beijing",
        .access_key = "AK_TEST_ACCESS_KEY",
        .secret_key = "SK_TEST_SECRET_KEY_0123456789",
        .x_date = "20261203T100000Z",
    };
    volc_sign_input_t epoch_in = explicit_in;
    epoch_in.x_date = NULL;
    epoch_in.now_epoch = 1796292000LL;

    volc_sign_output_t a, b;
    assert(volc_sign_build(&explicit_in, &a));
    assert(volc_sign_build(&epoch_in, &b));
    assert(strcmp(a.x_date, b.x_date) == 0);
    assert(strcmp(a.canonical_sha256, b.canonical_sha256) == 0);
    assert(strcmp(a.signature, b.signature) == 0);
    assert(strcmp(a.authorization, b.authorization) == 0);
}

static void test_invalid_inputs_fail_closed(void) {
    const volc_sign_input_t valid_get = {
        .kind = VOLC_SIGN_GET,
        .host = "billing.volcengineapi.com",
        .path = "/",
        .query = "Action=QueryBalanceAcct&Version=2022-01-01",
        .body = NULL,
        .service = "billing",
        .region = "cn-beijing",
        .access_key = "AK_TEST_ACCESS_KEY",
        .secret_key = "SK_TEST_SECRET_KEY_0123456789",
        .x_date = "20250329T180937Z",
    };
    volc_sign_output_t out;
    memset(&out, 0xAA, sizeof out);

    assert(!volc_sign_build(NULL, &out));
    assert(out.signature[0] == '\0');
    assert(!volc_sign_build(&valid_get, NULL));

    // GET 带请求体：拒绝，避免签一个实际会被发出的畸形请求。
    volc_sign_input_t get_with_body = valid_get;
    get_with_body.body = "{}";
    assert(!volc_sign_build(&get_with_body, &out));

    // POST 没有请求体：签名覆盖请求体，缺体只能 fail-closed。
    volc_sign_input_t post_without_body = valid_get;
    post_without_body.kind = VOLC_SIGN_POST;
    post_without_body.body = NULL;
    assert(!volc_sign_build(&post_without_body, &out));

    // 非法 X-Date 形状。
    volc_sign_input_t bad_date = valid_get;
    bad_date.x_date = "2026-12-03T10:00:00Z";
    assert(!volc_sign_build(&bad_date, &out));
    bad_date.x_date = "2026120T100000Z"; // 少一位
    assert(!volc_sign_build(&bad_date, &out));

    // 不可信 epoch。
    volc_sign_input_t bad_epoch = valid_get;
    bad_epoch.x_date = NULL;
    bad_epoch.now_epoch = 0;
    assert(!volc_sign_build(&bad_epoch, &out));

    // 超长字段：拒绝而不是截断后签名。
    volc_sign_input_t long_host = valid_get;
    char host[80];
    memset(host, 'a', sizeof host);
    host[sizeof host - 1] = '\0';
    long_host.host = host;
    assert(!volc_sign_build(&long_host, &out));

    // 未知 kind。
    volc_sign_input_t unknown = valid_get;
    unknown.kind = (volc_sign_kind_t)99;
    assert(!volc_sign_build(&unknown, &out));
}

int main(void) {
    test_sha256_known_answers();
    test_hmac_rfc4231_vectors();
    test_hex_encode_contract();
    test_x_date_formatting();
    test_balance_call_canonical_request_matches_the_documented_sample();
    test_plan_call_signature_known_answer();
    test_epoch_and_explicit_date_paths_agree();
    test_invalid_inputs_fail_closed();
    puts("volc sign tests: PASS");
    return 0;
}
