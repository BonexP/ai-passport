// tests/test_volc_longpress.c —— 火山页长按 UP 切换两个视图的纯逻辑测试。
#include <assert.h>
#include <stdio.h>

#include "page_router.h"

static void test_volc_longpress_switches_both_ways(void) {
    assert(page_router_resolve(PAGE_VOLC, DEMO_NAV_INPUT_UP_LONG) == ROUTE_TO_VOLC_NEXT);
    assert(page_router_resolve(PAGE_VOLC_RING, DEMO_NAV_INPUT_UP_LONG) == ROUTE_TO_VOLC_NEXT);

    assert(page_volc_view_next(PAGE_VOLC) == PAGE_VOLC_RING);
    assert(page_volc_view_next(PAGE_VOLC_RING) == PAGE_VOLC);
    assert(page_volc_view_next(page_volc_view_next(PAGE_VOLC)) == PAGE_VOLC);
}

static void test_original_shortcuts_survive_on_both_views(void) {
    const page_id_t views[] = {PAGE_VOLC, PAGE_VOLC_RING};
    for (size_t i = 0; i < sizeof views / sizeof views[0]; i++) {
        assert(page_router_resolve(views[i], DEMO_NAV_INPUT_OK_LONG) == ROUTE_TO_STATUS);
        // 配网入口仍只在状态页，火山页长按 UP 已改作视图切换，不会误开热点。
        assert(page_router_resolve(views[i], DEMO_NAV_INPUT_UP_LONG) != ROUTE_TO_PROVISION);
        assert(page_router_resolve(views[i], DEMO_NAV_INPUT_OK_CLICK) == ROUTE_REFRESH_VOLC);
    }
}

static void test_other_pages_do_not_toggle(void) {
    const page_id_t pages[] = {PAGE_STATUS, PAGE_WEATHER, PAGE_USAGE, PAGE_QUOTE,
                               PAGE_MENU, PAGE_DEMO, PAGE_PROVISION};
    for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++) {
        assert(page_volc_view_next(pages[i]) == pages[i]);
    }
}

int main(void) {
    test_volc_longpress_switches_both_ways();
    test_original_shortcuts_survive_on_both_views();
    test_other_pages_do_not_toggle();
    puts("volc longpress tests: PASS");
    return 0;
}
