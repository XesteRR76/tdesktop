#ifndef VLESS_CORE_H
#define VLESS_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t vless_engine_t;
typedef uint64_t vless_conn_t;

enum {
    VLESS_OK = 0,
    VLESS_ERR_INVALID_ARG = -1,
    VLESS_ERR_NOT_INITIALIZED = -2,
    VLESS_ERR_INVALID_HANDLE = -3,
    VLESS_ERR_CONFIG = -4,
    VLESS_ERR_CONNECT = -5,
    VLESS_ERR_TIMEOUT = -6,
    VLESS_ERR_EOF = -7,
    VLESS_ERR_WOULD_BLOCK = -8,
    VLESS_ERR_CANCELLED = -9,
    VLESS_ERR_CLOSED = -10,
    VLESS_ERR_INTERNAL = -11,
    VLESS_ERR_BUFFER_TOO_SMALL = -12
};

enum {
    VLESS_EVENT_CONNECTED = 1u << 0,
    VLESS_EVENT_READABLE  = 1u << 1,
    VLESS_EVENT_WRITABLE  = 1u << 2,
    VLESS_EVENT_EOF       = 1u << 3,
    VLESS_EVENT_ERROR     = 1u << 4
};

enum {
    VLESS_SHUT_RD = 0,
    VLESS_SHUT_WR = 1,
    VLESS_SHUT_RDWR = 2
};

typedef void (*vless_event_cb)(vless_conn_t conn, uint32_t events, uintptr_t user_data);

int32_t vless_core_init(void);
vless_engine_t vless_core_create(void);

int32_t vless_core_validate_config(
    const char* config_input,
    char* out_normalized_json,
    int32_t out_json_cap,
    char* out_err,
    int32_t out_err_cap);

int32_t vless_core_parse_link(
    const char* input,
    char* out_json,
    int32_t out_json_cap,
    char* out_err,
    int32_t out_err_cap);

int32_t vless_core_build_link(
    const char* profile_json,
    char* out_link,
    int32_t out_link_cap,
    char* out_err,
    int32_t out_err_cap);

int32_t vless_core_apply_config(vless_engine_t engine, const char* config_input);
int32_t vless_core_set_dns_servers(const char* csv_servers);

vless_conn_t vless_core_connect(
    vless_engine_t engine,
    const char* target_host,
    uint16_t target_port,
    const char* override_config,
    uint32_t timeout_ms);

int32_t vless_core_set_event_callback(
    vless_conn_t conn,
    vless_event_cb cb,
    uintptr_t user_data);

int32_t vless_core_read(
    vless_conn_t conn,
    uint8_t* buf,
    int32_t cap,
    uint32_t timeout_ms);

int32_t vless_core_write(
    vless_conn_t conn,
    const uint8_t* data,
    int32_t len,
    uint32_t timeout_ms);

int32_t vless_core_shutdown(vless_conn_t conn, int32_t how);
int32_t vless_core_close(vless_conn_t conn);
int32_t vless_core_destroy(vless_engine_t engine);

int32_t vless_core_probe(
    vless_engine_t engine,
    const char* config_input,
    const char* target_host,
    uint16_t target_port,
    uint32_t timeout_ms,
    char* out_report_json,
    int32_t out_cap);

int32_t vless_core_get_stats(vless_engine_t engine, char* out_json, int32_t out_cap);
int32_t vless_core_get_logs(char* out_buf, int32_t out_cap);
int32_t vless_core_get_last_error(uint64_t handle, char* out_buf, int32_t out_cap);
const char* vless_core_get_version(void);

#ifdef __cplusplus
}
#endif

#endif /* VLESS_CORE_H */
