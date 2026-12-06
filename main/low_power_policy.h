// main/low_power_policy.h —— 空闲背光分级策略(纯逻辑,便于 host 测试)。
//
// 这是 G1 的第一阶段:只管背光,不碰睡眠/射频。背光是这类小电池设备最直接的
// 耗电项,而自动浅睡还要处理 LVGL 刷新与按键 ADC 定时器,必须单独验证。
//
// 本模块只做纯逻辑,不含并发保护;运行时由 main/power_owner 在临界区调用。
#pragma once

#include <stdbool.h>
#include <stdint.h>

// 空闲 60 秒调暗,6 分钟熄灭。用墙钟时间差,不依赖 tick 计数。
#define LOW_POWER_DIM_AFTER_US   (60LL * 1000LL * 1000LL)
#define LOW_POWER_BLANK_AFTER_US (6LL * 60LL * 1000LL * 1000LL)

#define LOW_POWER_ACTIVE_PERCENT 100u
#define LOW_POWER_DIM_PERCENT    40u
#define LOW_POWER_BLANK_PERCENT  0u

typedef enum {
    LOW_POWER_STAGE_ACTIVE = 0,
    LOW_POWER_STAGE_DIM,
    LOW_POWER_STAGE_BLANK,
} low_power_stage_t;

typedef struct {
    low_power_stage_t stage;
    int64_t last_activity_us;
    bool enabled;
} low_power_policy_t;

// 开机启动策略:ACTIVE,从 now_us 开始计时。
void low_power_policy_init(low_power_policy_t *p, int64_t now_us);

// 用户活动:回到 ACTIVE 并重新计时。暂停期间忽略,让独占页面自己管背光。
void low_power_policy_activity(low_power_policy_t *p, int64_t now_us);

// 页面独占背光(Display / Low Power):暂停策略;退出时恢复并从 ACTIVE 重新计时。
void low_power_policy_suspend(low_power_policy_t *p);
void low_power_policy_resume(low_power_policy_t *p, int64_t now_us);

// 周期推进:按经过时间返回当前阶段。暂停时原样返回,调用方不应施加背光。
low_power_stage_t low_power_policy_update(low_power_policy_t *p, int64_t now_us);

bool low_power_policy_enabled(const low_power_policy_t *p);

// 阶段到背光百分比的映射,供调用方和测试共用。
uint8_t low_power_stage_backlight(low_power_stage_t stage);
