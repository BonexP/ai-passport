#include "low_power_policy.h"

void low_power_policy_init(low_power_policy_t *p, int64_t now_us) {
    p->stage = LOW_POWER_STAGE_ACTIVE;
    p->last_activity_us = now_us;
    p->enabled = true;
}

void low_power_policy_activity(low_power_policy_t *p, int64_t now_us) {
    if (!p->enabled) return;
    p->stage = LOW_POWER_STAGE_ACTIVE;
    p->last_activity_us = now_us;
}

void low_power_policy_suspend(low_power_policy_t *p) {
    p->enabled = false;
}

void low_power_policy_resume(low_power_policy_t *p, int64_t now_us) {
    p->enabled = true;
    p->stage = LOW_POWER_STAGE_ACTIVE;
    p->last_activity_us = now_us;
}

low_power_stage_t low_power_policy_update(low_power_policy_t *p, int64_t now_us) {
    if (!p->enabled) return p->stage;

    int64_t elapsed = now_us - p->last_activity_us;
    // 时间倒退(测试桩或时钟校正)时当作刚活动过,回到 ACTIVE 而不是误判超时。
    if (elapsed < 0) elapsed = 0;

    if (elapsed >= LOW_POWER_BLANK_AFTER_US) {
        p->stage = LOW_POWER_STAGE_BLANK;
    } else if (elapsed >= LOW_POWER_DIM_AFTER_US) {
        p->stage = LOW_POWER_STAGE_DIM;
    } else {
        p->stage = LOW_POWER_STAGE_ACTIVE;
    }
    return p->stage;
}

bool low_power_policy_enabled(const low_power_policy_t *p) {
    return p->enabled;
}

uint8_t low_power_stage_backlight(low_power_stage_t stage) {
    switch (stage) {
        case LOW_POWER_STAGE_DIM:   return LOW_POWER_DIM_PERCENT;
        case LOW_POWER_STAGE_BLANK: return LOW_POWER_BLANK_PERCENT;
        case LOW_POWER_STAGE_ACTIVE:
        default:                    return LOW_POWER_ACTIVE_PERCENT;
    }
}
