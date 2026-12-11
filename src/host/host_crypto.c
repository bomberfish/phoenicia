/*
 * Host module: Crypto (20)
 * Key generation and AES-GCM decryption.
 * PoC uses Windows CNG stubs; real impl would use BCrypt* APIs.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#define CRYPTO_DECRYPT      453
#define CRYPTO_DROP_KEY     454
#define CRYPTO_GENERATE_KEY 455

#define MAX_KEYS            32
#define KEY_SIZE            32  /* 256-bit */

typedef struct {
    int id;
    uint8_t key[KEY_SIZE];
    int in_use;
} crypto_key_t;

static crypto_key_t s_keys[MAX_KEYS];
static int s_next_key_id = 1;
static CRITICAL_SECTION s_crypto_lock;
static int s_initialized = 0;

static void generate_random_bytes(uint8_t *buf, size_t len)
{
    /* PoC: use CRT rand. Real impl: BCryptGenRandom */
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

void host_crypto_init(void)
{
    if (s_initialized) return;
    InitializeCriticalSectionEx(&s_crypto_lock, 0, 0);
    memset(s_keys, 0, sizeof(s_keys));
    srand((unsigned int)GetTickCount64());
    s_initialized = 1;
}

void host_crypto_shutdown(void)
{
    if (!s_initialized) return;
    EnterCriticalSection(&s_crypto_lock);
    memset(s_keys, 0, sizeof(s_keys));
    LeaveCriticalSection(&s_crypto_lock);
    DeleteCriticalSection(&s_crypto_lock);
    s_initialized = 0;
}

int host_crypto_handler(int method_id, const char *args_json,
                        const uint8_t *body, size_t body_len,
                        char **result_json, uint8_t **result_body,
                        size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case CRYPTO_GENERATE_KEY: {
        int key_id;
        int i;
        HOST_LOG("Crypto.generateKey");
        EnterCriticalSection(&s_crypto_lock);
        for (i = 0; i < MAX_KEYS; i++) {
            if (!s_keys[i].in_use) {
                s_keys[i].in_use = 1;
                s_keys[i].id = s_next_key_id++;
                generate_random_bytes(s_keys[i].key, KEY_SIZE);
                key_id = s_keys[i].id;
                LeaveCriticalSection(&s_crypto_lock);
                host_fire_event(EVENT_CRYPTO,
                    "{\"type\":\"keyGenerated\"}", NULL, 0);
                *result_json = json_result("{\"keyId\":%d}", key_id);
                return 0;
            }
        }
        LeaveCriticalSection(&s_crypto_lock);
        *result_json = json_result("{\"error\":\"key_table_full\"}");
        return -1;
    }
    case CRYPTO_DECRYPT: {
        int key_id = json_get_int(args_json, "keyId", -1);
        crypto_key_t *k;
        HOST_LOG("Crypto.decrypt keyId=%d bodyLen=%zu", key_id, body_len);
        if (key_id < 0 || !body || body_len == 0) {
            *result_json = json_result("{\"error\":\"invalid_args\"}");
            return -1;
        }
        EnterCriticalSection(&s_crypto_lock);
        k = find_key(key_id);
        if (!k) {
            LeaveCriticalSection(&s_crypto_lock);
            *result_json = json_result("{\"error\":\"key_not_found\"}");
            return -1;
        }
        /* PoC: XOR "decrypt" — real impl would use BCryptDecrypt with AES-GCM */
        {
            size_t i;
            uint8_t *out = (uint8_t *)malloc(body_len);
            for (i = 0; i < body_len; i++)
                out[i] = body[i] ^ k->key[i % KEY_SIZE];
            LeaveCriticalSection(&s_crypto_lock);
            *result_body = out;
            *result_body_len = body_len;
            *result_json = json_result("{\"ok\":true,\"size\":%zu}", body_len);
        }
        return 0;
    }
    case CRYPTO_DROP_KEY: {
        int key_id = json_get_int(args_json, "keyId", -1);
        crypto_key_t *k;
        HOST_LOG("Crypto.dropKey keyId=%d", key_id);
        EnterCriticalSection(&s_crypto_lock);
        k = find_key(key_id);
        if (k) {
            memset(k->key, 0, KEY_SIZE);
            k->in_use = 0;
        }
        LeaveCriticalSection(&s_crypto_lock);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":20,\"method\":%d}",
            method_id);
        return -1;
    }
}
