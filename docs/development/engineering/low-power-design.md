<p align="right"><a href="low-power-design.zh_CN.md">简体中文</a> · <strong>English</strong></p>

# Low-Power Design and Implementation Plan

This document records the audited low-power state of the firmware on branch
`feature/my-custom` (audit date 2026-12-06), the idle backlight policy already
implemented, and the work still needed for a longer battery life. Facts below
come from the current sources and configuration; items listed as missing are
proposals, not implemented behavior.

## 1. Implemented baseline

| Area | File and symbol | Main logic | Coverage and limit |
| --- | --- | --- | --- |
| Manual sleep entry | `main/demo_low_power.c`: `demo_low_power_enter()`, `sleep_task()`, `demo_low_power_key()` | A menu page with two cards; UP/DOWN selects, OK starts a dedicated worker. Worker accepts `SLEEP_COMMAND_LIGHT` / `SLEEP_COMMAND_DEEP` / `SLEEP_COMMAND_STOP` by task notification. | Trigger is manual only. The idle timer changes backlight only; it never starts a sleep mode. |
| Light sleep | `demo_low_power.c`: `esp_sleep_enable_timer_wakeup(LIGHT_SLEEP_TIME_US)`, `esp_light_sleep_start()`, `bsp_audio_wake()` | Arms a 2 s RTC timer, suspends audio, turns backlight off, sleeps, then restores backlight and audio even if suspend or sleep failed. | Returns to the same page. Timer wake only. Sleep duration is printed on screen. |
| Deep sleep | `demo_low_power.c`: `esp_deep_sleep_enable_gpio_wakeup()`, `esp_deep_sleep_start()` | Arms a 5 s RTC timer and GPIO0 low-level wake, refuses to sleep while a key is held, then runs a terminal peripheral shutdown before sleeping. | Wake reboots the application. RTC slow memory holds `s_deep_sleep_magic` and `s_deep_sleep_count` for the wake counter. |
| ES8311 suspend and resume | `components/bsp/src/bsp_audio.c`: `bsp_audio_sleep()`, `es8311_force_sleep()`, `bsp_audio_wake()`; private readback policy in `bsp_es8311_sleep_check.c` | Writes a 15-register suspend sequence, reads back six key registers, retries once after 5 ms, stops I2S TX/RX, releases the codec object, and keeps the shared I2C bus and I2S channels. Resume restores the saved format. | Used by both sleep modes. Independent of whether audio was ever opened. |
| I2S terminal handoff | `bsp_audio.c`: `bsp_audio_prepare_deep_sleep()` | Leaves MCLK/BCLK/WS/DOUT/DIN as high-impedance inputs with internal pulls disabled. | Deep sleep only. Not recoverable without reboot. |
| Fuel gauge suspend | `components/bsp/src/bsp_battery.c`: `bsp_battery_sleep()` | Writes `CW_CONFIG_SLEEP` (0xF0) to CW2017, waits 5 ms, reads back, retries once. | Deep sleep only; failure is logged but shutdown continues. |
| Display power-down | `components/bsp/src/bsp_display.c`: `bsp_display_backlight()`, `bsp_display_prepare_deep_sleep()` | LEDC backlight duty control; deep sleep sends display-off and sleep-in, stops PWM, writes safe LCD pin levels, holds the pins, and enables deep-sleep hold. | Manual backlight levels 100/50/10 are routed through `power_owner_backlight()` in `main/demo_display.c`; idle dimming is listed in the next row. |
| Idle backlight staging (G1 phase 1) | `main/low_power_policy.{h,c}` (pure state machine), `main/power_owner.{h,c}` (single runtime owner), `main/main.c` (`idle_policy_timer_cb()`, `power_owner_activity()`) | A 1 s esp_timer advances wall-clock stages: 60 s to 40%, 6 min to 0%; any key restores 100%. One critical section serializes policy state, the shadow level and every LEDC write. `power_exclusive` pages suspend the policy and resume on exit, including the `stop()` failure path. | Backlight only: no codec or radio changes and no automatic light/deep sleep. Host tests: `tests/test_low_power_policy.c`, `tests/test_idle_policy_wiring.py`. |
| Shared I2C handoff | `components/bsp/src/bsp_i2c.c`: `bsp_i2c_prepare_deep_sleep()` | Sets SDA/SCL as inputs with internal pulls disabled. | Terminal deep-sleep operation. External board pull-ups still consume static current. |
| Button wake handoff | `components/bsp/src/bsp_button.c`: `bsp_button_prepare_deep_sleep()` | Stops button devices and ADC, returns GPIO0 to digital input with pull-up, reads back the level before sleep. | Terminal. Without this step the low-level wake condition would be true at sleep entry. |
| Boot wake guard | `main/main.c`: `esp_sleep_get_wakeup_causes()`, `key_guard_arm()`, `KEY_GUARD_MAX_US`; `main/key_guard.h` | Reads the wake bitmap, masks key actions for up to 10 s after GPIO wake, and disarms early once the released voltage is measured. | Host tests: `tests/test_key_wake_contract.py` and `tests/test_key_guard.c`. |
| Radio and network idle discipline | `main/net_schedule.h` (`NET_SCHEDULE_INTERVAL_MS`, `NET_SCHEDULE_QUOTE_INTERVAL_MS`, backoff constants), `main/main.c` (`services_pause()`, `services_resume()`), `main/wifi_radio_owner.h` | Fetching is gated on connectivity, valid time and page visibility; no background polling when the page is hidden. Radio-exclusive pages stop the network worker, time service and resident Wi-Fi service, then resume them on exit. | Reduces work while a page is open; does not put the radio into 802.11 power save or power it down on idle. |
| Build and host tests | `sdkconfig.defaults`, `tools/validate.sh` | Static contracts for the shutdown order and readback policy, C host tests for audio/battery/button recovery and worker lifecycle, Python tests for deep-sleep and key-wake wiring. | `CONFIG_PM_ENABLE`, automatic light sleep and Wi-Fi power-save options are not set. No current measurements are recorded. |

## 2. Configured parameters

| Parameter | Value | Location | Meaning |
| --- | --- | --- | --- |
| `LIGHT_SLEEP_TIME_US` | 2,000,000 us | `main/demo_low_power.c` | RTC timer for light sleep. |
| `DEEP_SLEEP_TIME_US` | 5,000,000 us | `main/demo_low_power.c` | RTC timer for deep sleep. |
| `DEEP_SLEEP_MAGIC` | 0x464F4C4F | `main/demo_low_power.c` | RTC memory marker for the wake counter. |
| `SLEEP_STOP_TIMEOUT_MS` | 3,000 ms | `main/demo_low_power.c` | Worker stop acknowledgement deadline. |
| `ES8311_SLEEP_ATTEMPTS` / `ES8311_SLEEP_RETRY_MS` | 2 / 5 ms | `components/bsp/src/bsp_audio.c` | Suspend sequence retry policy. |
| `CW_CONFIG_SLEEP` | 0xF0 | `components/bsp/src/bsp_battery.c` | CW2017 sleep register value. |
| `BSP_BTN_MV_RELEASED_MIN` | 1,900 mV | `components/bsp/include/bsp_pins.h` | Released-key decision used before sleep and at boot. |
| `KEY_GUARD_MAX_US` | 10 s | `main/main.c` | Safety deadline for the post-wake key guard. |
| `BSP_BL_LEDC_RES` / `BSP_BL_LEDC_FREQ_HZ` | 10 bit / 5,000 Hz | `components/bsp/include/bsp_pins.h` | Backlight PWM resolution and frequency. |
| `LOW_POWER_DIM_AFTER_US` / `LOW_POWER_BLANK_AFTER_US` | 60 s / 6 min | `main/low_power_policy.h` | Idle thresholds for backlight stages. |
| `LOW_POWER_LIGHT_SLEEP_AFTER_US` / `LOW_POWER_DEEP_SLEEP_AFTER_US` | 6.5 min / 8.5 min | `main/low_power_policy.h` | Logic-only sleep thresholds; no runtime sleep entry yet. |
| `LOW_POWER_ACTIVE_PERCENT` / `LOW_POWER_DIM_PERCENT` / `LOW_POWER_BLANK_PERCENT` | 100 / 40 / 0 | `main/low_power_policy.h` | Backlight levels for each stage. |
| Idle timer period | 1,000,000 us | `main/main.c` | Granularity of `idle_policy_timer_cb()`. |
| `CONFIG_LV_DEF_REFR_PERIOD` | 20 ms | `sdkconfig.defaults` | LVGL refresh period; a recurring wake source for automatic light sleep. |
| `CONFIG_FREERTOS_HZ` | 1,000 Hz | `sdkconfig.defaults` | Tick rate. |
| NimBLE roles | peripheral and broadcaster enabled; central, observer and NVS persistence disabled; one connection | `sdkconfig.defaults` | Minimal configured BLE surface. |

## 3. Gaps and implementation plan

Each item states the goal, affected scope, modules, and verification. G1 phase 1
(backlight staging) is shipped; the G1 sleep stages are implemented as pure
state-machine logic only. Physical sleep entry, PM and radio policies stay
pending until current measurements exist.

### G1 - Automatic staged idle policy

- **Delivered (phase 1, runtime):** idle backlight staging.
  `main/power_owner.{h,c}` is the single owner of LEDC writes and policy state
  under one critical section; `main/main.c` drives it with a 1 s esp_timer and
  reports key activity. `power_exclusive` pages suspend the policy and resume on
  exit, including the `stop()` failure path.
- **Delivered (phase 2, logic only):** `main/low_power_policy.{h,c}` now models
  the full chain ACTIVE -> DIM -> BLANK -> LIGHT_SLEEP -> DEEP_SLEEP with wall-clock
  thresholds (60 s, 6 min, 6.5 min, 8.5 min). `low_power_stage_action()` reports a
  one-shot sleep action on threshold crossing so a caller cannot repeatedly
  re-enter sleep. Host tests cover stage transitions, activity reset, suspend from
  ACTIVE/DIM/BLANK, repeated suspend, stale stages, resume, and one-shot actions.
- **Not delivered:** no runtime sleep entry. The 1 s timer still applies backlight
  only. Wiring sleep into the LVGL refresh task, button ADC, audio suspend and the
  boot wake guard is deferred to on-device work. Automatic light sleep must not
  cancel a wake path; key wake is the intended source.
- **Impact when wired:** `main/main.c` page lifecycle, every page that writes
  backlight, the LVGL refresh task, and the audio/radio sleep path.
- **Verification:** host tests above pass without hardware. On-device checks are
  still needed for stage timing, key wake, page exemption, sleep latency and
  long-idle current.

### G2 - ESP-IDF power management and automatic light sleep

- **Goal:** allow idle CPU frequency scaling and automatic light sleep, while
  keeping LVGL and key input responsive.
- **Impact:** `sdkconfig.defaults`, LVGL refresh setup, the button ADC scan
  timer, network worker timing and any deadline-based scheduling.
- **Modules:** enable and configure `CONFIG_PM_ENABLE` with explicit
  `esp_pm_configure()` limits; add runtime locks only around latency-critical
  work; move idle deadlines to wall-clock time because timers created with
  `skip_unhandled_events` do not track elapsed time across light sleep.
- **Verification:** build with the new configuration, measure current in idle
  and active states, check that display, buttons and TLS requests still meet
  their latency budgets, and confirm the device does not miss wake-ups.

### G3 - Radio power policy tied to sleep

- **Goal:** use Wi-Fi power save while connected, and define an explicit
  connected-versus-radio-off trade-off for long idle windows.
- **Impact:** the resident Wi-Fi service, network worker, SNTP time, and any
  page that expects push or fresh data after wake.
- **Modules:** configure `esp_wifi_set_ps()` and listen interval; add a
  sleep-entry hook that either keeps the link for instant wake or stops the
  station and silences retrying clients; add a reconnect and data-refresh step
  on wake. The existing `wifi_radio_owner` mutex covers service handoff but not
  power-save mode.
- **Verification:** host tests for the policy state; on-device current
  measurement for radio-on and radio-off windows, reconnect time, and
  confirmation that no retry storm or user-visible alert appears after wake.

### G4 - Battery-aware actions

- **Goal:** use the existing CW2017 SOC reading to warn the user and, at defined
  thresholds, shorten idle timeouts or force deep sleep.
- **Impact:** status, battery, weather, quote and usage pages that show SOC;
  the idle policy from G1.
- **Modules:** a pure policy module with thresholds and hysteresis, a single
  consumer of `bsp_battery_soc()` that feeds both UI and policy, and explicit
  handling of the `-1` unavailable reading.
- **Verification:** host tests for threshold crossing and hysteresis with
  stubbed SOC values; on-device check that a low battery visibly changes the
  policy and that an unavailable gauge does not trigger a false shutdown.

### G5 - Wake-source and state-retention contract

- **Goal:** define which wake sources are allowed per product state and what
  state survives deep sleep.
- **Impact:** `main/demo_low_power.c`, `main/main.c` boot guard, RTC memory
  budget, and every screen that assumes a warm start.
- **Modules:** a wake-cause decoder using the bitmap API rather than a single
  cause, an explicit RTC retention layout, and per-source post-wake actions.
  The current implementation retains only a magic value and a wake counter.
- **Verification:** host tests for cause decoding; on-device matrix for timer
  wake, key wake and combined causes, checking the correct screen and that the
  wake key does not fire an action.

### G6 - Power measurement baseline

- **Goal:** publish measured current for active, idle, light sleep and deep
  sleep states instead of relying on qualitative claims.
- **Impact:** acceptance checklists in
  `docs/hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md` and the device-test
  handoff.
- **Modules:** a documented measurement setup, a repeatable state sequence,
  and a results table with battery voltage, board revision and instrument.
- **Verification:** repeat the same sequence after each power-related change;
  record numbers with the measuring method. No numbers exist in the repository
  today.

## 4. Boundaries and non-goals

- The terminal sleep helpers in the BSP cannot be undone in the same boot.
  After `bsp_i2c_prepare_deep_sleep()`, `bsp_audio_prepare_deep_sleep()`,
  `bsp_button_prepare_deep_sleep()` or `bsp_display_prepare_deep_sleep()`
  succeeds, the only valid path is immediate deep sleep or reboot.
- Devices on the always-on 3.3 V rail and external I2C pull-ups keep drawing
  current in deep sleep. Removing that current requires a hardware load switch,
  not a firmware change.
- Every application backlight write goes through `power_owner_backlight()`.
  The only direct `bsp_display_backlight()` call in `main/` is inside
  `power_owner.c`; BSP-internal writes during terminal deep sleep are outside
  this owner because the device reboots before any policy can observe them.
- Deep sleep restarts the application. Only data explicitly placed in RTC
  memory survives; credentials and personal data must never be logged or
  stored for this purpose.
- This document does not authorize flashing, commits or publication. Firmware
  changes follow the normal validation gate and the on-device handoff in
  `docs/development/ai-guide.md`.

## 5. Validation gate for future work

```text
python tools/check_repo.py          # repository checks, available locally
./tools/validate.sh --static        # repository checks + host tests
./tools/validate.sh --firmware      # ESP-IDF build and merged-image check
./tools/validate.sh                 # complete gate
```

Report `Build`, `Host tests`, `Device tests` and `Unverified` separately. A
successful build is not hardware acceptance; current draw and wake behavior
must be checked on the device.
