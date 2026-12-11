#include "msvc_compat.h"
/*
 * Host module: Access (1) + AccessSignIn (1255)
 * Auth state management using binary wire protocol.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef enum {
    AUTH_SIGNED_OUT = 0,
    AUTH_SIGNING_IN,
    AUTH_SIGNED_IN,
    AUTH_ERROR
} auth_state_t;

static auth_state_t s_auth_state = AUTH_SIGNED_OUT;
static char s_auth_token[512];

const char *host_access_get_token(void)
{
    return s_auth_token[0] ? s_auth_token : NULL;
}

static void fire_access_event(const char *type_str)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 539); /* type */
    ww_string_c(&w, type_str);
    args = ww_take(&w, &args_len);
    host_send_event(294, args, args_len, NULL, 0);
    free(args);
}

/* --- Access (module 1) --- */

static jobject access_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;

    switch (hdr->method) {
    case 64: { /* signIn */
        s_auth_state = AUTH_SIGNING_IN;
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 65: { /* signOut */
        s_auth_state = AUTH_SIGNED_OUT;
        s_auth_token[0] = '\0';
        fire_access_event("signedOut");
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 66: { /* status */
        const char *state_str;
        switch (s_auth_state) {
        case AUTH_SIGNED_IN:  state_str = "signedIn"; break;
        case AUTH_SIGNING_IN: state_str = "signingIn"; break;
        case AUTH_ERROR:      state_str = "error"; break;
        default:              state_str = "signedOut"; break;
        }
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 2);
        ww_u16(&w, 627); /* state */
        ww_string_c(&w, state_str);
        ww_u16(&w, 525); /* token */
        if (s_auth_token[0])
            ww_bool(&w, 1);
        else
            ww_bool(&w, 0);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    default:
        return NULL;
    }
}

/* --- AccessSignIn (module 1255) --- */

static jobject access_signin_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;

    switch (hdr->method) {
    case 1256: { /* metadata */
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 2);
        ww_u16(&w, 0);
        ww_null(&w); /* captchaSiteKey */
        ww_u16(&w, 1);
        ww_null(&w); /* captchaService */
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 1257: { /* login */
        WireArena arena;
        Wv decoded;
        const Wv *token_val;

        wire_arena_init(&arena, 4096);
        if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) == 0) {
            token_val = wv_obj_get(&decoded, 525); /* token key */
            if (token_val && token_val->tag == WV_STR && token_val->v.str.len > 0) {
                size_t tlen = (size_t)token_val->v.str.len;
                if (tlen >= sizeof(s_auth_token))
                    tlen = sizeof(s_auth_token) - 1;
                memcpy(s_auth_token, token_val->v.str.data, tlen);
                s_auth_token[tlen] = '\0';
                s_auth_state = AUTH_SIGNED_IN;
                fire_access_event("signedIn");
            } else {
                s_auth_state = AUTH_SIGNING_IN;
            }
        }
        wire_arena_free(&arena);

        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 1258: { /* poll */
        const char *state_str;
        switch (s_auth_state) {
        case AUTH_SIGNED_IN:  state_str = "complete"; break;
        case AUTH_SIGNING_IN: state_str = "pending"; break;
        case AUTH_ERROR:      state_str = "error"; break;
        default:              state_str = "idle"; break;
        }
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 627); /* state */
        ww_string_c(&w, state_str);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 1259: { /* cancel */
        if (s_auth_state == AUTH_SIGNING_IN)
            s_auth_state = AUTH_SIGNED_OUT;
        return NULL;
    }
    case 1260: { /* fresh */
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 1261: { /* needsSignIn */
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, s_auth_state != AUTH_SIGNED_IN);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 1262: { /* sameOrigin */
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        jobject r = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return r;
    }
    case 1263: /* exchangeStart */
    case 1264: /* exchange */
        return NULL;
    default:
        return NULL;
    }
}

void host_access_register(void)
{
    bridge_register_module(1, access_handler, NULL);
    bridge_register_module(1255, access_signin_handler, NULL);
}
