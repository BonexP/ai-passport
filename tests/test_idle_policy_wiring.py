#!/usr/bin/env python3
"""Static contracts for the idle backlight policy and its single owner."""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]


def read(relative_path: str) -> str:
    return (ROOT / relative_path).read_text(encoding="utf-8")


def function_body(source: str, name: str) -> str:
    match = re.search(rf"\b{re.escape(name)}\s*\([^;]*?\)\s*\{{", source)
    if not match:
        raise AssertionError(f"function not found: {name}")
    start = match.end() - 1
    depth = 0
    for index in range(start, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start + 1:index]
    raise AssertionError(f"function is unterminated: {name}")


class IdlePolicyWiringTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.main = read("main/main.c")
        cls.demo = read("main/demo.h")
        cls.display_page = read("main/demo_display.c")
        cls.sleep_page = read("main/demo_low_power.c")
        cls.owner = read("main/power_owner.c")
        cls.policy_header = read("main/low_power_policy.h")
        cls.process_input = function_body(cls.main, "process_input")

    def test_pages_can_claim_backlight(self) -> None:
        self.assertIn("bool power_exclusive;", self.demo)
        for name in ("Display", "Low Power"):
            match = re.search(rf"\.name = \"{name}\".*?\}}", self.main, re.DOTALL)
            self.assertIsNotNone(match, f"demo entry not found: {name}")
            self.assertIn(".power_exclusive = true", match.group(0))

    def test_key_activity_and_timer_go_through_owner(self) -> None:
        on_key = function_body(self.main, "on_key")
        self.assertIn("power_owner_activity();", on_key)
        self.assertNotIn("bsp_display_backlight(", on_key)
        tick = function_body(self.main, "idle_policy_timer_cb")
        self.assertIn("power_owner_tick();", tick)
        self.assertNotIn("bsp_display_backlight(", tick)

    def test_timer_starts_with_error_logging(self) -> None:
        app_main = function_body(self.main, "app_main")
        self.assertIn("power_owner_init();", app_main)
        self.assertIn("esp_timer_create(", app_main)
        self.assertIn("esp_timer_start_periodic(", app_main)
        self.assertIn("start_err", app_main)
        self.assertIn("空闲背光定时器启动失败", app_main)

    def test_exit_resumes_even_when_stop_fails(self) -> None:
        segment = self.process_input[
            self.process_input.index("if (s_page == PAGE_DEMO)"):
            self.process_input.index("// ---- 菜单态 ----")
        ]
        failure = segment[
            segment.index("if (e != ESP_OK)"):
            segment.index("// 在加锁前恢复")
        ]
        self.assertIn("power_owner_resume();", failure)
        success = segment[segment.index("// 在加锁前恢复"):]
        self.assertLess(
            success.index("power_owner_resume();"),
            success.index("bsp_lvgl_lock(500)"),
        )

    def test_suspend_happens_after_page_enter(self) -> None:
        segment = self.process_input[
            self.process_input.index("if (result.action == DEMO_NAV_ACTION_ENTER)"):
        ]
        self.assertLess(
            segment.index("demo->enter();"),
            segment.index("power_owner_suspend();"),
        )

    def test_exit_does_not_resuspend_policy(self) -> None:
        segment = self.process_input[
            self.process_input.index("if (s_page == PAGE_DEMO)"):
            self.process_input.index("// ---- 菜单态 ----")
        ]
        exit_index = segment.index("demo->exit();")
        self.assertLess(segment.index("power_owner_resume();"), exit_index)
        self.assertNotIn("power_owner_backlight(", segment[exit_index:])
        for source, name in (
            (self.display_page, "demo_display_exit"),
            (self.sleep_page, "demo_low_power_exit"),
        ):
            self.assertNotIn(
                "power_owner_backlight(", function_body(source, name), name
            )

    def test_sleep_worker_writes_backlight_guarded(self) -> None:
        worker = function_body(self.sleep_page, "sleep_task")
        for line in worker.splitlines():
            if "power_owner_backlight(100);" in line:
                self.assertIn("s_stop_requested", line)

    def test_backlight_has_single_owner(self) -> None:
        for source, label in (
            (self.main, "main.c"),
            (self.display_page, "demo_display.c"),
            (self.sleep_page, "demo_low_power.c"),
        ):
            self.assertNotIn("bsp_display_backlight(", source, label)
        self.assertIn("power_owner_backlight(", self.display_page)
        self.assertIn("power_owner_backlight(", self.sleep_page)
        self.assertIn("bsp_display_backlight(", self.owner)
        self.assertIn("portENTER_CRITICAL(&s_mux)", self.owner)

    def test_stale_single_writer_comment_removed(self) -> None:
        self.assertNotIn("单一写入者", self.main)
        self.assertNotIn("单一写入者", self.policy_header)

    def test_pm_and_radio_policies_remain_offline_only(self) -> None:
        # G2/G3 need device current measurements before enabling PM or changing
        # Wi-Fi power-save. Keep that boundary explicit and host-checkable.
        defaults = read("sdkconfig.defaults")
        self.assertNotIn("CONFIG_PM_ENABLE=y", defaults)
        for source in (self.main, self.owner):
            self.assertNotIn("esp_pm_configure(", source)
            self.assertNotIn("esp_pm_lock", source)
            self.assertNotIn("esp_wifi_set_ps(", source)
        self.assertIn("LOW_POWER_STAGE_LIGHT_SLEEP", self.policy_header)
        self.assertIn("LOW_POWER_STAGE_DEEP_SLEEP", self.policy_header)
        self.assertIn("low_power_stage_action", self.policy_header)


if __name__ == "__main__":
    unittest.main()
