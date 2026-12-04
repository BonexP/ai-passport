// main/page_volc.h —— 火山引擎页：AgentPlan 额度与账户可用余额。
//
// 三个入口都要求调用方持有 LVGL 锁；内部的定时器跑在 LVGL 任务里，本身已持锁，
// 因此回调里不再加锁。页面只读 app_data 快照，从不发起网络请求——刷新由 main.c
// 转给 net_worker（两个数据源一起刷新），按键路径保持非阻塞。
//
// 与 page_usage 同构：所有文案由 volc_view（纯逻辑、有主机测试）算出来，
// 本文件只负责把它们贴到 label 上。
#pragma once

void page_volc_build(void);   // 建页并立刻画一帧
void page_volc_destroy(void); // 幂等：先删定时器再删对象树
void page_volc_refresh(void); // 强制重画一次
