// main/main.c —— FoloToy AI Passport BSP 驱动参考示例:初始化 + 菜单 + 按键分发。
//
// 按键语义(全局统一):
//   上/下 短按   菜单中=移动选中项;演示页中=该页自定义
//   确定  短按   菜单中=进入选中项;演示页中=该页自定义
//   确定  长按   演示页中=返回菜单(由本文件统一拦截)
#include <stdio.h>

#include "sdkconfig.h"

#include "bsp_i2c.h"
#include "bsp_display.h"
#include "bsp_button.h"
#include "bsp_audio.h"
#include "bsp_battery.h"
#include "bsp_pins.h"      // 错误日志里要打印 BSP_LCD_* 引脚号
#include "app_config.h"
#include "app_config_check.h"
#include "app_time.h"
#include "diag_repl.h"
#include "demo.h"
#include "demo_navigation.h"
#include "key_guard.h"
#include "power_owner.h"
#include "net_worker.h"
#include "page_ring.h"
#include "page_router.h"
#include "page_status.h"
#include "page_usage.h"
#include "page_quote.h"
#include "page_volc.h"
#include "page_volc_ring.h"
#include "page_weather.h"
#include "ui_pixel.h"
#include "wifi_profile_service.h"
#include "wifi_provision_service.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "main";

static const demo_entry_t DEMOS[] = {
    { .name = "Display", .enter = demo_display_enter, .exit = demo_display_exit,
      .key = demo_display_key, .power_exclusive = true },
    { .name = "Button", .enter = demo_button_enter, .exit = demo_button_exit,
      .key = demo_button_key },
    { .name = "Audio", .enter = demo_audio_enter, .exit = demo_audio_exit,
      .key = demo_audio_key, .start = demo_audio_start, .stop = demo_audio_stop,
      .radio_exclusive = true },
    { .name = "Battery", .enter = demo_battery_enter, .exit = demo_battery_exit,
      .key = demo_battery_key },
    { .name = "BLE", .enter = demo_ble_enter, .exit = demo_ble_exit,
      .key = demo_ble_key, .start = demo_ble_start, .stop = demo_ble_stop,
      .radio_exclusive = true },
    { .name = "Low Power", .enter = demo_low_power_enter, .exit = demo_low_power_exit,
      .key = demo_low_power_key, .start = demo_low_power_start, .stop = demo_low_power_stop,
      .radio_exclusive = true, .power_exclusive = true },
};

// 菜单下标用具名常量：删掉 Wi-Fi 那一项后 BLE 与 Low Power 各前移一位，而 s_ok[]
// 是按位置赋值的 —— 编译器不会发现这种错位，只能靠这张表加编译期断言兜住。
enum {
    IDX_DISPLAY = 0,
    IDX_BUTTON,
    IDX_AUDIO,
    IDX_BATTERY,
    IDX_BLE,
    IDX_LOW_POWER,
    DEMO_COUNT,
};
_Static_assert(sizeof(DEMOS) / sizeof(DEMOS[0]) == (size_t)DEMO_COUNT, "menu index drift");

#define INPUT_QUEUE_DEPTH 8

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t event;
} input_event_t;

// 各外设初始化结果:失败的项在菜单里标 [FAIL] 且不允许进入。
static bool s_ok[DEMO_COUNT];

static lv_obj_t *s_menu_scr;
static lv_obj_t *s_cards[DEMO_COUNT];
static lv_obj_t *s_rows[DEMO_COUNT];
static lv_obj_t *s_mascot;
static demo_navigation_t s_navigation;
static QueueHandle_t s_input_queue;
static TaskHandle_t s_input_task;
static volatile bool s_input_ready;

// 当前页。状态页是开机首屏，菜单退到它后面；s_navigation 只负责菜单光标。
static page_id_t s_page = PAGE_STATUS;
static bool s_service_paused;

// 空闲背光分级:策略状态与背光写入由 power_owner 以临界区统一保护。
static esp_timer_handle_t s_idle_timer;

// 开机引导门：wifi_boot 任务在抢射频，配网入口必须等它落定，否则会 double claim。
typedef enum { BOOT_WAITING = 0, BOOT_DONE } boot_state_t;
static volatile boot_state_t s_boot_state = BOOT_WAITING;

static TaskHandle_t s_boot_task;

static void menu_refresh(void) {
    for (size_t i = 0; i < DEMO_COUNT; i++) {
        lv_label_set_text_fmt(s_rows[i], "%s%s",
                              DEMOS[i].name,
                              s_ok[i] ? "" : "  [FAIL]");
        ui_pixel_set_selected(s_cards[i], i == s_navigation.selected, s_ok[i]);
        lv_obj_set_style_text_color(s_rows[i],
            s_ok[i] ? lv_color_hex(UI_INK) : lv_color_hex(0x7A2020), 0);
    }
}

static void menu_build(void) {
    s_menu_scr = ui_pixel_screen_create("FoloToy");

    for (size_t i = 0; i < DEMO_COUNT; i++) {
        int x = 11 + (int)(i % 2) * 112;
        int y = 52 + (int)(i / 2) * 47;
        s_cards[i] = ui_pixel_panel_create(s_menu_scr, x, y, 102, 40, UI_PAPER);
        s_rows[i] = lv_label_create(s_cards[i]);
        lv_obj_set_style_text_font(s_rows[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(s_rows[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(s_rows[i]);
    }

    s_mascot = ui_pixel_mascot_create(s_menu_scr, 101, 242);

    menu_refresh();
    lv_screen_load(s_menu_scr);
}

static void enter_menu(void) {
    menu_build();
    s_page = PAGE_MENU;
}

// 吃无线资源的页面（Audio / BLE / Low Power）进去前要把常驻 Wi-Fi 服务停掉。
// **先置标志再停**：服务可能还没起来（开机头 200 ms），此时直接 return 会让
// s_service_paused 留在 false，退出时就不会恢复，设备会永久断网。
static void services_pause(void) {
    s_service_paused = true;
    // 先停依赖网络的服务，再停 Wi-Fi。net_worker 持有在途 TLS 连接，SNTP 持有
    // STA netif 句柄，顺序反了它们会指向已经销毁的 netif。
    net_worker_stop();
    app_time_stop();
    if (wifi_profile_service_running()) wifi_profile_service_stop();
    if (wifi_profile_service_running()) {
        ESP_LOGE(TAG, "Wi-Fi 服务未能停止:页面可能起不来无线功能");
    }
}

static void services_resume(void) {
    if (!s_service_paused) return;
    s_service_paused = false;
    // 配网超时会自己把联网服务拉起来，这里不要再 start 一次（会失败并刷错误日志）。
    if (!wifi_profile_service_running()) {
        esp_err_t e = wifi_profile_service_start();
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi 服务恢复失败: %s", esp_err_to_name(e));
            return;
        }
    }
    // 幂等：配网超时那条路径下 Wi-Fi 已经在跑，但 SNTP 还没起。
    if (app_time_start() != ESP_OK) {
        ESP_LOGW(TAG, "SNTP 未能启动:HTTPS 会一直等到时间可用");
    }
}

// 空闲分级推进统一交给 power_owner;本回调只负责按时触发。
static void idle_policy_timer_cb(void *arg) {
    (void)arg;
    power_owner_tick();
}

// 进入天气页。调用方必须已经持有 LVGL 锁，且已经销毁了上一页。
// 网络任务是懒启动的：没打开过任何产品页就不占那 6 KB 栈。
static void enter_weather_page(void) {
    page_weather_build();
    s_page = PAGE_WEATHER;

    // 启动时若 SNTP 没起来（netif 尚未就绪），进入产品页是一个明确的"现在要用网络"
    // 的信号，这里再试一次；app_time_start 幂等。
    if (!app_time_is_valid()) {
        (void)app_time_start();
    }

    esp_err_t e = net_worker_start();
    if (e != ESP_OK) {
        // 起不来也要让页面能显示 "Updating..."，不要黑屏。
        ESP_LOGE(TAG, "网络任务启动失败: %s", esp_err_to_name(e));
    }
    net_worker_set_visible(NET_SOURCE_WEATHER, true);
    net_worker_request_refresh(NET_SOURCE_WEATHER); // 进页面立即判断一次，不必等 10 分钟
}

// 进入用量页。与天气页同构，只换页面与数据源。
static void enter_usage_page(void) {
    page_usage_build();
    s_page = PAGE_USAGE;

    if (!app_time_is_valid()) {
        (void)app_time_start();
    }

    esp_err_t e = net_worker_start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "网络任务启动失败: %s", esp_err_to_name(e));
    }
    net_worker_set_visible(NET_SOURCE_USAGE, true);
    net_worker_request_refresh(NET_SOURCE_USAGE);
}

// 进入火山引擎页。这一页由两个管控面数据源驱动（套餐额度 + 账户余额），
// 与天气/用量/行情页同构：页面只读快照，取数由 worker 负责。
static void enter_volc_page(void) {
    page_volc_build();
    s_page = PAGE_VOLC;

    if (!app_time_is_valid()) {
        (void)app_time_start();
    }

    esp_err_t e = net_worker_start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "网络任务启动失败: %s", esp_err_to_name(e));
    }
    net_worker_set_visible(NET_SOURCE_PLAN, true);
    net_worker_set_visible(NET_SOURCE_BALANCE, true);
    // 进页面立即判断一次：两个源各自按自己的调度，本轮最多取一个。
    net_worker_request_refresh(NET_SOURCE_PLAN);
    net_worker_request_refresh(NET_SOURCE_BALANCE);
}

// 进入行情页。与天气/用量页同构，只换页面与数据源。
static void enter_quote_page(void) {
    page_quote_build();
    s_page = PAGE_QUOTE;

    if (!app_time_is_valid()) {
        (void)app_time_start();
    }

    esp_err_t e = net_worker_start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "网络任务启动失败: %s", esp_err_to_name(e));
    }
    net_worker_set_visible(NET_SOURCE_QUOTE, true);
    net_worker_request_refresh(NET_SOURCE_QUOTE);
}

// 销毁一个产品页并关掉它的源。target 是"要离开的那一页"。
// 先关门再拆页面：worker 不会再为新的一帧发请求。
static void leave_product_page(page_id_t page) {
    switch (page) {
    case PAGE_WEATHER:
        net_worker_set_visible(NET_SOURCE_WEATHER, false);
        page_weather_destroy();
        break;
    case PAGE_USAGE:
        net_worker_set_visible(NET_SOURCE_USAGE, false);
        page_usage_destroy();
        break;
    case PAGE_QUOTE:
        net_worker_set_visible(NET_SOURCE_QUOTE, false);
        page_quote_destroy();
        break;
    case PAGE_VOLC:
        // 一页两个源：先同时关门，再拆页面。
        net_worker_set_visible(NET_SOURCE_PLAN, false);
        net_worker_set_visible(NET_SOURCE_BALANCE, false);
        page_volc_destroy();
        break;
    case PAGE_VOLC_RING:
        // 第二视图复用同两个数据源：只拆页面，源由 enter 时重新声明。
        net_worker_set_visible(NET_SOURCE_PLAN, false);
        net_worker_set_visible(NET_SOURCE_BALANCE, false);
        page_volc_ring_destroy();
        break;
    default:
        break; // 状态页/菜单/配网不是产品页，由调用方各自处理
    }
}

// 产品页环的统一入口。调用方必须已经持有 LVGL 锁。
//
// 这里把原来"状态↔天气"的两页特例收成一个函数：多页之后特例会变成成对分支，
// 每加一页就翻倍。顺序与装箱都在 page_ring（纯逻辑、有主机测试）里。
static void page_switch(page_id_t target) {
    if (target == s_page) {
        return; // page_ring 对非环内页原样返回，这里据此忽略
    }

    leave_product_page(s_page);
    if (s_page == PAGE_STATUS) {
        // 状态页不是"产品页"但也是环成员：它没有源要关，只需要销毁屏。
        // 菜单/配网不在环里，走不到这条路径。
        status_page_destroy();
    }

    switch (target) {
    case PAGE_STATUS:
        status_page_build();
        s_page = PAGE_STATUS;
        break;
    case PAGE_WEATHER:
        enter_weather_page();
        break;
    case PAGE_USAGE:
        enter_usage_page();
        break;
    case PAGE_QUOTE:
        enter_quote_page();
        break;
    case PAGE_VOLC:
        enter_volc_page();
        break;
    case PAGE_VOLC_RING:
        page_volc_ring_build();
        s_page = PAGE_VOLC_RING;
        // 两个视图共享数据源，切到环页后照旧保持刷新。
        if (!app_time_is_valid()) (void)app_time_start();
        const esp_err_t start_err = net_worker_start();
        if (start_err != ESP_OK) {
            ESP_LOGE(TAG, "网络任务启动失败: %s", esp_err_to_name(start_err));
        }
        net_worker_set_visible(NET_SOURCE_PLAN, true);
        net_worker_set_visible(NET_SOURCE_BALANCE, true);
        net_worker_request_refresh(NET_SOURCE_PLAN);
        net_worker_request_refresh(NET_SOURCE_BALANCE);
        break;
    default:
        // 环里不该出现别的页；不改状态是这里唯一安全的处理。
        break;
    }
}

#if CONFIG_FOLOTOY_DIAG_REPL
static void diag_set_err(char *err, size_t cap, const char *text) {
    if (err != NULL && cap > 0) {
        (void)snprintf(err, cap, "%s", text);
    }
}

page_id_t diag_current_page(void) {
    return s_page;
}

const char *diag_page_name(page_id_t page) {
    switch (page) {
    case PAGE_STATUS:
        return "status";
    case PAGE_WEATHER:
        return "weather";
    case PAGE_USAGE:
        return "usage";
    case PAGE_QUOTE:
        return "quote";
    case PAGE_VOLC:
        return "volc";
    case PAGE_VOLC_RING:
        return "volc_ring";
    case PAGE_MENU:
        return "menu";
    case PAGE_DEMO:
        return "demo";
    case PAGE_PROVISION:
        return "provision";
    default:
        return "unknown";
    }
}

const char *diag_boot_state_name(void) {
    return s_boot_state == BOOT_DONE ? "done" : "waiting";
}

bool diag_services_paused(void) {
    return s_service_paused;
}

bool diag_page_switch(page_id_t target, char *err, size_t cap) {
    if (target != PAGE_STATUS && target != PAGE_WEATHER && target != PAGE_USAGE &&
        target != PAGE_QUOTE && target != PAGE_VOLC && target != PAGE_VOLC_RING) {
        diag_set_err(err, cap, "target page is not a product page");
        return false;
    }
    // 先做一次免加锁的快速判断，免得在菜单/演示/配网页上无谓地去抢 LVGL 锁。
    // 真正的判定在锁内再做一次：s_page 由按键任务在锁内改写，只有锁内读到的
    // 才是与 page_switch 一致的那份状态。
    if (s_page != PAGE_STATUS && s_page != PAGE_WEATHER && s_page != PAGE_USAGE &&
        s_page != PAGE_QUOTE && s_page != PAGE_VOLC && s_page != PAGE_VOLC_RING) {
        diag_set_err(err, cap, "current page is not a product page");
        return false;
    }
    if (!bsp_lvgl_lock(500)) {
        diag_set_err(err, cap, "LVGL is busy");
        return false;
    }

    bool ok = true;
    if (s_page != PAGE_STATUS && s_page != PAGE_WEATHER && s_page != PAGE_USAGE &&
        s_page != PAGE_QUOTE && s_page != PAGE_VOLC && s_page != PAGE_VOLC_RING) {
        // 复核：从快速判断到这里之间，用户可能已经长按进了配网/菜单。
        diag_set_err(err, cap, "current page is not a product page");
        ok = false;
    } else if (target != s_page) {
        page_switch(target);
    }

    bsp_lvgl_unlock();
    return ok;
}
#endif // CONFIG_FOLOTOY_DIAG_REPL

static demo_nav_input_t navigation_input(bsp_btn_t btn, bsp_btn_ev_t event) {
    if (event == BSP_BTN_LONG && btn == BSP_BTN_OK) return DEMO_NAV_INPUT_OK_LONG;
    if (event == BSP_BTN_LONG && btn == BSP_BTN_UP) return DEMO_NAV_INPUT_UP_LONG;
    if (event != BSP_BTN_CLICK) return DEMO_NAV_INPUT_OTHER;
    if (btn == BSP_BTN_UP) return DEMO_NAV_INPUT_UP_CLICK;
    if (btn == BSP_BTN_DOWN) return DEMO_NAV_INPUT_DOWN_CLICK;
    if (btn == BSP_BTN_OK) return DEMO_NAV_INPUT_OK_CLICK;
    return DEMO_NAV_INPUT_OTHER;
}

static void process_input(const input_event_t *input) {
    const demo_nav_input_t nav_input = navigation_input(input->btn, input->event);
    const route_action_t route = page_router_resolve(s_page, nav_input);

    if (route == ROUTE_TO_STATUS) {
        if (!bsp_lvgl_lock(500)) return;
        if (s_page == PAGE_WEATHER || s_page == PAGE_USAGE || s_page == PAGE_QUOTE ||
            s_page == PAGE_VOLC || s_page == PAGE_VOLC_RING) {
            // 长按 OK 从任一产品页回状态页：统一走 page_switch，
            // 免得每加一页就在这里多一个分支、并忘了关掉该页的数据源。
            page_switch(PAGE_STATUS);
        } else {
            if (s_menu_scr != NULL) {
                lv_obj_delete(s_menu_scr);
                s_menu_scr = NULL;
                s_mascot = NULL;
            }
            status_page_build();
            s_page = PAGE_STATUS;
        }
        bsp_lvgl_unlock();
        return;
    }

    // 火山页长按 UP：当前视图 ↔ 额度环视图。复用 page_switch 保持数据源
    // 的开关与销毁逻辑单一来源；纯逻辑路由/视图关系由 page_router 主机测试覆盖。
    if (route == ROUTE_TO_VOLC_NEXT) {
        const page_id_t target = page_volc_view_next(s_page);
        if (target == s_page) return;
        if (!bsp_lvgl_lock(500)) return;
        page_switch(target);
        bsp_lvgl_unlock();
        return;
    }

    // 产品页环：短按上下在状态页、天气页、用量页之间切换。菜单/配网不在环里，
    // page_ring 会原样返回当前页，这里据此忽略。三页之后不再写特例，统一走
    // page_switch；顺序与装箱都在 page_ring（纯逻辑、有主机测试）。
    if (route == ROUTE_PAGE_NEXT || route == ROUTE_PAGE_PREV) {
        const page_id_t target =
            (route == ROUTE_PAGE_NEXT) ? page_ring_next(s_page) : page_ring_prev(s_page);
        if (target == s_page) return;
        if (!bsp_lvgl_lock(500)) return;
        page_switch(target);
        bsp_lvgl_unlock();
        return;
    }

    // 产品页单击 OK：只投递请求，真正的 TLS 在 worker 里跑。
    if (route == ROUTE_REFRESH_WEATHER) {
        net_worker_request_refresh(NET_SOURCE_WEATHER);
        if (bsp_lvgl_lock(500)) {
            page_weather_refresh(); // 让 "Updating..." 立刻可见
            bsp_lvgl_unlock();
        }
        return;
    }

    if (route == ROUTE_REFRESH_USAGE) {
        net_worker_request_refresh(NET_SOURCE_USAGE);
        if (bsp_lvgl_lock(500)) {
            page_usage_refresh();
            bsp_lvgl_unlock();
        }
        return;
    }

    if (route == ROUTE_REFRESH_QUOTE) {
        net_worker_request_refresh(NET_SOURCE_QUOTE);
        if (bsp_lvgl_lock(500)) {
            page_quote_refresh();
            bsp_lvgl_unlock();
        }
        return;
    }

    // Volcengine 页一页两个源：OK 一次把两个都排队，worker 下一轮各取一个。
    // 两个视图各自有屏幕，refresh 要打到目前显示的那个，否则早退成空操作。
    if (route == ROUTE_REFRESH_VOLC) {
        net_worker_request_refresh(NET_SOURCE_PLAN);
        net_worker_request_refresh(NET_SOURCE_BALANCE);
        if (bsp_lvgl_lock(500)) {
            if (s_page == PAGE_VOLC_RING) {
                page_volc_ring_refresh();
            } else {
                page_volc_refresh();
            }
            bsp_lvgl_unlock();
        }
        return;
    }

    if (route == ROUTE_TO_MENU) {
        if (!bsp_lvgl_lock(500)) return;
        status_page_destroy();
        enter_menu();
        bsp_lvgl_unlock();
        return;
    }

    if (route == ROUTE_TO_PROVISION) {
        // 开机头两百毫秒里 wifi_boot 任务可能正在抢射频，此时进配网会 double claim。
        if (s_boot_state != BOOT_DONE) return;
        // 停服务最坏要等网络任务退出再停 Wi-Fi（数秒级），必须在解锁之后做，
        // 否则整个 UI 冻住。这条路径只在用户主动长按进配网时触发。
        services_pause();
        if (wifi_provision_service_start() != ESP_OK) {
            // 起不来就回常驻服务：宁可配不了网，也不能让设备停在断网状态。
            services_resume();
            return;
        }
        s_page = PAGE_PROVISION;
        if (bsp_lvgl_lock(500)) {
            status_page_refresh();
            bsp_lvgl_unlock();
        }
        return;
    }

    if (route == ROUTE_PROVISION_EXIT) {
        // 幂等：5 分钟超时已经关过热点时，这里只负责回收 worker。
        wifi_provision_service_stop();
        s_page = PAGE_STATUS;
        services_resume();
        if (bsp_lvgl_lock(500)) {
            status_page_refresh();
            bsp_lvgl_unlock();
        }
        return;
    }

    if (s_page == PAGE_DEMO) {
        if (s_navigation.active < 0) return; // 防御:状态不同步
        const demo_entry_t *demo = &DEMOS[s_navigation.active];

        if (route != ROUTE_DEMO_EXIT) {
            demo->key(input->btn, input->event);
            return;
        }

        esp_err_t e = demo->stop ? demo->stop() : ESP_OK;
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "%s 页面停止失败: %s", demo->name, esp_err_to_name(e));
            // stop() 超时也不能把空闲策略永久留在暂停态。
            if (demo->power_exclusive) power_owner_resume();
            return;
        }
        // 在加锁前恢复:即使后面的 LVGL 锁拿不到,也不能让策略永久暂停。
        if (demo->power_exclusive) power_owner_resume();
        if (!bsp_lvgl_lock(500)) return;
        demo->exit();
        demo_navigation_complete_exit(&s_navigation);
        enter_menu();
        bsp_lvgl_unlock();
        // 页面对象已经释放,此时再把 Wi-Fi 栈拉起来。
        if (demo->radio_exclusive) services_resume();
        return;
    }

    // ---- 菜单态 ----
    if (route == ROUTE_IGNORE) return;
    if (!bsp_lvgl_lock(500)) return;

    const demo_nav_result_t result =
        demo_navigation_handle(&s_navigation, nav_input, s_ok[s_navigation.selected]);

    if (result.action == DEMO_NAV_ACTION_REFRESH) {
        menu_refresh();
        ui_pixel_mascot_jump(s_mascot);
        bsp_lvgl_unlock();
        return;
    }

    if (result.action == DEMO_NAV_ACTION_ENTER) {
        const demo_entry_t *demo = &DEMOS[result.index];
        ui_pixel_mascot_jump(s_mascot);
        lv_obj_delete(s_menu_scr);
        s_menu_scr = NULL;
        s_mascot = NULL;
        demo->enter();
        if (demo->power_exclusive) power_owner_suspend();
        s_page = PAGE_DEMO;
        bsp_lvgl_unlock();

        // 停服务放在解锁之后：stop() 最坏等 worker 两秒,持 LVGL 锁会冻住整个 UI。
        // 也放在 enter() 之后：enter() 只吃独立的 LVGL 池,真正吃系统堆的是 start()。
        if (demo->radio_exclusive) services_pause();

        esp_err_t e = demo->start ? demo->start() : ESP_OK;
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "%s 页面启动失败: %s", demo->name, esp_err_to_name(e));
        }
        return;
    }

    bsp_lvgl_unlock();
}

static void input_task(void *arg) {
    (void)arg;
    input_event_t input;
    for (;;) {
        if (xQueueReceive(s_input_queue, &input, portMAX_DELAY) == pdTRUE) {
            process_input(&input);
        }
    }
}

static esp_err_t input_dispatch_init(void) {
    s_input_queue = xQueueCreate(INPUT_QUEUE_DEPTH, sizeof(input_event_t));
    if (!s_input_queue) return ESP_ERR_NO_MEM;
    // 8192 而不是 4096：按键回调在这一层同步建页（page_*_build → 首帧 render），
    // 而 render 会把 app_data_t（约 1.1 KB）连同 Wi-Fi 快照一起放上栈，下面还压着
    // LVGL 的 lv_label_set_text → lv_snprintf → newlib vfprintf 调用链。真机上 4 KB
    // 会踩穿栈（panic: Stack protection fault, task "demo_input"）。LVGL 任务本身
    // 用 7 KB，这里取同一量级。
    if (xTaskCreate(input_task, "demo_input", 8192, NULL, 5, &s_input_task) != pdPASS) {
        vQueueDelete(s_input_queue);
        s_input_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void input_dispatch_deinit(void) {
    s_input_ready = false;
    if (s_input_task) {
        vTaskDelete(s_input_task);
        s_input_task = NULL;
    }
    if (s_input_queue) {
        vQueueDelete(s_input_queue);
        s_input_queue = NULL;
    }
}

// Waking from deep sleep by key reboots the chip while that key is still held: the
// button component starts a few hundred milliseconds later, registers a press that
// is already down, and grades it a long press once it has been down for its
// threshold (500 ms here), so an unintended action fires almost immediately. Drop
// key actions until that press comes up; the deadline is only a safety net so a
// stuck key cannot leave the pad dead. The state machine lives in key_guard.h so it
// can be unit-tested without the rest of the demo.
#define KEY_GUARD_MAX_US (10LL * 1000 * 1000)
static key_guard_t s_key_guard;

// button callbacks run on the shared esp_timer task; enqueue only and return immediately.
static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    power_owner_activity();
    // Consume the guard before the readiness check: a release can arrive after the
    // post-init voltage sample but before input dispatch is ready, and dropping it
    // here would leave the guard armed to swallow the next real press.
    const bool was_armed = s_key_guard.armed;
    if (key_guard_consume(&s_key_guard, ev == BSP_BTN_RELEASE, esp_timer_get_time())) {
        // The release and the deadline both arrive on this task; log the disarm
        // transition once it happens.
        if (was_armed && !s_key_guard.armed) {
            ESP_LOGI(TAG, "唤醒键已松手,按键恢复响应");
        }
        return;
    }
    if (!s_input_ready || !s_input_queue) return;
    const input_event_t input = { .btn = btn, .event = ev };
    (void)xQueueSend(s_input_queue, &input, 0);
}

// 一次性引导任务：栈初始化可能耗时数百毫秒（NVS 打开、预设落盘、Wi-Fi 驱动启动），
// 放在 app_main 里会让首屏黑着。跑完自杀。
//
// 结束时无条件置 BOOT_DONE：失败也不该永久封锁配网入口——那时用户更需要它。
static void wifi_boot_task(void *arg) {
    (void)arg;
    esp_err_t err = wifi_profile_service_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "常驻 Wi-Fi 服务启动失败: %s", esp_err_to_name(err));
    } else if (app_time_start() != ESP_OK) {
        // 校时失败不阻塞启动：没有时钟时天气会显示 Waiting for time，
        // 但配网、状态页与离线快照仍然可用。
        ESP_LOGW(TAG, "SNTP 未能启动:HTTPS 会一直等到时间可用");
    }
    s_boot_state = BOOT_DONE;
    vTaskDelete(NULL);
}

// 开机把"配置有没有生效、哪里写错了"写进日志。
// 本地头文件缺失是合法构建（CI 就是这样），但必须能区分"故意用默认值"与"文件没被编进来"。
static void log_config_self_check(void) {
    ESP_LOGI(TAG, "本地配置: %s", app_config_local_present() ? "present" : "absent (defaults)");

    // key 的三种形态只打"有没有"，绝不打值：这是自检日志，不是泄露通道。
    const char *amd_key = app_config_amd_key();
    ESP_LOGI(TAG, "AMD key: %s", amd_key == NULL ? "not configured"
                                    : amd_key[0] == '\0' ? "empty (invalid)"
                                    : "configured");
    if (!app_config_amd_key_valid(amd_key)) {
        ESP_LOGW(TAG, "AMD key: %s", app_config_issue_text(APP_CONFIG_ISSUE_AMD_KEY_INVALID));
    }

    // 火山 AK/SK 只报形态（absent / present / invalid），绝不打值。
    // 半个凭据签不了任何东西，自检把它和"两个都没配"分开报，避免误以为功能坏了。
    const volc_credential_state_t volc_state =
        app_config_volc_credentials_state(app_config_volc_ak(), app_config_volc_sk());
    switch (volc_state) {
    case VOLC_CREDENTIAL_ABSENT:
        ESP_LOGI(TAG, "Volcengine credentials: not configured");
        break;
    case VOLC_CREDENTIAL_PRESENT:
        ESP_LOGI(TAG, "Volcengine credentials: configured");
        break;
    case VOLC_CREDENTIAL_INVALID:
        ESP_LOGW(TAG, "Volcengine credentials: %s",
                 app_config_issue_text(APP_CONFIG_ISSUE_VOLC_CREDENTIALS));
        break;
    }

    app_config_issue_t issues[APP_CONFIG_ISSUE_MAX];
    const size_t found =
        app_config_check(app_config_wifi_table(), app_config_wifi_count(),
                         app_config_quote_table(), app_config_quote_count(), issues,
                         APP_CONFIG_ISSUE_MAX);
    if (found == 0) {
        ESP_LOGI(TAG, "配置自检: OK (%u presets, %u quotes)",
                 (unsigned)app_config_wifi_count(), (unsigned)app_config_quote_count());
        return;
    }

    ESP_LOGW(TAG, "配置自检: %u 个问题", (unsigned)found);
    const size_t shown = found < APP_CONFIG_ISSUE_MAX ? found : APP_CONFIG_ISSUE_MAX;
    for (size_t i = 0; i < shown; i++) {
        ESP_LOGW(TAG, "  #%u: %s", (unsigned)issues[i].index,
                 app_config_issue_text(issues[i].code));
    }
    if (found > shown) {
        ESP_LOGW(TAG, "  其余 %u 条省略", (unsigned)(found - shown));
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "FoloToy AI Passport BSP demo 启动");
    log_config_self_check();
    const uint32_t wake_causes = esp_sleep_get_wakeup_causes();
    if (wake_causes & ~(1u << ESP_SLEEP_WAKEUP_UNDEFINED)) {
        ESP_LOGI(TAG, "休眠唤醒原因位图: 0x%02x", (unsigned)wake_causes);
    }
    // 按键唤醒时,那颗键在整个启动期间还按着。先挡住它的动作(见 on_key)。
    if (wake_causes & (1u << ESP_SLEEP_WAKEUP_GPIO)) {
        key_guard_arm(&s_key_guard, esp_timer_get_time(), KEY_GUARD_MAX_US);
        ESP_LOGI(TAG, "按键唤醒:先屏蔽按键动作,直到那颗键松手");
    }

    bsp_i2c_init();
    bsp_i2c_scan();

    // 屏幕是本 demo 的 UI 载体,失败就没有菜单可言 —— 打清楚日志后退出,
    // 不做"串口菜单"降级(那会让本文件复杂一倍,违背参考示例的初衷)。
    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "显示/LVGL 初始化失败,demo 无法继续。"
                      "检查 SPI 接线(MOSI=%d SCLK=%d CS=%d DC=%d BL=%d)",
                 BSP_LCD_MOSI, BSP_LCD_SCLK, BSP_LCD_CS, BSP_LCD_DC, BSP_LCD_BL);
        return;
    }
    power_owner_init();

    const esp_timer_create_args_t idle_timer_args = {
        .callback = idle_policy_timer_cb,
        .name = "idle_policy",
        .skip_unhandled_events = false,
    };
    if (esp_timer_create(&idle_timer_args, &s_idle_timer) == ESP_OK) {
        const esp_err_t start_err = esp_timer_start_periodic(s_idle_timer, 1000000);
        if (start_err != ESP_OK) {
            ESP_LOGW(TAG, "空闲背光定时器启动失败: %s", esp_err_to_name(start_err));
        }
    } else {
        ESP_LOGW(TAG, "空闲背光定时器创建失败:分级策略不可用");
    }

    demo_navigation_init(&s_navigation, DEMO_COUNT);

    // 其余外设单项失败不阻塞:菜单里标 [FAIL],其他项照常可测。
    s_ok[IDX_DISPLAY] = true;                         // Display 已确认可用
    esp_err_t input_err = input_dispatch_init();
    esp_err_t button_err = input_err == ESP_OK
                         ? bsp_button_init(on_key, NULL)
                         : ESP_ERR_INVALID_STATE;
    s_ok[IDX_BUTTON] = input_err == ESP_OK && button_err == ESP_OK;
    if (input_err != ESP_OK) {
        ESP_LOGE(TAG, "按键事件任务创建失败: %s", esp_err_to_name(input_err));
    } else if (button_err != ESP_OK) {
        ESP_LOGE(TAG, "按键初始化失败: %s", esp_err_to_name(button_err));
        input_dispatch_deinit();
    } else if (s_key_guard.armed) {
        // 若唤醒键在按键驱动启动前就已松手,组件不会产生 release 事件,守卫会一直
        // 拦到兜底。初始化完成后按真实电压同步一次:已松手立即撤防。
        const bool released = bsp_button_read_mv() >= BSP_BTN_MV_RELEASED_MIN;
        key_guard_sync_released(&s_key_guard, released);
        if (!s_key_guard.armed) {
            ESP_LOGI(TAG, "唤醒键在按键驱动启动前已松手,提前撤防");
        }
    }
    s_ok[IDX_AUDIO] = (bsp_audio_init() == ESP_OK);
    s_ok[IDX_BATTERY] = (bsp_battery_init() == ESP_OK);
    s_ok[IDX_BLE] = true;                              // 页面内按需初始化并显示错误
    s_ok[IDX_LOW_POWER] = true;

    if (bsp_lvgl_lock(1000)) {
        status_page_build();                            // 首屏是状态页
        s_page = PAGE_STATUS;
        bsp_lvgl_unlock();
        s_input_ready = true;
    }

    // 栈初始化挪出 app_main；状态页在 seq == 0 期间显示 "Starting Wi-Fi..."。
    if (xTaskCreate(wifi_boot_task, "wifi_boot", 4096, NULL, 4, &s_boot_task) != pdPASS) {
        ESP_LOGE(TAG, "常驻 Wi-Fi 服务任务创建失败");
    }

#if CONFIG_FOLOTOY_DIAG_REPL
    // 放在所有大任务创建之后，避免 USB-Serial-JTAG 驱动缓冲区把堆切碎后
    // 再创建 Wi-Fi/输入任务失败（社区实测过的启动顺序坑）。
    diag_repl_start();
#endif

    ESP_LOGI(TAG, "就绪:Display=%d Button=%d Audio=%d Battery=%d", s_ok[IDX_DISPLAY],
             s_ok[IDX_BUTTON], s_ok[IDX_AUDIO], s_ok[IDX_BATTERY]);
}
