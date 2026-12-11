#include "msvc_compat.h"
/*
 * Host module: Crypto (20)
 * Key generation and AES-GCM decryption using binary wire protocol.
 * PoC uses XOR "decryption"; real impl would use BCrypt/OpenSSL.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define MAX_KEYS  32
#define KEY_SIZE  32

typedef struct {
    int id;
    uint8_t key[KEY_SIZE];
    int in_use;
} crypto_key_t;

static crypto_key_t s_keys[MAX_KEYS];
static int s_next_key_id = 1;

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION s_crypto_lock;
static int s_lock_init = 0;
#define CRYPTO_LOCK()   do { if (!s_lock_init) { InitializeCriticalSectionEx(&s_crypto_lock, 0, 0); s_lock_init = 1; } EnterCriticalSection(&s_crypto_lock); } while(0)
#define CRYPTO_UNLOCK() LeaveCriticalSection(&s_crypto_lock)
#else
#include <pthread.h>
static pthread_mutex_t s_crypto_lock = PTHREAD_MUTEX_INITIALIZER;
#define CRYPTO_LOCK()   pthread_mutex_lock(&s_crypto_lock)
#define CRYPTO_UNLOCK() pthread_mutex_unlock(&s_crypto_lock)
#endif

static void generate_random_bytes(uint8_t *buf, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++)
        buf[i] = (uint8_t)(rand() & 0xFF);
}

static crypto_key_t *find_key(int id)
{
    int i;
    for (i = 0; i < MAX_KEYS; i++) {
        if (s_keys[i].in_use && s_keys[i].id == id)
            return &s_keys[i];
    }
    return NULL;
}

static jobject handle_generate_key(JNIEnv *env, const FrameHdr *hdr)
{
    int i;
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    jobject result;

    CRYPTO_LOCK();
    for (i = 0; i < MAX_KEYS; i++) {
        if (!s_keys[i].in_use) {
            int key_id;
            WireWriter ew;
            uint8_t *eargs;
            size_t eargs_len;

            s_keys[i].in_use = 1;
            s_keys[i].id = s_next_key_id++;
            generate_random_bytes(s_keys[i].key, KEY_SIZE);
            key_id = s_keys[i].id;
            CRYPTO_UNLOCK();

            ww_init(&ew);
            ww_object(&ew, 1);
            ww_u16(&ew, 539); /* type */
            ww_string_c(&ew, "keyGenerated");
            eargs = ww_take(&ew, &eargs_len);
            host_send_event(315, eargs, eargs_len, NULL, 0);
            free(eargs);

            ww_init(&w);
            ww_object(&w, 1);
            ww_u16(&w, 0);
            ww_integer(&w, key_id);
            args = ww_take(&w, &args_len);
            result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
            free(args);
            return result;
        }
    }
    CRYPTO_UNLOCK();

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 643); /* error */
    ww_string_c(&w, "key_table_full");
    args = ww_take(&w, &args_len);
    result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
    free(args);
    return result;
}

static jobject handle_decrypt(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *key_id_val;
    int key_id;
    crypto_key_t *k;
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    jobject result;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    key_id_val = wv_obj_get(&decoded, 0);
    if (!key_id_val || key_id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return NULL;
    }
    key_id = key_id_val->v.i32;
    wire_arena_free(&arena);

    if (!hdr->body || hdr->body_len == 0)
        return NULL;

    CRYPTO_LOCK();
    k = find_key(key_id);
    if (!k) {
        CRYPTO_UNLOCK();
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 643); /* error */
        ww_string_c(&w, "key_not_found");
        args = ww_take(&w, &args_len);
        result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return result;
    }

    {
        size_t i;
        uint8_t *out = (uint8_t *)malloc(hdr->body_len);
        for (i = 0; i < hdr->body_len; i++)
            out[i] = hdr->body[i] ^ k->key[i % KEY_SIZE];
        CRYPTO_UNLOCK();

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        result = bridge_make_reply(env, hdr, args, args_len, out, hdr->body_len);
        free(args);
        free(out);
        return result;
    }
}

static jobject handle_drop_key(JNIEnv *env, const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *key_id_val;
    int key_id;
    crypto_key_t *k;

    (void)env;
    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    key_id_val = wv_obj_get(&decoded, 0);
    if (!key_id_val || key_id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return NULL;
    }
    key_id = key_id_val->v.i32;
    wire_arena_free(&arena);

    CRYPTO_LOCK();
    k = find_key(key_id);
    if (k) {
        memset(k->key, 0, KEY_SIZE);
        k->in_use = 0;
    }
    CRYPTO_UNLOCK();
    return NULL;
}

static jobject crypto_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    switch (hdr->method) {
    case 455: return handle_generate_key(env, hdr);
    case 453: return handle_decrypt(env, hdr);
    case 454: return handle_drop_key(env, hdr);
    default:  return NULL;
    }
}

void host_crypto_init(void)
{
#ifdef _WIN32
    if (!s_lock_init) {
        InitializeCriticalSectionEx(&s_crypto_lock, 0, 0);
        s_lock_init = 1;
    }
#endif
    memset(s_keys, 0, sizeof(s_keys));
}

void host_crypto_shutdown(void)
{
    CRYPTO_LOCK();
    memset(s_keys, 0, sizeof(s_keys));
    CRYPTO_UNLOCK();
}

void host_crypto_register(void)
{
    bridge_register_module(20, crypto_handler, NULL);
}
