// tests/demo_stubs/esp_http_client.h —— 主机测试用的 esp_http_client 最小声明。
//
// 只声明 net_http.c 实际用到的字段与函数；行为由 demo_http_client_stack.c 提供。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct esp_http_client *esp_http_client_handle_t;

typedef enum {
    HTTP_EVENT_ERROR = 0,
    HTTP_EVENT_ON_CONNECTED,
    HTTP_EVENT_HEADERS_SENT,
    HTTP_EVENT_ON_HEADER,
    HTTP_EVENT_ON_DATA,
    HTTP_EVENT_ON_FINISH,
    HTTP_EVENT_DISCONNECTED,
} esp_http_client_event_id_t;

typedef struct esp_http_client_event {
    esp_http_client_event_id_t event_id;
    esp_http_client_handle_t   client;
    void                      *data;
    int                        data_len;
    char                      *header_key;
    char                      *header_value;
    void                      *user_data;
} esp_http_client_event_t;

typedef esp_err_t (*http_event_handle_cb)(esp_http_client_event_t *evt);

// net_http.c 只用到 GET / POST 两个值；枚举形状与 esp-idf 保持一致。
typedef enum {
    HTTP_METHOD_GET = 0,
    HTTP_METHOD_POST = 1,
} esp_http_client_method_t;

typedef struct {
    const char *url;
    esp_http_client_method_t method;
    int         timeout_ms;
    esp_err_t (*crt_bundle_attach)(void *conf);
    int         buffer_size;
    int         buffer_size_tx;
    bool        keep_alive_enable;
    http_event_handle_cb event_handler;
    void        *user_data;
} esp_http_client_config_t;

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
void                     esp_http_client_cleanup(esp_http_client_handle_t client);
esp_err_t                esp_http_client_set_header(esp_http_client_handle_t client,
                                                    const char *key, const char *value);
esp_err_t                esp_http_client_open(esp_http_client_handle_t client, int write_len);
int                      esp_http_client_write(esp_http_client_handle_t client,
                                                const char *buffer, int len);
int64_t                  esp_http_client_fetch_headers(esp_http_client_handle_t client);
int                      esp_http_client_get_status_code(esp_http_client_handle_t client);
int                      esp_http_client_read(esp_http_client_handle_t client, char *buffer,
                                              int len);
esp_err_t                esp_http_client_close(esp_http_client_handle_t client);
