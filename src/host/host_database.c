#include "msvc_compat.h"
/*
 * Host module: Database (22)
 * File-backed key-value store using binary wire protocol.
 *
 * Wire prop keys (from phoenix-qt guest_store.cc):
 *   kName=394, kHandle=400, kKey=405, kFound=406, kPrefix=407,
 *   kCount=409, kOk=410, kUsed=411, kError=403, kKeys=2796, kLimit=1632
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#if WINAPI_FAMILY != WINAPI_FAMILY_PHONE_APP
#include <shlobj.h>
#endif
#else
#include <pthread.h>
#include <sys/stat.h>
#endif

/* Wire prop keys */
#define K_NAME    394
#define K_HANDLE  400
#define K_ERROR   403
#define K_KEY     405
#define K_FOUND   406
#define K_PREFIX  407
#define K_COUNT   409
#define K_OK      410
#define K_USED    411
#define K_KEYS    2796
#define K_LIMIT   1632

#define MAX_DATABASES  16
#define MAX_KV_ENTRIES 4096
#define PATH_MAX_LEN   512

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
    char path[PATH_MAX_LEN];
    kv_entry_t *entries;
    int entry_count;
    int entry_cap;
#ifdef _WIN32
    CRITICAL_SECTION lock;
#else
    pthread_mutex_t lock;
#endif
} database_t;

static database_t s_dbs[MAX_DATABASES];
static int s_next_db_id = 1;
static char s_db_base_path[PATH_MAX_LEN] = {0};

#ifdef _WIN32
static CRITICAL_SECTION s_db_lock;
static int s_lock_init = 0;
#define DB_GLOCK()   do { if (!s_lock_init) { InitializeCriticalSectionEx(&s_db_lock, 0, 0); s_lock_init = 1; } EnterCriticalSection(&s_db_lock); } while(0)
#define DB_GUNLOCK() LeaveCriticalSection(&s_db_lock)
#define DB_LOCK(d)   EnterCriticalSection(&(d)->lock)
#define DB_UNLOCK(d) LeaveCriticalSection(&(d)->lock)
#define DB_LOCK_INIT(d) InitializeCriticalSectionEx(&(d)->lock, 0, 0)
#define DB_LOCK_DESTROY(d) DeleteCriticalSection(&(d)->lock)
#else
static pthread_mutex_t s_db_lock = PTHREAD_MUTEX_INITIALIZER;
#define DB_GLOCK()   pthread_mutex_lock(&s_db_lock)
#define DB_GUNLOCK() pthread_mutex_unlock(&s_db_lock)
#define DB_LOCK(d)   pthread_mutex_lock(&(d)->lock)
#define DB_UNLOCK(d) pthread_mutex_unlock(&(d)->lock)
#define DB_LOCK_INIT(d) pthread_mutex_init(&(d)->lock, NULL)
#define DB_LOCK_DESTROY(d) pthread_mutex_destroy(&(d)->lock)
#endif

void host_database_set_base_path(const char *path)
{
    if (path) {
        snprintf(s_db_base_path, sizeof(s_db_base_path), "%s\\db", path);
#ifdef _WIN32
        CreateDirectoryA(s_db_base_path, NULL);
#endif
    }
}

static void ensure_base_path(void)
{
    if (s_db_base_path[0]) return;
#ifdef _WIN32
    {
#if WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
        strncpy(s_db_base_path, ".\\db", sizeof(s_db_base_path));
#else
        char app_data[PATH_MAX_LEN];
        if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, app_data))) {
            snprintf(s_db_base_path, sizeof(s_db_base_path),
                     "%s\\Phoenicia\\db", app_data);
        } else {
            strncpy(s_db_base_path, ".\\db", sizeof(s_db_base_path));
        }
#endif
        CreateDirectoryA(s_db_base_path, NULL);
    }
#else
    strncpy(s_db_base_path, "./db", sizeof(s_db_base_path));
    mkdir(s_db_base_path, 0755);
#endif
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

    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active && strcmp(s_dbs[i].name, name) == 0)
            return &s_dbs[i];
    }

    for (i = 0; i < MAX_DATABASES; i++) {
        if (!s_dbs[i].active) {
            db = &s_dbs[i];
            memset(db, 0, sizeof(*db));
            db->active = 1;
            db->db_id = s_next_db_id++;
            db->readonly = readonly;
            strncpy(db->name, name, sizeof(db->name) - 1);
#ifdef _WIN32
            snprintf(db->path, sizeof(db->path), "%s\\%s.kvdb", s_db_base_path, name);
#else
            snprintf(db->path, sizeof(db->path), "%s/%s.kvdb", s_db_base_path, name);
#endif
            db->entry_cap = 256;
            db->entries = (kv_entry_t *)calloc(db->entry_cap, sizeof(kv_entry_t));
            db->entry_count = 0;
            DB_LOCK_INIT(db);

            {
                FILE *f = fopen(db->path, "rb");
                if (f) {
                    uint32_t count = 0;
                    uint32_t j;
                    if (fread(&count, 4, 1, f) == 1 && count <= MAX_KV_ENTRIES) {
                        for (j = 0; j < count; j++) {
                            uint16_t key_len = 0;
                            uint32_t val_len = 0;
                            kv_entry_t *e;
                            if (fread(&key_len, 2, 1, f) != 1) break;
                            if (key_len >= 256) break;
                            if (db->entry_count >= db->entry_cap) {
                                db->entry_cap *= 2;
                                db->entries = (kv_entry_t *)realloc(
                                    db->entries, db->entry_cap * sizeof(kv_entry_t));
                            }
                            e = &db->entries[db->entry_count];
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
        if (e->value && val_len > 0)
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

static const char *wv_str_c(const Wv *v, char *buf, size_t bufsz)
{
    size_t len;
    if (!v || v->tag != WV_STR) return NULL;
    len = (size_t)v->v.str.len;
    if (len >= bufsz) len = bufsz - 1;
    memcpy(buf, v->v.str.data, len);
    buf[len] = '\0';
    return buf;
}

static jobject reply_ok(JNIEnv *env, const FrameHdr *hdr)
{
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;
    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, K_OK);
    ww_bool(&w, 1);
    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

/* ------------------------------------------------------------------ */
/* Handlers                                                           */
/* ------------------------------------------------------------------ */

static jobject handle_open(JNIEnv *env, const FrameHdr *hdr, int readonly)
{
    WireArena arena;
    Wv val;
    char name_buf[128];
    const char *name;
    database_t *db;
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    name = wv_str_c(wv_obj_get(&val, K_NAME), name_buf, sizeof(name_buf));
    if (!name) {
        wire_arena_free(&arena);
        return NULL;
    }

    DB_GLOCK();
    db = open_database(name, readonly);
    DB_GUNLOCK();
    wire_arena_free(&arena);

    if (!db) return NULL;

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, K_HANDLE);
    ww_integer(&w, db->db_id);
    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

static jobject handle_get(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh, *fk;
    int db_id;
    char key_buf[256];
    const char *key;
    database_t *db;
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    fh = wv_obj_get(&val, K_HANDLE);
    fk = wv_obj_get(&val, K_KEY);
    db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
    key = wv_str_c(fk, key_buf, sizeof(key_buf));

    db = find_db(db_id);
    if (!db || !key) {
        wire_arena_free(&arena);
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, K_FOUND);
        ww_bool(&w, 0);
        a = ww_take(&w, &al);
        r = bridge_make_reply(env, hdr, a, al, NULL, 0);
        free(a);
        return r;
    }

    DB_LOCK(db);
    {
        kv_entry_t *entry = db_find_entry(db, key);
        if (entry && entry->value) {
            ww_init(&w);
            ww_object(&w, 1);
            ww_u16(&w, K_FOUND);
            ww_bool(&w, 1);
            a = ww_take(&w, &al);
            r = bridge_make_reply(env, hdr, a, al, entry->value, entry->value_len);
            free(a);
        } else {
            ww_init(&w);
            ww_object(&w, 1);
            ww_u16(&w, K_FOUND);
            ww_bool(&w, 0);
            a = ww_take(&w, &al);
            r = bridge_make_reply(env, hdr, a, al, NULL, 0);
            free(a);
        }
    }
    DB_UNLOCK(db);
    wire_arena_free(&arena);
    return r;
}

static jobject handle_write(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh, *fk;
    int db_id;
    char key_buf[256];
    const char *key;
    database_t *db;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    fh = wv_obj_get(&val, K_HANDLE);
    fk = wv_obj_get(&val, K_KEY);
    db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
    key = wv_str_c(fk, key_buf, sizeof(key_buf));

    db = find_db(db_id);
    if (!db || !key || db->readonly) {
        wire_arena_free(&arena);
        return NULL;
    }

    DB_LOCK(db);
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
        if (hdr->body && hdr->body_len > 0) {
            entry->value = (uint8_t *)malloc(hdr->body_len);
            memcpy(entry->value, hdr->body, hdr->body_len);
            entry->value_len = hdr->body_len;
        } else {
            entry->value = NULL;
            entry->value_len = 0;
        }
        flush_database(db);
    }
    DB_UNLOCK(db);
    wire_arena_free(&arena);

    return reply_ok(env, hdr);
}

static jobject handle_scan(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh, *fp, *fl;
    int db_id, limit, count, i;
    char prefix_buf[256];
    const char *prefix;
    size_t plen;
    database_t *db;
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    fh = wv_obj_get(&val, K_HANDLE);
    fp = wv_obj_get(&val, K_PREFIX);
    fl = wv_obj_get(&val, K_LIMIT);
    db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
    prefix = wv_str_c(fp, prefix_buf, sizeof(prefix_buf));
    limit = (fl && fl->tag == WV_I32) ? fl->v.i32 : 100;

    db = find_db(db_id);
    if (!db) {
        wire_arena_free(&arena);
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, K_KEYS);
        ww_u8(&w, 7);
        ww_i32(&w, 0);
        a = ww_take(&w, &al);
        r = bridge_make_reply(env, hdr, a, al, NULL, 0);
        free(a);
        return r;
    }

    plen = prefix ? strlen(prefix) : 0;

    DB_LOCK(db);
    count = 0;
    for (i = 0; i < db->entry_count && count < limit; i++) {
        if (!prefix || strncmp(db->entries[i].key, prefix, plen) == 0)
            count++;
    }

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, K_KEYS);
    ww_u8(&w, 7);
    ww_i32(&w, count);
    count = 0;
    for (i = 0; i < db->entry_count && count < limit; i++) {
        if (!prefix || strncmp(db->entries[i].key, prefix, plen) == 0) {
            ww_string_c(&w, db->entries[i].key);
            count++;
        }
    }
    DB_UNLOCK(db);
    wire_arena_free(&arena);

    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

static jobject handle_clear(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh;
    int db_id, i;
    database_t *db;

    wire_arena_init(&arena, 1024);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) == 0) {
        fh = wv_obj_get(&val, K_HANDLE);
        db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
        db = find_db(db_id);
        if (db && !db->readonly) {
            DB_LOCK(db);
            for (i = 0; i < db->entry_count; i++)
                free(db->entries[i].value);
            db->entry_count = 0;
            flush_database(db);
            DB_UNLOCK(db);
        }
    }
    wire_arena_free(&arena);
    return reply_ok(env, hdr);
}

static jobject handle_usage(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh;
    int db_id;
    database_t *db;
    size_t total = 0;
    int entry_count = 0;
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    wire_arena_init(&arena, 1024);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) == 0) {
        fh = wv_obj_get(&val, K_HANDLE);
        db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
        db = find_db(db_id);
        if (db) {
            int i;
            DB_LOCK(db);
            for (i = 0; i < db->entry_count; i++)
                total += db->entries[i].value_len + strlen(db->entries[i].key);
            entry_count = db->entry_count;
            DB_UNLOCK(db);
        }
    }
    wire_arena_free(&arena);

    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, K_USED);
    ww_long_integer(&w, (int64_t)total);
    ww_u16(&w, K_COUNT);
    ww_integer(&w, entry_count);
    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

static jobject handle_close(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh;
    int db_id, i;
    database_t *db;

    wire_arena_init(&arena, 1024);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) == 0) {
        fh = wv_obj_get(&val, K_HANDLE);
        db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
        DB_GLOCK();
        db = find_db(db_id);
        if (db) {
            DB_LOCK(db);
            flush_database(db);
            for (i = 0; i < db->entry_count; i++)
                free(db->entries[i].value);
            free(db->entries);
            DB_UNLOCK(db);
            DB_LOCK_DESTROY(db);
            db->active = 0;
        }
        DB_GUNLOCK();
    }
    wire_arena_free(&arena);
    return reply_ok(env, hdr);
}

static jobject handle_destroy(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv val;
    const Wv *fh;
    int db_id, i;
    database_t *db;

    wire_arena_init(&arena, 1024);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &val) == 0) {
        fh = wv_obj_get(&val, K_HANDLE);
        db_id = (fh && fh->tag == WV_I32) ? fh->v.i32 : -1;
        DB_GLOCK();
        db = find_db(db_id);
        if (db) {
            DB_LOCK(db);
            for (i = 0; i < db->entry_count; i++)
                free(db->entries[i].value);
            free(db->entries);
#ifdef _WIN32
            DeleteFileA(db->path);
#else
            remove(db->path);
#endif
            DB_UNLOCK(db);
            DB_LOCK_DESTROY(db);
            db->active = 0;
        }
        DB_GUNLOCK();
    }
    wire_arena_free(&arena);
    return reply_ok(env, hdr);
}

static jobject handle_list(JNIEnv *env, const FrameHdr *hdr)
{
    int i, count;
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    DB_GLOCK();
    count = 0;
    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active) count++;
    }

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, K_KEYS);
    ww_u8(&w, 7);
    ww_i32(&w, count);
    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active)
            ww_string_c(&w, s_dbs[i].name);
    }
    DB_GUNLOCK();

    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

/* ------------------------------------------------------------------ */
/* Module handler                                                     */
/* ------------------------------------------------------------------ */

static jobject database_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    switch (hdr->method) {
    case 379:  return handle_open(env, hdr, 0);
    case 2950: return handle_open(env, hdr, 1);
    case 380:
    case 2838: return handle_get(env, hdr);
    case 381:  return handle_scan(env, hdr);
    case 382:  return handle_write(env, hdr);
    case 383:  return handle_clear(env, hdr);
    case 384:  return handle_usage(env, hdr);
    case 385:
    case 386:  return reply_ok(env, hdr);
    case 387:  return handle_close(env, hdr);
    case 388:  return handle_destroy(env, hdr);
    case 389:  return handle_list(env, hdr);
    default:   return NULL;
    }
}

void host_database_init(void)
{
    ensure_base_path();
    memset(s_dbs, 0, sizeof(s_dbs));
}

void host_database_shutdown(void)
{
    int i, j;
    for (i = 0; i < MAX_DATABASES; i++) {
        if (s_dbs[i].active) {
            for (j = 0; j < s_dbs[i].entry_count; j++)
                free(s_dbs[i].entries[j].value);
            free(s_dbs[i].entries);
            DB_LOCK_DESTROY(&s_dbs[i]);
            s_dbs[i].active = 0;
        }
    }
}

void host_database_register(void)
{
    host_database_init();
    bridge_register_module(22, database_handler, NULL);
}
