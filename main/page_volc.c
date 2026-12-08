// main/page_volc.c —— 火山引擎页的实现。契约见 page_volc.h。
//
// 渲染只依赖三份快照：Wi-Fi（是否连着网）、app_data 里的套餐记录与余额记录。
// 页面不判断"该不该取数"，也不判断"该说什么"——后者全在 volc_view。
//
// 版面（240x320）：
//   页眉   AI PASSPORT / 电量
//   标题   Volcengine
//   套餐卡 Agent Plan - <档位> / 环形已用额度（5h/Week/Month 轮换） / reset / 三窗额度
//   余额卡 Balance <金额> <币种> / Cash 与 Arrears 明细
//   状态行 最近一次刷新结局与新鲜度
//   页脚   OK refresh   UP/DOWN page
#include "page_volc.h"

#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "app_data.h"
#include "app_data_shared.h"
#include "app_time.h"
#include "bsp_battery.h"
#include "esp_timer.h"
#include "ui_product.h"
#include "volc_view.h"
#include "wifi_status.h"
#include "wifi_status_shared.h"

#define VOLC_TICK_MS       1000u
#define VOLC_BATTERY_EVERY 10u // 10 秒刷一次电量：走 I2C，没必要每秒读

// 环形额度几何。坐标相对套餐卡片（卡片在屏上位于 16,74，尺寸 208x108）。
// 环放左侧，右侧留给标题与 5h/Week/Month 三行文字。
#define VOLC_RING_X      6
#define VOLC_RING_Y      30
#define VOLC_RING_SIZE   54
#define VOLC_RING_WIDTH  5
#define VOLC_TEXT_X      66
#define VOLC_TEXT_W      138
// 环中心文字每 3 秒在 5h / Week / Month 之间轮换，弧线跟着同一个窗口。
#define VOLC_RING_EVERY  3u

static lv_obj_t *s_scr;
static lv_obj_t *s_battery;

// 套餐卡片
static lv_obj_t *s_plan_header;
static lv_obj_t *s_plan_line1;
static lv_obj_t *s_plan_reset;
static lv_obj_t *s_plan_line2;
static lv_obj_t *s_plan_line3;
static lv_obj_t *s_plan_msg;
static lv_obj_t *s_ring;
static lv_obj_t *s_ring_caption;

// 余额卡片
static lv_obj_t *s_balance_line;
static lv_obj_t *s_balance_detail;
static lv_obj_t *s_balance_msg;

static lv_obj_t *s_status;
static lv_obj_t *s_hint;
static lv_timer_t *s_timer;

static unsigned s_ticks;
static uint16_t s_shown_wifi_seq;
static uint16_t s_shown_plan_seq;
static uint16_t s_shown_balance_seq;
static bool     s_shown_valid;
static int64_t  s_build_ms; // 首次请求迟迟不回时，用它把 "Updating..." 换成"重试中"
static unsigned s_ring_window; // 0=5h 1=Week 2=Month
static plan_state_t s_ring_plan; // 最近一次套餐快照，供环轮换时重画

static void show(lv_obj_t *obj, bool visible) {
    if (obj == NULL) return;
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

// 把某个窗口的已用比例画成环，并把该窗口标签+百分比写进环中心。
// 三窗共用的千分比来自 volc_view，页面只管贴到 LVGL 对象上。
static void render_ring(const plan_state_t *plan) {
    if (s_ring == NULL) return;
    const volc_plan_line_t line = (volc_plan_line_t)s_ring_window;
    const int permille = volc_view_plan_permille_for(plan, line);

    char buf[24];
    const bool ok = volc_view_plan_ring_caption(plan, line, buf, sizeof buf);

    // permille 0 是"已用 0%"，不是"没有数据"：弧仍要显示成空环；
    // 只有 -1（窗口缺失/额度无效）才藏起来。
    const bool has_ratio = volc_view_plan_ring_has_ratio(permille);
    show(s_ring, has_ratio);
    show(s_ring_caption, ok);
    if (has_ratio) {
        // 整圈 360° 对应 1000‰，从 3 点方向顺时针填充（LVGL 角度 90° 在正下方）。
        // 满额时钳到 359°：LVGL 把 360° 归一化成 0°，直接与起点重合会画成空弧。
        int end = (permille * 360) / 1000;
        if (end >= 360) end = 359;
        lv_arc_set_angles(s_ring, 0, (uint16_t)end);
    }
    if (ok) {
        lv_label_set_text(s_ring_caption, buf);
    }
}

// 卡片里"有数据"与"没数据"是两套控件：没数据时整块数字都藏起来，只留一句
// 状态文案；有数据时反过来。两组控件不能同时可见，否则会看到数字叠着错误提示。
static void render_plan_card(volc_view_state_t state, const plan_state_t *plan) {
    char buf[64];
    const bool has_data = (state == VOLC_VIEW_DATA);

    bool header_ok = has_data && volc_view_plan_header(plan, buf, sizeof buf);
    if (header_ok) lv_label_set_text(s_plan_header, buf);
    show(s_plan_header, header_ok);

    bool line1_ok =
        has_data && volc_view_plan_line(plan, VOLC_PLAN_LINE_FIVE_HOUR, buf, sizeof buf);
    if (line1_ok) lv_label_set_text(s_plan_line1, buf);
    show(s_plan_line1, line1_ok);

    bool reset_ok = has_data && volc_view_plan_reset(plan, buf, sizeof buf);
    if (reset_ok) lv_label_set_text(s_plan_reset, buf);
    show(s_plan_reset, reset_ok);

    bool line2_ok = has_data && volc_view_plan_line(plan, VOLC_PLAN_LINE_WEEK, buf,
                                                    sizeof buf);
    if (line2_ok) lv_label_set_text(s_plan_line2, buf);
    show(s_plan_line2, line2_ok);

    bool line3_ok = has_data && volc_view_plan_line(plan, VOLC_PLAN_LINE_MONTH, buf,
                                                    sizeof buf);
    if (line3_ok) lv_label_set_text(s_plan_line3, buf);
    show(s_plan_line3, line3_ok);

    // 环跟着当前选中的窗口；快照留一份给轮换定时器，避免它直接读共享数据。
    if (plan != NULL) {
        s_ring_plan = *plan;
    }
    render_ring(has_data ? &s_ring_plan : NULL);

    const char *message = has_data ? NULL : volc_view_message(state);
    show(s_plan_msg, message != NULL);
    lv_label_set_text(s_plan_msg, message != NULL ? message : "");
}

static void render_balance_card(volc_view_state_t state, const balance_state_t *balance) {
    char buf[64];
    const bool has_data = (state == VOLC_VIEW_DATA);

    bool line_ok = has_data && volc_view_balance_line(balance, buf, sizeof buf);
    if (line_ok) lv_label_set_text(s_balance_line, buf);
    show(s_balance_line, line_ok);

    bool detail_ok = has_data && volc_view_balance_detail(balance, buf, sizeof buf);
    if (detail_ok) lv_label_set_text(s_balance_detail, buf);
    show(s_balance_detail, detail_ok);

    const char *message = has_data ? NULL : volc_view_message(state);
    show(s_balance_msg, message != NULL);
    lv_label_set_text(s_balance_msg, message != NULL ? message : "");
}

static void render(void) {
    wifi_status_snapshot_t wifi;
    app_data_t data;
    wifi_status_read(wifi_status_shared(), &wifi);
    app_data_read(app_data_shared(), &data);

    // 两个管控面源都只要求"连着网"：它们与设备地点无关（地点属于天气）。
    const bool connected = (wifi.phase == WIFI_PHASE_CONNECTED);
    const int64_t now_ms = esp_timer_get_time() / 1000;
    const bool waited_long = (now_ms - s_build_ms) >= 20000;

    // 两个凭据都配了才算"有 key"：半个凭据签不出任何请求。
    const char *ak = app_config_volc_ak();
    const char *sk = app_config_volc_sk();
    const bool has_key = ak != NULL && sk != NULL && ak[0] != '\0' && sk[0] != '\0';

    const plan_record_t *plan_record = &data.plan;
    const balance_record_t *balance_record = &data.balance;

    const volc_view_state_t plan_state =
        volc_view_state(has_key, connected, app_time_is_valid(), plan_record->plan.has_data,
                        plan_record->status, waited_long);
    const volc_view_state_t balance_state =
        volc_view_state(has_key, connected, app_time_is_valid(),
                        balance_record->balance.has_data, balance_record->status,
                        waited_long);

    render_plan_card(plan_state, &plan_record->plan);
    render_balance_card(balance_state, &balance_record->balance);

    // 状态行报"最近一次取数有多新"或"哪张卡片刚失败但数字还在"。
    // 两个源各自成功过时取较新的那个年龄；都没成功过就是 -1（不编时间）。
    int64_t age_ms = -1;
    if (plan_record->plan.has_data && plan_record->fetched_uptime_ms >= 0) {
        age_ms = now_ms - plan_record->fetched_uptime_ms;
    }
    if (balance_record->balance.has_data && balance_record->fetched_uptime_ms >= 0) {
        const int64_t balance_age = now_ms - balance_record->fetched_uptime_ms;
        if (age_ms < 0 || balance_age < age_ms) {
            age_ms = balance_age;
        }
    }

    char status[64];
    if (volc_view_status_line(plan_state, plan_record->status, balance_state,
                              balance_record->status, age_ms, status, sizeof status)) {
        lv_label_set_text(s_status, status);
        show(s_status, true);
    } else {
        lv_label_set_text(s_status, "");
        show(s_status, false);
    }

    ui_product_battery_text(s_battery, bsp_battery_soc());
}

static void tick(lv_timer_t *timer) {
    (void)timer;
    if (s_scr == NULL) return;

    s_ticks++;
    const bool battery_due = (s_ticks % VOLC_BATTERY_EVERY) == 0u;
    const bool ring_due = (s_ticks % VOLC_RING_EVERY) == 0u;
    if (ring_due) {
        s_ring_window = (s_ring_window + 1u) % 3u;
        render_ring(s_ring_plan.has_data ? &s_ring_plan : NULL);
    }

    wifi_status_snapshot_t wifi;
    app_data_t data;
    wifi_status_read(wifi_status_shared(), &wifi);
    app_data_read(app_data_shared(), &data);

    // 三份快照（Wi-Fi、套餐、余额）都没变就不重画；"多久前更新"由 1 s 定时器
    // 保证，不依赖 seq。
    if (s_shown_valid && wifi.seq == s_shown_wifi_seq && data.plan.seq == s_shown_plan_seq &&
        data.balance.seq == s_shown_balance_seq && !battery_due) {
        return;
    }

    render();
    s_shown_wifi_seq = wifi.seq;
    s_shown_plan_seq = data.plan.seq;
    s_shown_balance_seq = data.balance.seq;
    s_shown_valid = true;
}

void page_volc_refresh(void) {
    if (s_scr == NULL) return;
    render();

    wifi_status_snapshot_t wifi;
    app_data_t data;
    wifi_status_read(wifi_status_shared(), &wifi);
    app_data_read(app_data_shared(), &data);
    s_shown_wifi_seq = wifi.seq;
    s_shown_plan_seq = data.plan.seq;
    s_shown_balance_seq = data.balance.seq;
    s_shown_valid = true;
}

void page_volc_build(void) {
    if (s_scr != NULL) return; // 幂等

    s_scr = ui_product_screen();
    s_battery = ui_product_header(s_scr);

    (void)ui_product_text(s_scr, 18, 36, 204, 24, "Volcengine", &lv_font_montserrat_20,
                          UI_P_CARD);
    ui_product_rule(s_scr, 18, 66, 204);

    // ---- 套餐卡片 ----
    lv_obj_t *plan_card = ui_product_card(s_scr, 16, 74, 208, 108, UI_P_CARD);
    ui_product_seal_bar(s_scr, 16, 74, 6, 108);

    // ---- 环形额度：左侧弧线 + 中心文字 ----
    s_ring = lv_arc_create(plan_card);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_ring, VOLC_RING_X, VOLC_RING_Y);
    lv_obj_set_size(s_ring, VOLC_RING_SIZE, VOLC_RING_SIZE);
    lv_arc_set_range(s_ring, 0, 1000);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_arc_set_angles(s_ring, 0, 0);
    lv_obj_set_style_arc_width(s_ring, VOLC_RING_WIDTH, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(UI_P_RULE), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring, VOLC_RING_WIDTH, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(UI_P_SEAL), LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(s_ring, 0, 0);
    // 纯展示：去掉旋钮与点击，避免这条弧线抢焦点或改变按键行为。
    lv_obj_set_style_opa(s_ring, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);

    // 环中心文字单独放 label（LVGL 的 arc 没有中心 label 部件）。
    s_ring_caption = ui_product_text(plan_card, VOLC_RING_X, VOLC_RING_Y + 18,
                                     VOLC_RING_SIZE, 18, "", &lv_font_montserrat_14,
                                     UI_P_INK);
    lv_obj_set_style_text_align(s_ring_caption, LV_TEXT_ALIGN_CENTER, 0);

    s_plan_header = ui_product_text(plan_card, VOLC_TEXT_X, 6, VOLC_TEXT_W, 18, "",
                                    &lv_font_montserrat_14, UI_P_INK);
    s_plan_line1 = ui_product_text(plan_card, VOLC_TEXT_X, 26, VOLC_TEXT_W, 16, "",
                                   &lv_font_montserrat_14, UI_P_INK);
    s_plan_reset = ui_product_text(plan_card, VOLC_TEXT_X, 52, VOLC_TEXT_W, 16, "",
                                   &lv_font_montserrat_14, UI_P_MUTED);
    s_plan_line2 = ui_product_text(plan_card, VOLC_TEXT_X, 70, VOLC_TEXT_W, 16, "",
                                   &lv_font_montserrat_14, UI_P_MUTED);
    s_plan_line3 = ui_product_text(plan_card, VOLC_TEXT_X, 88, VOLC_TEXT_W, 16, "",
                                   &lv_font_montserrat_14, UI_P_MUTED);
    s_plan_msg = ui_product_text(plan_card, VOLC_TEXT_X, 34, VOLC_TEXT_W, 40, "",
                                 &lv_font_montserrat_14, UI_P_MUTED);
    lv_obj_set_style_text_align(s_plan_msg, LV_TEXT_ALIGN_CENTER, 0);

    // ---- 余额卡片 ----
    lv_obj_t *balance_card = ui_product_card(s_scr, 16, 188, 208, 58, UI_P_CARD);
    ui_product_seal_bar(s_scr, 16, 188, 6, 58);

    // 20 px 的 "Balance 77.01 CNY" 约 175 px 宽，卡片内可用宽度给到 192 px，
    // 既保留金额的视觉重量，又不会在最长的负数金额上被截断。
    s_balance_line = ui_product_text(balance_card, 12, 4, 192, 26, "",
                                     &lv_font_montserrat_20, UI_P_INK);
    s_balance_detail = ui_product_text(balance_card, 12, 32, 192, 16, "",
                                       &lv_font_montserrat_14, UI_P_MUTED);
    s_balance_msg = ui_product_text(balance_card, 12, 16, 192, 28, "",
                                    &lv_font_montserrat_14, UI_P_MUTED);
    lv_obj_set_style_text_align(s_balance_msg, LV_TEXT_ALIGN_CENTER, 0);

    // ---- 状态行与页脚 ----
    s_status = ui_product_text(s_scr, 18, 256, 204, 16, "", &lv_font_montserrat_14, UI_P_DIM);
    s_hint = ui_product_text(s_scr, 0, 296, 240, 18, "OK refresh   UP/DOWN page",
                             &lv_font_montserrat_14, UI_P_DIM);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);

    s_ticks = 0;
    s_shown_valid = false;
    s_build_ms = esp_timer_get_time() / 1000;
    page_volc_refresh(); // 首帧不留空标签
    s_timer = lv_timer_create(tick, VOLC_TICK_MS, NULL);
    lv_screen_load(s_scr);
}

void page_volc_destroy(void) {
    // 顺序不能反：定时器会碰 label，必须先删定时器再删对象树。
    if (s_timer != NULL) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_battery = NULL;
    s_plan_header = NULL;
    s_plan_line1 = NULL;
    s_plan_reset = NULL;
    s_plan_line2 = NULL;
    s_plan_line3 = NULL;
    s_plan_msg = NULL;
    s_ring = NULL;
    s_ring_caption = NULL;
    s_balance_line = NULL;
    s_balance_detail = NULL;
    s_balance_msg = NULL;
    s_status = NULL;
    s_hint = NULL;
    s_ticks = 0;
    s_shown_valid = false;
    s_ring_window = 0;
    memset(&s_ring_plan, 0, sizeof s_ring_plan);
}
