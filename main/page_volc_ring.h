// main/page_volc_ring.h —— 火山引擎页的第二视图：套餐额度环。
//
// 与 page_volc 平级、同生命周期：build/destroy/refresh 都要求调用方持有 LVGL 锁。
// 本视图画套餐额度环，5h/Week/Month 每 3 秒轮换，不改主视图的任何绘制细节；
// 页面之间由 page_router + main.c 的长按切换来往返。
#pragma once

void page_volc_ring_build(void);   // 建环页并立刻画一帧
void page_volc_ring_destroy(void); // 幂等：先删定时器再删对象树
void page_volc_ring_refresh(void); // 强制重画一次
