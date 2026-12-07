// main/page_quote.h —— 行情页：8 行股票化的自选标的行情表。
//
// 与 page_usage 同构：三个入口都要求调用方持有 LVGL 锁；页面只读 app_data 快照，
// 不发起网络请求，刷新由 main.c 转给 net_worker，按键路径保持非阻塞。
// 每个标的占一行（两排）：名称 + 大字号现价（右对齐），下一排是带箭头与显式
// 正负号的涨跌额/涨跌幅（涨印章红、跌墨绿、平灰）与成交额（ASCII 单位），
// 行间 1px 分隔线。240x320 上 8 个标的全部可见，不引入中文字形或新字库。
#pragma once

void page_quote_build(void);   // 建页并立刻画一帧
void page_quote_destroy(void); // 幂等：先删定时器再删对象树
void page_quote_refresh(void); // 强制重画一次
