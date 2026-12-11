/*
 * Host module: Crypto (20)
 * Key generation and encryption via Windows CNG (BCrypt APIs).
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#ifdef _WIN32
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

/* Method IDs */
#define CRYPTO_DECRYPT      453
#define CRYPTO_DROP_KEY     454
#define CRYPTO_GENERATE_KEY 455

#define MAX_CRYPTO_KEYS 32
#define AES_KEY_SIZE    32  /* AES-256 */

typedef struct {
    int key_id;
    int active;
    uint8_t key_data[AES_KEY_SIZE];
#ifdef _WIN32
    BCRYPT_KEY_HANDLE h_key;
#endif
} crypto_key_t;

static crypto_key_t s_keys[MAX_CRYPTO_KEYS];
static CRITICAL_SECTION s_crypto_lock;
static int s_next_key_id = 1;

void host_crypto_init(void)
{
    InitializeCriticalSection(&s_crypto_lock);
    memset(s_keys, 0, sizeof(s_keys));
}

void host_crypto_shutdown(void)
{
    int i;
    EnterCriticalSection(&s_crypto_lock);
    for (i = 0; i < MAX_CRYPTO_KEYS; i++) {
        if (s_keys[i].active) {
#ifdef _WIN32
            if (s_keys[i].h_key)
                BCryptDestroyKey(s_keys[i].h_key);
#endif
            SecureZeroMemory(s_keys[i].key_data, AES_KEY_SIZE);
            s_keys[i].active = 0;
        }
    }
    LeaveCriticalSection(&s_crypto_lock);
    DeleteCriticalSection(&s_crypto_lock);
}

static crypto_key_t *find_key(int key_id)
{
    int i;
    for (i = 0; i < MAX_CRYPTO_KEYS; i++) {
        if (s_keys[i].active && s_keys[i].key_id == key_id)
            return &s_keys[i];
    }
    return NULL;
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
#ifdef _WIN32
        BCRYPT_ALG_HANDLE h_alg = NULL;
        NTSTATUS status;
        crypto_key_t *ck = NULL;
        int i;

        HOST_LOG("Crypto.generateKey");

        EnterCriticalSection(&s_crypto_lock);
        for (i = 0; i < MAX_CRYPTO_KEYS; i++) {
            if (!s_keys[i].active) {
                ck = &s_keys[i];
                break;
            }
        }
        if (!ck) {
            LeaveCriticalSection(&s_crypto_lock);
            *result_json = json_result("{\"error\":\"too_many_keys\"}");
            return -1;
        }

        memset(ck, 0, sizeof(*ck));
        ck->key_id = s_next_key_id++;
        ck->active = 1;

        /* Generate random key bytes */
        status = BCryptOpenAlgorithmProvider(&h_alg, BCRYPT_RNG_ALGORITHM,
                                             NULL, 0);
        if (BCRYPT_SUCCESS(status)) {
            BCryptGenRandom(h_alg, ck->key_data, AES_KEY_SIZE, 0);
            BCryptCloseAlgorithmProvider(h_alg, 0);
        }

        /* Create AES key handle */
        status = BCryptOpenAlgorithmProvider(&h_alg, BCRYPT_AES_ALGORITHM,
                                             NULL, 0);
        if (BCRYPT_SUCCESS(status)) {
            BCryptSetProperty(h_alg, BCRYPT_CHAINING_MODE,
                (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
                sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
            BCryptGenerateSymmetricKey(h_alg, &ck->h_key, NULL, 0,
                ck->key_data, AES_KEY_SIZE, 0);
            BCryptCloseAlgorithmProvider(h_alg, 0);
        }

        LeaveCriticalSection(&s_crypto_lock);

        /* Fire @crypto event with key ID */
        {
            char ev[128];
            snprintf(ev, sizeof(ev), "{\"type\":\"keyGenerated\",\"keyId\":%d}",
                     ck->key_id);
            host_fire_event(EVENT_CRYPTO, ev, NULL, 0);
        }

        *result_json = json_result("{\"keyId\":%d}", ck->key_id);
#else
        *result_json = json_result("{\"error\":\"not_available\"}");
#endif
        return 0;
    }
    case CRYPTO_DECRYPT: {
#ifdef _WIN32
        int key_id = json_get_int(args_json, "keyId", -1);
        crypto_key_t *ck;
        NTSTATUS status;
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth_info;
        ULONG plaintext_len = 0;
        uint8_t *plaintext = NULL;

        HOST_LOG("Crypto.decrypt keyId=%d bodyLen=%zu", key_id, body_len);

        EnterCriticalSection(&s_crypto_lock);
        ck = find_key(key_id);
        if (!ck || !ck->h_key || !body || body_len < 28) {
            LeaveCriticalSection(&s_crypto_lock);
            *result_json = json_result("{\"error\":\"invalid_key_or_data\"}");
            return -1;
        }

        /*
         * Expected body layout: [12-byte nonce][ciphertext][16-byte tag]
         * AES-256-GCM
         */
        {
            const uint8_t *nonce = body;
            size_t nonce_len = 12;
            const uint8_t *tag = body + body_len - 16;
            size_t tag_len = 16;
            const uint8_t *ciphertext = body + 12;
            size_t ct_len = body_len - 12 - 16;

            BCRYPT_INIT_AUTH_MODE_INFO(auth_info);
            auth_info.pbNonce = (PUCHAR)nonce;
            auth_info.cbNonce = (ULONG)nonce_len;
            auth_info.pbTag = (PUCHAR)tag;
            auth_info.cbTag = (ULONG)tag_len;

            plaintext = (uint8_t *)malloc(ct_len);
            status = BCryptDecrypt(ck->h_key,
                (PUCHAR)ciphertext, (ULONG)ct_len,
                &auth_info,
                NULL, 0,
                plaintext, (ULONG)ct_len, &plaintext_len, 0);
        }
        LeaveCriticalSection(&s_crypto_lock);

        if (!BCRYPT_SUCCESS(status)) {
            free(plaintext);
            *result_json = json_result(
                "{\"error\":\"decrypt_failed\",\"status\":\"0x%08lx\"}",
                (unsigned long)status);
            return -1;
        }

        *result_json = json_result("{\"ok\":true,\"length\":%lu}",
                                    (unsigned long)plaintext_len);
        *result_body = plaintext;
        *result_body_len = plaintext_len;
#else
        *result_json = json_result("{\"error\":\"not_available\"}");
#endif
        return 0;
    }
    case CRYPTO_DROP_KEY: {
        int key_id = json_get_int(args_json, "keyId", -1);
        HOST_LOG("Crypto.dropKey keyId=%d", key_id);
        EnterCriticalSection(&s_crypto_lock);
        {
            crypto_key_t *ck = find_key(key_id);
            if (ck) {
#ifdef _WIN32
                if (ck->h_key) BCryptDestroyKey(ck->h_key);
                SecureZeroMemory(ck->key_data, AES_KEY_SIZE);
#endif
                ck->active = 0;
            }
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
