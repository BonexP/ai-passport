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

    puts("low-power policy stage tests: PASS");
    return 0;
}
