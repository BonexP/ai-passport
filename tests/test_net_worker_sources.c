// tests/test_net_worker_sources.c —— 多数据源 worker 的决策与隔离测试（白盒）。
//
// test_net_worker.c 覆盖天气单源的记账（节流、载入、起停），本文件只补多源之后
// 新增的那部分语义，两者不重叠：
//   - 一个源失败不推进另一个源的退避（隔离）
//   - 页面不可见的源不取数
//   - 两个源同时到期时，一轮只取一个，第二个等下一轮
//   - 没有 key 时用量源的门禁始终关着
//   - 失败发布只改 status，不擦掉已有数字
//   - 状态码到 usage_status_t 的每一条映射
//
// 与 test_net_worker.c 同样以 include .c 的方式白盒测试：任务体不跑（桩里的
// vTaskDelay 是空操作，while 循环会原地自旋），只测它做出决定的那几个函数。
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "demo_stubs/demo_runtime.c"

#include "../main/net_worker.c"

/* ---- 被测文件依赖外部符号的替身与记录 ---- */

static bool    s_time_valid = true;
static int64_t s_time_epoch = 1767225600;

bool app_time_is_valid(void) { return s_time_valid; }
int64_t app_time_now(void) { return s_time_valid ? s_time_epoch : 0; }

// 编译期 key 的替身：用例通过改它来模拟"配了 key / 没配 key"。
//
// 注意这**不能**写成一条长得像真 key 的字符串：tools/check_repo.py 有一条
// "rc-" + 20 位以上字母数字的机密规则，测试夹具也会被它拦下来（这是好事）。
// 用带连字符的形式，明显不是凭据，规则也不会命中。
#define TEST_KEY_PRESENT "test-key-not-a-credential"

static const char *s_amd_key;

const char *app_config_amd_key(void) { return s_amd_key; }

// P6：火山管控面凭据的替身。两个都缺 = 源门禁关闭；只配一个也算关闭。
static const char *s_volc_ak;
static const char *s_volc_sk;

const char *app_config_volc_ak(void) { return s_volc_ak; }
const char *app_config_volc_sk(void) { return s_volc_sk; }

// P3 行情：本文件测用量/天气的多源隔离，不测行情。自选表返回 0，
// 行情源门禁虽开但映射不到任何代码，不会调用 net_http_get_ex（它的断言只认用量头）。
size_t app_config_quote_count(void) { return 0; }
const app_config_quote_t *app_config_quote_table(void) { return NULL; }
bool quote_symbol_to_code(const char *symbol, char *out, size_t cap) {
    (void)symbol; (void)out; (void)cap; return false;
}
bool quote_url_build(char **codes, size_t count, char *buf, size_t cap) {
    (void)codes; (void)count; (void)buf; (void)cap; return false;
}
bool quote_parse(const char *body, char **codes, char **labels, size_t count,
                 quote_state_t *out) {
    (void)body; (void)codes; (void)labels; (void)count; (void)out; return false;
}

// 天气与用量两条路径分别记录"是否被调用"，这是"每轮最多取一个"的判据。
static int s_weather_calls;
static int s_usage_calls;

bool weather_url_build(const app_location_t *loc, char *buf, size_t cap) {
    (void)loc;
    if (buf != NULL && cap > 0) {
        snprintf(buf, cap, "https://example.invalid/weather");
    }
    return true;
}

bool weather_parse_current(const char *json, weather_state_t *out) {
    (void)json;
    (void)out;
    return false; // 天气取数一律失败：本文件不关心它的成功路径
}

// 下一次 net_http_get_ex 的行为，由用例设置。
static http_result_t s_ex_result = HTTP_RESULT_OK;
static int           s_ex_status;
static int           s_ex_body_valid; // 1 = 返回一份可解析的用量报文

// 默认返回 USAGE_BODY；用例可以用它换成更大的、仍可解析的报文，
// 用来验证共享响应缓冲的容量。长度含结尾 NUL 之外的全部字节。
static const char *s_ex_custom_body;
static size_t      s_ex_custom_len;

static const char USAGE_BODY[] =
    "{\"daily_cost_limit_usd\":2.0,"
    "\"daily_cost_used_usd\":0.4512,"
    "\"daily_cost_remaining_usd\":1.5488,"
    "\"daily_reset_at\":\"2026-11-12T00:00:00+08:00\","
    "\"today\":{\"requests\":42,\"errors\":3,\"total_tokens\":180600}}";

// P6：套餐调用是本项目唯一带方法 + 请求体的源。用 (method, url) 区分三种请求，
// 各自计数，才能断言"缺凭据时零 socket"与"两个源分轮取数"。
static int           s_plan_calls;
static int           s_balance_calls;

static http_result_t s_plan_result = HTTP_RESULT_OK;
static int           s_plan_status = 200;
static const char   *s_plan_body;
static size_t        s_plan_body_len;
static http_result_t s_balance_result = HTTP_RESULT_OK;
static int           s_balance_status = 200;
static const char   *s_balance_body;
static size_t        s_balance_body_len;

// 文档里的代表性响应（压缩成一行）：AFP 的 Quota/Used 是字符串，ResetTime 是毫秒整数。
static const char PLAN_BODY[] =
    "{\"ResponseMetadata\":{\"RequestId\":\"r1\",\"Action\":\"GetAFPUsage\","
    "\"Version\":\"2024-01-01\",\"Service\":\"ark\",\"Region\":\"cn-beijing\"},"
    "\"Result\":{\"PlanType\":\"Large\","
    "\"AFPFiveHour\":{\"Quota\":\"50.0\",\"Used\":\"12.5\","
    "\"SubscribeTime\":1778788800000,\"ResetTime\":1778806800000},"
    "\"AFPDaily\":{\"Quota\":\"100.0\",\"Used\":\"22.5\","
    "\"SubscribeTime\":1778716800000,\"ResetTime\":1778803200000},"
    "\"AFPWeekly\":{\"Quota\":\"500.0\",\"Used\":\"150.0\","
    "\"SubscribeTime\":1778457600000,\"ResetTime\":1779062400000},"
    "\"AFPMonthly\":{\"Quota\":\"2000.0\",\"Used\":\"850.5\","
    "\"SubscribeTime\":1777939200000,\"ResetTime\":1780531200000}}}";

static const char BALANCE_BODY[] =
    "{\"ResponseMetadata\":{\"RequestId\":\"r2\",\"Action\":\"QueryBalanceAcct\","
    "\"Version\":\"2022-01-01\",\"Service\":\"billing\"},"
    "\"Result\":{\"AccountID\":210000000,\"ArrearsBalance\":\"1.01\","
    "\"AvailableBalance\":\"77.01\",\"CashBalance\":\"83.01\","
    "\"CreditLimit\":\"0.01\",\"FreezeAmount\":\"5.01\"}}";

static const char KEY_REJECTED_BODY[] =
    "{\"ResponseMetadata\":{\"Error\":{\"Code\":\"InvalidAccessKey\","
    "\"Message\":\"invalid ak\"}}}";
static const char CLOCK_SKEW_BODY[] =
    "{\"ResponseMetadata\":{\"Error\":{\"Code\":\"InvalidTimestamp\","
    "\"Message\":\"expired\"}}}";
static const char NO_PLAN_BODY[] =
    "{\"ResponseMetadata\":{\"Error\":{\"Code\":\"ResourceNotFound.Plan\","
    "\"Message\":\"no personal plan\"}}}";

// 把"桩给出的结局 + 报文"按 net_http 的契约写回请求缓冲。
static http_result_t deliver(http_result_t result, int status, const char *body,
                             size_t body_len, const net_http_request_t *req) {
    if (req->body_len != NULL) {
        *req->body_len = 0;
    }
    if (req->status_out != NULL) {
        *req->status_out = status;
    }
    if (result == HTTP_RESULT_OK && body != NULL && req->body != NULL && req->body_cap > 0) {
        if (body_len < req->body_cap) {
            memcpy(req->body, body, body_len);
            req->body[body_len] = '\0';
            if (req->body_len != NULL) *req->body_len = body_len;
        } else {
            const size_t accepted = req->body_cap - 1;
            memcpy(req->body, body, accepted);
            req->body[accepted] = '\0';
            if (req->body_len != NULL) *req->body_len = accepted;
            return HTTP_RESULT_TRUNCATED;
        }
    }
    return result;
}

http_result_t net_http_get_ex(const net_http_request_t *req) {
    assert(req != NULL);
    // 三条带认证的链路都必须给 Authorization 与状态码出口。
    assert(req->header_count >= 1);
    assert(req->status_out != NULL);

    const bool is_plan = req->method != NULL && strcmp(req->method, "POST") == 0;
    const bool is_balance =
        !is_plan && req->url != NULL && strstr(req->url, "billing") != NULL;

    if (is_plan) {
        s_plan_calls++;
        // 套餐签名覆盖请求体，体必须是恰好 {} 的两个字节。
        assert(req->req_body != NULL && req->req_body_len == 2);
        assert(strcmp(req->req_body, "{}") == 0);
        return deliver(s_plan_result, s_plan_status, s_plan_body, s_plan_body_len, req);
    }
    if (is_balance) {
        s_balance_calls++;
        // 余额是 GET：不能带请求体。
        assert(req->req_body == NULL);
        return deliver(s_balance_result, s_balance_status, s_balance_body,
                       s_balance_body_len, req);
    }

    s_usage_calls++;
    return deliver(s_ex_result, s_ex_status,
                   s_ex_body_valid ? (s_ex_custom_body != NULL ? s_ex_custom_body : USAGE_BODY)
                                   : NULL,
                   s_ex_body_valid ? (s_ex_custom_body != NULL ? s_ex_custom_len
                                                               : sizeof USAGE_BODY - 1)
                                   : 0,
                   req);
}

http_result_t net_http_get(const char *url, char *body, size_t body_cap, size_t *body_len,
                           uint32_t timeout_ms) {
    (void)url;
    (void)body;
    (void)body_cap;
    (void)timeout_ms;
    s_weather_calls++;
    if (body_len != NULL) *body_len = 0;
    return HTTP_RESULT_TRANSPORT; // 天气一律失败，便于观察退避
}

/* ---- 夹具 ---- */

static app_location_t location(void) {
    app_location_t loc;
    memset(&loc, 0, sizeof loc);
    loc.has_location = true;
    loc.lat_udeg = 32123456;
    loc.lon_udeg = 119654321;
    strcpy(loc.place, "Zhenjiang");
    return loc;
}

static void reset_all(void) {
    test_nvs_clear();
    s_saved_valid = false;
    s_last_save_ms = -1;
    memset(&s_last_saved, 0, sizeof s_last_saved);
    app_data_bus_init(app_data_shared(), NULL);

    for (size_t i = 0; i < NET_SOURCE_COUNT; i++) {
        net_schedule_init(&s_sources[i].sched);
        s_sources[i].visible = false;
        s_sources[i].refresh = false;
    }

    s_weather_calls = 0;
    s_usage_calls = 0;
    s_ex_result = HTTP_RESULT_OK;
    s_ex_status = 200;
    s_ex_body_valid = 1;
    s_ex_custom_body = NULL;
    s_ex_custom_len = 0;
    s_amd_key = TEST_KEY_PRESENT;
    s_time_valid = true;

    // P6：默认两个凭据都在、两个调用都成功，用例按需改坏其中一路。
    s_volc_ak = "AK_TEST_ACCESS_KEY";
    s_volc_sk = "SK_TEST_SECRET_KEY_0123456789";
    s_plan_calls = 0;
    s_balance_calls = 0;
    s_plan_result = HTTP_RESULT_OK;
    s_plan_status = 200;
    s_plan_body = PLAN_BODY;
    s_plan_body_len = sizeof PLAN_BODY - 1;
    s_balance_result = HTTP_RESULT_OK;
    s_balance_status = 200;
    s_balance_body = BALANCE_BODY;
    s_balance_body_len = sizeof BALANCE_BODY - 1;
}

// 构造一份与真实接口同形、但大于旧 4 KB 缓冲的用量报文。
// 只要求解析器读到的字段在开头；by_model 是数组，解析器按既有契约整体跳过。
static char s_large_body[6000];

static void build_large_usage_body(void) {
    static const char PREFIX[] =
        "{\"daily_cost_limit_usd\":2.0,"
        "\"daily_cost_used_usd\":0.4512,"
        "\"daily_cost_remaining_usd\":1.5488,"
        "\"daily_reset_at\":\"2026-11-12T00:00:00+08:00\","
        "\"today\":{\"requests\":42,\"errors\":3,\"total_tokens\":180600},"
        "\"last_30_days\":{\"requests\":420,\"total_tokens\":1806000,\"cost\":1.2},"
        "\"by_model\":[";
    size_t n = sizeof PREFIX - 1;
    memcpy(s_large_body, PREFIX, n);

    // 30 个模型足以让报文越过 4096 字节，同时仍小于当前 8 KB 缓冲。
    for (int i = 0; i < 30; i++) {
        const int written = snprintf(
            s_large_body + n, sizeof s_large_body - n,
            "%s{\"model\":\"model-%02d\",\"requests\":100,\"errors\":1,"
            "\"total_tokens\":1234567,\"prompt_tokens\":1000000,"
            "\"completion_tokens\":234567,\"cost\":0.1234}",
            i == 0 ? "" : ",", i);
        assert(written > 0);
        assert((size_t)written < sizeof s_large_body - n);
        n += (size_t)written;
    }

    const int written = snprintf(s_large_body + n, sizeof s_large_body - n, "],\"recent\":[]}");
    assert(written > 0);
    assert((size_t)written < sizeof s_large_body - n);
    n += (size_t)written;

    // 这份报文必须大于旧缓冲、且能放进新缓冲，否则用例失去意义。
    assert(n > 4096);
    assert(n < 8192);
    s_ex_custom_body = s_large_body;
    s_ex_custom_len = n;
}

// 让一个源处于"门都开、且已到期"的状态。
static void arm_source(net_source_id_t id) {
    s_sources[id].visible = true;
    net_schedule_set_context(&s_sources[id].sched, true, true, true);
    net_schedule_request_refresh(&s_sources[id].sched);
}

/* ---- 门禁 ---- */

static void test_usage_gate_closed_without_a_key(void) {
    reset_all();
    app_location_t loc = location();
    s_amd_key = NULL;

    assert(!source_gate_open(NET_SOURCE_USAGE, &loc));

    // 空串与 NULL 必须等价：模板里写 "" 也是"没配"。
    s_amd_key = "";
    assert(!source_gate_open(NET_SOURCE_USAGE, &loc));

    s_amd_key = TEST_KEY_PRESENT;
    assert(source_gate_open(NET_SOURCE_USAGE, &loc));
}

static void test_weather_gate_needs_a_location(void) {
    reset_all();
    app_location_t none;
    memset(&none, 0, sizeof none);

    assert(!source_gate_open(NET_SOURCE_WEATHER, &none));
    assert(!source_gate_open(NET_SOURCE_WEATHER, NULL));

    app_location_t loc = location();
    assert(source_gate_open(NET_SOURCE_WEATHER, &loc));
}

// 用量请求与设备地点无关：一个配网时没填地点的网络，仍然应该能查用量。
// 这条曾经是真实缺陷——最初的实现把"连着网"和"有地点"合成一个条件，
// 于是没填地点的网络下用量页永远显示 No network。
static void test_usage_gate_does_not_need_a_location(void) {
    reset_all();
    app_location_t none;
    memset(&none, 0, sizeof none);

    s_amd_key = TEST_KEY_PRESENT;
    assert(source_gate_open(NET_SOURCE_USAGE, &none));
    assert(source_gate_open(NET_SOURCE_USAGE, NULL));
}

/* ---- 隔离：一个源失败不推进另一个源的退避 ---- */

static void test_weather_failure_does_not_touch_usage_backoff(void) {
    reset_all();
    arm_source(NET_SOURCE_USAGE);
    arm_source(NET_SOURCE_WEATHER);

    // 这一轮取天气（抢占顺序在前）。天气在我们桩里一律失败。
    app_location_t loc = location();
    const int64_t now = 1000;
    net_schedule_begin(&s_sources[NET_SOURCE_WEATHER].sched, now);
    assert(!fetch_weather_once(NULL, &loc));
    net_schedule_on_failure(&s_sources[NET_SOURCE_WEATHER].sched, now);

    assert(s_sources[NET_SOURCE_WEATHER].sched.failures == 1);
    // 关键断言：用量的退避一动不动。
    assert(s_sources[NET_SOURCE_USAGE].sched.failures == 0);
}

static void test_usage_failure_does_not_touch_weather_backoff(void) {
    reset_all();
    arm_source(NET_SOURCE_WEATHER);
    arm_source(NET_SOURCE_USAGE);

    s_ex_result = HTTP_RESULT_HTTP_STATUS;
    s_ex_status = 401;
    s_ex_body_valid = 0;

    const int64_t now = 1000;
    net_schedule_begin(&s_sources[NET_SOURCE_USAGE].sched, now);
    assert(!fetch_usage_once());
    net_schedule_on_failure(&s_sources[NET_SOURCE_USAGE].sched, now);

    assert(s_sources[NET_SOURCE_USAGE].sched.failures == 1);
    assert(s_sources[NET_SOURCE_WEATHER].sched.failures == 0);
}

static void test_success_clears_only_its_own_backoff(void) {
    reset_all();
    s_sources[NET_SOURCE_WEATHER].sched.failures = 3;
    s_sources[NET_SOURCE_USAGE].sched.failures = 3;

    net_schedule_on_success(&s_sources[NET_SOURCE_USAGE].sched, 1000);
    assert(s_sources[NET_SOURCE_USAGE].sched.failures == 0);
    assert(s_sources[NET_SOURCE_WEATHER].sched.failures == 3);
}

/* ---- 可见性 ---- */

static void test_hidden_source_is_never_due(void) {
    reset_all();
    app_location_t loc = location();

    // 用量不可见，但其余条件都满足。
    net_schedule_set_context(&s_sources[NET_SOURCE_USAGE].sched, true, true, false);
    net_schedule_request_refresh(&s_sources[NET_SOURCE_USAGE].sched);
    assert(!net_schedule_due(&s_sources[NET_SOURCE_USAGE].sched, 100000));

    // 可见之后立刻就能取（force 还没被消费）。
    net_schedule_set_context(&s_sources[NET_SOURCE_USAGE].sched, true, true, true);
    assert(net_schedule_due(&s_sources[NET_SOURCE_USAGE].sched, 100000));
    (void)loc;
}

/* ---- 每轮最多一个 ---- */

static void test_both_sources_due_but_one_fetch_per_round(void) {
    reset_all();
    arm_source(NET_SOURCE_WEATHER);
    arm_source(NET_SOURCE_USAGE);

    const int64_t now = 5000;
    app_location_t loc = location();

    // 复刻 worker 循环里的那一段：按顺序找第一个到期的，取完就 break。
    int fetched = 0;
    for (size_t i = 0; i < NET_SOURCE_COUNT; i++) {
        const net_source_id_t id = (net_source_id_t)i;
        if (!source_gate_open(id, &loc)) continue;
        if (!net_schedule_due(&s_sources[i].sched, now)) continue;

        net_schedule_begin(&s_sources[i].sched, now);
        (void)fetch_source(id, NULL, &loc);
        fetched++;
        break;
    }

    assert(fetched == 1);
    // 天气在前，所以这一轮只可能是天气。
    assert(s_weather_calls == 1);
    assert(s_usage_calls == 0);

    // 用量的 force 还没被消费，下一轮仍然是"到期"的。
    assert(net_schedule_due(&s_sources[NET_SOURCE_USAGE].sched, now + 250));
}

/* ---- 失败发布保留数字 ---- */

static void test_failure_keeps_the_previous_numbers(void) {
    reset_all();

    // 先成功发布一份用量。
    assert(fetch_usage_once());
    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.usage.usage.has_data);
    assert(got.usage.usage.remaining_1e4 == 15488);
    assert(got.usage.status == USAGE_STATUS_OK);
    const uint16_t seq_after_success = got.usage.seq;

    // 再失败一次：数字必须原样留着，只有 status 和 seq 变。
    s_ex_result = HTTP_RESULT_HTTP_STATUS;
    s_ex_status = 401;
    s_ex_body_valid = 0;
    assert(!fetch_usage_once());

    app_data_read(app_data_shared(), &got);
    assert(got.usage.usage.has_data);              // 仍然有数据
    assert(got.usage.usage.remaining_1e4 == 15488); // 数字没被擦
    assert(got.usage.usage.today_requests == 42);
    assert(got.usage.status == USAGE_STATUS_KEY_REJECTED);
    assert(got.usage.seq == (uint16_t)(seq_after_success + 1));
}

static void test_no_key_publishes_its_own_status(void) {
    reset_all();
    s_amd_key = NULL;
    assert(!fetch_usage_once()); // 不发请求，直接返回 false
    assert(s_usage_calls == 0);  // 关键：一个 socket 都没开

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.usage.status == USAGE_STATUS_NO_KEY);
    assert(!got.usage.usage.has_data);
}

/* ---- 状态码映射 ---- */

static void test_status_code_mapping(void) {
    // 2xx 成功
    assert(classify_usage_result(HTTP_RESULT_OK, 200) == USAGE_STATUS_OK);

    // 断 auth：401 / 403 同类。
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 401) == USAGE_STATUS_KEY_REJECTED);
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 403) == USAGE_STATUS_KEY_REJECTED);

    // 限流
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 429) == USAGE_STATUS_RATE_LIMITED);

    // 服务端故障与其余 4xx
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 500) == USAGE_STATUS_UNAVAILABLE);
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 502) == USAGE_STATUS_UNAVAILABLE);
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 503) == USAGE_STATUS_UNAVAILABLE);
    assert(classify_usage_result(HTTP_RESULT_HTTP_STATUS, 404) == USAGE_STATUS_UNAVAILABLE);

    // 截断是"内容不完整"，必须与传输失败分开。
    assert(classify_usage_result(HTTP_RESULT_TRUNCATED, 200) == USAGE_STATUS_TRUNCATED);

    // 200 + 非 JSON（门户页）
    assert(classify_usage_result(HTTP_RESULT_CONTENT_TYPE, 200) == USAGE_STATUS_BAD_BODY);

    // 传输层
    assert(classify_usage_result(HTTP_RESULT_TIMEOUT, 0) == USAGE_STATUS_UNAVAILABLE);
    assert(classify_usage_result(HTTP_RESULT_TLS, 0) == USAGE_STATUS_UNAVAILABLE);
    assert(classify_usage_result(HTTP_RESULT_TRANSPORT, 0) == USAGE_STATUS_UNAVAILABLE);
}

/* ---- 刷新标志 ---- */

static void test_refresh_flags_are_per_source(void) {
    reset_all();

    net_worker_request_refresh(NET_SOURCE_USAGE);
    assert(s_sources[NET_SOURCE_USAGE].refresh);
    assert(!s_sources[NET_SOURCE_WEATHER].refresh);

    net_worker_request_refresh(NET_SOURCE_WEATHER);
    assert(s_sources[NET_SOURCE_WEATHER].refresh);
    assert(s_sources[NET_SOURCE_USAGE].refresh); // 两者独立，不互相清除
}

static void test_visibility_flags_are_per_source(void) {
    reset_all();

    net_worker_set_visible(NET_SOURCE_USAGE, true);
    assert(s_sources[NET_SOURCE_USAGE].visible);
    assert(!s_sources[NET_SOURCE_WEATHER].visible);

    net_worker_set_visible(NET_SOURCE_USAGE, false);
    assert(!s_sources[NET_SOURCE_USAGE].visible);
}

static void test_out_of_range_source_id_is_ignored(void) {
    reset_all();
    // 越界 id 必须是空操作，不能越写数组。
    net_worker_set_visible((net_source_id_t)99, true);
    net_worker_request_refresh((net_source_id_t)99);

    // reset_all 之后所有源都是不可见、不刷新的；越界调用一个都不该改变。
    for (size_t i = 0; i < NET_SOURCE_COUNT; i++) {
        assert(!s_sources[i].visible);
        assert(!s_sources[i].refresh);
    }
}

/* ---- 成功路径填齐运行时字段 ---- */

static void test_success_fills_the_runtime_fields(void) {
    reset_all();
    assert(fetch_usage_once());

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.usage.status == USAGE_STATUS_OK);
    assert(got.usage.usage.has_limit);
    assert(got.usage.usage.limit_1e4 == 20000);
    assert(got.usage.usage.used_1e4 == 4512);
    // 运行时字段来自发布者，不是报文。
    assert(got.usage.fetched_epoch == (int32_t)s_time_epoch);
    assert(got.usage.fetched_uptime_ms >= 0);
    // seq 由总线维护。
    assert(got.usage.seq == 1);
}

// 真实接口在 2026-11 返回约 4.3 KB；旧 4 KB 缓冲会把完整报文误判成截断。
// 这个用例直接走 fetch_usage_once，确认更大的报文仍能发布成功。
static void test_large_usage_body_is_not_truncated(void) {
    reset_all();
    build_large_usage_body();

    assert(fetch_usage_once());

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.usage.status == USAGE_STATUS_OK);
    assert(got.usage.usage.has_data);
    assert(got.usage.usage.remaining_1e4 == 15488);
    assert(got.usage.usage.today_requests == 42);
}


/* ---- P6：火山管控面两个源 ---- */

static void test_volc_gate_requires_both_credentials(void) {
    reset_all();
    app_location_t loc = location();

    s_volc_ak = NULL;
    s_volc_sk = NULL;
    assert(!source_gate_open(NET_SOURCE_PLAN, &loc));
    assert(!source_gate_open(NET_SOURCE_BALANCE, &loc));

    // 只有 AK：半个凭据签不了任何东西，门也必须关着。
    s_volc_ak = "AK_TEST_ACCESS_KEY";
    assert(!source_gate_open(NET_SOURCE_PLAN, &loc));
    assert(!source_gate_open(NET_SOURCE_BALANCE, &loc));

    s_volc_sk = "SK_TEST_SECRET_KEY_0123456789";
    assert(source_gate_open(NET_SOURCE_PLAN, &loc));
    assert(source_gate_open(NET_SOURCE_BALANCE, &loc));

    // 空串与 NULL 等价。
    s_volc_ak = "";
    assert(!source_gate_open(NET_SOURCE_PLAN, &loc));
}

static void test_volc_without_credentials_opens_no_socket(void) {
    reset_all();
    s_volc_ak = NULL;
    s_volc_sk = NULL;

    assert(!fetch_plan_once());
    assert(!fetch_balance_once());
    assert(s_plan_calls == 0);
    assert(s_balance_calls == 0);

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.plan.status == VOLC_STATUS_NO_KEY);
    assert(!got.plan.plan.has_data);
    assert(got.balance.status == VOLC_STATUS_NO_KEY);
    assert(!got.balance.balance.has_data);
}

static void test_plan_success_parses_the_documented_payload(void) {
    reset_all();
    assert(fetch_plan_once());

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.plan.status == VOLC_STATUS_OK);
    assert(got.plan.plan.has_data);
    assert(strcmp(got.plan.plan.plan_type, "Large") == 0);
    assert(got.plan.plan.five_hour.has_data);
    assert(got.plan.plan.five_hour.used_1e2 == 1250);
    assert(got.plan.plan.five_hour.quota_1e2 == 5000);
    assert(got.plan.plan.five_hour.has_reset);
    assert(got.plan.plan.five_hour.reset_epoch_ms == 1778806800000LL);
    assert(got.plan.plan.daily.used_1e2 == 2250);
    assert(got.plan.plan.weekly.used_1e2 == 15000);
    assert(got.plan.plan.weekly.quota_1e2 == 50000);
    assert(got.plan.plan.monthly.used_1e2 == 85050);
    assert(got.plan.plan.monthly.quota_1e2 == 200000);
    assert(got.plan.fetched_epoch == (int32_t)s_time_epoch);
    assert(got.plan.seq == 1);
}

static void test_balance_success_parses_the_documented_payload(void) {
    reset_all();
    assert(fetch_balance_once());

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.balance.status == VOLC_STATUS_OK);
    assert(got.balance.balance.has_data);
    assert(got.balance.balance.available_cents == 7701);
    assert(got.balance.balance.cash_cents == 8301);
    assert(got.balance.balance.arrears_cents == 101);
    assert(got.balance.balance.has_currency == false); // 报文没给 Currency
    assert(got.balance.seq == 1);
}

// 失败不能让已有数字消失：这是用量/行情/套餐共用的同一条语义。
static void test_volc_failure_keeps_numbers_and_only_moves_status(void) {
    reset_all();
    assert(fetch_plan_once());
    assert(fetch_balance_once());

    s_plan_result = HTTP_RESULT_HTTP_STATUS;
    s_plan_status = 401;
    s_plan_body = KEY_REJECTED_BODY;
    s_plan_body_len = sizeof KEY_REJECTED_BODY - 1;
    assert(!fetch_plan_once());

    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.plan.status == VOLC_STATUS_KEY_REJECTED);
    assert(got.plan.plan.has_data);
    assert(got.plan.plan.five_hour.used_1e2 == 1250);
    // 余额这一路完全没被碰到。
    assert(got.balance.status == VOLC_STATUS_OK);
    assert(got.balance.balance.available_cents == 7701);
}

static void test_balance_no_plan_envelope_maps_to_no_plan(void) {
    reset_all();
    s_balance_result = HTTP_RESULT_HTTP_STATUS;
    s_balance_status = 404;
    s_balance_body = NO_PLAN_BODY;
    s_balance_body_len = sizeof NO_PLAN_BODY - 1;

    assert(!fetch_balance_once());
    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.balance.status == VOLC_STATUS_NO_PLAN);
    assert(!got.balance.balance.has_data);
}

static void test_plan_clock_skew_envelope_maps_to_check_clock(void) {
    reset_all();
    s_plan_result = HTTP_RESULT_HTTP_STATUS;
    s_plan_status = 400;
    s_plan_body = CLOCK_SKEW_BODY;
    s_plan_body_len = sizeof CLOCK_SKEW_BODY - 1;

    assert(!fetch_plan_once());
    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.plan.status == VOLC_STATUS_CHECK_CLOCK);
}

static void test_plan_bad_body_is_not_a_transport_failure(void) {
    reset_all();
    s_plan_result = HTTP_RESULT_OK;
    s_plan_body = "{}";
    s_plan_body_len = 2;

    assert(!fetch_plan_once());
    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.plan.status == VOLC_STATUS_BAD_BODY);
    assert(!got.plan.plan.has_data);
}

static void test_plan_truncated_is_its_own_status(void) {
    reset_all();
    s_plan_result = HTTP_RESULT_TRUNCATED;
    s_plan_body = PLAN_BODY;
    s_plan_body_len = sizeof PLAN_BODY - 1;

    assert(!fetch_plan_once());
    app_data_t got;
    app_data_read(app_data_shared(), &got);
    assert(got.plan.status == VOLC_STATUS_TRUNCATED);
}

// 两个管控面源互不影响退避：套餐 500 不该推进余额的退避。
static void test_volc_sources_keep_independent_backoff(void) {
    reset_all();
    arm_source(NET_SOURCE_PLAN);
    arm_source(NET_SOURCE_BALANCE);

    s_plan_result = HTTP_RESULT_HTTP_STATUS;
    s_plan_status = 500;
    s_plan_body = NULL;
    s_plan_body_len = 0;

    const int64_t now = 1000;
    net_schedule_begin(&s_sources[NET_SOURCE_PLAN].sched, now);
    assert(!fetch_plan_once());
    net_schedule_on_failure(&s_sources[NET_SOURCE_PLAN].sched, now);

    assert(s_sources[NET_SOURCE_PLAN].sched.failures == 1);
    assert(s_sources[NET_SOURCE_BALANCE].sched.failures == 0);
    assert(s_balance_calls == 0);
}

// 两个源同时到期时，一轮仍只取一个；第二个等下一轮。
static void test_two_volc_sources_fetch_in_separate_iterations(void) {
    reset_all();
    arm_source(NET_SOURCE_PLAN);
    arm_source(NET_SOURCE_BALANCE);
    app_location_t loc = location();

    const int64_t now = 5000;
    int fetched = 0;
    for (size_t i = 0; i < NET_SOURCE_COUNT; i++) {
        const net_source_id_t id = (net_source_id_t)i;
        if (!source_gate_open(id, &loc)) continue;
        if (!net_schedule_due(&s_sources[i].sched, now)) continue;

        net_schedule_begin(&s_sources[i].sched, now);
        assert(fetch_source(id, NULL, &loc));
        net_schedule_on_success(&s_sources[i].sched, now);
        fetched++;
        break;
    }
    assert(fetched == 1);
    // 套餐在余额之前，所以这一轮只可能是套餐。
    assert(s_plan_calls == 1);
    assert(s_balance_calls == 0);
    assert(net_schedule_due(&s_sources[NET_SOURCE_BALANCE].sched, now + 250));
}

int main(void) {
    test_usage_gate_closed_without_a_key();
    test_weather_gate_needs_a_location();
    test_usage_gate_does_not_need_a_location();
    test_weather_failure_does_not_touch_usage_backoff();
    test_usage_failure_does_not_touch_weather_backoff();
    test_success_clears_only_its_own_backoff();
    test_hidden_source_is_never_due();
    test_both_sources_due_but_one_fetch_per_round();
    test_failure_keeps_the_previous_numbers();
    test_no_key_publishes_its_own_status();
    test_status_code_mapping();
    test_refresh_flags_are_per_source();
    test_visibility_flags_are_per_source();
    test_out_of_range_source_id_is_ignored();
    test_success_fills_the_runtime_fields();
    test_large_usage_body_is_not_truncated();
    test_volc_gate_requires_both_credentials();
    test_volc_without_credentials_opens_no_socket();
    test_plan_success_parses_the_documented_payload();
    test_balance_success_parses_the_documented_payload();
    test_volc_failure_keeps_numbers_and_only_moves_status();
    test_balance_no_plan_envelope_maps_to_no_plan();
    test_plan_clock_skew_envelope_maps_to_check_clock();
    test_plan_bad_body_is_not_a_transport_failure();
    test_plan_truncated_is_its_own_status();
    test_volc_sources_keep_independent_backoff();
    test_two_volc_sources_fetch_in_separate_iterations();
    puts("net worker sources tests: PASS");
    return 0;
}
