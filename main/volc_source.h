// main/volc_source.h —— 火山引擎 AgentPlan 额度与账户余额的请求组装、解析与格式化
// （纯逻辑）。
//
// 两条管控面调用（契约自官方文档，2026-12-03 读取）：
//   1. 套餐额度：POST https://ark.cn-beijing.volcengineapi.com/
//      ?Action=GetAFPUsage&Version=2024-01-01，请求体 {}
//      Result.PlanType 为 Small/Medium/Large/Max；四个窗口 AFPFiveHour / AFPDaily /
//      AFPWeekly / AFPMonthly 各含 Quota 与 Used 以及 SubscribeTime / ResetTime
//      （epoch 毫秒整数）。**注意**：官方字段表把 Quota/Used 写成 string，但
//      2026-12-03 实测响应里它们是 **JSON 数字**（如 2000、1496.419，小数最多四位），
//      所以解析器两种形态都接受，并四舍五入到 1e-2 定点。
//   2. 账户余额：GET https://billing.volcengineapi.com/
//      ?Action=QueryBalanceAcct&Version=2022-01-01，无请求体、无参数
//      Result 里的金额字段（AvailableBalance / CashBalance / ArrearsBalance 等）都是
//      **两位小数的 JSON 字符串**，可用余额为负表示欠费。
//
// 单位约定：AFP 以 1e-2 的定点整数存储（"12.50" → 1250），金额以"分"存储
// （"77.01" → 7701）。解析之后再没有浮点，页面显示与比较都用整数，避免
// 12.5 在 float 里变成 12.4999 这类"看起来对、算起来错"的问题。
//
// 错误处理与 AMD 用量链路的关键差异：管控面的 4xx/5xx 带 JSON 响应体，
// ResponseMetadata.Error.Code 区分"没订阅""凭据被拒""时钟偏移""无权限""限流"，
// 所以非 2xx 也必须看响应体，不能一律归成"响应异常"。
//
// 所有函数不 include ESP-IDF / LVGL，可在主机上用文档化的真实报文测试。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "http_body.h"
#include "volc_sign.h"

// 两个 URL 都约 100 字节；160 给网关前缀与环境参数留余量。
#define VOLC_URL_MAX 160

// 请求体：套餐调用固定 "{}"，余额调用空串。定长缓冲方便调用方按值持有。
#define VOLC_BODY_MAX 8

#define VOLC_PLAN_TYPE_MAX 16
#define VOLC_CURRENCY_MAX  8

// AFP 1e-2 定点上界：int32 能表示的最大值，约 2147 万 AFP。超出判解析失败，
// 不显示半截数字。
#define VOLC_AFP_1E2_MAX 2147483647

// 金额以分为单位的上界：1e12 分 = 100 亿元，远超个人账户的合理范围，
// 用来挡住错位的小数点与溢出。
#define VOLC_MONEY_CENTS_MAX 1000000000000LL

// 一次取数的结局。与 usage_status_t 同一套思路：它是"对用户意味着什么"，
// 不是传输层的机械分类；页面据此解释卡片为什么空着。
typedef enum {
    VOLC_STATUS_NONE = 0,       // 本次开机还没有请求过
    VOLC_STATUS_OK,             // 最近一次成功
    VOLC_STATUS_NO_KEY,         // 编译期没配 AK/SK：没开 socket
    VOLC_STATUS_KEY_REJECTED,   // InvalidAccessKey / SignatureDoesNotMatch / 401
    VOLC_STATUS_CHECK_CLOCK,    // InvalidTimestamp / 400
    VOLC_STATUS_NO_PLAN,        // ResourceNotFound.Plan / 404：账户没有个人 AgentPlan
    VOLC_STATUS_NOT_ALLOWED,    // OperationDenied.CheckAllowActionKey / 403
    VOLC_STATUS_RATE_LIMITED,   // FlowLimitExceeded / 429
    VOLC_STATUS_UNAVAILABLE,    // 5xx、超时、TLS、传输层失败
    VOLC_STATUS_TRUNCATED,      // 报文超过缓冲：内容不完整
    VOLC_STATUS_BAD_BODY,       // 无法解析、类型不符、或未映射的服务端错误码
} volc_status_t;

// 一个额度窗口。has_data = false 表示响应里没有这个窗口；present 但字段非法会
// 让整份报文判失败，而不是显示半截额度。
typedef struct {
    bool    has_data;
    int32_t used_1e2;      // AFP 1e-2
    int32_t quota_1e2;     // AFP 1e-2
    bool    has_reset;
    int64_t reset_epoch_ms;
} volc_window_t;

// 一次成功的套餐观测。AFPDaily 解析但页面不显示（只对部分模型类别生效）。
typedef struct {
    bool          has_data;
    char          plan_type[VOLC_PLAN_TYPE_MAX]; // "Small"/"Medium"/"Large"/"Max"
    volc_window_t five_hour;
    volc_window_t daily;
    volc_window_t weekly;
    volc_window_t monthly;
} plan_state_t;

// 一次成功的余额观测。Currency 在公开响应字段表里缺失，按可选处理；
// 缺失时页面标 CNY（国内账户结算币种），字段存在且合法时以它为准。
typedef struct {
    bool    has_data;
    int64_t available_cents; // 可为负：负值表示欠费
    int64_t cash_cents;
    int64_t arrears_cents;
    bool    has_currency;
    char    currency[VOLC_CURRENCY_MAX];
} balance_state_t;

// 一次已签名的管控面调用。worker 只负责把它翻译成 net_http_request_t。
// method 指向静态字符串，不拥有。
typedef struct {
    const char *method; // "GET" / "POST"
    char        url[VOLC_URL_MAX];
    char        body[VOLC_BODY_MAX];
    size_t      body_len;
    bool        has_body; // POST 时为 true，worker 据此设置方法与请求体
    char        content_type[24];
    volc_sign_output_t sign;
} volc_call_t;

// 两个请求 URL。**永远不会包含凭据**：AK/SK 只参与 Authorization 头。
bool volc_plan_url_build(char *buf, size_t cap);
bool volc_balance_url_build(char *buf, size_t cap);

// 组装两个已签名调用。ak/sk 必须非空；now_epoch 是 UTC 秒（SNTP 已同步）。
// *_at 变体用调用方给的 X-Date，只为让主机测试可复现；设备路径用 now_epoch。
bool volc_plan_call_build(const char *ak, const char *sk, int64_t now_epoch, volc_call_t *out);
bool volc_balance_call_build(const char *ak, const char *sk, int64_t now_epoch,
                             volc_call_t *out);
bool volc_plan_call_build_at(const char *ak, const char *sk, const char *x_date,
                             volc_call_t *out);
bool volc_balance_call_build_at(const char *ak, const char *sk, const char *x_date,
                                volc_call_t *out);

// 解析 GetAFPUsage 响应体。成功时 out->has_data = true 并填齐存在的窗口。
//
// 失败条件（任一即 false，out 内容未定义）：
//   - json 为 NULL / out 为 NULL；文档不是以 '{' 开头的对象
//   - Result.PlanType 缺失、为 null、不是字符串、为空或超长
//   - 某个存在的窗口不是对象，或其 Quota/Used 缺失、为 null、不是数字也不是十进制
//     字符串、为负、字符串超过四位小数、超出 VOLC_AFP_1E2_MAX
//   - ResetTime 存在但不是 JSON 整数；ResetTime 缺失容忍（has_reset = false）
// 缺失的窗口不算失败：报文只给四个窗口里的几个时，页面只显示有的那几个。
bool volc_parse_plan(const char *json, plan_state_t *out);

// 解析 QueryBalanceAcct 响应体。成功时 out->has_data = true。
//
// 失败条件：文档不是对象；Result.AvailableBalance / CashBalance / ArrearsBalance
// 任一缺失、为 null、不是两位小数字符串（允许负号）或超出 VOLC_MONEY_CENTS_MAX。
// Currency 可选：缺失、null 或类型不符都按"未提供"处理，不判整份报文失败。
bool volc_parse_balance(const char *json, balance_state_t *out);

// 从错误响应体里取 ResponseMetadata.Error.Code。成功返回 true 并写入 out。
bool volc_parse_error_code(const char *json, char *out, size_t cap);

// 传输结果 + 状态码 + 响应体 → 用户可见结局。规则：
//   非 2xx 时先看错误码，再按 HTTP 状态码兜底（401/403/404/429/400/5xx）。
//   2xx 但 Content-Type 不是 JSON → BAD_BODY（门户页）。
//   截断 → TRUNCATED；超时/TLS/传输层 → UNAVAILABLE。
//   2xx → OK（是否可解析由调用方接着用 volc_parse_* 判断）。
volc_status_t volc_classify(http_result_t result, int status, const char *body);

// 定点格式化（页面与测试共用，绝不输出浮点）。
//   AFP 1e-2 → "50.0" / "12.5" / "12.55"：至少一位小数，末位为 0 时只留一位。
//   金额"分" → "77.01" / "0.00" / "-12.34"：恒定两位小数。
//   ResetTime epoch 毫秒 → 北京时间 "18:00"（固定 +08:00，cn-beijing 管控面）；
//   epoch <= 0、超出 2100 年或缓冲不足返回 false。
bool volc_format_afp(int32_t afp_1e2, char *buf, size_t cap);
bool volc_format_money(int64_t cents, char *buf, size_t cap);
bool volc_format_reset_clock(int64_t epoch_ms, char *buf, size_t cap);
