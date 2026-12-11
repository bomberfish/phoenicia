#include "msvc_compat.h"
/*
 * Host module: Storage (52) — Binary wire protocol
 *
 * Methods:
 *   214 = get  (key → found + body)
 *   215 = capabilities (→ {1140: false, 1141: false})
 *   216 = remove (key)
 *   217 = set  (key + body)
 *
 * Wire keys: StorageKey=405, StorageFound=406, Secure=437
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define MAX_ENTRIES 1024
#define MAX_KEY_LEN 256

typedef struct {
    char key[MAX_KEY_LEN];
    uint8_t *data;
    size_t data_len;
    int secure;
} StorageEntry;

static StorageEntry g_entries[MAX_ENTRIES];
static int g_entry_count = 0;
static const char *g_storage_path = NULL;

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_storage_lock;
static int g_lock_init = 0;
#define STORAGE_LOCK()   do { if (!g_lock_init) { InitializeCriticalSectionEx(&g_storage_lock, 0, 0); g_lock_init = 1; } EnterCriticalSection(&g_storage_lock); } while(0)
#define STORAGE_UNLOCK() LeaveCriticalSection(&g_storage_lock)
#else
#include <pthread.h>
static pthread_mutex_t g_storage_lock = PTHREAD_MUTEX_INITIALIZER;
#define STORAGE_LOCK()   pthread_mutex_lock(&g_storage_lock)
#define STORAGE_UNLOCK() pthread_mutex_unlock(&g_storage_lock)
#endif

static StorageEntry *find_entry(const char *key, size_t key_len, int secure)
{
    int i;
    for (i = 0; i < g_entry_count; i++) {
        if (g_entries[i].secure == secure &&
            strlen(g_entries[i].key) == key_len &&
            memcmp(g_entries[i].key, key, key_len) == 0)
            return &g_entries[i];
    }
    return NULL;
}

static void persist_storage(void)
{
    FILE *f;
    int i;
    if (!g_storage_path) return;
    f = fopen(g_storage_path, "wb");
    if (!f) return;

    for (i = 0; i < g_entry_count; i++) {
        uint32_t klen = (uint32_t)strlen(g_entries[i].key);
        uint32_t dlen = (uint32_t)g_entries[i].data_len;
        uint8_t sec = (uint8_t)g_entries[i].secure;
        fwrite(&sec, 1, 1, f);
        fwrite(&klen, 4, 1, f);
        fwrite(g_entries[i].key, 1, klen, f);
        fwrite(&dlen, 4, 1, f);
        if (dlen > 0)
            fwrite(g_entries[i].data, 1, dlen, f);
    }
    fclose(f);
}

static void load_storage(void)
{
    FILE *f;
    if (!g_storage_path) return;
    f = fopen(g_storage_path, "rb");
    if (!f) return;

    while (g_entry_count < MAX_ENTRIES) {
        uint8_t sec;
        uint32_t klen, dlen;
        StorageEntry *e;

        if (fread(&sec, 1, 1, f) != 1) break;
        if (fread(&klen, 4, 1, f) != 1) break;
        if (klen >= MAX_KEY_LEN) break;

        e = &g_entries[g_entry_count];
        if (fread(e->key, 1, klen, f) != klen) break;
        e->key[klen] = '\0';
        e->secure = sec;

        if (fread(&dlen, 4, 1, f) != 1) break;
        e->data_len = dlen;
        if (dlen > 0) {
            e->data = (uint8_t *)malloc(dlen);
            if (!e->data) break;
            if (fread(e->data, 1, dlen, f) != dlen) { free(e->data); break; }
        } else {
            e->data = NULL;
        }
        g_entry_count++;
    }
    fclose(f);
}

static jobject handle_capabilities(JNIEnv *env, const FrameHdr *hdr)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;

    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, 1140);
    ww_u8(&w, 1); /* false */
    ww_u16(&w, 1141);
    ww_u8(&w, 1); /* false */
    args = ww_take(&w, &args_len);

    return bridge_make_reply(env, hdr, args, args_len, NULL, 0);
}

static jobject handle_get(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *key_val, *secure_val;
    const char *key_str;
    size_t key_len;
    int secure;
    StorageEntry *entry;
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    jobject result;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    key_val = wv_obj_get(&decoded, 405);
    if (!key_val || key_val->tag != WV_STR) {
        wire_arena_free(&arena);
        return NULL;
    }
    key_str = (const char *)key_val->v.str.data;
    key_len = key_val->v.str.len;

    secure_val = wv_obj_get(&decoded, 437);
    secure = (secure_val && secure_val->tag == WV_BOOL && secure_val->v.boolean) ? 1 : 0;

    STORAGE_LOCK();
    entry = find_entry(key_str, key_len, secure);

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 406); /* StorageFound */
    ww_u8(&w, entry ? 2 : 1); /* true/false */
    args = ww_take(&w, &args_len);

    if (entry && entry->data)
        result = bridge_make_reply(env, hdr, args, args_len,
                                   entry->data, entry->data_len);
    else
        result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
    STORAGE_UNLOCK();
    free(args);
    wire_arena_free(&arena);
    return result;
}

static void handle_set_or_remove(const FrameHdr *hdr, int is_set)
{
    WireArena arena;
    Wv decoded;
    const Wv *key_val, *secure_val;
    const char *key_str;
    size_t key_len;
    int secure;
    StorageEntry *entry;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }

    key_val = wv_obj_get(&decoded, 405);
    if (!key_val || key_val->tag != WV_STR) {
        wire_arena_free(&arena);
        return;
    }
    key_str = (const char *)key_val->v.str.data;
    key_len = key_val->v.str.len;

    secure_val = wv_obj_get(&decoded, 437);
    secure = (secure_val && secure_val->tag == WV_BOOL && secure_val->v.boolean) ? 1 : 0;

    STORAGE_LOCK();
    entry = find_entry(key_str, key_len, secure);

    if (!is_set) {
        if (entry) {
            free(entry->data);
            if (entry != &g_entries[g_entry_count - 1])
                *entry = g_entries[g_entry_count - 1];
            g_entry_count--;
        }
    } else {
        if (!entry) {
            if (g_entry_count >= MAX_ENTRIES) {
                STORAGE_UNLOCK();
                wire_arena_free(&arena);
                return;
            }
            entry = &g_entries[g_entry_count++];
            if (key_len >= MAX_KEY_LEN) key_len = MAX_KEY_LEN - 1;
            memcpy(entry->key, key_str, key_len);
            entry->key[key_len] = '\0';
            entry->secure = secure;
            entry->data = NULL;
            entry->data_len = 0;
        }
        free(entry->data);
        entry->data_len = hdr->body_len;
        if (hdr->body_len > 0) {
            entry->data = (uint8_t *)malloc(hdr->body_len);
            if (entry->data)
                memcpy(entry->data, hdr->body, hdr->body_len);
            else
                entry->data_len = 0;
        } else {
            entry->data = NULL;
        }
    }

    persist_storage();
    STORAGE_UNLOCK();
    wire_arena_free(&arena);
}

static jobject storage_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;

    switch (hdr->method) {
    case 214: return handle_get(env, hdr);
    case 215: return handle_capabilities(env, hdr);
    case 216: handle_set_or_remove(hdr, 0); return NULL;
    case 217: handle_set_or_remove(hdr, 1); return NULL;
    default:  return NULL;
    }
}

void host_storage_set_path(const char *path)
{
    g_storage_path = path;
    if (path)
        load_storage();
}

void host_storage_register(void)
{
    bridge_register_module(52, storage_handler, NULL);
}
