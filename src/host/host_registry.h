#ifndef HOST_REGISTRY_H
#define HOST_REGISTRY_H

#include "host_common.h"

/* Initialize all host modules and register handlers */
void host_registry_init(host_event_callback_t event_cb);

/* Shutdown all host modules */
void host_registry_shutdown(void);

/* Dispatch a bridge.invoke call to the appropriate module handler.
 * Returns 0 on success, -1 if module not found. */
int host_registry_dispatch(
    int module_id,
    int method_id,
    const char *args_json,
    const uint8_t *body,
    size_t body_len,
    char **result_json,
    uint8_t **result_body,
    size_t *result_body_len
);

/* Individual module handlers (declared here, defined in respective .c files) */
int host_access_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_access_signin_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_networking_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_websocket_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_database_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_storage_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_deviceinfo_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_crypto_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_timing_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_appstate_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_strings_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_uimanager_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_stub_handler(int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);
int host_stub_handler_ex(int module_id, int method_id, const char *args_json, const uint8_t *body, size_t body_len, char **result_json, uint8_t **result_body, size_t *result_body_len);

/* Module init/shutdown for modules that need it */
void host_networking_init(void);
void host_networking_shutdown(void);
void host_websocket_init(void);
void host_websocket_shutdown(void);
void host_database_init(void);
void host_database_shutdown(void);
void host_storage_init(void);
void host_storage_shutdown(void);
void host_crypto_init(void);
void host_crypto_shutdown(void);
void host_timing_init(void);
void host_timing_shutdown(void);

#endif /* HOST_REGISTRY_H */
