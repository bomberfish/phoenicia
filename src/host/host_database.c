/*
 * Host module: Database (22)
 * Simple file-backed key-value store for Discord caching.
 * Uses flat binary files in app local storage.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#ifdef _WIN32
#include <shlobj.h>
#endif

/* Method IDs */
#define DB_OPEN          379
#define DB_GET           380
#define DB_SCAN          381
#define DB_WRITE         382
#define DB_CLEAR         383
#define DB_USAGE         384
#define DB_COMPACT       385
#define DB_OPTIMIZE      386
#define DB_CLOSE         387
#define DB_DESTROY       388
#define DB_LIST          389
#define DB_GET_MANY      2838
#define DB_OPEN_READONLY 2950

#define MAX_DATABASES 16
#define MAX_KV_ENTRIES 4096

typedef struct {
    char key[256];
    uint8_t *value;
    size_t value_len;
} kv_entry_t;

typedef struct {
    int db_id;
    int active;
    int readonly;
    char name[128];
    char path[MAX_PATH];
    kv_entry_t *entries;
    int entry_count;
    int entry_cap;
    CRITICAL_SECTION lock;
} database_t;

static database_t s_dbs[MAX_DATABASES];
static CRITICAL_SECTION s_db_lock;
static int s_next_db_id = 1;
static char s_db_base_path[MAX_PATH] = {0};

static void ensure_base_path(void)
{
    if (s_db_base_path[0]) return;
#ifdef _WIN32
    {
        char app_data[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, app_data))) {
            snprintf(s_db_base_path, sizeof(s_db_base_path),
                     "%s\\WPDiscord\\db", app_data);
        } else {
            strncpy(s_db_base_path, ".\\db", sizeof(s_db_base_path));
        }
        CreateDirectoryA(s_db_base_path, NULL);
    }
#else
    strncpy(s_db_base_path, "./db", sizeof(s_db_base_path));
#endif
}

void host_database_init(void)
{
    InitializeCriticalSection(&s_db_lock);
    memset(s_dbs, 0, sizeof(s_dbs));
    ensure_base_path();
}

void host_database_shutdown(void)
{
    int i, j;
    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active) {
            for (j = 0; j < s_dbs[i].entry_count; j++)
                free(s_dbs[i].entries[j].value);
            free(s_dbs[i].entries);
            DeleteCriticalSection(&s_dbs[i].lock);
            s_dbs[i].active = 0;
        }
    }
    DeleteCriticalSection(&s_db_lock);
}

static database_t *find_db(int db_id)
{
    int i;
    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active && s_dbs[i].db_id == db_id)
            return &s_dbs[i];
    }
    return NULL;
}

static database_t *open_database(const char *name, int readonly)
{
    int i;
    database_t *db;

    /* Check if already open */
    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active && strcmp(s_dbs[i].name, name) == 0)
            return &s_dbs[i];
    }

    /* Allocate new slot */
    for (i = 0; i < MAX_DATABASES; i++) {
        if (!s_dbs[i].active) {
            db = &s_dbs[i];
            memset(db, 0, sizeof(*db));
            db->active = 1;
            db->db_id = s_next_db_id++;
            db->readonly = readonly;
            strncpy(db->name, name, sizeof(db->name) - 1);
            snprintf(db->path, sizeof(db->path), "%s\\%s.kvdb", s_db_base_path, name);
            db->entry_cap = 256;
            db->entries = (kv_entry_t *)calloc(db->entry_cap, sizeof(kv_entry_t));
            db->entry_count = 0;
            InitializeCriticalSection(&db->lock);

            /* Try to load existing data from disk */
            {
                FILE *f = fopen(db->path, "rb");
                if (f) {
                    uint32_t count = 0;
                    uint32_t j;
                    if (fread(&count, 4, 1, f) == 1 && count <= MAX_KV_ENTRIES) {
                        for (j = 0; j < count; j++) {
                            uint16_t key_len = 0;
                            uint32_t val_len = 0;
                            if (fread(&key_len, 2, 1, f) != 1) break;
                            if (key_len >= 256) break;
                            if (db->entry_count >= db->entry_cap) {
                                db->entry_cap *= 2;
                                db->entries = (kv_entry_t *)realloc(
                                    db->entries, db->entry_cap * sizeof(kv_entry_t));
                            }
                            {
                                kv_entry_t *e = &db->entries[db->entry_count];
                                memset(e, 0, sizeof(*e));
                                if (fread(e->key, 1, key_len, f) != key_len) break;
                                e->key[key_len] = '\0';
                                if (fread(&val_len, 4, 1, f) != 1) break;
                                if (val_len > 16 * 1024 * 1024) break;
                                e->value = (uint8_t *)malloc(val_len);
                                e->value_len = val_len;
                                if (fread(e->value, 1, val_len, f) != val_len) {
                                    free(e->value);
                                    e->value = NULL;
                                    break;
                                }
                                db->entry_count++;
                            }
                        }
                    }
                    fclose(f);
                }
            }
            return db;
        }
    }
    return NULL;
}

static void flush_database(database_t *db)
{
    FILE *f;
    int i;
    uint32_t count;

    if (db->readonly) return;
    f = fopen(db->path, "wb");
    if (!f) return;

    count = (uint32_t)db->entry_count;
    fwrite(&count, 4, 1, f);
    for (i = 0; i < db->entry_count; i++) {
        kv_entry_t *e = &db->entries[i];
        uint16_t key_len = (uint16_t)strlen(e->key);
        uint32_t val_len = (uint32_t)e->value_len;
        fwrite(&key_len, 2, 1, f);
        fwrite(e->key, 1, key_len, f);
        fwrite(&val_len, 4, 1, f);
        fwrite(e->value, 1, val_len, f);
    }
    fclose(f);
}

static kv_entry_t *db_find_entry(database_t *db, const char *key)
{
    int i;
    for (i = 0; i < db->entry_count; i++) {
        if (strcmp(db->entries[i].key, key) == 0)
            return &db->entries[i];
    }
    return NULL;
}

int host_database_handler(int method_id, const char *args_json,
                          const uint8_t *body, size_t body_len,
                          char **result_json, uint8_t **result_body,
                          size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case DB_OPEN:
    case DB_OPEN_READONLY: {
        char *name = json_get_string(args_json, "name");
        database_t *db;
        int readonly = (method_id == DB_OPEN_READONLY);

        HOST_LOG("Database.open name=%s readonly=%d", name ? name : "(null)", readonly);

        if (!name) {
            *result_json = json_result("{\"error\":\"missing_name\"}");
            return -1;
        }

        EnterCriticalSection(&s_db_lock);
        db = open_database(name, readonly);
        LeaveCriticalSection(&s_db_lock);
        free(name);

        if (!db) {
            *result_json = json_result("{\"error\":\"too_many_databases\"}");
            return -1;
        }
        *result_json = json_result("{\"dbId\":%d}", db->db_id);
        return 0;
    }
    case DB_GET:
    case DB_GET_MANY: {
        int db_id = json_get_int(args_json, "dbId", -1);
        char *key = json_get_string(args_json, "key");
        database_t *db;

        HOST_LOG("Database.get db=%d key=%s", db_id, key ? key : "(null)");

        db = find_db(db_id);
        if (!db || !key) {
            free(key);
            *result_json = json_result("{\"found\":false}");
            return 0;
        }

        EnterCriticalSection(&db->lock);
        {
            kv_entry_t *entry = db_find_entry(db, key);
            if (entry && entry->value) {
                *result_json = json_result("{\"found\":true,\"length\":%u}",
                    (unsigned)entry->value_len);
                *result_body = (uint8_t *)malloc(entry->value_len);
                memcpy(*result_body, entry->value, entry->value_len);
                *result_body_len = entry->value_len;
            } else {
                *result_json = json_result("{\"found\":false}");
            }
        }
        LeaveCriticalSection(&db->lock);
        free(key);
        return 0;
    }
    case DB_WRITE: {
        int db_id = json_get_int(args_json, "dbId", -1);
        char *key = json_get_string(args_json, "key");
        database_t *db;

        HOST_LOG("Database.write db=%d key=%s len=%zu", db_id,
                 key ? key : "(null)", body_len);

        db = find_db(db_id);
        if (!db || !key || db->readonly) {
            free(key);
            *result_json = json_result("{\"ok\":false,\"error\":\"invalid\"}");
            return -1;
        }

        EnterCriticalSection(&db->lock);
        {
            kv_entry_t *entry = db_find_entry(db, key);
            if (entry) {
                free(entry->value);
            } else {
                if (db->entry_count >= db->entry_cap) {
                    db->entry_cap *= 2;
                    db->entries = (kv_entry_t *)realloc(
                        db->entries, db->entry_cap * sizeof(kv_entry_t));
                }
                entry = &db->entries[db->entry_count++];
                memset(entry, 0, sizeof(*entry));
                strncpy(entry->key, key, sizeof(entry->key) - 1);
            }
            if (body && body_len > 0) {
                entry->value = (uint8_t *)malloc(body_len);
                memcpy(entry->value, body, body_len);
                entry->value_len = body_len;
            } else {
                entry->value = NULL;
                entry->value_len = 0;
            }
            flush_database(db);
        }
        LeaveCriticalSection(&db->lock);
        free(key);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case DB_SCAN: {
        int db_id = json_get_int(args_json, "dbId", -1);
        char *prefix = json_get_string(args_json, "prefix");
        int limit = json_get_int(args_json, "limit", 100);
        database_t *db;
        char *buf;
        int buf_len, buf_cap, count, i;
        size_t plen;

        HOST_LOG("Database.scan db=%d prefix=%s", db_id,
                 prefix ? prefix : "(null)");

        db = find_db(db_id);
        if (!db) {
            free(prefix);
            *result_json = json_result("{\"keys\":[]}");
            return 0;
        }

        plen = prefix ? strlen(prefix) : 0;
        buf_cap = 4096;
        buf = (char *)malloc(buf_cap);
        buf_len = snprintf(buf, buf_cap, "{\"keys\":[");
        count = 0;

        EnterCriticalSection(&db->lock);
        for (i = 0; i < db->entry_count && count < limit; i++) {
            if (!prefix || strncmp(db->entries[i].key, prefix, plen) == 0) {
                if (count > 0) {
                    buf[buf_len++] = ',';
                }
                buf_len += snprintf(buf + buf_len, buf_cap - buf_len,
                    "\"%s\"", db->entries[i].key);
                if (buf_len > buf_cap - 512) {
                    buf_cap *= 2;
                    buf = (char *)realloc(buf, buf_cap);
                }
                count++;
            }
        }
        LeaveCriticalSection(&db->lock);

        buf_len += snprintf(buf + buf_len, buf_cap - buf_len, "]}");
        free(prefix);

        *result_json = buf;
        return 0;
    }
    case DB_CLEAR: {
        int db_id = json_get_int(args_json, "dbId", -1);
        database_t *db = find_db(db_id);
        HOST_LOG("Database.clear db=%d", db_id);
        if (db && !db->readonly) {
            int i;
            EnterCriticalSection(&db->lock);
            for (i = 0; i < db->entry_count; i++)
                free(db->entries[i].value);
            db->entry_count = 0;
            flush_database(db);
            LeaveCriticalSection(&db->lock);
        }
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case DB_USAGE: {
        int db_id = json_get_int(args_json, "dbId", -1);
        database_t *db = find_db(db_id);
        size_t total = 0;
        if (db) {
            int i;
            EnterCriticalSection(&db->lock);
            for (i = 0; i < db->entry_count; i++)
                total += db->entries[i].value_len + strlen(db->entries[i].key);
            LeaveCriticalSection(&db->lock);
        }
        *result_json = json_result("{\"bytes\":%u,\"entries\":%d}",
            (unsigned)total, db ? db->entry_count : 0);
        return 0;
    }
    case DB_COMPACT:
    case DB_OPTIMIZE: {
        HOST_LOG("Database.compact/optimize (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case DB_CLOSE: {
        int db_id = json_get_int(args_json, "dbId", -1);
        database_t *db;
        int i;
        HOST_LOG("Database.close db=%d", db_id);
        EnterCriticalSection(&s_db_lock);
        db = find_db(db_id);
        if (db) {
            EnterCriticalSection(&db->lock);
            flush_database(db);
            for (i = 0; i < db->entry_count; i++)
                free(db->entries[i].value);
            free(db->entries);
            LeaveCriticalSection(&db->lock);
            DeleteCriticalSection(&db->lock);
            db->active = 0;
        }
        LeaveCriticalSection(&s_db_lock);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case DB_DESTROY: {
        int db_id = json_get_int(args_json, "dbId", -1);
        database_t *db;
        HOST_LOG("Database.destroy db=%d", db_id);
        EnterCriticalSection(&s_db_lock);
        db = find_db(db_id);
        if (db) {
            int i;
            EnterCriticalSection(&db->lock);
            for (i = 0; i < db->entry_count; i++)
                free(db->entries[i].value);
            free(db->entries);
            DeleteFileA(db->path);
            LeaveCriticalSection(&db->lock);
            DeleteCriticalSection(&db->lock);
            db->active = 0;
        }
        LeaveCriticalSection(&s_db_lock);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case DB_LIST: {
        char *buf;
        int buf_len, buf_cap, i, count;
        HOST_LOG("Database.list");
        buf_cap = 2048;
        buf = (char *)malloc(buf_cap);
        buf_len = snprintf(buf, buf_cap, "{\"databases\":[");
        count = 0;
        EnterCriticalSection(&s_db_lock);
        for (i = 0; i < MAX_DATABASES; i++) {
            if (s_dbs[i].active) {
                if (count > 0) buf[buf_len++] = ',';
                buf_len += snprintf(buf + buf_len, buf_cap - buf_len,
                    "\"%s\"", s_dbs[i].name);
                count++;
            }
        }
        LeaveCriticalSection(&s_db_lock);
        buf_len += snprintf(buf + buf_len, buf_cap - buf_len, "]}");
        *result_json = buf;
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":22,\"method\":%d}",
            method_id);
        return -1;
    }
}
