#include "power_owner.h"

#include "bsp_display.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "low_power_policy.h"

// 临界区覆盖状态读写与 LEDC 写入,避免"检查 enabled 后被 suspend 抢占,
// 再用旧 stage 覆盖页面亮度"以及 64 位 last_activity_us 的撕裂读。
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static low_power_policy_t s_policy;
static uint8_t s_level = LOW_POWER_ACTIVE_PERCENT;

// 调用方必须已持有 s_mux。
static void apply_locked(uint8_t percent) {
    s_level = percent;
    bsp_display_backlight(percent);
}

void power_owner_init(void) {
    portENTER_CRITICAL(&s_mux);
    low_power_policy_init(&s_policy, esp_timer_get_time());
    apply_locked(LOW_POWER_ACTIVE_PERCENT);
    portEXIT_CRITICAL(&s_mux);
}

void power_owner_backlight(uint8_t percent) {
    portENTER_CRITICAL(&s_mux);
    // 页面接管背光:暂停策略,退出页面时再恢复。
    low_power_policy_suspend(&s_policy);
    apply_locked(percent);
    portEXIT_CRITICAL(&s_mux);
}

void power_owner_activity(void) {
    portENTER_CRITICAL(&s_mux);
    if (low_power_policy_enabled(&s_policy)) {
        low_power_policy_activity(&s_policy, esp_timer_get_time());
        if (s_level != LOW_POWER_ACTIVE_PERCENT) {
            apply_locked(LOW_POWER_ACTIVE_PERCENT);
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

void power_owner_tick(void) {
    portENTER_CRITICAL(&s_mux);
    if (low_power_policy_enabled(&s_policy)) {
        const low_power_stage_t stage =
            low_power_policy_update(&s_policy, esp_timer_get_time());
        const uint8_t level = low_power_stage_backlight(stage);
        if (level != s_level) apply_locked(level);
    }
    portEXIT_CRITICAL(&s_mux);
}

void power_owner_suspend(void) {
    portENTER_CRITICAL(&s_mux);
    low_power_policy_suspend(&s_policy);
    portEXIT_CRITICAL(&s_mux);
}

void power_owner_resume(void) {
    portENTER_CRITICAL(&s_mux);
    low_power_policy_resume(&s_policy, esp_timer_get_time());
    apply_locked(LOW_POWER_ACTIVE_PERCENT);
    portEXIT_CRITICAL(&s_mux);
}
