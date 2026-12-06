// main/power_owner.h —— 背光与空闲分级的唯一运行时所有者。
//
// 所有 bsp_display_backlight() 调用都必须经过这里,包括应用页面。策略状态、
// 影子亮度与 LEDC 写入在同一个临界区内完成,因此任意任务调用都不会互相覆盖。
// 纯状态机仍在 low_power_policy.{h,c},便于脱离 ESP-IDF 做主机测试。
#pragma once

#include <stdint.h>

// 初始化策略并安装全亮基线。必须在 bsp_display_init() 成功后调用。
void power_owner_init(void);

// 所有背光写入的唯一入口。页面自己管亮度时调它;同时暂停空闲策略,
// 防止下一拍自动分级把亮度改回去。退出页面时由 power_owner_resume() 恢复。
void power_owner_backlight(uint8_t percent);

// 空闲分级事件。任何任务都可以调用;内部临界区保护 64 位时间与影子亮度。
void power_owner_activity(void);
void power_owner_tick(void);
void power_owner_suspend(void);
void power_owner_resume(void);
