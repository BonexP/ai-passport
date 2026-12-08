// tests/test_volc_source.c —— 火山管控面请求组装、解析、错误映射与格式化的主机测试。
//
// 报文取自官方文档（2026-12-03 读取）的响应示例：AFP 的 Quota/Used 是字符串，
// ResetTime 是 epoch 毫秒整数；余额金额全是字符串。本文件锁定三条取舍：
//   - 缺窗口是合法的（页面隐藏该行），窗口存在但字段坏则整份失败；
//   - 定点整数，解析之后没有浮点；三位小数、指数、尾随垃圾都拒绝；
//   - 非 2xx 先看 ResponseMetadata.Error.Code，再按状态码兜底。
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "volc_source.h"

// 文档里的套餐响应（压缩成一行）。字段表把 Quota/Used 写成 string，这里先保留
// 文档形态，另有 test_plan_accepts_numeric_afp_fields 覆盖实测的数字形态。
static const char PLAN_OK[] =
    "{"
    "\"ResponseMetadata\":{\"RequestId\":\"r1\",\"Action\":\"GetAFPUsage\","
    "\"Version\":\"2024-01-01\",\"Service\":\"ark\",\"Region\":\"cn-beijing\"},"
    "\"Result\":{"
    "\"PlanType\":\"Large\","
    "\"AFPFiveHour\":{\"Quota\":\"50.0\",\"Used\":\"12.5\","
    "\"SubscribeTime\":1778788800000,\"ResetTime\":1778806800000},"
    "\"AFPDaily\":{\"Quota\":\"100.0\",\"Used\":\"22.5\","
    "\"SubscribeTime\":1778716800000,\"ResetTime\":1778803200000},"
    "\"AFPWeekly\":{\"Quota\":\"500.0\",\"Used\":\"150.0\","
    "\"SubscribeTime\":1778457600000,\"ResetTime\":1779062400000},"
    "\"AFPMonthly\":{\"Quota\":\"2000.0\",\"Used\":\"850.5\","
    "\"SubscribeTime\":1777939200000,\"ResetTime\":1780531200000}"
    "}}";

// 文档里的余额响应。注意金额都是字符串。
static const char BALANCE_OK[] =
    "{"
    "\"ResponseMetadata\":{\"RequestId\":\"r2\",\"Action\":\"QueryBalanceAcct\","
    "\"Version\":\"2022-01-01\",\"Service\":\"billing\"},"
    "\"Result\":{"
    "\"AccountID\":210000000,"
    "\"ArrearsBalance\":\"1.01\","
    "\"AvailableBalance\":\"77.01\","
    "\"CashBalance\":\"83.01\","
    "\"CreditLimit\":\"0.01\","
    "\"FreezeAmount\":\"5.01\""
    "}}";

static const char AK[] = "AK_TEST_ACCESS_KEY";
static const char SK[] = "SK_TEST_SECRET_KEY_0123456789";

// ---- URL ----

static void test_urls_are_fixed_and_credential_free(void) {
    char url[VOLC_URL_MAX];
    assert(volc_plan_url_build(url, sizeof url));
    assert(strcmp(url, "https://ark.cn-beijing.volcengineapi.com/"
                       "?Action=GetAFPUsage&Version=2024-01-01") == 0);
    assert(strstr(url, AK) == NULL);
    assert(strstr(url, SK) == NULL);
    assert(strstr(url, "Credential") == NULL);

    assert(volc_balance_url_build(url, sizeof url));
    assert(strcmp(url, "https://billing.volcengineapi.com/"
                       "?Action=QueryBalanceAcct&Version=2022-01-01") == 0);
    assert(strstr(url, AK) == NULL);
    assert(strstr(url, SK) == NULL);

    // 缓冲不足：失败并清空，绝不返回半截 URL。
    char small[8];
    assert(!volc_plan_url_build(small, sizeof small));
    assert(small[0] == '\0');
    assert(!volc_balance_url_build(small, sizeof small));
    assert(!volc_plan_url_build(NULL, 64));
    assert(!volc_plan_url_build(url, 0));
}


// 实测响应里 Quota/Used 是 JSON 数字，且小数可达四位（1496.419、6975.4319）。
// 这里用等形不等值的假数据锁定"数字形态"与四舍五入到 1e-2 的规则。
static void test_plan_accepts_numeric_afp_fields(void) {
    static const char PLAN_NUMERIC[] =
        "{\"Result\":{\"PlanType\":\"small\","
        "\"AFPFiveHour\":{\"Quota\":2000,\"Used\":123.4567,"
        "\"SubscribeTime\":1796304097000,\"ResetTime\":1796322097000},"
        "\"AFPDaily\":{\"Quota\":10000,\"Used\":0},"
        "\"AFPWeekly\":{\"Quota\":7000,\"Used\":456.789},"
        "\"AFPMonthly\":{\"Quota\":20000,\"Used\":9698.7186}}}";
    plan_state_t plan;
    assert(volc_parse_plan(PLAN_NUMERIC, &plan));
    assert(plan.has_data);
    assert(strcmp(plan.plan_type, "small") == 0);
    assert(plan.five_hour.has_data);
    assert(plan.five_hour.quota_1e2 == 200000);
    assert(plan.five_hour.used_1e2 == 12346); // 123.4567 → 123.46
    assert(plan.five_hour.has_reset);
    assert(plan.daily.used_1e2 == 0);
    assert(plan.weekly.used_1e2 == 45679); // 456.789 → 456.79
    assert(plan.monthly.used_1e2 == 969872); // 9698.7186 → 9698.72
}

// 字符串形态同样允许四位小数并四舍五入；这是文档形态与实测形态的共同下限。
static void test_plan_string_afp_rounds_to_hundredths(void) {
    static const char PLAN_STRING[] =
        "{\"Result\":{\"PlanType\":\"Large\","
        "\"AFPFiveHour\":{\"Quota\":\"50.005\",\"Used\":\"12.344\"}}}";
    plan_state_t plan;
    assert(volc_parse_plan(PLAN_STRING, &plan));
    assert(plan.five_hour.quota_1e2 == 5001); // 50.005 → 50.01（half up）
    assert(plan.five_hour.used_1e2 == 1234);  // 12.344 → 12.34
}

// ---- 已签名调用 ----

static void test_plan_call_is_a_signed_post_with_the_empty_object_body(void) {
    volc_call_t call;
    assert(volc_plan_call_build_at(AK, SK, "20261203T100000Z", &call));

    assert(strcmp(call.method, "POST") == 0);
    assert(strcmp(call.url, "https://ark.cn-beijing.volcengineapi.com/"
                            "?Action=GetAFPUsage&Version=2024-01-01") == 0);
    assert(call.has_body);
    assert(call.body_len == 2);
    assert(strcmp(call.body, "{}") == 0);
    assert(strcmp(call.content_type, "application/json") == 0);
    assert(strcmp(call.sign.x_date, "20261203T100000Z") == 0);
    assert(strcmp(call.sign.signed_headers,
                  "content-type;host;x-content-sha256;x-date") == 0);

    // 与 tests/test_volc_sign.c 的已知答案逐字节一致：这里验证的是"接线"，
    // 签名算法本身在那里验证。
    assert(strcmp(call.sign.authorization,
                  "HMAC-SHA256 Credential=AK_TEST_ACCESS_KEY/20261203/cn-beijing/ark/"
                  "request, SignedHeaders=content-type;host;x-content-sha256;x-date, "
                  "Signature=4815f88af17c58019587dba182c1c79e56c81ceba327f219622c6b9069577a5f") ==
           0);
}

static void test_balance_call_is_a_signed_get_without_a_body(void) {
    volc_call_t call;
    assert(volc_balance_call_build_at(AK, SK, "20250329T180937Z", &call));

    assert(strcmp(call.method, "GET") == 0);
    assert(strcmp(call.url, "https://billing.volcengineapi.com/"
                            "?Action=QueryBalanceAcct&Version=2022-01-01") == 0);
    assert(!call.has_body);
    assert(call.body_len == 0);
    assert(call.body[0] == '\0');
    assert(call.content_type[0] == '\0');
    assert(strcmp(call.sign.signed_headers, "host;x-date") == 0);
    assert(strcmp(call.sign.authorization,
                  "HMAC-SHA256 Credential=AK_TEST_ACCESS_KEY/20250329/cn-beijing/billing/"
                  "request, SignedHeaders=host;x-date, Signature="
                  "6d12da985cf43f8de117b35418ee53b752ddbc6149bae2bb798d56115bfaa13f") == 0);
}

static void test_epoch_and_explicit_date_call_paths_agree(void) {
    volc_call_t from_epoch;
    volc_call_t explicit_date;
    assert(volc_plan_call_build(AK, SK, 1796292000LL, &from_epoch));
    assert(volc_plan_call_build_at(AK, SK, "20261203T100000Z", &explicit_date));
    assert(strcmp(from_epoch.sign.authorization, explicit_date.sign.authorization) == 0);
}

static void test_call_build_rejects_missing_or_bad_credentials(void) {
    volc_call_t call;
    memset(&call, 0xAA, sizeof call);
    assert(!volc_plan_call_build(NULL, SK, 1796292000LL, &call));
    assert(!volc_plan_call_build(AK, NULL, 1796292000LL, &call));
    assert(!volc_plan_call_build("", SK, 1796292000LL, &call));
    assert(!volc_balance_call_build(AK, "", 1796292000LL, &call));
    assert(!volc_plan_call_build_at(AK, SK, "bad-date", &call));
    assert(!volc_plan_call_build(AK, SK, 0LL, &call)); // 时间不可信
}

// ---- 解析：套餐 ----

static void test_plan_parses_the_documented_payload(void) {
    plan_state_t plan;
    assert(volc_parse_plan(PLAN_OK, &plan));
    assert(plan.has_data);
    assert(strcmp(plan.plan_type, "Large") == 0);

    assert(plan.five_hour.has_data);
    assert(plan.five_hour.used_1e2 == 1250);
    assert(plan.five_hour.quota_1e2 == 5000);
    assert(plan.five_hour.has_reset);
    assert(plan.five_hour.reset_epoch_ms == 1778806800000LL);

    // AFPDaily 解析但不显示：这里仍验证它被正确读出。
    assert(plan.daily.used_1e2 == 2250);
    assert(plan.daily.quota_1e2 == 10000);

    assert(plan.weekly.used_1e2 == 15000);
    assert(plan.weekly.quota_1e2 == 50000);
    assert(plan.monthly.used_1e2 == 85050);
    assert(plan.monthly.quota_1e2 == 200000);
}

// 报文只给部分窗口是合法的：页面只显示存在的行，不能因此判整份失败。
static void test_plan_missing_windows_are_tolerated(void) {
    static const char PARTIAL[] =
        "{\"Result\":{\"PlanType\":\"Small\","
        "\"AFPFiveHour\":{\"Quota\":\"50.0\",\"Used\":\"12.5\"}}}";
    plan_state_t plan;
    assert(volc_parse_plan(PARTIAL, &plan));
    assert(plan.has_data);
    assert(strcmp(plan.plan_type, "Small") == 0);
    assert(plan.five_hour.has_data);
    assert(plan.five_hour.has_reset == false); // 没给 ResetTime：不编钟点
    assert(!plan.daily.has_data);
    assert(!plan.weekly.has_data);
    assert(!plan.monthly.has_data);
}

// 线上实测：5 小时窗口尚未启用时，服务端给它 SubscribeTime/ResetTime = -1。
// 这是"没有可显示的重置钟点"，不是坏报文；整份响应仍应解析成功。
static void test_plan_negative_reset_sentinel_means_no_clock(void) {
    static const char LIVE_UNUSED_FIVE_HOUR[] =
        "{\"Result\":{\"PlanType\":\"small\","
        "\"AFPFiveHour\":{\"Quota\":2000,\"Used\":0,\"SubscribeTime\":-1,\"ResetTime\":-1},"
        "\"AFPWeekly\":{\"Quota\":7000,\"Used\":3490.9253,"
        "\"SubscribeTime\":1796572800000,\"ResetTime\":1797177600000},"
        "\"AFPMonthly\":{\"Quota\":20000,\"Used\":13214.3239,"
        "\"SubscribeTime\":1794758399000,\"ResetTime\":1797350399000},"
        "\"AFPDaily\":{\"Quota\":10000,\"Used\":0,"
        "\"SubscribeTime\":1796659200000,\"ResetTime\":1796745600000}}}";

    plan_state_t plan;
    assert(volc_parse_plan(LIVE_UNUSED_FIVE_HOUR, &plan));
    assert(plan.has_data);
    assert(strcmp(plan.plan_type, "small") == 0);
    assert(plan.five_hour.has_data);
    assert(plan.five_hour.used_1e2 == 0);
    assert(plan.five_hour.quota_1e2 == 200000); // 2000 AFP
    assert(plan.five_hour.has_reset == false); // -1 = 窗口还没开始，不编钟点
    assert(plan.daily.has_data);
    assert(plan.weekly.used_1e2 == 349093);  // 3490.9253 → 3490.93
    assert(plan.weekly.quota_1e2 == 700000);
    assert(plan.monthly.used_1e2 == 1321432); // 13214.3239 → 13214.32
    assert(plan.monthly.quota_1e2 == 2000000);
}

// 窗口存在但字段坏了不能"当作缺失"：那会把坏报文显示成一张空卡片。
static void test_plan_present_window_with_bad_field_fails(void) {
    static const char MISSING_QUOTA[] =
        "{\"Result\":{\"PlanType\":\"Large\","
        "\"AFPFiveHour\":{\"Used\":\"12.5\"}}}";
    static const char NULL_WINDOW[] =
        "{\"Result\":{\"PlanType\":\"Large\",\"AFPFiveHour\":null}}";
    static const char NULL_QUOTA[] =
        "{\"Result\":{\"PlanType\":\"Large\","
        "\"AFPFiveHour\":{\"Quota\":null,\"Used\":\"12.5\"}}}";
    // 数字形态现在是被接受的（实测如此）；这里把类型错误换成布尔值。
    static const char BOOL_QUOTA[] =
        "{\"Result\":{\"PlanType\":\"Large\","
        "\"AFPFiveHour\":{\"Quota\":true,\"Used\":\"12.5\"}}}";
    static const char STRING_RESET[] =
        "{\"Result\":{\"PlanType\":\"Large\","
        "\"AFPFiveHour\":{\"Quota\":\"50.0\",\"Used\":\"12.5\",\"ResetTime\":\"1778806800000\"}}}";

    plan_state_t plan;
    assert(!volc_parse_plan(MISSING_QUOTA, &plan));
    assert(!volc_parse_plan(NULL_WINDOW, &plan));
    assert(!volc_parse_plan(NULL_QUOTA, &plan));
    assert(!volc_parse_plan(BOOL_QUOTA, &plan));
    assert(!volc_parse_plan(STRING_RESET, &plan));
}

static void test_plan_requires_a_valid_plan_type(void) {
    static const char MISSING[] = "{\"Result\":{\"AFPFiveHour\":{\"Quota\":\"1.0\",\"Used\":\"0.0\"}}}";
    static const char NULL_TYPE[] = "{\"Result\":{\"PlanType\":null}}";
    static const char EMPTY_TYPE[] = "{\"Result\":{\"PlanType\":\"\"}}";
    static const char LONG_TYPE[] = "{\"Result\":{\"PlanType\":\"1234567890123456\"}}";
    static const char ARRAY[] = "[]";
    static const char EMPTY_DOC[] = "";

    plan_state_t plan;
    assert(!volc_parse_plan(MISSING, &plan));
    assert(!volc_parse_plan(NULL_TYPE, &plan));
    assert(!volc_parse_plan(EMPTY_TYPE, &plan));
    assert(!volc_parse_plan(LONG_TYPE, &plan));
    assert(!volc_parse_plan(ARRAY, &plan));
    assert(!volc_parse_plan(EMPTY_DOC, &plan));
    assert(!volc_parse_plan(NULL, &plan));
    assert(!volc_parse_plan(PLAN_OK, NULL));
}

// AFP 字符串的解析契约：最多两位小数、不接受负号/指数/空白/尾随垃圾。
static void test_plan_afp_strings_are_strict(void) {
    const char *bad[] = {
        "\"12.55555\"", // 超过四位小数：口径变了，不能悄悄丢精度
        "\"-1.0\"", "\"1e3\"", "\"12.\"", "\"\"", "\"abc\"",
        "\" 12.5\"", "\"12.5x\"", "\"+12.5\"", "\"21474836.48\"",
        "-1",       // JSON 数字形态也不接受负值
        "1000000000", // JSON 数字超出 AFP 上界
    };
    char doc[256];
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        snprintf(doc, sizeof doc,
                 "{\"Result\":{\"PlanType\":\"Large\","
                 "\"AFPFiveHour\":{\"Quota\":%s,\"Used\":\"1.0\"}}}",
                 bad[i]);
        plan_state_t plan;
        assert(!volc_parse_plan(doc, &plan));
    }

    // 恰好在上界内：int32 能以 1e-2 表示的最大 AFP。
    static const char MAX_OK[] =
        "{\"Result\":{\"PlanType\":\"Large\","
        "\"AFPFiveHour\":{\"Quota\":\"21474836.47\",\"Used\":\"0\"}}}";
    plan_state_t plan;
    assert(volc_parse_plan(MAX_OK, &plan));
    assert(plan.five_hour.quota_1e2 == 2147483647);
    assert(plan.five_hour.used_1e2 == 0);
}

// ---- 解析：余额 ----

static void test_balance_parses_the_documented_payload(void) {
    balance_state_t balance;
    assert(volc_parse_balance(BALANCE_OK, &balance));
    assert(balance.has_data);
    assert(balance.available_cents == 7701);
    assert(balance.cash_cents == 8301);
    assert(balance.arrears_cents == 101);
    assert(!balance.has_currency); // 字段表里没有 Currency
}

static void test_balance_currency_is_optional(void) {
    static const char WITH_CURRENCY[] =
        "{\"Result\":{\"AvailableBalance\":\"77.01\",\"CashBalance\":\"83.01\","
        "\"ArrearsBalance\":\"0.00\",\"Currency\":\"USD\"}}";
    balance_state_t balance;
    assert(volc_parse_balance(WITH_CURRENCY, &balance));
    assert(balance.has_currency);
    assert(strcmp(balance.currency, "USD") == 0);
}

// 可用余额可以为负（欠费）；页面要能如实显示负号。
static void test_balance_negative_available_balance_is_allowed(void) {
    static const char NEGATIVE[] =
        "{\"Result\":{\"AvailableBalance\":\"-77.01\",\"CashBalance\":\"0.00\","
        "\"ArrearsBalance\":\"77.01\"}}";
    balance_state_t balance;
    assert(volc_parse_balance(NEGATIVE, &balance));
    assert(balance.available_cents == -7701);
    assert(balance.arrears_cents == 7701);
}

static void test_balance_rejects_bad_money_fields(void) {
    static const char NUMBER_AVAILABLE[] =
        "{\"Result\":{\"AvailableBalance\":77.01,\"CashBalance\":\"83.01\","
        "\"ArrearsBalance\":\"0.00\"}}";
    static const char NULL_AVAILABLE[] =
        "{\"Result\":{\"AvailableBalance\":null,\"CashBalance\":\"83.01\","
        "\"ArrearsBalance\":\"0.00\"}}";
    static const char THREE_DECIMALS[] =
        "{\"Result\":{\"AvailableBalance\":\"77.012\",\"CashBalance\":\"83.01\","
        "\"ArrearsBalance\":\"0.00\"}}";
    static const char MISSING_CASH[] =
        "{\"Result\":{\"AvailableBalance\":\"77.01\",\"ArrearsBalance\":\"0.00\"}}";
    static const char TOO_BIG[] =
        "{\"Result\":{\"AvailableBalance\":\"10000000001.00\",\"CashBalance\":\"0.00\","
        "\"ArrearsBalance\":\"0.00\"}}";

    balance_state_t balance;
    assert(!volc_parse_balance(NUMBER_AVAILABLE, &balance));
    assert(!volc_parse_balance(NULL_AVAILABLE, &balance));
    assert(!volc_parse_balance(THREE_DECIMALS, &balance));
    assert(!volc_parse_balance(MISSING_CASH, &balance));
    assert(!volc_parse_balance(TOO_BIG, &balance));
    assert(!volc_parse_balance(NULL, &balance));
    assert(!volc_parse_balance(BALANCE_OK, NULL));
}

// ---- 错误信封与映射 ----

static void test_error_code_extraction(void) {
    static const char ERROR[] =
        "{\"ResponseMetadata\":{\"Error\":{\"Code\":\"InvalidAccessKey\","
        "\"Message\":\"bad ak\"}}}";
    char code[64];
    assert(volc_parse_error_code(ERROR, code, sizeof code));
    assert(strcmp(code, "InvalidAccessKey") == 0);

    // 没有错误体的成功报文（或门户页）不产生错误码。
    char small[8];
    assert(!volc_parse_error_code(PLAN_OK, code, sizeof code));
    assert(!volc_parse_error_code(ERROR, small, sizeof small)); // 放不下就失败
    assert(!volc_parse_error_code(NULL, code, sizeof code));
}

static void test_error_code_mapping_covers_every_documented_code(void) {
    struct {
        const char   *code;
        volc_status_t expect;
    } cases[] = {
        {"InvalidAccessKey", VOLC_STATUS_KEY_REJECTED},
        {"SignatureDoesNotMatch", VOLC_STATUS_KEY_REJECTED},
        {"InvalidTimestamp", VOLC_STATUS_CHECK_CLOCK},
        {"ResourceNotFound.Plan", VOLC_STATUS_NO_PLAN},
        {"OperationDenied.CheckAllowActionKey", VOLC_STATUS_NOT_ALLOWED},
        {"FlowLimitExceeded", VOLC_STATUS_RATE_LIMITED},
        {"ServiceUnavailableTemp", VOLC_STATUS_UNAVAILABLE},
        {"InternalError", VOLC_STATUS_UNAVAILABLE},
        {"UnknownCode", VOLC_STATUS_BAD_BODY},
    };

    char doc[160];
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        snprintf(doc, sizeof doc,
                 "{\"ResponseMetadata\":{\"Error\":{\"Code\":\"%s\"}}}", cases[i].code);
        assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 400, doc) == cases[i].expect);
        // 同一个错误码在不同 HTTP 状态码下结论应一致：错误码优先于状态码。
        assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 500, doc) == cases[i].expect);
    }
}

static void test_classify_falls_back_to_the_status_code(void) {
    // 没有可读错误体时，按状态码兜底。
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 400, NULL) == VOLC_STATUS_CHECK_CLOCK);
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 401, NULL) == VOLC_STATUS_KEY_REJECTED);
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 403, NULL) == VOLC_STATUS_NOT_ALLOWED);
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 404, NULL) == VOLC_STATUS_NO_PLAN);
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 429, NULL) == VOLC_STATUS_RATE_LIMITED);
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 500, NULL) == VOLC_STATUS_UNAVAILABLE);
    assert(volc_classify(HTTP_RESULT_HTTP_STATUS, 418, NULL) == VOLC_STATUS_BAD_BODY);

    // 传输层与内容层面的分类。
    assert(volc_classify(HTTP_RESULT_OK, 200, PLAN_OK) == VOLC_STATUS_OK);
    assert(volc_classify(HTTP_RESULT_TRUNCATED, 200, NULL) == VOLC_STATUS_TRUNCATED);
    assert(volc_classify(HTTP_RESULT_CONTENT_TYPE, 200, NULL) == VOLC_STATUS_BAD_BODY);
    assert(volc_classify(HTTP_RESULT_TIMEOUT, 0, NULL) == VOLC_STATUS_UNAVAILABLE);
    assert(volc_classify(HTTP_RESULT_TLS, 0, NULL) == VOLC_STATUS_UNAVAILABLE);
    assert(volc_classify(HTTP_RESULT_TRANSPORT, 0, NULL) == VOLC_STATUS_UNAVAILABLE);
}

// ---- 格式化 ----

static void test_afp_formatting(void) {
    char buf[32];
    assert(volc_format_afp(1250, buf, sizeof buf));
    assert(strcmp(buf, "12.5") == 0);
    assert(volc_format_afp(5000, buf, sizeof buf));
    assert(strcmp(buf, "50.0") == 0);
    assert(volc_format_afp(1255, buf, sizeof buf));
    assert(strcmp(buf, "12.55") == 0);
    assert(volc_format_afp(1205, buf, sizeof buf));
    assert(strcmp(buf, "12.05") == 0);
    assert(volc_format_afp(0, buf, sizeof buf));
    assert(strcmp(buf, "0.0") == 0);
    assert(volc_format_afp(-1250, buf, sizeof buf));
    assert(strcmp(buf, "-12.5") == 0);
    assert(volc_format_afp(2147483647, buf, sizeof buf));
    assert(strcmp(buf, "21474836.47") == 0);

    char small[4];
    assert(!volc_format_afp(1255, small, sizeof small));
    assert(small[0] == '\0');
    assert(!volc_format_afp(0, buf, 0));
}

static void test_money_formatting(void) {
    char buf[32];
    assert(volc_format_money(7701, buf, sizeof buf));
    assert(strcmp(buf, "77.01") == 0);
    assert(volc_format_money(0, buf, sizeof buf));
    assert(strcmp(buf, "0.00") == 0);
    assert(volc_format_money(1, buf, sizeof buf));
    assert(strcmp(buf, "0.01") == 0);
    assert(volc_format_money(100, buf, sizeof buf));
    assert(strcmp(buf, "1.00") == 0);
    assert(volc_format_money(-7701, buf, sizeof buf));
    assert(strcmp(buf, "-77.01") == 0);
    assert(volc_format_money(1000000000000LL, buf, sizeof buf));
    assert(strcmp(buf, "10000000000.00") == 0);

    char small[4];
    assert(!volc_format_money(7701, small, sizeof small));
    assert(small[0] == '\0');
    assert(!volc_format_money(0, buf, 0));
}

static void test_reset_clock_formatting(void) {
    char buf[32];
    // 2026-05-15T01:00:00Z → 北京时间 09:00（固定 +08:00）。
    assert(volc_format_reset_clock(1778806800000LL, buf, sizeof buf));
    assert(strcmp(buf, "09:00") == 0);
    assert(volc_format_reset_clock(1780531200000LL, buf, sizeof buf));
    assert(strcmp(buf, "08:00") == 0);

    // 缺失/越界不编钟点。
    assert(!volc_format_reset_clock(0, buf, sizeof buf));
    assert(buf[0] == '\0');
    assert(!volc_format_reset_clock(-1, buf, sizeof buf));
    assert(!volc_format_reset_clock(4102444800000LL, buf, sizeof buf));

    char small[4];
    assert(!volc_format_reset_clock(1778806800000LL, small, sizeof small));
    assert(small[0] == '\0');
    assert(!volc_format_reset_clock(1778806800000LL, buf, 0));
}

int main(void) {
    test_urls_are_fixed_and_credential_free();
    test_plan_call_is_a_signed_post_with_the_empty_object_body();
    test_balance_call_is_a_signed_get_without_a_body();
    test_epoch_and_explicit_date_call_paths_agree();
    test_call_build_rejects_missing_or_bad_credentials();
    test_plan_parses_the_documented_payload();
    test_plan_missing_windows_are_tolerated();
    test_plan_negative_reset_sentinel_means_no_clock();
    test_plan_present_window_with_bad_field_fails();
    test_plan_requires_a_valid_plan_type();
    test_plan_afp_strings_are_strict();
    test_plan_accepts_numeric_afp_fields();
    test_plan_string_afp_rounds_to_hundredths();
    test_balance_parses_the_documented_payload();
    test_balance_currency_is_optional();
    test_balance_negative_available_balance_is_allowed();
    test_balance_rejects_bad_money_fields();
    test_error_code_extraction();
    test_error_code_mapping_covers_every_documented_code();
    test_classify_falls_back_to_the_status_code();
    test_afp_formatting();
    test_money_formatting();
    test_reset_clock_formatting();
    puts("volc source tests: PASS");
    return 0;
}
