#include <assert.h>
#include <stdio.h>

#include "low_power_policy.h"

int main(void) {
    low_power_policy_t p;
    low_power_policy_init(&p, 1000000);

    assert(low_power_policy_enabled(&p));
    assert(p.stage == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_stage_backlight(p.stage) == LOW_POWER_ACTIVE_PERCENT);

    // 59 秒仍是全亮,60 秒进入调暗。
    assert(low_power_policy_update(&p, 1000000 + LOW_POWER_DIM_AFTER_US - 1)
           == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_policy_update(&p, 1000000 + LOW_POWER_DIM_AFTER_US)
           == LOW_POWER_STAGE_DIM);
    assert(low_power_stage_backlight(p.stage) == LOW_POWER_DIM_PERCENT);

    // 6 分钟熄灭,并保持不变。
    assert(low_power_policy_update(&p, 1000000 + LOW_POWER_BLANK_AFTER_US)
           == LOW_POWER_STAGE_BLANK);
    assert(low_power_stage_backlight(p.stage) == LOW_POWER_BLANK_PERCENT);
    assert(low_power_policy_update(&p, 1000000 + LOW_POWER_BLANK_AFTER_US + 1000000)
           == LOW_POWER_STAGE_BLANK);

    // 任意活动回到全亮并重新计时。
    low_power_policy_activity(&p, 1000000 + LOW_POWER_BLANK_AFTER_US + 2000000);
    assert(p.stage == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_policy_update(&p, 1000000 + LOW_POWER_BLANK_AFTER_US + 2000000
                                   + LOW_POWER_DIM_AFTER_US - 1)
           == LOW_POWER_STAGE_ACTIVE);

    // 从 ACTIVE 暂停:活动与推进都不改变阶段。
    low_power_policy_suspend(&p);
    assert(!low_power_policy_enabled(&p));
    low_power_policy_activity(&p, 900000000);
    assert(low_power_policy_update(&p, 900000000) == LOW_POWER_STAGE_ACTIVE);

    // 恢复时从 ACTIVE 重新计时。
    low_power_policy_resume(&p, 900000000);
    assert(low_power_policy_enabled(&p));
    assert(low_power_policy_update(&p, 900000000 + LOW_POWER_DIM_AFTER_US - 1)
           == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_policy_update(&p, 900000000 + LOW_POWER_DIM_AFTER_US)
           == LOW_POWER_STAGE_DIM);

    // 时间倒退当作刚活动过,回到全亮而不是算出已经超时。
    low_power_policy_update(&p, 1);
    assert(p.stage == LOW_POWER_STAGE_ACTIVE);

    // 从 DIM 暂停:重复 suspend 幂等;update 返回陈旧 DIM,不再推进时间;
    // 暂停期间的活动被忽略;resume 后立即全亮并重新计时。
    low_power_policy_t q;
    low_power_policy_init(&q, 0);
    assert(low_power_policy_update(&q, LOW_POWER_DIM_AFTER_US) == LOW_POWER_STAGE_DIM);
    low_power_policy_suspend(&q);
    low_power_policy_suspend(&q);
    assert(!low_power_policy_enabled(&q));
    const int64_t dim_activity = q.last_activity_us;
    assert(low_power_policy_update(&q, LOW_POWER_BLANK_AFTER_US) == LOW_POWER_STAGE_DIM);
    assert(q.last_activity_us == dim_activity);
    assert(low_power_stage_backlight(q.stage) == LOW_POWER_DIM_PERCENT);
    low_power_policy_activity(&q, LOW_POWER_BLANK_AFTER_US);
    assert(q.stage == LOW_POWER_STAGE_DIM);
    low_power_policy_resume(&q, LOW_POWER_BLANK_AFTER_US);
    assert(low_power_policy_enabled(&q));
    assert(q.stage == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_stage_backlight(q.stage) == LOW_POWER_ACTIVE_PERCENT);

    // 从 BLANK 暂停:继续 update 仍返回 BLANK,不会自行亮回;恢复后全亮。
    low_power_policy_init(&q, 0);
    assert(low_power_policy_update(&q, LOW_POWER_BLANK_AFTER_US) == LOW_POWER_STAGE_BLANK);
    low_power_policy_suspend(&q);
    assert(low_power_policy_update(&q, 2 * LOW_POWER_BLANK_AFTER_US)
           == LOW_POWER_STAGE_BLANK);
    low_power_policy_activity(&q, 2 * LOW_POWER_BLANK_AFTER_US);
    assert(q.stage == LOW_POWER_STAGE_BLANK);
    low_power_policy_resume(&q, 2 * LOW_POWER_BLANK_AFTER_US);
    assert(q.stage == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_policy_update(&q, 2 * LOW_POWER_BLANK_AFTER_US
                                   + LOW_POWER_DIM_AFTER_US - 1)
           == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_policy_update(&q, 2 * LOW_POWER_BLANK_AFTER_US
                                   + LOW_POWER_DIM_AFTER_US)
           == LOW_POWER_STAGE_DIM);

    // 熄灭后继续空闲:30 秒进浅睡,再 2 分钟进深睡;两个阶段背光都保持熄灭。
    low_power_policy_t s;
    low_power_policy_init(&s, 0);
    assert(low_power_policy_update(&s, LOW_POWER_LIGHT_SLEEP_AFTER_US - 1)
           == LOW_POWER_STAGE_BLANK);
    assert(low_power_policy_update(&s, LOW_POWER_LIGHT_SLEEP_AFTER_US)
           == LOW_POWER_STAGE_LIGHT_SLEEP);
    assert(low_power_stage_backlight(s.stage) == LOW_POWER_BLANK_PERCENT);
    assert(low_power_policy_update(&s, LOW_POWER_DEEP_SLEEP_AFTER_US - 1)
           == LOW_POWER_STAGE_LIGHT_SLEEP);
    assert(low_power_policy_update(&s, LOW_POWER_DEEP_SLEEP_AFTER_US)
           == LOW_POWER_STAGE_DEEP_SLEEP);
    assert(low_power_stage_backlight(s.stage) == LOW_POWER_BLANK_PERCENT);
    // 深睡后保持,不会自己退回浅睡。
    assert(low_power_policy_update(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 1000000)
           == LOW_POWER_STAGE_DEEP_SLEEP);

    // 睡眠动作只在跨过门槛的那一次给出,重复推进不重复触发。
    assert(low_power_stage_action(LOW_POWER_STAGE_BLANK, LOW_POWER_STAGE_LIGHT_SLEEP)
           == LOW_POWER_ACTION_LIGHT_SLEEP);
    assert(low_power_stage_action(LOW_POWER_STAGE_LIGHT_SLEEP,
                                  LOW_POWER_STAGE_LIGHT_SLEEP)
           == LOW_POWER_ACTION_NONE);
    assert(low_power_stage_action(LOW_POWER_STAGE_LIGHT_SLEEP,
                                  LOW_POWER_STAGE_DEEP_SLEEP)
           == LOW_POWER_ACTION_DEEP_SLEEP);
    assert(low_power_stage_action(LOW_POWER_STAGE_DEEP_SLEEP,
                                  LOW_POWER_STAGE_DEEP_SLEEP)
           == LOW_POWER_ACTION_NONE);
    assert(low_power_stage_action(LOW_POWER_STAGE_ACTIVE, LOW_POWER_STAGE_DIM)
           == LOW_POWER_ACTION_NONE);

    // 深睡阶段任意活动回到 ACTIVE,重新计时;暂停/恢复同样适用。
    low_power_policy_activity(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 2000000);
    assert(s.stage == LOW_POWER_STAGE_ACTIVE);
    assert(low_power_policy_update(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 2000000
                                    + LOW_POWER_DIM_AFTER_US - 1)
           == LOW_POWER_STAGE_ACTIVE);
    low_power_policy_suspend(&s);
    assert(low_power_policy_update(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 3000000)
           == LOW_POWER_STAGE_ACTIVE);
    low_power_policy_activity(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 3000000);
    assert(s.stage == LOW_POWER_STAGE_ACTIVE);
    low_power_policy_resume(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 3000000);
    assert(low_power_policy_update(&s, LOW_POWER_DEEP_SLEEP_AFTER_US + 3000000
                                    + LOW_POWER_LIGHT_SLEEP_AFTER_US)
           == LOW_POWER_STAGE_LIGHT_SLEEP);

    puts("low-power policy stage tests: PASS");
    return 0;
}
