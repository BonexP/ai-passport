// main/low_power_policy.h —— 空闲分级策略(纯逻辑,便于 host 测试)。
//
// 状态机覆盖背光与睡眠阶段:ACTIVE -> DIM -> BLANK -> LIGHT_SLEEP -> DEEP_SLEEP。
// 本模块只做纯逻辑,不含并发保护、ESP-IDF 调用或 LVGL 操作;运行时由
// main/power_owner 在临界区调用,真正的睡眠接线在完成电流测量后再接入。
#pragma once

#include <stdbool.h>
#include <stdint.h>

// 空闲 60 秒调暗,6 分钟熄灭。用墙钟时间差,不依赖 tick 计数。
#define LOW_POWER_DIM_AFTER_US        (60LL * 1000LL * 1000LL)
#define LOW_POWER_BLANK_AFTER_US      (6LL * 60LL * 1000LL * 1000LL)
// 熄灭后再空闲 30 秒进入浅睡,再 2 分钟进入深睡。深睡是最终的省电兜底。
#define LOW_POWER_LIGHT_SLEEP_AFTER_US (LOW_POWER_BLANK_AFTER_US + 30LL * 1000LL * 1000LL)
#define LOW_POWER_DEEP_SLEEP_AFTER_US  (LOW_POWER_LIGHT_SLEEP_AFTER_US + 2LL * 60LL * 1000LL * 1000LL)

#define LOW_POWER_ACTIVE_PERCENT 100u
#define LOW_POWER_DIM_PERCENT    40u
#define LOW_POWER_BLANK_PERCENT  0u

typedef enum {
    LOW_POWER_STAGE_ACTIVE = 0,
    LOW_POWER_STAGE_DIM,
    LOW_POWER_STAGE_BLANK,
    LOW_POWER_STAGE_LIGHT_SLEEP,
    LOW_POWER_STAGE_DEEP_SLEEP,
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

// 阶段推进时需要采取的动作。纯数据,便于运行时层 switch 而不反向依赖策略实现。
typedef enum {
    LOW_POWER_ACTION_NONE = 0,   // 背光变化或无需动作
    LOW_POWER_ACTION_LIGHT_SLEEP,
    LOW_POWER_ACTION_DEEP_SLEEP,
} low_power_action_t;

// 给定上一次与当前阶段,返回本次推进需要执行的睡眠动作。至少有一个阶段跨过
// 睡眠门槛时才触发;同一阶段内重复调用返回 NONE,避免反复入睡。
low_power_action_t low_power_stage_action(low_power_stage_t previous,
                                          low_power_stage_t current);
