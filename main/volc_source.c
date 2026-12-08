// main/volc_source.c —— 火山引擎管控面请求组装、解析与格式化。契约见 volc_source.h。
//
// 两份正式契约（2026-12-03 从官方文档核对）：
//   GetAFPUsage      POST ark.cn-beijing.volcengineapi.com，空 JSON 体 {}
//                    Result.PlanType + 四个窗口；Quota/Used 是 JSON **字符串**，
//                    SubscribeTime/ResetTime 是 JSON 整数（epoch 毫秒）。
//   QueryBalanceAcct GET  billing.volcengineapi.com，无请求体
//                    Result 的金额字段是 JSON **字符串**。
//
// 解析器的取舍与 usage_source 一致：缺字段/类型不符/越界一律整份判失败，绝不显示
// 半截数字；唯一例外是"窗口对象整体缺失"（合法，页面隐藏该行）与 Currency
// （公开字段表里没有它，只能按可选处理）。
#include "volc_source.h"

#include "json_field.h"

#include <stdio.h>
#include <string.h>

// ---- 端点常量 ----
//
// URL 里只有 Action 与 Version，没有任何凭据：AK/SK 只进 Authorization 头。
#define VOLC_PLAN_HOST  "ark.cn-beijing.volcengineapi.com"
#define VOLC_PLAN_QUERY "Action=GetAFPUsage&Version=2024-01-01"
#define VOLC_PLAN_URL   "https://" VOLC_PLAN_HOST "/?" VOLC_PLAN_QUERY
#define VOLC_PLAN_SERVICE "ark"

#define VOLC_BALANCE_HOST  "billing.volcengineapi.com"
#define VOLC_BALANCE_QUERY "Action=QueryBalanceAcct&Version=2022-01-01"
#define VOLC_BALANCE_URL   "https://" VOLC_BALANCE_HOST "/?" VOLC_BALANCE_QUERY
#define VOLC_BALANCE_SERVICE "billing"

#define VOLC_REGION "cn-beijing"
#define VOLC_PATH   "/"

// 金额与 ResetTime 都乘到毫秒/分，最大值沿用"2100-01-01"的可信上界。
#define VOLC_RESET_EPOCH_MS_MAX 4102444800000LL

static bool copy_text(char *dst, size_t cap, const char *src) {
    if (dst == NULL || cap == 0) {
        return false;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return false;
    }
    const size_t n = strlen(src);
    if (n >= cap) {
        return false;
    }
    memcpy(dst, src, n + 1);
    return true;
}

// ---- 十进制字符串 → 定点整数 ----
//
// AFP 与金额在响应里都是字符串（"12.5"、"77.01"），不是 JSON 数字。这里按
// 字符严格解析，全程整数：最多两位小数；AFP 不接受负号；金额接受负号。
// 三位小数、指数、空白、尾随垃圾都判失败——把一个解析不了的余额"四舍五入"
// 成看起来合理的数字，比报错更糟。
static bool ascii_digit(char c) {
    return c >= '0' && c <= '9';
}

static bool parse_fixed_2(const char *text, bool allow_negative, int64_t max_magnitude,
                          int64_t *out) {
    if (text == NULL || out == NULL || text[0] == '\0') {
        return false;
    }

    const char *p = text;
    bool negative = false;
    if (*p == '-') {
        if (!allow_negative) {
            return false;
        }
        negative = true;
        p++;
        if (*p == '\0') {
            return false;
        }
    }
    if (*p == '+') {
        return false; // 文档从不给正号；接受它只会掩盖格式错误
    }
    if (!ascii_digit(*p)) {
        return false;
    }

    uint64_t magnitude = 0;
    while (ascii_digit(*p)) {
        const uint64_t digit = (uint64_t)(*p - '0');
        if (magnitude > ((uint64_t)max_magnitude - digit) / 10u) {
            return false;
        }
        magnitude = magnitude * 10u + digit;
        if (magnitude > (uint64_t)max_magnitude) {
            return false;
        }
        p++;
    }

    if (*p == '.') {
        p++;
        if (!ascii_digit(*p)) {
            return false; // "12." 不是数
        }
        uint64_t fraction = 0;
        unsigned digits = 0;
        while (ascii_digit(*p)) {
            digits++;
            if (digits > 2) {
                return false; // 1e-2 定点装不下三位小数
            }
            fraction = fraction * 10u + (uint64_t)(*p - '0');
            p++;
        }
        if (digits == 1) {
            fraction *= 10u;
        }
        // 整数部分 * 100 + 小数部分，先检查不会越过上界。
        if (magnitude > ((uint64_t)max_magnitude - fraction) / 100u) {
            return false;
        }
        magnitude = magnitude * 100u + fraction;
        if (magnitude > (uint64_t)max_magnitude) {
            return false;
        }
    } else {
        if (magnitude > (uint64_t)max_magnitude / 100u) {
            return false;
        }
        magnitude *= 100u;
    }

    if (*p != '\0') {
        return false; // 尾随空格/单位/垃圾
    }

    *out = negative ? -(int64_t)magnitude : (int64_t)magnitude;
    return true;
}

// AFP 的 Quota/Used 在官方字段表里写的是 string，但 2026-12-03 实测响应里是
// **JSON 数字**（如 2000、"1496.419" 中的数字形态），小数最多四位。文档与线上
// 不一致时以线上为准，所以两种形态都接受：
//   - JSON 数字：用 double 读取后四舍五入到 1e-2；
//   - JSON 字符串：按字符解析，最多四位小数，四舍五入到 1e-2。
// 结果是 1e-2 定点整数（1496.419 → 149642）。显示精度只有一两位小数，四舍五入
// 到百分位不会改变用户决策；但"五位小数""负值""非数字"仍然判失败。
static bool parse_afp_decimal(const char *text, int32_t *out) {
    if (text == NULL || out == NULL || text[0] == '\0') {
        return false;
    }
    const char *p = text;
    if (*p == '-') {
        return false; // AFP 用量不接受负号
    }
    if (*p == '+') {
        return false;
    }
    if (!ascii_digit(*p)) {
        return false;
    }

    uint64_t whole = 0;
    while (ascii_digit(*p)) {
        const uint64_t digit = (uint64_t)(*p - '0');
        if (whole > ((uint64_t)VOLC_AFP_1E2_MAX / 100u - digit) / 10u) {
            return false;
        }
        whole = whole * 10u + digit;
        p++;
    }

    uint64_t hundredths = 0;
    if (*p == '.') {
        p++;
        if (!ascii_digit(*p)) {
            return false;
        }
        unsigned frac_digits = 0;
        unsigned frac_int = 0;
        while (ascii_digit(*p)) {
            frac_digits++;
            if (frac_digits > 4) {
                return false; // 实测最多四位；更多说明口径变了，不能悄悄丢精度
            }
            frac_int = frac_int * 10u + (unsigned)(*p - '0');
            p++;
        }
        // 把小数部分补到四位，再四舍五入到百分位（half up）。
        uint64_t scaled_1e4 = frac_int;
        for (unsigned i = frac_digits; i < 4; i++) {
            scaled_1e4 *= 10u;
        }
        hundredths = (scaled_1e4 + 50u) / 100u;
        if (hundredths >= 100u) {
            hundredths = 0;
            whole++;
        }
    }
    if (*p != '\0') {
        return false;
    }

    if (whole > (uint64_t)VOLC_AFP_1E2_MAX / 100u) {
        return false;
    }
    const uint64_t magnitude = whole * 100u + hundredths;
    if (magnitude > (uint64_t)VOLC_AFP_1E2_MAX) {
        return false;
    }
    *out = (int32_t)magnitude;
    return true;
}

// 一个 AFP 字段：先按字符串读，失败再按 JSON 数字读。两种形态都不接受负值。
static bool parse_afp_value(const char *json, const char *path, int32_t *out) {
    char text[32];
    if (json_field_string(json, path, text, sizeof text)) {
        return parse_afp_decimal(text, out);
    }

    double number = 0.0;
    if (!json_field_number(json, path, &number)) {
        return false;
    }
    if (!(number >= 0.0) || number > (double)VOLC_AFP_1E2_MAX / 100.0) {
        return false;
    }
    const int64_t hundredths = (int64_t)(number * 100.0 + 0.5);
    if (hundredths < 0 || hundredths > VOLC_AFP_1E2_MAX) {
        return false;
    }
    *out = (int32_t)hundredths;
    return true;
}

// ---- URL 与已签名调用 ----

bool volc_plan_url_build(char *buf, size_t cap) {
    return copy_text(buf, cap, VOLC_PLAN_URL);
}

bool volc_balance_url_build(char *buf, size_t cap) {
    return copy_text(buf, cap, VOLC_BALANCE_URL);
}

// 组装一次调用。plan=true 走 POST + "{}"，否则 GET + 空体。
// x_date 非 NULL 时交给签名模块（测试用），否则按 now_epoch 格式化。
static bool call_build(bool plan, const char *ak, const char *sk, const char *x_date,
                       int64_t now_epoch, volc_call_t *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof *out);
    if (ak == NULL || sk == NULL || ak[0] == '\0' || sk[0] == '\0') {
        return false;
    }

    const char *url = plan ? VOLC_PLAN_URL : VOLC_BALANCE_URL;
    if (strlen(url) >= sizeof out->url) {
        return false;
    }
    memcpy(out->url, url, strlen(url) + 1);

    if (plan) {
        out->method = "POST";
        out->has_body = true;
        memcpy(out->body, "{}", sizeof "{}");
        out->body_len = 2;
        memcpy(out->content_type, "application/json", sizeof "application/json");
    } else {
        out->method = "GET";
        out->has_body = false;
        out->body[0] = '\0';
        out->body_len = 0;
        out->content_type[0] = '\0';
    }

    const volc_sign_input_t in = {
        .kind = plan ? VOLC_SIGN_POST : VOLC_SIGN_GET,
        .host = plan ? VOLC_PLAN_HOST : VOLC_BALANCE_HOST,
        .path = VOLC_PATH,
        .query = plan ? VOLC_PLAN_QUERY : VOLC_BALANCE_QUERY,
        .body = plan ? "{}" : NULL,
        .service = plan ? VOLC_PLAN_SERVICE : VOLC_BALANCE_SERVICE,
        .region = VOLC_REGION,
        .access_key = ak,
        .secret_key = sk,
        .x_date = x_date,
        .now_epoch = now_epoch,
    };
    return volc_sign_build(&in, &out->sign);
}

bool volc_plan_call_build(const char *ak, const char *sk, int64_t now_epoch, volc_call_t *out) {
    return call_build(true, ak, sk, NULL, now_epoch, out);
}

bool volc_balance_call_build(const char *ak, const char *sk, int64_t now_epoch,
                             volc_call_t *out) {
    return call_build(false, ak, sk, NULL, now_epoch, out);
}

bool volc_plan_call_build_at(const char *ak, const char *sk, const char *x_date,
                             volc_call_t *out) {
    return call_build(true, ak, sk, x_date, 0, out);
}

bool volc_balance_call_build_at(const char *ak, const char *sk, const char *x_date,
                                volc_call_t *out) {
    return call_build(false, ak, sk, x_date, 0, out);
}

// ---- 解析 ----

// 一个额度窗口。窗口键不存在是合法的（has_data = false）；存在但字段非法时
// 返回 false，把整份报文判成坏报文。
static bool parse_window(const char *json, const char *name, volc_window_t *out) {
    memset(out, 0, sizeof *out);

    char path[64];
    int written = snprintf(path, sizeof path, "Result.%s", name);
    if (written < 0 || (size_t)written >= sizeof path) {
        return false;
    }
    if (!json_field_exists(json, path)) {
        return true; // 报文没给这个窗口：页面隐藏该行
    }

    char quota_path[64];
    char used_path[64];
    char reset_path[64];
    written = snprintf(quota_path, sizeof quota_path, "Result.%s.Quota", name);
    if (written < 0 || (size_t)written >= sizeof quota_path) return false;
    written = snprintf(used_path, sizeof used_path, "Result.%s.Used", name);
    if (written < 0 || (size_t)written >= sizeof used_path) return false;
    written = snprintf(reset_path, sizeof reset_path, "Result.%s.ResetTime", name);
    if (written < 0 || (size_t)written >= sizeof reset_path) return false;

    int32_t quota_1e2 = 0;
    int32_t used_1e2 = 0;
    if (!parse_afp_value(json, quota_path, &quota_1e2)) {
        return false; // 窗口存在但配额缺失/类型不符
    }
    if (!parse_afp_value(json, used_path, &used_1e2)) {
        return false;
    }

    out->has_data = true;
    out->quota_1e2 = quota_1e2;
    out->used_1e2 = used_1e2;

    // ResetTime 为整数毫秒；缺失时页面不显示钟点，但它不影响额度数字。
    // 线上实测：窗口尚未启用时服务端发 SubscribeTime/ResetTime = -1，这是
    // "没有重置时间"的哨兵值，不是坏报文——额度仍应显示，只是不显示钟点。
    if (json_field_exists(json, reset_path)) {
        double reset_ms = 0;
        if (!json_field_number(json, reset_path, &reset_ms)) {
            return false; // 给了这个键却不是数字（例如字符串）
        }
        if (reset_ms <= 0.0) {
            out->has_reset = false; // -1/0：窗口还没开始，下一轮照常画额度
        } else if (reset_ms >= (double)VOLC_RESET_EPOCH_MS_MAX) {
            return false;
        } else {
            const int64_t reset = (int64_t)reset_ms;
            if ((double)reset != reset_ms) {
                return false; // 毫秒时间戳必须是整数（double 在 2^53 内可精确表示）
            }
            out->has_reset = true;
            out->reset_epoch_ms = reset;
        }
    }
    return true;
}

bool volc_parse_plan(const char *json, plan_state_t *out) {
    if (json == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof *out);

    char plan_type[VOLC_PLAN_TYPE_MAX];
    if (!json_field_string(json, "Result.PlanType", plan_type, sizeof plan_type)) {
        return false;
    }
    if (plan_type[0] == '\0') {
        return false; // 空档位无法命名套餐
    }
    memcpy(out->plan_type, plan_type, strlen(plan_type) + 1);

    if (!parse_window(json, "AFPFiveHour", &out->five_hour)) {
        return false;
    }
    // AFPDaily 解析但页面不显示（只对部分模型类别生效），保留给后续版本。
    if (!parse_window(json, "AFPDaily", &out->daily)) {
        return false;
    }
    if (!parse_window(json, "AFPWeekly", &out->weekly)) {
        return false;
    }
    if (!parse_window(json, "AFPMonthly", &out->monthly)) {
        return false;
    }

    out->has_data = true;
    return true;
}

bool volc_parse_balance(const char *json, balance_state_t *out) {
    if (json == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof *out);

    char available[32];
    char cash[32];
    char arrears[32];
    if (!json_field_string(json, "Result.AvailableBalance", available, sizeof available)) {
        return false;
    }
    if (!json_field_string(json, "Result.CashBalance", cash, sizeof cash)) {
        return false;
    }
    if (!json_field_string(json, "Result.ArrearsBalance", arrears, sizeof arrears)) {
        return false;
    }

    int64_t available_cents = 0;
    int64_t cash_cents = 0;
    int64_t arrears_cents = 0;
    // AvailableBalance 可以是负数（欠费）；现金余额与欠费额在正常账户上非负，
    // 但接口没有承诺，所以统一允许负号、由页面按数值显示。
    if (!parse_fixed_2(available, true, VOLC_MONEY_CENTS_MAX, &available_cents)) {
        return false;
    }
    if (!parse_fixed_2(cash, true, VOLC_MONEY_CENTS_MAX, &cash_cents)) {
        return false;
    }
    if (!parse_fixed_2(arrears, true, VOLC_MONEY_CENTS_MAX, &arrears_cents)) {
        return false;
    }

    out->has_data = true;
    out->available_cents = available_cents;
    out->cash_cents = cash_cents;
    out->arrears_cents = arrears_cents;

    // Currency 在公开响应字段表里缺失，按可选处理：没有就交给页面标 CNY。
    char currency[VOLC_CURRENCY_MAX];
    if (json_field_string(json, "Result.Currency", currency, sizeof currency) &&
        currency[0] != '\0') {
        out->has_currency = true;
        memcpy(out->currency, currency, strlen(currency) + 1);
    }
    return true;
}

bool volc_parse_error_code(const char *json, char *out, size_t cap) {
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    char code[64];
    if (!json_field_string(json, "ResponseMetadata.Error.Code", code, sizeof code)) {
        return false;
    }
    return copy_text(out, cap, code);
}

// 服务端错误码 → 用户可见结局。未公开码按"坏响应"处理：我们不知道它意味着
// 什么，就不要替它编一个"稍后重试"。
static volc_status_t status_from_error_code(const char *code) {
    if (strcmp(code, "InvalidAccessKey") == 0 ||
        strcmp(code, "SignatureDoesNotMatch") == 0) {
        return VOLC_STATUS_KEY_REJECTED;
    }
    if (strcmp(code, "InvalidTimestamp") == 0) {
        return VOLC_STATUS_CHECK_CLOCK;
    }
    if (strcmp(code, "ResourceNotFound.Plan") == 0) {
        return VOLC_STATUS_NO_PLAN;
    }
    if (strcmp(code, "OperationDenied.CheckAllowActionKey") == 0) {
        return VOLC_STATUS_NOT_ALLOWED;
    }
    if (strcmp(code, "FlowLimitExceeded") == 0) {
        return VOLC_STATUS_RATE_LIMITED;
    }
    if (strcmp(code, "ServiceUnavailableTemp") == 0 || strcmp(code, "InternalError") == 0) {
        return VOLC_STATUS_UNAVAILABLE;
    }
    return VOLC_STATUS_BAD_BODY;
}

volc_status_t volc_classify(http_result_t result, int status, const char *body) {
    if (result == HTTP_RESULT_TRUNCATED) {
        return VOLC_STATUS_TRUNCATED;
    }
    if (result == HTTP_RESULT_CONTENT_TYPE) {
        return VOLC_STATUS_BAD_BODY; // 200 + 非 JSON：多半是网关门户页
    }
    if (result == HTTP_RESULT_OK) {
        return VOLC_STATUS_OK; // 是否可解析由调用方接着判断
    }
    if (result == HTTP_RESULT_TIMEOUT || result == HTTP_RESULT_TLS ||
        result == HTTP_RESULT_TRANSPORT) {
        return VOLC_STATUS_UNAVAILABLE;
    }

    // 到这里一定是"服务器应答了非 2xx"。先看响应体里的业务错误码：
    // 404 可能是"没订阅"也可能是路由错，401 与 403 也各有细分。
    char code[64];
    if (volc_parse_error_code(body, code, sizeof code) && code[0] != '\0') {
        return status_from_error_code(code);
    }

    switch (status) {
    case 400: return VOLC_STATUS_CHECK_CLOCK;
    case 401: return VOLC_STATUS_KEY_REJECTED;
    case 403: return VOLC_STATUS_NOT_ALLOWED;
    case 404: return VOLC_STATUS_NO_PLAN;
    case 429: return VOLC_STATUS_RATE_LIMITED;
    default: break;
    }
    if (status >= 500) {
        return VOLC_STATUS_UNAVAILABLE;
    }
    return VOLC_STATUS_BAD_BODY;
}

// ---- 格式化 ----
//
// 全是整数运算：解析器之后不再出现浮点，显示也就不会出现 12.4999 这种数。

bool volc_format_afp(int32_t afp_1e2, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';

    const int64_t value = afp_1e2;
    const bool negative = value < 0;
    const uint64_t magnitude =
        negative ? (uint64_t)(-(value + 1)) + 1u : (uint64_t)value;
    const uint64_t whole = magnitude / 100u;
    const uint64_t fraction = magnitude % 100u;

    int written;
    if (fraction % 10u == 0) {
        // 至少保留一位小数：页面文案是 "50.0 AFP"，不是 "50 AFP"；而 1250
        // 应显示 "12.5" 而不是 "12.50"——末位为 0 时只留一位。
        written = snprintf(buf, cap, "%s%llu.%llu", negative ? "-" : "",
                           (unsigned long long)whole,
                           (unsigned long long)((magnitude / 10u) % 10u));
    } else {
        written = snprintf(buf, cap, "%s%llu.%02llu", negative ? "-" : "",
                           (unsigned long long)whole,
                           (unsigned long long)fraction);
    }
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

bool volc_format_money(int64_t cents, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (cents == INT64_MIN) {
        return false; // 取绝对值会溢出；真实余额不可能到这个量级
    }

    const bool negative = cents < 0;
    const uint64_t magnitude = negative ? (uint64_t)(-cents) : (uint64_t)cents;
    const int written = snprintf(buf, cap, "%s%llu.%02llu", negative ? "-" : "",
                                 (unsigned long long)(magnitude / 100u),
                                 (unsigned long long)(magnitude % 100u));
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

bool volc_format_reset_clock(int64_t epoch_ms, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (epoch_ms <= 0 || epoch_ms >= VOLC_RESET_EPOCH_MS_MAX) {
        return false;
    }

    // cn-beijing 管控面固定 +08:00。只借偏移算钟点，不做日历换算。
    const int64_t seconds = epoch_ms / 1000 + 8 * 3600;
    const int64_t seconds_of_day = seconds % 86400;
    const unsigned hour = (unsigned)(seconds_of_day / 3600);
    const unsigned minute = (unsigned)((seconds_of_day / 60) % 60);

    const int written = snprintf(buf, cap, "%02u:%02u", hour, minute);
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}
