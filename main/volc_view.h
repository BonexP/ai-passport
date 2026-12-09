// main/volc_view.h —— 火山引擎页该显示什么（纯逻辑）。
//
// 与 usage_view 同一套理由：页面只负责把这里算出来的文字贴到 label 上。
// 这一页有两个独立数据源（套餐额度、账户余额），它们的失败互不擦除对方的数字，
// 所以状态机按"每张卡片一份"来设计：卡片没有数据时用状态文案占位；有数据时数字
// 保留，最近一次失败只体现在底部状态行。
//
// 失败映射是这一页的主要用途之一："没订阅 AgentPlan""凭据被拒""时钟偏移"
// 是三个不同答案，页面必须分开说。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "volc_source.h"

typedef enum {
    VOLC_VIEW_DATA = 0,      // 有数据：卡片显示数字
    VOLC_VIEW_NO_KEY,        // 编译期没配 AK/SK：构建形态，不是网络故障
    VOLC_VIEW_KEY_REJECTED,  // 凭据被拒
    VOLC_VIEW_CHECK_CLOCK,   // 时钟超出签名窗口
    VOLC_VIEW_NO_PLAN,       // 账户没有个人 AgentPlan
    VOLC_VIEW_NOT_ALLOWED,   // 该凭据无权调用此动作
    VOLC_VIEW_RATE_LIMITED,  // 被限流
    VOLC_VIEW_UNAVAILABLE,   // 5xx / 超时 / TLS / 传输层
    VOLC_VIEW_WAIT_TIME,     // 有凭据但还没校时：TLS 校验不了证书，不开 socket
    VOLC_VIEW_UPDATING,      // 首次请求还没回来
    VOLC_VIEW_RETRYING,      // 等得太久仍无数据
    VOLC_VIEW_BAD_BODY,      // 报文无法解析 / 被截断
} volc_view_state_t;

// 决定一张卡片显示哪一种状态。参数与 usage_view_state 同构：
//   has_key     编译期 AK/SK 是否都在（app_config_volc_ak/sk 非空）
//   connected   Wi-Fi 是否处于已连接
//   time_valid  SNTP 是否已同步
//   has_data    总线上是否已有过一次成功观测
//   status      最近一次请求的结局
//   waited_long 已等待超过阈值仍无数据
// 判断顺序即优先级：有数据 → 数据；没有数据时 构建形态 → 服务端明确结论 →
// 本机网络/校时 → 远端猜测。
volc_view_state_t volc_view_state(bool has_key, bool connected, bool time_valid,
                                  bool has_data, volc_status_t status, bool waited_long);

// 卡片没有数据时显示的一句话；有数据时返回 NULL。
const char *volc_view_message(volc_view_state_t state);

// 最近一次失败对用户的一句话（不含来源前缀），用于"有数据但刷新失败"的状态行。
// OK / NONE 返回 NULL。
const char *volc_view_status_message(volc_status_t status);

// 套餐卡片。plan 的 has_data 必须由调用方确认；返回 false 表示该行不显示
// （例如报文没给周窗口，或额度未知）。
bool volc_view_plan_header(const plan_state_t *plan, char *buf, size_t cap); // "Agent Plan - Large"
typedef enum {
    VOLC_PLAN_LINE_FIVE_HOUR = 0,
    VOLC_PLAN_LINE_WEEK,
    VOLC_PLAN_LINE_MONTH,
} volc_plan_line_t;
// "5h 12.5 / 50.0 AFP" / "Wk 150.0/500.0" / "Mo 850.5/2000.0"
// 周/月行压缩标签和空格，适配 240x320 套餐卡右侧文本列。
bool volc_view_plan_line(const plan_state_t *plan, volc_plan_line_t line, char *buf, size_t cap);
// "reset 18:00"。ResetTime 缺失、越界或时:分为非法值时返回 false，不编一个钟点。
bool volc_view_plan_reset(const plan_state_t *plan, char *buf, size_t cap);
// 窗口的已用比例，用于环形额度展示。窗口缺失、额度 <= 0 时返回 -1
// （页面据此隐藏弧线）。返回值夹在 0..1000，超额按 1000 画。
int volc_view_plan_permille(const plan_state_t *plan);
int volc_view_plan_permille_for(const plan_state_t *plan, volc_plan_line_t line);
// 有效比例包含 0（已用 0%，应画成空环）；只有 -1 才表示窗口缺失/额度无效，
// 页面这时才隐藏弧线。环视图与套餐卡小环共用这一条判定，避免两处漂移。
bool volc_view_plan_ring_has_ratio(int permille);

// 环形中心文字：把窗口的千分比与该窗口的已用 AFP 关联到环上，如 "5h 25%"。
// 窗口缺失、额度 <= 0、缓冲不足时返回 false（页面隐藏中心文字）。
bool volc_view_plan_ring_caption(const plan_state_t *plan, volc_plan_line_t line, char *buf,
                                 size_t cap);

// 余额卡片。"Balance 77.01 CNY" / "Cash 83.01  Arrears 0.00"。
bool volc_view_balance_line(const balance_state_t *balance, char *buf, size_t cap);
bool volc_view_balance_detail(const balance_state_t *balance, char *buf, size_t cap);

// 底部状态行。只报"有保留数字但最近一次刷新失败"的来源，以及整体新鲜度：
//   - 两张卡片都有数据、最近一次都成功 → "Updated just now" / "Updated N min ago"
//   - 一张卡片有数据但最近失败 → "Plan: Key rejected" / "Balance: Rate limited"
//   - 两张都这样且失败原因相同 → "Plan+balance: Key rejected"
//   - 两张都这样且原因不同 → "Plan and balance failed"（一行放不下两种长文案）
//   - 两张卡片都没有数据 → 不显示（各自的卡片已经写着状态文案）
// age_ms 是最近一次成功取数的年龄（页面取两个数据源里较新的那个）；< 0 表示未知，
// 此时只报失败前缀，不编一个时间。
bool volc_view_status_line(volc_view_state_t plan_view, volc_status_t plan_status,
                           volc_view_state_t balance_view, volc_status_t balance_status,
                           int64_t age_ms, char *buf, size_t cap);
