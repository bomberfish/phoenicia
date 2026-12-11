/*
 * Host module: Storage (52)
 * Simple persistent key-value storage (like Android SharedPreferences).
 * Backed by a JSON file in local app data.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#ifdef _WIN32
#include <shlobj.h>
#endif

/* Method IDs */
#define STORAGE_CLEAR_PRODUCTION 213
#define STORAGE_GET              214
#define STORAGE_PRODUCTION       215
#define STORAGE_REMOVE           216
#define STORAGE_SET              217

#define MAX_STORAGE_ENTRIES 512

typedef struct {
    char key[256];
    char *value;
} storage_entry_t;

static storage_entry_t s_entries[MAX_STORAGE_ENTRIES];
static int s_entry_count = 0;
static CRITICAL_SECTION s_storage_lock;
static char s_storage_path[MAX_PATH] = {0};

static void storage_ensure_path(void)
{
    if (s_storage_path[0]) return;
#ifdef _WIN32
    {
        char app_data[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, app_data))) {
            snprintf(s_storage_path, sizeof(s_storage_path),
                     "%s\\WPDiscord\\storage.json", app_data);
            /* Ensure directory exists */
            {
                char dir[MAX_PATH];
                snprintf(dir, sizeof(dir), "%s\\WPDiscord", app_data);
                CreateDirectoryA(dir, NULL);
            }
        } else {
            strncpy(s_storage_path, ".\\storage.json", sizeof(s_storage_path));
        }
    }
#else
    strncpy(s_storage_path, "./storage.json", sizeof(s_storage_path));
#endif
}

static void storage_load(void)
{
    FILE *f;
    char *buf;
    long len;
    const char *p;

    f = fopen(s_storage_path, "rb");
    if (!f) return;

    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 2 || len > 4 * 1024 * 1024) { fclose(f); return; }

    buf = (char *)malloc(len + 1);
    if (fread(buf, 1, len, f) != (size_t)len) { free(buf); fclose(f); return; }
    buf[len] = '\0';
    fclose(f);

    /* Minimal JSON object parser: {"key":"value","key2":"value2",...} */
    p = buf;
    while (*p && *p != '{') p++;
    if (*p == '{') p++;

    while (*p && s_entry_count < MAX_STORAGE_ENTRIES) {
        const char *key_start, *key_end, *val_start, *val_end;

        while (*p && *p != '"') { if (*p == '}') goto done; p++; }
        if (*p != '"') break;
        key_start = ++p;
        while (*p && *p != '"') { if (*p == '\\') p++; p++; }
        key_end = p;
        if (*p == '"') p++;

        while (*p && *p != ':') p++;
        if (*p == ':') p++;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;

        if (*p == '"') {
            size_t klen, vlen;
            val_start = ++p;
            while (*p && *p != '"') { if (*p == '\\') p++; p++; }
            val_end = p;
            if (*p == '"') p++;

            klen = (size_t)(key_end - key_start);
            vlen = (size_t)(val_end - val_start);
            if (klen < 256) {
                storage_entry_t *e = &s_entries[s_entry_count++];
                memcpy(e->key, key_start, klen);
                e->key[klen] = '\0';
                e->value = (char *)malloc(vlen + 1);
                memcpy(e->value, val_start, vlen);
                e->value[vlen] = '\0';
            }
        } else {
            /* Skip non-string values (null, number, bool) */
            while (*p && *p != ',' && *p != '}') p++;
        }
        if (*p == ',') p++;
    }
done:
    free(buf);
}

static void storage_save(void)
{
    FILE *f;
    int i;

    f = fopen(s_storage_path, "wb");
    if (!f) return;

    fputc('{', f);
    for (i = 0; i < s_entry_count; i++) {
        if (i > 0) fputc(',', f);
        fprintf(f, "\"%s\":\"%s\"", s_entries[i].key,
                s_entries[i].value ? s_entries[i].value : "");
    }
    fputc('}', f);
    fclose(f);
}

static storage_entry_t *storage_find(const char *key)
{
    int i;
    for (i = 0; i < s_entry_count; i++) {
        if (strcmp(s_entries[i].key, key) == 0)
            return &s_entries[i];
    }
    return NULL;
}

void host_storage_init(void)
{
    InitializeCriticalSection(&s_storage_lock);
    memset(s_entries, 0, sizeof(s_entries));
    s_entry_count = 0;
    storage_ensure_path();
    storage_load();
}

void host_storage_shutdown(void)
{
    int i;
    EnterCriticalSection(&s_storage_lock);
    storage_save();
    for (i = 0; i < s_entry_count; i++)
        free(s_entries[i].value);
    s_entry_count = 0;
    LeaveCriticalSection(&s_storage_lock);
    DeleteCriticalSection(&s_storage_lock);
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
        HOST_LOG("Storage.get key=%s", key ? key : "(null)");
        if (key) {
            storage_entry_t *e;
            EnterCriticalSection(&s_storage_lock);
            e = storage_find(key);
            if (e && e->value) {
                *result_json = json_result("{\"value\":\"%s\"}", e->value);
            } else {
                *result_json = json_result("{\"value\":null}");
            }
            LeaveCriticalSection(&s_storage_lock);
            free(key);
        } else {
            *result_json = json_result("{\"value\":null}");
        }
        return 0;
    }
    case STORAGE_SET: {
        char *key = json_get_string(args_json, "key");
        char *value = json_get_string(args_json, "value");
        HOST_LOG("Storage.set key=%s", key ? key : "(null)");
        if (key) {
            storage_entry_t *e;
            EnterCriticalSection(&s_storage_lock);
            e = storage_find(key);
            if (e) {
                free(e->value);
                e->value = value ? _strdup(value) : NULL;
            } else if (s_entry_count < MAX_STORAGE_ENTRIES) {
                e = &s_entries[s_entry_count++];
                strncpy(e->key, key, sizeof(e->key) - 1);
                e->value = value ? _strdup(value) : NULL;
            }
            storage_save();
            LeaveCriticalSection(&s_storage_lock);
        }
        free(key);
        free(value);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case STORAGE_REMOVE: {
        char *key = json_get_string(args_json, "key");
        HOST_LOG("Storage.remove key=%s", key ? key : "(null)");
        if (key) {
            int i;
            EnterCriticalSection(&s_storage_lock);
            for (i = 0; i < s_entry_count; i++) {
                if (strcmp(s_entries[i].key, key) == 0) {
                    free(s_entries[i].value);
                    memmove(&s_entries[i], &s_entries[i+1],
                            (s_entry_count - i - 1) * sizeof(storage_entry_t));
                    s_entry_count--;
                    break;
                }
            }
            storage_save();
            LeaveCriticalSection(&s_storage_lock);
        }
        free(key);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case STORAGE_PRODUCTION: {
        HOST_LOG("Storage.production");
        *result_json = json_result("{\"production\":true}");
        return 0;
    }
    case STORAGE_CLEAR_PRODUCTION: {
        HOST_LOG("Storage.clearProduction");
        EnterCriticalSection(&s_storage_lock);
        {
            int i;
            for (i = 0; i < s_entry_count; i++)
                free(s_entries[i].value);
            s_entry_count = 0;
            storage_save();
        }
        LeaveCriticalSection(&s_storage_lock);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":52,\"method\":%d}",
            method_id);
        return -1;
    }
}
