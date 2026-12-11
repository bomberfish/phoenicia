/*
 * Host modules: Access (1) and AccessSignIn (1255)
 * Handles Discord login flow and auth state.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Method IDs — Access (module 1) */
#define ACCESS_SIGN_IN  64
#define ACCESS_SIGN_OUT 65
#define ACCESS_STATUS   66

/* Method IDs — AccessSignIn (module 1255) */
#define SIGNIN_METADATA      1256
#define SIGNIN_LOGIN         1257
#define SIGNIN_POLL          1258
#define SIGNIN_CANCEL        1259
#define SIGNIN_FRESH         1260
#define SIGNIN_NEEDS_SIGN_IN 1261
#define SIGNIN_SAME_ORIGIN   1262
#define SIGNIN_EXCHANGE_START 1263
#define SIGNIN_EXCHANGE      1264

typedef enum {
    AUTH_SIGNED_OUT = 0,
    AUTH_SIGNING_IN,
    AUTH_SIGNED_IN,
    AUTH_ERROR
} auth_state_t;

static auth_state_t s_auth_state = AUTH_SIGNED_OUT;
static char s_auth_token[512] = {0};
static char s_user_id[64] = {0};

/* Store token from successful login */
static void set_auth_token(const char *token)
{
    strncpy(s_auth_token, token, sizeof(s_auth_token) - 1);
    s_auth_token[sizeof(s_auth_token) - 1] = '\0';
    s_auth_state = AUTH_SIGNED_IN;
}

const char *host_access_get_token(void)
{
    return s_auth_token[0] ? s_auth_token : NULL;
}

int host_access_handler(int method_id, const char *args_json,
                        const uint8_t *body, size_t body_len,
                        char **result_json, uint8_t **result_body,
                        size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case ACCESS_SIGN_IN: {
        HOST_LOG("Access.signIn");
        s_auth_state = AUTH_SIGNING_IN;
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case ACCESS_SIGN_OUT: {
        HOST_LOG("Access.signOut");
        s_auth_state = AUTH_SIGNED_OUT;
        s_auth_token[0] = '\0';
        s_user_id[0] = '\0';
        host_fire_event(EVENT_ACCESS,
            "{\"type\":\"signedOut\"}", NULL, 0);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case ACCESS_STATUS: {
        const char *state_str;
        switch (s_auth_state) {
        case AUTH_SIGNED_IN:  state_str = "signedIn"; break;
        case AUTH_SIGNING_IN: state_str = "signingIn"; break;
        case AUTH_ERROR:      state_str = "error"; break;
        default:              state_str = "signedOut"; break;
        }
        *result_json = json_result(
            "{\"state\":\"%s\",\"hasToken\":%s}",
            state_str,
            s_auth_token[0] ? "true" : "false");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":1,\"method\":%d}",
            method_id);
        return -1;
    }
}

int host_access_signin_handler(int method_id, const char *args_json,
                               const uint8_t *body, size_t body_len,
                               char **result_json, uint8_t **result_body,
                               size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case SIGNIN_METADATA: {
        HOST_LOG("AccessSignIn.metadata");
        *result_json = json_result(
            "{\"captchaSiteKey\":null,\"captchaService\":null}");
        return 0;
    }
    case SIGNIN_LOGIN: {
        /*
         * The core sends login credentials here.
         * Extract email/password or token from args, authenticate with Discord.
         * For PoC: if args contains a "token" field, use it directly.
         * Otherwise extract login+password for the credential flow.
         */
        char *token = json_get_string(args_json, "token");
        char *login = json_get_string(args_json, "login");
        char *password = json_get_string(args_json, "password");

        HOST_LOG("AccessSignIn.login login=%s hasToken=%d",
                 login ? login : "(null)", token != NULL);

        if (token && token[0]) {
            set_auth_token(token);
            host_fire_event(EVENT_ACCESS,
                "{\"type\":\"signedIn\"}", NULL, 0);
            *result_json = json_result("{\"ok\":true,\"token\":\"%s\"}", token);
        } else if (login && password) {
            /*
             * Real login flow: the Rust core will use Networking module to
             * POST to discord.com/api/v9/auth/login with these credentials.
             * We just need to pass them through. The core handles the actual
             * API call; we just provide the host-side state management.
             */
            s_auth_state = AUTH_SIGNING_IN;
            *result_json = json_result("{\"ok\":true,\"pending\":true}");
        } else {
            s_auth_state = AUTH_ERROR;
            *result_json = json_result(
                "{\"ok\":false,\"error\":\"missing_credentials\"}");
        }
        free(token);
        free(login);
        free(password);
        return 0;
    }
    case SIGNIN_POLL: {
        const char *state_str;
        switch (s_auth_state) {
        case AUTH_SIGNED_IN:  state_str = "complete"; break;
        case AUTH_SIGNING_IN: state_str = "pending"; break;
        case AUTH_ERROR:      state_str = "error"; break;
        default:              state_str = "idle"; break;
        }
        *result_json = json_result("{\"state\":\"%s\"}", state_str);
        return 0;
    }
    case SIGNIN_CANCEL: {
        HOST_LOG("AccessSignIn.cancel");
        if (s_auth_state == AUTH_SIGNING_IN)
            s_auth_state = AUTH_SIGNED_OUT;
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case SIGNIN_FRESH: {
        *result_json = json_result("{\"fresh\":true}");
        return 0;
    }
    case SIGNIN_NEEDS_SIGN_IN: {
        *result_json = json_result("{\"needsSignIn\":%s}",
            s_auth_state == AUTH_SIGNED_IN ? "false" : "true");
        return 0;
    }
    case SIGNIN_SAME_ORIGIN: {
        *result_json = json_result("{\"sameOrigin\":true}");
        return 0;
    }
    case SIGNIN_EXCHANGE_START:
    case SIGNIN_EXCHANGE: {
        /* Token exchange — used for account switching.
         * Stub for day-1. */
        *result_json = json_result("{\"error\":\"not_implemented\"}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":1255,\"method\":%d}",
            method_id);
        return -1;
    }
}
