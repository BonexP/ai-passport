// main/volc_view.c —— 火山引擎页状态与文案的纯逻辑实现。契约见 volc_view.h。
#include "volc_view.h"

#include <stdio.h>
#include <string.h>

// 页面文案一律 ASCII：默认 Montserrat 没有中文字形，中文只出现在源码注释里
// （见 docs/development/engineering/coding-conventions.md 的字体清单）。

volc_view_state_t volc_view_state(bool has_key, bool connected, bool time_valid, bool has_data,
                                  volc_status_t status, bool waited_long) {
    // 有数据就画数据。最近一次失败只影响状态行，不把已有数字藏起来。
    if (has_data) return VOLC_VIEW_DATA;

    // 以下都是"还没有数据"，按确定性从高到低排：
    // 本机构建形态 → 服务端明确结论 → 本机网络/校时 → 远端猜测。
    if (!has_key) return VOLC_VIEW_NO_KEY;

    switch (status) {
    case VOLC_STATUS_KEY_REJECTED:  return VOLC_VIEW_KEY_REJECTED;
    case VOLC_STATUS_CHECK_CLOCK:   return VOLC_VIEW_CHECK_CLOCK;
    case VOLC_STATUS_NO_PLAN:       return VOLC_VIEW_NO_PLAN;
    case VOLC_STATUS_NOT_ALLOWED:   return VOLC_VIEW_NOT_ALLOWED;
    case VOLC_STATUS_RATE_LIMITED:  return VOLC_VIEW_RATE_LIMITED;
    case VOLC_STATUS_TRUNCATED:     return VOLC_VIEW_BAD_BODY;
    case VOLC_STATUS_BAD_BODY:      return VOLC_VIEW_BAD_BODY;
    default:                        break;
    }

    if (!connected) return VOLC_VIEW_UNAVAILABLE;
    // 校时未完成时发不出 HTTPS（证书有效期校验会失败），它是本机状态而不是
    // 对方的错，所以排在"服务不可用"之前。
    if (!time_valid) return VOLC_VIEW_WAIT_TIME;
    if (status == VOLC_STATUS_UNAVAILABLE) return VOLC_VIEW_UNAVAILABLE;

    return waited_long ? VOLC_VIEW_RETRYING : VOLC_VIEW_UPDATING;
}

const char *volc_view_message(volc_view_state_t state) {
    switch (state) {
    case VOLC_VIEW_DATA:          return NULL;
    case VOLC_VIEW_NO_KEY:        return "Key not configured";
    case VOLC_VIEW_KEY_REJECTED:  return "Key rejected";
    case VOLC_VIEW_CHECK_CLOCK:   return "Check clock";
    case VOLC_VIEW_NO_PLAN:       return "No Agent Plan";
    case VOLC_VIEW_NOT_ALLOWED:   return "Not allowed";
    case VOLC_VIEW_RATE_LIMITED:  return "Rate limited";
    case VOLC_VIEW_UNAVAILABLE:   return "No network";
    case VOLC_VIEW_WAIT_TIME:     return "Waiting for time";
    case VOLC_VIEW_UPDATING:      return "Updating...";
    case VOLC_VIEW_RETRYING:      return "No data - retrying";
    case VOLC_VIEW_BAD_BODY:      return "Bad response";
    }
    return NULL;
}

const char *volc_view_status_message(volc_status_t status) {
    switch (status) {
    case VOLC_STATUS_KEY_REJECTED:  return "Key rejected";
    case VOLC_STATUS_CHECK_CLOCK:   return "Check clock";
    case VOLC_STATUS_NO_PLAN:       return "No Agent Plan";
    case VOLC_STATUS_NOT_ALLOWED:   return "Not allowed";
    case VOLC_STATUS_RATE_LIMITED:  return "Rate limited";
    case VOLC_STATUS_UNAVAILABLE:   return "No network";
    case VOLC_STATUS_TRUNCATED:     return "Bad response";
    case VOLC_STATUS_BAD_BODY:      return "Bad response";
    case VOLC_STATUS_NO_KEY:        return "Key not configured";
    case VOLC_STATUS_OK:
    case VOLC_STATUS_NONE:
        return NULL;
    }
    return NULL;
}

bool volc_view_plan_header(const plan_state_t *plan, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (plan == NULL || !plan->has_data || plan->plan_type[0] == '\0') {
        return false;
    }
    // 实测 PlanType 是小写（"small"），而 UI 里套餐档位按专有名词显示更自然：
    // 首字母大写，其余原样，不改变服务端给的值。
    char type[VOLC_PLAN_TYPE_MAX];
    memcpy(type, plan->plan_type, sizeof type);
    if (type[0] >= 'a' && type[0] <= 'z') {
        type[0] = (char)(type[0] - 'a' + 'A');
    }
    const int written = snprintf(buf, cap, "Agent Plan - %s", type);
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

bool volc_view_plan_line(const plan_state_t *plan, volc_plan_line_t line, char *buf,
                         size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (plan == NULL || !plan->has_data) {
        return false;
    }

    const volc_window_t *window = NULL;
    const char *label = "";
    switch (line) {
    case VOLC_PLAN_LINE_FIVE_HOUR:
        window = &plan->five_hour;
        label = "5h";
        break;
    case VOLC_PLAN_LINE_WEEK:
        window = &plan->weekly;
        label = "Week";
        break;
    case VOLC_PLAN_LINE_MONTH:
        window = &plan->monthly;
        label = "Month";
        break;
    default:
        return false;
    }
    if (window == NULL || !window->has_data) {
        return false; // 报文没给这个窗口：隐藏该行，不编一个 0
    }

    char used[24];
    char quota[24];
    if (!volc_format_afp(window->used_1e2, used, sizeof used)) {
        return false;
    }
    if (!volc_format_afp(window->quota_1e2, quota, sizeof quota)) {
        return false;
    }

    int written;
    // 卡片右侧是 138 px 的文本列；"Month 850.5 / 2000.0" 在 14px 字号下粗估约
    // 136 px，接近列宽上界。周/月窗口只压缩标签与空格，数值原样保留。
    if (line == VOLC_PLAN_LINE_FIVE_HOUR) {
        written = snprintf(buf, cap, "%s %s / %s AFP", label, used, quota);
    } else {
        const char *compact_label = line == VOLC_PLAN_LINE_WEEK ? "Wk" : "Mo";
        written = snprintf(buf, cap, "%s %s/%s", compact_label, used, quota);
    }
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

bool volc_view_plan_reset(const plan_state_t *plan, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (plan == NULL || !plan->has_data || !plan->five_hour.has_data ||
        !plan->five_hour.has_reset) {
        return false; // 没有 ResetTime 就不显示钟点
    }

    char clock[8];
    if (!volc_format_reset_clock(plan->five_hour.reset_epoch_ms, clock, sizeof clock)) {
        return false;
    }
    const int written = snprintf(buf, cap, "reset %s", clock);
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

// 三个窗口共用的标签与窗口指针：额度行和环中心文字都从这里取，避免两处标签漂移。
static const char *plan_line_label(volc_plan_line_t line) {
    switch (line) {
    case VOLC_PLAN_LINE_FIVE_HOUR: return "5h";
    case VOLC_PLAN_LINE_WEEK:      return "Week";
    case VOLC_PLAN_LINE_MONTH:     return "Month";
    default:                       return NULL;
    }
}

static const volc_window_t *plan_window_for(const plan_state_t *plan, volc_plan_line_t line) {
    if (plan == NULL || !plan->has_data) {
        return NULL;
    }
    switch (line) {
    case VOLC_PLAN_LINE_FIVE_HOUR: return &plan->five_hour;
    case VOLC_PLAN_LINE_WEEK:      return &plan->weekly;
    case VOLC_PLAN_LINE_MONTH:     return &plan->monthly;
    default:                       return NULL;
    }
}

int volc_view_plan_permille_for(const plan_state_t *plan, volc_plan_line_t line) {
    const volc_window_t *window = plan_window_for(plan, line);
    if (window == NULL || !window->has_data) {
        return -1;
    }
    const int32_t quota = window->quota_1e2;
    if (quota <= 0) {
        return -1; // 除零没有意义；"额度为 0"也不该画成 100% 用满
    }
    const int64_t permille = ((int64_t)window->used_1e2 * 1000 + quota / 2) / quota;
    if (permille < 0) return 0;
    if (permille > 1000) return 1000; // 超额按满格画，不画到框外
    return (int)permille;
}

int volc_view_plan_permille(const plan_state_t *plan) {
    return volc_view_plan_permille_for(plan, VOLC_PLAN_LINE_FIVE_HOUR);
}

bool volc_view_plan_ring_has_ratio(int permille) {
    return permille >= 0;
}

bool volc_view_plan_ring_caption(const plan_state_t *plan, volc_plan_line_t line, char *buf,
                                 size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    const char *label = plan_line_label(line);
    const int permille = volc_view_plan_permille_for(plan, line);
    if (label == NULL || permille < 0) {
        return false;
    }
    const int written = snprintf(buf, cap, "%s %d%%", label, permille / 10);
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

bool volc_view_balance_line(const balance_state_t *balance, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (balance == NULL || !balance->has_data) {
        return false;
    }

    char amount[32];
    if (!volc_format_money(balance->available_cents, amount, sizeof amount)) {
        return false;
    }
    const char *currency = balance->has_currency && balance->currency[0] != '\0'
                               ? balance->currency
                               : "CNY";
    const int written = snprintf(buf, cap, "Balance %s %s", amount, currency);
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

bool volc_view_balance_detail(const balance_state_t *balance, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';
    if (balance == NULL || !balance->has_data) {
        return false;
    }

    char cash[32];
    char arrears[32];
    if (!volc_format_money(balance->cash_cents, cash, sizeof cash)) {
        return false;
    }
    if (!volc_format_money(balance->arrears_cents, arrears, sizeof arrears)) {
        return false;
    }
    const int written = snprintf(buf, cap, "Cash %s  Arrears %s", cash, arrears);
    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}

// 状态行里"多久前更新"的措辞，与用量页同一套：分钟以下说 just now，
// 90 分钟以内按分钟，再久按小时。不精确到秒，因为没有决策依赖秒级精度。
static bool format_age(int64_t age_ms, char *buf, size_t cap) {
    const int64_t minutes = age_ms / 60000;
    int written;
    if (minutes < 1) {
        written = snprintf(buf, cap, "Updated just now");
    } else if (minutes <= 90) {
        written = snprintf(buf, cap, "Updated %d min ago", (int)minutes);
    } else {
        written = snprintf(buf, cap, "Updated %d h ago", (int)(minutes / 60));
    }
    return written >= 0 && (size_t)written < cap;
}

bool volc_view_status_line(volc_view_state_t plan_view, volc_status_t plan_status,
                           volc_view_state_t balance_view, volc_status_t balance_status,
                           int64_t age_ms, char *buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return false;
    }
    buf[0] = '\0';

    // 两张卡片都没有数据时，状态文案已经在各自卡片里，底部不需要复述一遍。
    if (plan_view != VOLC_VIEW_DATA && balance_view != VOLC_VIEW_DATA) {
        return false;
    }

    // 只有"有保留数字但最近一次刷新失败"的来源才进状态行；没有数据的来源
    // 由卡片自己解释。
    const char *plan_msg =
        plan_view == VOLC_VIEW_DATA ? volc_view_status_message(plan_status) : NULL;
    const char *balance_msg =
        balance_view == VOLC_VIEW_DATA ? volc_view_status_message(balance_status) : NULL;

    int written;
    if (plan_msg != NULL && balance_msg != NULL) {
        if (strcmp(plan_msg, balance_msg) == 0) {
            written = snprintf(buf, cap, "Plan+balance: %s", plan_msg);
        } else {
            // 一行放不下两种长文案，也不该为了塞进去缩写到看不懂。
            written = snprintf(buf, cap, "Plan and balance failed");
        }
    } else if (plan_msg != NULL) {
        written = snprintf(buf, cap, "Plan: %s", plan_msg);
    } else if (balance_msg != NULL) {
        written = snprintf(buf, cap, "Balance: %s", balance_msg);
    } else if (age_ms < 0) {
        return false; // 没有失败、也不知道多久前：不编一行字
    } else {
        char age[40];
        if (!format_age(age_ms, age, sizeof age)) {
            return false;
        }
        written = snprintf(buf, cap, "%s", age);
    }

    if (written < 0 || (size_t)written >= cap) {
        buf[0] = '\0';
        return false;
    }
    return true;
}
