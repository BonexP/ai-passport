// main/volc_sign.h —— 火山引擎 V4 请求签名（纯 C，可在主机上测试）。
//
// 为什么自己实现而不调用 mbedTLS：签名逻辑是这一页最容易出错、也最需要在主机上
// 逐字节比对的部分。把 SHA-256 / HMAC-SHA256 做成不依赖 ESP-IDF 的纯 C，主机测试
// 就能直接链接（不需要 mbedTLS 库），而设备上多出的几百字节代码远小于一次签名
// 失败带来的排查成本。
//
// 契约（与官方《API 签名》文档逐条对齐，2026-12-03 读取）：
//   规范请求 = 方法 \n 路径 \n 规范查询串 \n 规范请求头（每行以 \n 结尾）\n
//             已签名头清单 \n HexEncode(SHA256(请求体))
//   注意规范请求头块自身以 '\n' 结尾，再与已签名头清单用 '\n' 连接，因此两者之间
//   会自然出现一个空行。官方的规范请求示例正是这个形状。
//   待签字符串 = "HMAC-SHA256" \n X-Date \n 凭证范围 \n HexEncode(SHA256(规范请求))
//   凭证范围 = YYYYMMDD/区域/服务/request
//   签名密钥 = HMAC(HMAC(HMAC(HMAC(SK, YYYYMMDD), 区域), 服务), "request")，逐层用
//   原始二进制摘要作下一层密钥（官方各语言 SDK 示例均如此，文档里"Hex 类型密钥"
//   的措辞按 SDK 实现为准）。
//   已签名头：GET 无请求体 → host;x-date；POST JSON 请求体 →
//   content-type;host;x-content-sha256;x-date（ARK GetAFPUsage 的 cURL 示例如此）。
//
// 所有函数不 malloc、不建树；输出缓冲由调用方提供。任何格式化输出（含
// Authorization）只在内存里拼装，绝不写日志——本模块不打日志。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VOLC_SHA256_LEN 32
#define VOLC_HEX_LEN    65 // 32 字节摘要的十六进制串 + NUL
#define VOLC_X_DATE_LEN 24
#define VOLC_SIGNED_HEADERS_MAX 64
#define VOLC_AUTHORIZATION_MAX  512

// X-Date 只接受可信时间段，与 app_clock 的上/下界一致：早于 2024-01-01 只可能是
// 尚未校时，晚于 2100-01-01 只可能是写坏的时间。签名窗口本身由服务端判定
// （InvalidTimestamp），这里只挡明显的坏输入。
#define VOLC_X_DATE_MIN_EPOCH 1704067200LL  // 2024-01-01T00:00:00Z
#define VOLC_X_DATE_MAX_EPOCH 4102444800LL  // 2100-01-01T00:00:00Z

// SHA-256。data 可为 NULL 且 len 为 0（空串合法），输出 32 字节原始摘要。
void volc_sha256(const uint8_t *data, size_t len, uint8_t out[VOLC_SHA256_LEN]);

// HMAC-SHA256。key/data 可为 NULL（长度 0），输出 32 字节原始摘要。
void volc_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t data_len,
                      uint8_t out[VOLC_SHA256_LEN]);

// 32 字节摘要 → 小写十六进制串（64 字符 + NUL）。cap 不足返回 false 并清空。
bool volc_hex_encode(const uint8_t *data, size_t len, char *out, size_t cap);

// epoch 秒（UTC）→ "YYYYMMDDTHHMMSSZ"。epoch 不在可信窗口内、或缓冲不足时返回 false
// 并清空。刻意不用 gmtime：主机与固件的时区处理不同，而签名要求严格 UTC。
bool volc_format_x_date(int64_t epoch_seconds, char *buf, size_t cap);

// 两种请求形状。GET 不带请求体与 content-type；POST 固定 JSON 请求体。
typedef enum {
    VOLC_SIGN_GET = 0,
    VOLC_SIGN_POST,
} volc_sign_kind_t;

typedef struct {
    volc_sign_kind_t kind;
    const char *host;       // 例如 "ark.cn-beijing.volcengineapi.com"，必填
    const char *path;       // 例如 "/"，必填
    const char *query;      // 已按参数名升序、已 RFC3986 编码的规范查询串；可为 ""
    const char *body;       // GET 必须为 NULL 或 ""；POST 为 JSON 体（如 "{}"）
    const char *service;    // "ark" / "billing"，必填
    const char *region;     // "cn-beijing"，必填
    const char *access_key; // 必填
    const char *secret_key; // 必填
    // 以下两项决定 X-Date：x_date 非 NULL 时优先（仅测试用），否则用 now_epoch。
    const char *x_date;     // "YYYYMMDDTHHMMSSZ"；NULL 表示按 now_epoch 格式化
    int64_t     now_epoch;  // UTC 秒
} volc_sign_input_t;

typedef struct {
    char x_date[VOLC_X_DATE_LEN];
    char content_sha256[VOLC_HEX_LEN]; // 请求体的 SHA-256；GET 是空串的 SHA-256
    char canonical_sha256[VOLC_HEX_LEN]; // 规范请求的 SHA-256（测试可比对文档样例）
    char signature[VOLC_HEX_LEN];
    char signed_headers[VOLC_SIGNED_HEADERS_MAX];
    char authorization[VOLC_AUTHORIZATION_MAX];
} volc_sign_output_t;

// 计算一次签名。输入非法（空指针、字段超长、GET 带请求体、时间不可信、
// 缓冲不足）时返回 false 并清空 out。
bool volc_sign_build(const volc_sign_input_t *in, volc_sign_output_t *out);
