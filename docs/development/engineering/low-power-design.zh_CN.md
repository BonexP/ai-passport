<p align="right"><strong>简体中文</strong> · <a href="low-power-design.md">English</a></p>

# 低功耗设计与实现计划

本文记录 `feature/my-custom` 分支当前固件的低功耗现状（审计日期 2026-12-06）、已实现的空闲背光分级，以及延长续航仍需的工作。以下事实来自当前源码与配置；列为「未实现」的条目是方案，不是现有行为。

## 1. 已实现基线

| 领域 | 文件与符号 | 主要逻辑 | 覆盖范围与边界 |
| --- | --- | --- | --- |
| 手动睡眠入口 | `main/demo_low_power.c`：`demo_low_power_enter()`、`sleep_task()`、`demo_low_power_key()` | 页面有两张模式卡；UP/DOWN 选择，OK 启动专用 worker。worker 通过任务通知接收 `SLEEP_COMMAND_LIGHT` / `SLEEP_COMMAND_DEEP` / `SLEEP_COMMAND_STOP`。 | 只能手动触发。空闲计时器只改背光，不会自行进入睡眠。 |
| 浅睡眠 | `demo_low_power.c`：`esp_sleep_enable_timer_wakeup(LIGHT_SLEEP_TIME_US)`、`esp_light_sleep_start()`、`bsp_audio_wake()` | 武装 2 秒 RTC 定时器，暂停音频，关闭背光，睡眠；随后恢复背光与音频，即使暂停或睡眠失败也会恢复。 | 醒来回到同一页面。只有定时器唤醒。睡眠时长显示在屏幕上。 |
| 深睡眠 | `demo_low_power.c`：`esp_deep_sleep_enable_gpio_wakeup()`、`esp_deep_sleep_start()` | 武装 5 秒 RTC 定时器与 GPIO0 低电平唤醒；按键被按住时拒绝入睡；随后执行终端外设关断再睡眠。 | 唤醒后应用冷启动。RTC 慢速内存保存 `s_deep_sleep_magic` 与 `s_deep_sleep_count` 作为唤醒计数。 |
| ES8311 暂停与恢复 | `components/bsp/src/bsp_audio.c`：`bsp_audio_sleep()`、`es8311_force_sleep()`、`bsp_audio_wake()`；私有回读策略在 `bsp_es8311_sleep_check.c` | 写入 15 个寄存器的暂停序列，回读 6 个关键寄存器，5 ms 后重试一次，停止 I2S TX/RX，释放 codec 对象，保留共享 I2C 总线与 I2S 通道。恢复时还原保存的采样格式。 | 两种睡眠模式都会调用。不依赖此前是否播放过音频。 |
| I2S 终端交接 | `bsp_audio.c`：`bsp_audio_prepare_deep_sleep()` | 将 MCLK/BCLK/WS/DOUT/DIN 设为无内部上下拉的高阻输入。 | 仅深睡眠使用。不重启就无法恢复。 |
| 电量计暂停 | `components/bsp/src/bsp_battery.c`：`bsp_battery_sleep()` | 向 CW2017 写入 `CW_CONFIG_SLEEP`（0xF0），等待 5 ms 后回读，失败重试一次。 | 仅深睡眠使用；失败只记日志，关断流程继续。 |
| 显示掉电 | `components/bsp/src/bsp_display.c`：`bsp_display_backlight()`、`bsp_display_prepare_deep_sleep()` | LEDC 背光占空比控制；深睡眠时关显示、发 Sleep In、停 PWM、写入安全的 LCD 引脚电平、保持引脚并使能 deep-sleep hold。 | `main/demo_display.c` 的 100/50/10 三档手动背光统一走 `power_owner_backlight()`；空闲调暗见下一行。 |
| 空闲背光分级（G1 第一阶段） | `main/low_power_policy.{h,c}`（纯状态机）、`main/power_owner.{h,c}`（唯一运行时所有者）、`main/main.c`（`idle_policy_timer_cb()`、`power_owner_activity()`） | 1 秒 esp_timer 按墙钟时间推进：60 秒降到 40%、6 分钟降到 0%；任意按键恢复 100%。一个临界区串行化策略状态、影子亮度与全部 LEDC 写入。`power_exclusive` 页进入时暂停策略，退出时恢复，`stop()` 失败分支也会恢复。 | 只管背光：不改 codec/射频，不自动进入浅睡或深睡。主机测试：`tests/test_low_power_policy.c`、`tests/test_idle_policy_wiring.py`。 |
| 共享 I2C 交接 | `components/bsp/src/bsp_i2c.c`：`bsp_i2c_prepare_deep_sleep()` | 将 SDA/SCL 设为输入并关闭内部上下拉。 | 深睡眠终端操作。板上外部上拉仍会产生静态电流。 |
| 按键唤醒交接 | `components/bsp/src/bsp_button.c`：`bsp_button_prepare_deep_sleep()` | 停止按键设备与 ADC，把 GPIO0 交回普通数字输入并开启上拉，入睡前沿回读电平。 | 终端操作。不做这一步，低电平唤醒条件在入睡瞬间即成立。 |
| 开机唤醒守卫 | `main/main.c`：`esp_sleep_get_wakeup_causes()`、`key_guard_arm()`、`KEY_GUARD_MAX_US`；`main/key_guard.h` | 读取唤醒原因位图，GPIO 唤醒后最多屏蔽 10 秒按键动作，测到松手电压后提前撤防。 | 主机测试：`tests/test_key_wake_contract.py`、`tests/test_key_guard.c`。 |
| 射频与网络空闲约束 | `main/net_schedule.h`（`NET_SCHEDULE_INTERVAL_MS`、`NET_SCHEDULE_QUOTE_INTERVAL_MS`、退避常量）、`main/main.c`（`services_pause()`、`services_resume()`）、`main/wifi_radio_owner.h` | 取数受联网、时间有效、页面可见三门控；页面隐藏后不后台轮询。射频独占页面会停掉网络 worker、时间服务和常驻 Wi-Fi 服务，退出后恢复。 | 减少页面打开时的工作量；没有启用 802.11 省电，也没有空闲时彻底关射频。 |
| 构建与主机测试 | `sdkconfig.defaults`、`tools/validate.sh` | 关断顺序与回读策略的静态契约；音频/电量/按键恢复与 worker 生命周期的 C 主机测试；深睡与按键唤醒接线的 Python 测试。 | 未设置 `CONFIG_PM_ENABLE`、自动浅睡眠与 Wi-Fi 省电选项。没有记录电流实测数据。 |

## 2. 关键参数

| 参数 | 取值 | 位置 | 含义 |
| --- | --- | --- | --- |
| `LIGHT_SLEEP_TIME_US` | 2,000,000 us | `main/demo_low_power.c` | 浅睡眠 RTC 定时器。 |
| `DEEP_SLEEP_TIME_US` | 5,000,000 us | `main/demo_low_power.c` | 深睡眠 RTC 定时器。 |
| `DEEP_SLEEP_MAGIC` | 0x464F4C4F | `main/demo_low_power.c` | 唤醒计数的 RTC 内存标记。 |
| `SLEEP_STOP_TIMEOUT_MS` | 3,000 ms | `main/demo_low_power.c` | worker 停止确认超时。 |
| `ES8311_SLEEP_ATTEMPTS` / `ES8311_SLEEP_RETRY_MS` | 2 / 5 ms | `components/bsp/src/bsp_audio.c` | 暂停序列重试策略。 |
| `CW_CONFIG_SLEEP` | 0xF0 | `components/bsp/src/bsp_battery.c` | CW2017 睡眠寄存器值。 |
| `BSP_BTN_MV_RELEASED_MIN` | 1,900 mV | `components/bsp/include/bsp_pins.h` | 入睡前与开机时判断按键松开的阈值。 |
| `KEY_GUARD_MAX_US` | 10 秒 | `main/main.c` | 唤醒后按键守卫的安全兜底时限。 |
| `BSP_BL_LEDC_RES` / `BSP_BL_LEDC_FREQ_HZ` | 10 bit / 5,000 Hz | `components/bsp/include/bsp_pins.h` | 背光 PWM 分辨率与频率。 |
| `LOW_POWER_DIM_AFTER_US` / `LOW_POWER_BLANK_AFTER_US` | 60 秒 / 6 分钟 | `main/low_power_policy.h` | 背光分级的空闲阈值。 |
| `LOW_POWER_LIGHT_SLEEP_AFTER_US` / `LOW_POWER_DEEP_SLEEP_AFTER_US` | 6.5 分钟 / 8.5 分钟 | `main/low_power_policy.h` | 仅逻辑的睡眠阈值；尚无运行时睡眠接入。 |
| `LOW_POWER_ACTIVE_PERCENT` / `LOW_POWER_DIM_PERCENT` / `LOW_POWER_BLANK_PERCENT` | 100 / 40 / 0 | `main/low_power_policy.h` | 各阶段的背光百分比。 |
| 空闲定时器周期 | 1,000,000 us | `main/main.c` | `idle_policy_timer_cb()` 的推进粒度。 |
| `CONFIG_LV_DEF_REFR_PERIOD` | 20 ms | `sdkconfig.defaults` | LVGL 刷新周期；自动浅睡眠时会成为周期性唤醒源。 |
| `CONFIG_FREERTOS_HZ` | 1,000 Hz | `sdkconfig.defaults` | 系统 tick 频率。 |
| NimBLE 角色 | 启用 peripheral 与 broadcaster；禁用 central、observer 与 NVS 持久化；单连接 | `sdkconfig.defaults` | 已配置的最小 BLE 面。 |

## 3. 缺口与实施计划

每条给出目标、影响范围、模块与验证方式。G1 第一阶段（背光分级）已上线；G1 的睡眠阶段只实现了纯状态机逻辑。真正的睡眠接入、PM 与射频策略等有电流实测数据后再做。

### G1 — 自动分级空闲策略

- **已交付（第一阶段，运行时）：** 空闲背光分级。`main/power_owner.{h,c}` 在单一临界区内持有策略状态与全部 LEDC 写入；`main/main.c` 用 1 秒 esp_timer 推进并上报按键活动。`power_exclusive` 页进入时暂停策略，退出时恢复，`stop()` 失败分支也会恢复。
- **已交付（第二阶段，仅逻辑）：** `main/low_power_policy.{h,c}` 现在建模完整链路 ACTIVE → DIM → BLANK → LIGHT_SLEEP → DEEP_SLEEP，按墙钟时间设置阈值（60 秒、6 分钟、6.5 分钟、8.5 分钟）。`low_power_stage_action()` 在跨过门槛时给出一次性睡眠动作，避免调用方反复入睡。主机测试覆盖阶段迁移、活动重置、从 ACTIVE/DIM/BLANK 暂停、重复 suspend、陈旧 stage、恢复与一次性动作。
- **未交付：** 没有运行时睡眠接入。1 秒定时器仍然只改背光。把睡眠接入 LVGL 刷新、按键 ADC、音频暂停与开机唤醒守卫留到真机阶段。自动浅睡绝不能取消唤醒路径；按键唤醒是预期唤醒源。
- **接入后的影响范围：** `main/main.c` 页面生命周期、所有会写背光的页面、LVGL 刷新任务，以及音频/射频睡眠路径。
- **验证方式：** 上述主机测试无需硬件即可通过。仍需在真机确认阶段时序、按键唤醒、页面豁免、睡眠时延与长空闲电流。

### G2 — ESP-IDF 电源管理与自动浅睡眠

- **目标：** 允许空闲时 CPU 降频与自动浅睡眠，同时保持 LVGL 和按键输入可用。
- **影响范围：** `sdkconfig.defaults`、LVGL 刷新设置、按键 ADC 扫描定时器、网络 worker 时序，以及任何基于计时的调度。
- **待实现模块：** 启用并配置 `CONFIG_PM_ENABLE`，通过 `esp_pm_configure()` 明确上下限；只在时延敏感操作周围加运行时锁；把空闲期限改为墙钟时间——用 `skip_unhandled_events` 创建的计时器跨浅睡眠后不再反映真实流逝时间。
- **验证方式：** 用新配置构建，测量空闲与活跃电流，检查显示、按键和 TLS 请求的时延仍满足要求，并确认不漏唤醒。

### G3 — 与睡眠绑定的射频策略

- **目标：** 联网时启用 Wi-Fi 省电；对长时间空闲明确「保持连接」与「关射频」的取舍。
- **影响范围：** 常驻 Wi-Fi 服务、网络 worker、SNTP 时间服务，以及唤醒后期望推送或新数据的页面。
- **待实现模块：** 配置 `esp_wifi_set_ps()` 与 listen interval；增加入睡前钩子，二选一：保持链路以便立即唤醒，或停掉 STA 并让重试中的客户端静默；唤醒后增加重连与数据刷新步骤。现有 `wifi_radio_owner` 互斥只覆盖服务交接，不覆盖省电模式。
- **验证方式：** 策略状态的主机测试；真机测量射频开/关两种窗口的电流、重连耗时，并确认唤醒后没有重试风暴或用户可见告警。

### G4 — 基于电量的动作

- **目标：** 用现有 CW2017 SOC 读数提醒用户，并在阈值处缩短空闲超时或强制深睡眠。
- **影响范围：** 显示 SOC 的状态页、电量页、天气页、行情页与用量页，以及 G1 的空闲策略。
- **待实现模块：** 带阈值与迟滞的纯策略模块；让 `bsp_battery_soc()` 只有一个消费方，同时供给 UI 与策略；显式处理 `-1`（读不到）的取值。
- **验证方式：** 用桩 SOC 值做阈值穿越与迟滞的主机测试；真机确认低电量确实改变策略，且电量计不可用不会误触发关机。

### G5 — 唤醒源与状态保留契约

- **目标：** 明确每种产品状态允许哪些唤醒源，以及深睡眠后哪些状态可以保留。
- **影响范围：** `main/demo_low_power.c`、`main/main.c` 的开机守卫、RTC 内存预算，以及所有假设热启动的页面。
- **待实现模块：** 用唤醒原因位图而非单一原因的解码器；显式的 RTC 保留布局；每种唤醒源对应的唤醒后动作。当前只保留一个 magic 与唤醒计数。
- **验证方式：** 唤醒原因解码的主机测试；真机矩阵覆盖定时器唤醒、按键唤醒与组合原因，检查落到正确页面且唤醒键不触发动作。

### G6 — 电流测量基线

- **目标：** 给出活跃、空闲、浅睡眠、深睡眠各状态的实测电流，而不是定性描述。
- **影响范围：** `docs/hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md` 的验收清单与真机测试交接。
- **待实现模块：** 记录测量方法、可重复的状态序列，以及含电池电压、板卡版本和仪器的结果表。
- **验证方式：** 每次功耗相关改动后重复同一序列，并记录测量方法得到的数值。仓库目前没有任何数值。

## 4. 边界与非目标

- BSP 的终端睡眠接口一旦成功就无法在同一次运行中撤销。执行
  `bsp_i2c_prepare_deep_sleep()`、`bsp_audio_prepare_deep_sleep()`、
  `bsp_button_prepare_deep_sleep()` 或 `bsp_display_prepare_deep_sleep()` 之后，唯一合法路径是立即深睡眠或重启。
- 常通 3.3 V 电源轨上的器件与外部 I2C 上拉在深睡眠中仍然耗电。消除这部分电流需要硬件负载开关，不是固件改动能解决的。
- 所有应用背光写入都必须走 `power_owner_backlight()`。`main/` 里唯一直接调用 `bsp_display_backlight()` 的地方在 `power_owner.c`；BSP 在终端深睡内部的写入不属于该所有者，因为设备会重启，策略来不及观察。
- 深睡眠会重启应用。只有显式放入 RTC 内存的数据能保留；不得为此记录凭据或个人数据，日志中也不得出现这些内容。
- 本文不授权烧录、提交或发布。固件改动需走正常验证门禁与 `docs/development/ai-guide.md` 中的真机测试交接。

## 5. 后续工作的验证门禁

```text
python tools/check_repo.py          # 仓库检查，本机可运行
./tools/validate.sh --static        # 仓库检查 + 主机测试
./tools/validate.sh --firmware      # ESP-IDF 构建与合并镜像检查
./tools/validate.sh                 # 完整门禁
```

分别报告 `Build`、`Host tests`、`Device tests` 与 `Unverified`。构建成功不等于硬件验收；电流与唤醒行为必须在真机上确认。
