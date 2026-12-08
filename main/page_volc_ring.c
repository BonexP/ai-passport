// main/page_volc_ring.c —— 火山页第二视图：套餐额度环，三窗每 3 秒轮换。
//
// 只画一个 LVGL arc + 中心文字，所有数值仍由 volc_view（纯逻辑）给出；
// 不修改 page_volc.c 的任何绘制细节。契约见 page_volc_ring.h。
#include "page_volc_ring.h"

#include "app_data.h"
#include "app_data_shared.h"
#include "bsp_battery.h"
#include "esp_timer.h"
#include "ui_product.h"
#include "volc_view.h"

#define RING_TICK_MS 1000u
#define RING_EVERY   3u
#define RING_WINDOW_COUNT 3u

static lv_obj_t *s_scr;
static lv_obj_t *s_battery;
static lv_obj_t *s_arc;
static lv_obj_t *s_center;
static lv_obj_t *s_caption;
static lv_timer_t *s_timer;
static unsigned s_ticks;
static unsigned s_ring_window; // 0=5h 1=Week 2=Month
static uint16_t s_shown_plan_seq;
static bool s_shown_valid;

static void render(void) {
    app_data_t data;
    app_data_read(app_data_shared(), &data);
    const plan_state_t *plan = data.plan.has_data ? &data.plan : NULL;
    const volc_plan_line_t line = (volc_plan_line_t)s_ring_window;
    const int permille = volc_view_plan_permille_for(plan, line);

    char buf[24];
    if (permille > 0) {
        // LVGL 9 的角度单位是度（0..360）；range 已设为 0..1000，直接把千分比
        // 当 value 交给 value_update 换算成指示弧角度。满额 1000 对应整圈 360°。
        lv_arc_set_value(s_arc, permille);
        lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
    }
    if (volc_view_plan_ring_caption(plan, line, buf, sizeof buf)) {
        lv_label_set_text(s_center, buf);
    } else {
        lv_label_set_text(s_center, "Quota --");
    }

    if (volc_view_plan_reset(plan, buf, sizeof buf)) {
        lv_label_set_text(s_caption, buf);
    } else {
        lv_label_set_text(s_caption, "Quota --");
    }
    ui_product_battery_text(s_battery, bsp_battery_soc());

    s_shown_plan_seq = data.plan.seq;
    s_shown_valid = true;
}

static void tick(lv_timer_t *timer) {
    (void)timer;
    if (s_scr == NULL) return;

    s_ticks++;
    const bool ring_due = (s_ticks % RING_EVERY) == 0u;
    if (ring_due) {
        s_ring_window = (s_ring_window + 1u) % RING_WINDOW_COUNT;
    }

    app_data_t data;
    app_data_read(app_data_shared(), &data);
    if (!ring_due && s_shown_valid && data.plan.seq == s_shown_plan_seq) return;
    render();
}

void page_volc_ring_refresh(void) {
    if (s_scr != NULL) render();
}

void page_volc_ring_build(void) {
    if (s_scr != NULL) return; // 幂等

    s_scr = ui_product_screen();
    s_battery = ui_product_header(s_scr);

    (void)ui_product_text(s_scr, 18, 36, 204, 24, "Volcengine Quota",
                          &lv_font_montserrat_20, UI_P_CARD);
    ui_product_rule(s_scr, 18, 66, 204);

    s_arc = lv_arc_create(s_scr);
    lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_arc, 180, 180);
    lv_obj_center(s_arc);
    lv_arc_set_range(s_arc, 0, 1000);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_value(s_arc, 0);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(UI_P_RULE), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(UI_P_SEAL), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(s_arc, 0, 0);
    lv_obj_set_style_opa(s_arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);

    s_center = ui_product_text(s_scr, 0, 0, 160, 28, "", &lv_font_montserrat_20, UI_P_CARD);
    lv_obj_set_style_text_align(s_center, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align_to(s_center, s_arc, LV_ALIGN_CENTER, 0, 0);
    s_caption = ui_product_text(s_scr, 0, 268, 240, 20, "", &lv_font_montserrat_14, UI_P_DIM);
    lv_obj_set_style_text_align(s_caption, LV_TEXT_ALIGN_CENTER, 0);
    (void)ui_product_text(s_scr, 0, 296, 240, 18, "UP long: back   OK long: status",
                          &lv_font_montserrat_14, UI_P_DIM);

    s_ticks = 0;
    s_ring_window = 0;
    s_shown_valid = false;
    render();
    s_timer = lv_timer_create(tick, RING_TICK_MS, NULL);
    lv_screen_load(s_scr);
}

void page_volc_ring_destroy(void) {
    if (s_timer != NULL) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_scr != NULL) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_battery = NULL;
    s_arc = NULL;
    s_center = NULL;
    s_caption = NULL;
    s_ticks = 0;
    s_ring_window = 0;
    s_shown_valid = false;
}
