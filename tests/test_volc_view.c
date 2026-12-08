// tests/test_volc_view.c —— 火山引擎页状态与文案的主机测试。
//
// 这一页有两张卡片、两个独立数据源，所以测试分三块：每张卡片的状态映射、
// 卡片内的三行额度 + 两行余额、以及底部状态行的合成规则。全部只做字符串断言，
// 不涉及 LVGL。
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "volc_view.h"

static plan_state_t full_plan(void) {
    plan_state_t plan;
    memset(&plan, 0, sizeof plan);
    plan.has_data = true;
    strcpy(plan.plan_type, "Large");
    plan.five_hour.has_data = true;
    plan.five_hour.used_1e2 = 1250;
    plan.five_hour.quota_1e2 = 5000;
    plan.five_hour.has_reset = true;
    plan.five_hour.reset_epoch_ms = 1778806800000LL; // 北京时间 09:00
    plan.daily.has_data = true;
    plan.daily.used_1e2 = 2250;
    plan.daily.quota_1e2 = 10000;
    plan.weekly.has_data = true;
    plan.weekly.used_1e2 = 15000;
    plan.weekly.quota_1e2 = 50000;
    plan.monthly.has_data = true;
    plan.monthly.used_1e2 = 85050;
    plan.monthly.quota_1e2 = 200000;
    return plan;
}

static balance_state_t full_balance(void) {
    balance_state_t balance;
    memset(&balance, 0, sizeof balance);
    balance.has_data = true;
    balance.available_cents = 7701;
    balance.cash_cents = 8301;
    balance.arrears_cents = 0;
    return balance;
}

// ---- 状态映射 ----

static void test_state_prefers_data_then_build_then_server_verdict(void) {
    // 有数据时永远是 DATA：失败只改状态行。
    assert(volc_view_state(true, true, true, true, VOLC_STATUS_KEY_REJECTED, false) ==
           VOLC_VIEW_DATA);

    // 没有凭据是构建形态，优先于任何服务端结论。
    assert(volc_view_state(false, true, true, false, VOLC_STATUS_KEY_REJECTED, false) ==
           VOLC_VIEW_NO_KEY);

    // 服务端明确结论优先于"没联网/没校时"。
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_KEY_REJECTED, false) ==
           VOLC_VIEW_KEY_REJECTED);
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_CHECK_CLOCK, false) ==
           VOLC_VIEW_CHECK_CLOCK);
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_NO_PLAN, false) ==
           VOLC_VIEW_NO_PLAN);
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_NOT_ALLOWED, false) ==
           VOLC_VIEW_NOT_ALLOWED);
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_RATE_LIMITED, false) ==
           VOLC_VIEW_RATE_LIMITED);
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_BAD_BODY, false) ==
           VOLC_VIEW_BAD_BODY);
    assert(volc_view_state(true, false, false, false, VOLC_STATUS_TRUNCATED, false) ==
           VOLC_VIEW_BAD_BODY);

    // 本机状态：没联网 → 不可用；有网但没校时 → 等时间。
    assert(volc_view_state(true, false, true, false, VOLC_STATUS_NONE, false) ==
           VOLC_VIEW_UNAVAILABLE);
    assert(volc_view_state(true, true, false, false, VOLC_STATUS_NONE, false) ==
           VOLC_VIEW_WAIT_TIME);

    // 传输层失败 → 不可用；否则按等待时长区分 Updating / Retrying。
    assert(volc_view_state(true, true, true, false, VOLC_STATUS_UNAVAILABLE, false) ==
           VOLC_VIEW_UNAVAILABLE);
    assert(volc_view_state(true, true, true, false, VOLC_STATUS_NONE, false) ==
           VOLC_VIEW_UPDATING);
    assert(volc_view_state(true, true, true, false, VOLC_STATUS_NONE, true) ==
           VOLC_VIEW_RETRYING);
}

static void test_every_state_has_the_documented_message(void) {
    assert(volc_view_message(VOLC_VIEW_DATA) == NULL);
    assert(strcmp(volc_view_message(VOLC_VIEW_NO_KEY), "Key not configured") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_KEY_REJECTED), "Key rejected") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_CHECK_CLOCK), "Check clock") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_NO_PLAN), "No Agent Plan") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_NOT_ALLOWED), "Not allowed") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_RATE_LIMITED), "Rate limited") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_UNAVAILABLE), "No network") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_WAIT_TIME), "Waiting for time") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_UPDATING), "Updating...") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_RETRYING), "No data - retrying") == 0);
    assert(strcmp(volc_view_message(VOLC_VIEW_BAD_BODY), "Bad response") == 0);
}

static void test_status_message_covers_every_failure_status(void) {
    assert(volc_view_status_message(VOLC_STATUS_OK) == NULL);
    assert(volc_view_status_message(VOLC_STATUS_NONE) == NULL);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_KEY_REJECTED), "Key rejected") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_CHECK_CLOCK), "Check clock") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_NO_PLAN), "No Agent Plan") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_NOT_ALLOWED), "Not allowed") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_RATE_LIMITED), "Rate limited") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_UNAVAILABLE), "No network") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_TRUNCATED), "Bad response") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_BAD_BODY), "Bad response") == 0);
    assert(strcmp(volc_view_status_message(VOLC_STATUS_NO_KEY), "Key not configured") == 0);
}

// ---- 套餐卡片 ----

static void test_plan_header_and_lines(void) {
    plan_state_t plan = full_plan();
    char buf[64];

    assert(volc_view_plan_header(&plan, buf, sizeof buf));
    assert(strcmp(buf, "Agent Plan - Large") == 0);

    // 实测 PlanType 是小写（"small"）：显示时首字母大写，其余原样。
    strcpy(plan.plan_type, "small");
    assert(volc_view_plan_header(&plan, buf, sizeof buf));
    assert(strcmp(buf, "Agent Plan - Small") == 0);
    plan = full_plan();

    assert(volc_view_plan_line(&plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf));
    assert(strcmp(buf, "5h 12.5 / 50.0 AFP") == 0);

    assert(volc_view_plan_line(&plan, VOLC_PLAN_LINE_WEEK, buf, sizeof buf));
    assert(strcmp(buf, "Wk 150.0/500.0") == 0);

    assert(volc_view_plan_line(&plan, VOLC_PLAN_LINE_MONTH, buf, sizeof buf));
    assert(strcmp(buf, "Mo 850.5/2000.0") == 0);

    assert(volc_view_plan_reset(&plan, buf, sizeof buf));
    assert(strcmp(buf, "reset 09:00") == 0);
}

// 卡片右列只有 138 px：Week/Month 行用短标签且不空格，数值不变、长度受控。
static void test_long_week_month_plan_lines_are_compact(void) {
    plan_state_t plan = full_plan();
    plan.weekly.used_1e2 = 999999;
    plan.weekly.quota_1e2 = 1000000;
    plan.monthly.used_1e2 = 123456;
    plan.monthly.quota_1e2 = 987654;

    char buf[64];
    assert(volc_view_plan_line(&plan, VOLC_PLAN_LINE_WEEK, buf, sizeof buf));
    // volc_format_afp 会去掉末尾多余的 0：10000.00 显示成 10000.0。
    assert(strcmp(buf, "Wk 9999.99/10000.0") == 0);
    assert(strlen(buf) <= 19);

    assert(volc_view_plan_line(&plan, VOLC_PLAN_LINE_MONTH, buf, sizeof buf));
    assert(strcmp(buf, "Mo 1234.56/9876.54") == 0);
    assert(strlen(buf) <= 19);
}

// 缺失的窗口必须隐藏整行，不能显示成 0：报文没给就是不知道。
static void test_missing_plan_windows_hide_their_lines(void) {
    plan_state_t plan;
    memset(&plan, 0, sizeof plan);
    plan.has_data = true;
    strcpy(plan.plan_type, "Small");
    plan.five_hour.has_data = true;
    plan.five_hour.used_1e2 = 1250;
    plan.five_hour.quota_1e2 = 5000;

    char buf[64];
    assert(volc_view_plan_header(&plan, buf, sizeof buf));
    assert(strcmp(buf, "Agent Plan - Small") == 0);
    assert(volc_view_plan_line(&plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf));
    assert(!volc_view_plan_line(&plan, VOLC_PLAN_LINE_WEEK, buf, sizeof buf));
    assert(!volc_view_plan_line(&plan, VOLC_PLAN_LINE_MONTH, buf, sizeof buf));
    // 没有 ResetTime 就不显示 reset 行。
    assert(!volc_view_plan_reset(&plan, buf, sizeof buf));

    // 没有数据时整张卡片都不出数字。
    plan.has_data = false;
    assert(!volc_view_plan_header(&plan, buf, sizeof buf));
    assert(!volc_view_plan_line(&plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf));
}

static void test_plan_permille_contract(void) {
    plan_state_t plan = full_plan();
    assert(volc_view_plan_permille(&plan) == 250); // 12.5 / 50.0
    assert(volc_view_plan_permille_for(&plan, VOLC_PLAN_LINE_FIVE_HOUR) == 250);

    // 同一个千分比算法覆盖 Week / Month 窗口。
    assert(volc_view_plan_permille_for(&plan, VOLC_PLAN_LINE_WEEK) == 300);   // 150 / 500
    assert(volc_view_plan_permille_for(&plan, VOLC_PLAN_LINE_MONTH) == 425);  // 850.5 / 2000

    // 超额按满格画，不画到框外。
    plan.five_hour.used_1e2 = 6000;
    assert(volc_view_plan_permille(&plan) == 1000);

    // 额度为 0 / 没有窗口 / 没有数据：没有比例可言。
    plan.five_hour.used_1e2 = 1000;
    plan.five_hour.quota_1e2 = 0;
    assert(volc_view_plan_permille(&plan) == -1);
    plan.five_hour.has_data = false;
    assert(volc_view_plan_permille(&plan) == -1);
    plan.has_data = false;
    assert(volc_view_plan_permille(&plan) == -1);
    assert(volc_view_plan_permille(NULL) == -1);
    assert(volc_view_plan_permille_for(NULL, VOLC_PLAN_LINE_WEEK) == -1);
    assert(volc_view_plan_permille_for(&plan, VOLC_PLAN_LINE_WEEK) == -1);
}

// 0% 也是有效比例：环要画成空环，不能当成"没有数据"藏掉。
// 只有 -1（窗口缺失/额度无效）才隐藏弧线。
static void test_zero_permille_is_a_visible_ratio(void) {
    plan_state_t plan = full_plan();
    plan.five_hour.used_1e2 = 0;
    plan.five_hour.quota_1e2 = 5000;

    assert(volc_view_plan_permille(&plan) == 0);
    assert(volc_view_plan_ring_has_ratio(0));
    assert(volc_view_plan_ring_has_ratio(1));
    assert(volc_view_plan_ring_has_ratio(1000));
    assert(!volc_view_plan_ring_has_ratio(-1));
}

// 环中心文字把百分比与该窗口标签关联到弧线；缺失窗口不出字。
// 5h/Week/Month 的整字百分比、超额封顶、零额度和缺失数据都在这里守 contract。
static void test_plan_ring_caption(void) {
    plan_state_t plan = full_plan();
    char buf[24];

    assert(volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf));
    assert(strcmp(buf, "5h 25%") == 0);
    assert(volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_WEEK, buf, sizeof buf));
    assert(strcmp(buf, "Week 30%") == 0);
    assert(volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_MONTH, buf, sizeof buf));
    assert(strcmp(buf, "Month 42%") == 0);

    // 超额 100% 封顶，与弧线满格一致。
    plan.five_hour.used_1e2 = 6000;
    assert(volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf));
    assert(strcmp(buf, "5h 100%") == 0);

    // 没有数据的窗口、额度为 0、NULL 参数都不出字。
    plan = full_plan();
    plan.weekly.has_data = false;
    assert(!volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_WEEK, buf, sizeof buf));
    assert(buf[0] == '\0');
    plan = full_plan();
    plan.monthly.quota_1e2 = 0;
    assert(!volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_MONTH, buf, sizeof buf));
    assert(!volc_view_plan_ring_caption(NULL, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf));
    assert(!volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_FIVE_HOUR, NULL, sizeof buf));
    assert(!volc_view_plan_ring_caption(&plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, 0));
}

// ---- 余额卡片 ----

static void test_balance_lines_default_to_cny(void) {
    balance_state_t balance = full_balance();
    char buf[64];

    assert(volc_view_balance_line(&balance, buf, sizeof buf));
    assert(strcmp(buf, "Balance 77.01 CNY") == 0);

    assert(volc_view_balance_detail(&balance, buf, sizeof buf));
    assert(strcmp(buf, "Cash 83.01  Arrears 0.00") == 0);
}

static void test_balance_lines_honor_a_currency_field_and_negative_balance(void) {
    balance_state_t balance = full_balance();
    balance.available_cents = -7701;
    balance.arrears_cents = 7701;
    balance.has_currency = true;
    strcpy(balance.currency, "USD");

    char buf[64];
    assert(volc_view_balance_line(&balance, buf, sizeof buf));
    assert(strcmp(buf, "Balance -77.01 USD") == 0);
    assert(volc_view_balance_detail(&balance, buf, sizeof buf));
    assert(strcmp(buf, "Cash 83.01  Arrears 77.01") == 0);
}

static void test_balance_lines_hide_without_data(void) {
    balance_state_t balance = full_balance();
    balance.has_data = false;
    char buf[64];
    assert(!volc_view_balance_line(&balance, buf, sizeof buf));
    assert(!volc_view_balance_detail(&balance, buf, sizeof buf));
    assert(!volc_view_balance_line(NULL, buf, sizeof buf));
}

// ---- 底部状态行 ----

static void test_status_line_reports_freshness_when_both_healthy(void) {
    char buf[64];
    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                 VOLC_STATUS_OK, 0, buf, sizeof buf));
    assert(strcmp(buf, "Updated just now") == 0);

    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                 VOLC_STATUS_NONE, 120000, buf, sizeof buf));
    assert(strcmp(buf, "Updated 2 min ago") == 0);

    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                 VOLC_STATUS_OK, 5LL * 3600 * 1000, buf, sizeof buf));
    assert(strcmp(buf, "Updated 5 h ago") == 0);

    // 不知道多久前：不编一行时间。
    assert(!volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                  VOLC_STATUS_OK, -1, buf, sizeof buf));
}

// 有保留数字但最近刷新失败：状态行点名是哪张卡片坏了。
static void test_status_line_names_the_failed_source(void) {
    char buf[64];
    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_KEY_REJECTED,
                                 VOLC_VIEW_DATA, VOLC_STATUS_OK, 0, buf, sizeof buf));
    assert(strcmp(buf, "Plan: Key rejected") == 0);

    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                 VOLC_STATUS_RATE_LIMITED, 0, buf, sizeof buf));
    assert(strcmp(buf, "Balance: Rate limited") == 0);

    // 两边同因：合成一句，不重复两遍。
    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_UNAVAILABLE,
                                 VOLC_VIEW_DATA, VOLC_STATUS_UNAVAILABLE, 0, buf, sizeof buf));
    assert(strcmp(buf, "Plan+balance: No network") == 0);

    // 两边不同因：一行放不下两种长文案，说"都失败了"比缩写到看不懂好。
    assert(volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_KEY_REJECTED,
                                 VOLC_VIEW_DATA, VOLC_STATUS_RATE_LIMITED, 0, buf, sizeof buf));
    assert(strcmp(buf, "Plan and balance failed") == 0);
}

// 卡片没有数据时由卡片自己的文案解释，状态行不替它复述。
static void test_status_line_ignores_cards_without_data(void) {
    char buf[64];
    assert(volc_view_status_line(VOLC_VIEW_UPDATING, VOLC_STATUS_NONE, VOLC_VIEW_UPDATING,
                                 VOLC_STATUS_NONE, 0, buf, sizeof buf) == false);

    // 只有余额有数据：正常新鲜度。
    assert(volc_view_status_line(VOLC_VIEW_UPDATING, VOLC_STATUS_NONE, VOLC_VIEW_DATA,
                                 VOLC_STATUS_OK, 0, buf, sizeof buf));
    assert(strcmp(buf, "Updated just now") == 0);

    // 有数据的一边失败：照常点名。
    assert(volc_view_status_line(VOLC_VIEW_UPDATING, VOLC_STATUS_NONE, VOLC_VIEW_DATA,
                                 VOLC_STATUS_KEY_REJECTED, 0, buf, sizeof buf));
    assert(strcmp(buf, "Balance: Key rejected") == 0);
}

static void test_status_line_respects_buffer_capacity(void) {
    char tiny[8];
    assert(!volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                  VOLC_STATUS_OK, 0, tiny, sizeof tiny));
    assert(tiny[0] == '\0');
    assert(!volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                  VOLC_STATUS_OK, 0, NULL, 64));
    assert(!volc_view_status_line(VOLC_VIEW_DATA, VOLC_STATUS_OK, VOLC_VIEW_DATA,
                                  VOLC_STATUS_OK, 0, tiny, 0));
}

int main(void) {
    test_state_prefers_data_then_build_then_server_verdict();
    test_every_state_has_the_documented_message();
    test_status_message_covers_every_failure_status();
    test_plan_header_and_lines();
    test_long_week_month_plan_lines_are_compact();
    test_missing_plan_windows_hide_their_lines();
    test_plan_permille_contract();
    test_zero_permille_is_a_visible_ratio();
    test_plan_ring_caption();
    test_balance_lines_default_to_cny();
    test_balance_lines_honor_a_currency_field_and_negative_balance();
    test_balance_lines_hide_without_data();
    test_status_line_reports_freshness_when_both_healthy();
    test_status_line_names_the_failed_source();
    test_status_line_ignores_cards_without_data();
    test_status_line_respects_buffer_capacity();
    puts("volc view tests: PASS");
    return 0;
}
