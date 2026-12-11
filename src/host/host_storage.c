/*
 * Host module: Storage (52)
 * Simple key-value persistent storage backed by a JSON file.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#define STORAGE_GET             214
#define STORAGE_SET             217
#define STORAGE_REMOVE          216
#define STORAGE_PRODUCTION      215
#define STORAGE_CLEAR_PROD      213

#define MAX_STORAGE_ENTRIES     512
#define MAX_KEY_LEN             256
#define MAX_VALUE_LEN           4096
#define STORAGE_FILE_PATH       "discord_storage.json"

typedef struct {
    char key[MAX_KEY_LEN];
    char value[MAX_VALUE_LEN];
} storage_entry_t;

static storage_entry_t s_entries[MAX_STORAGE_ENTRIES];
static int s_entry_count = 0;
static int s_initialized = 0;
static CRITICAL_SECTION s_storage_lock;

static int find_entry(const char *key)
{
    int i;
    for (i = 0; i < s_entry_count; i++) {
        if (strcmp(s_entries[i].key, key) == 0)
            return i;
    }
    return -1;
}

static void storage_load(void)
{
    FILE *f;
    char line[MAX_KEY_LEN + MAX_VALUE_LEN + 32];

    f = fopen(STORAGE_FILE_PATH, "r");
    if (!f) return;

    s_entry_count = 0;
    while (fgets(line, sizeof(line), f) && s_entry_count < MAX_STORAGE_ENTRIES) {
        char *k = json_get_string(line, "k");
        char *v = json_get_string(line, "v");
        if (k && v) {
            strncpy(s_entries[s_entry_count].key, k, MAX_KEY_LEN - 1);
            s_entries[s_entry_count].key[MAX_KEY_LEN - 1] = '\0';
            strncpy(s_entries[s_entry_count].value, v, MAX_VALUE_LEN - 1);
            s_entries[s_entry_count].value[MAX_VALUE_LEN - 1] = '\0';
            s_entry_count++;
        }
        free(k);
        free(v);
    }
    fclose(f);
}

static void storage_save(void)
{
    FILE *f;
    int i;

    f = fopen(STORAGE_FILE_PATH, "w");
    if (!f) return;

    for (i = 0; i < s_entry_count; i++) {
        fprintf(f, "{\"k\":\"%s\",\"v\":\"%s\"}\n",
                s_entries[i].key, s_entries[i].value);
    }
    fclose(f);
}

void host_storage_init(void)
{
    if (s_initialized) return;
    InitializeCriticalSectionEx(&s_storage_lock, 0, 0);
    storage_load();
    s_initialized = 1;
}

void host_storage_shutdown(void)
{
    if (!s_initialized) return;
    EnterCriticalSection(&s_storage_lock);
    storage_save();
    LeaveCriticalSection(&s_storage_lock);
    DeleteCriticalSection(&s_storage_lock);
    s_initialized = 0;
}

int host_storage_handler(int method_id, const char *args_json,
                         const uint8_t *body, size_t body_len,
                         char **result_json, uint8_t **result_body,
                         size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case STORAGE_GET: {
        char *key = json_get_string(args_json, "key");
        int idx;
        HOST_LOG("Storage.get key=%s", key ? key : "(null)");
        if (!key) {
            *result_json = json_result("{\"error\":\"missing_key\"}");
            return -1;
        }
        EnterCriticalSection(&s_storage_lock);
        idx = find_entry(key);
        if (idx >= 0)
            *result_json = json_result("{\"value\":\"%s\"}", s_entries[idx].value);
        else
            *result_json = json_result("{\"value\":null}");
        LeaveCriticalSection(&s_storage_lock);
        free(key);
        return 0;
    }
    case STORAGE_SET: {
        char *key = json_get_string(args_json, "key");
        char *value = json_get_string(args_json, "value");
        int idx;
        HOST_LOG("Storage.set key=%s", key ? key : "(null)");
        if (!key) {
            free(value);
            *result_json = json_result("{\"error\":\"missing_key\"}");
            return -1;
        }
        EnterCriticalSection(&s_storage_lock);
        idx = find_entry(key);
        if (idx >= 0) {
            strncpy(s_entries[idx].value, value ? value : "", MAX_VALUE_LEN - 1);
            s_entries[idx].value[MAX_VALUE_LEN - 1] = '\0';
        } else if (s_entry_count < MAX_STORAGE_ENTRIES) {
            strncpy(s_entries[s_entry_count].key, key, MAX_KEY_LEN - 1);
            s_entries[s_entry_count].key[MAX_KEY_LEN - 1] = '\0';
            strncpy(s_entries[s_entry_count].value, value ? value : "", MAX_VALUE_LEN - 1);
            s_entries[s_entry_count].value[MAX_VALUE_LEN - 1] = '\0';
            s_entry_count++;
        }
        storage_save();
        LeaveCriticalSection(&s_storage_lock);
        free(key);
        free(value);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case STORAGE_REMOVE: {
        char *key = json_get_string(args_json, "key");
        int idx;
        HOST_LOG("Storage.remove key=%s", key ? key : "(null)");
        if (!key) {
            *result_json = json_result("{\"error\":\"missing_key\"}");
            return -1;
        }
        EnterCriticalSection(&s_storage_lock);
        idx = find_entry(key);
        if (idx >= 0) {
            s_entries[idx] = s_entries[s_entry_count - 1];
            s_entry_count--;
            storage_save();
        }
        LeaveCriticalSection(&s_storage_lock);
        free(key);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case STORAGE_PRODUCTION:
        *result_json = json_result("{\"namespace\":\"production\"}");
        return 0;
    case STORAGE_CLEAR_PROD:
        HOST_LOG("Storage.clearProduction");
        EnterCriticalSection(&s_storage_lock);
        s_entry_count = 0;
        storage_save();
        LeaveCriticalSection(&s_storage_lock);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":52,\"method\":%d}",
            method_id);
        return -1;
    }
}
