/*
 * bridge.h — Phoenix bridge API (binary wire protocol)
 *
 * The guest calls 3 bridge methods through JNI:
 *   invoke([B)[B  — kind-1 binary frame → kind-2 reply (or NULL)
 *   applyOps([BI)V — render ops batch (version byte + op stream)
 *   log(I,String)V — guest log message
 *
 * Frames start with 4 zero bytes → smuggled ops, forwarded to applyOps.
 */

#ifndef PHOENIX_BRIDGE_H
#define PHOENIX_BRIDGE_H

#include <stdint.h>
#include <stddef.h>
#include "bridge_jni.h"
#include "wire.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Module IDs                                                         */
/* ------------------------------------------------------------------ */

#define MODULE_ACCESS               1
#define MODULE_ADVERTISING_ID       2
#define MODULE_AGE_SIGNALS          3
#define MODULE_ANNOUNCER            4
#define MODULE_APP_ATTEST           5
#define MODULE_APP_ICON             6
#define MODULE_APP_REVIEW           7
#define MODULE_APP_SHORTCUTS        8
#define MODULE_APP_STATE            9
#define MODULE_BACKGROUND_SYNC      10
#define MODULE_BACKGROUND_TASK      11
#define MODULE_BACKGROUND_UPLOADS   12
#define MODULE_BROWSER              13
#define MODULE_BUG_REPORTER         14
#define MODULE_BUNDLED_MUSIC        15
#define MODULE_CLIENT_SWITCH        16
#define MODULE_CLIPBOARD            17
#define MODULE_CONTACTS             18
#define MODULE_CRASH_REPORTS        19
#define MODULE_CRYPTO               20
#define MODULE_DATA                 21
#define MODULE_DATABASE             22
#define MODULE_DEBUG_LOGS           23
#define MODULE_DEVICE_INFO          24
#define MODULE_DEVICE_SILENT_MODE   25
#define MODULE_DIAGNOSTICS          26
#define MODULE_DISCORD_VARIANTS     27
#define MODULE_FOLDABLE_LAYOUT      28
#define MODULE_FRAME_TRACE          29
#define MODULE_GOOGLE_PLAY_BILLING  30
#define MODULE_HAPTICS              31
#define MODULE_IMAGE_LOADS          32
#define MODULE_IMAGES               33
#define MODULE_IOS_ATTRIBUTION      34
#define MODULE_KEY_COMMANDS         35
#define MODULE_KEYBOARD             36
#define MODULE_LINKING              37
#define MODULE_LIVE_ACTIVITY        38
#define MODULE_LOTTIE               39
#define MODULE_MEDIA                40
#define MODULE_MEDIA_PICKER         41
#define MODULE_MEDIA_TRANSCODER     42
#define MODULE_NETWORKING           43
#define MODULE_ORIENTATION          44
#define MODULE_PASSKEYS             45
#define MODULE_PERF                 46
#define MODULE_PUSH                 47
#define MODULE_SCANNER              48
#define MODULE_SCREEN_WAKE_LOCK     49
#define MODULE_SHARE                50
#define MODULE_SMS_CONSENT          51
#define MODULE_STORAGE              52
#define MODULE_STORE_KIT            53
#define MODULE_SYSTEM_OVERLAY       54
#define MODULE_TELEMETRY_RING       55
#define MODULE_TEXT_METRICS          56
#define MODULE_TIMING               57
#define MODULE_TRACKING             58
#define MODULE_UI_MANAGER           59
#define MODULE_UPDATES              60
#define MODULE_VOICE                61
#define MODULE_WEB_FRAME            62
#define MODULE_WEB_SOCKET           63
#define MODULE_HOST_RULES           1183
#define MODULE_ACCESS_SIGN_IN       1255
#define MODULE_CRASH_REPORTER       1281
#define MODULE_OTA                  1323
#define MODULE_PUSH_CONTENT         1395
#define MODULE_RN_STRINGS           1403
#define MODULE_PLAY_INTEGRITY       1439
#define MODULE_DIGITAL_CREDENTIALS  1445
#define MODULE_ON_DEMAND_RESOURCE   1473
#define MODULE_PRODUCTION_WRITE     1738
#define MODULE_APP_TRANSACTION      2010
#define MODULE_PLAYBACK_SESSION     2402
#define MODULE_DATE_PICKER_DIALOG   2465
#define MODULE_COMPANION_AUTH       2745
#define MODULE_BACKGROUND_SPANS     3222
#define MODULE_USER_ACTIVITY        3459

/* ------------------------------------------------------------------ */
/* Method IDs for day-1 modules                                       */
/* ------------------------------------------------------------------ */

/* Access (1) */
#define METHOD_ACCESS_SIGN_IN       64
#define METHOD_ACCESS_SIGN_OUT      65
#define METHOD_ACCESS_STATUS        66

/* AccessSignIn (1255) */
#define METHOD_ASI_METADATA         1256
#define METHOD_ASI_LOGIN            1257
#define METHOD_ASI_POLL             1258
#define METHOD_ASI_CANCEL           1259
#define METHOD_ASI_FRESH            1260
#define METHOD_ASI_NEEDS_SIGN_IN    1261
#define METHOD_ASI_SAME_ORIGIN      1262
#define METHOD_ASI_EXCHANGE_START   1263
#define METHOD_ASI_EXCHANGE         1264

/* Networking (43) */
#define METHOD_NET_CANCEL           167
#define METHOD_NET_REQUEST          168
#define METHOD_NET_UPLOAD           169

/* WebSocket (63) */
#define METHOD_WS_CLOSE             289
#define METHOD_WS_DROP_EARLY        290
#define METHOD_WS_OPEN              291
#define METHOD_WS_SEND_BINARY       292
#define METHOD_WS_SEND_TEXT         293
#define METHOD_WS_ADOPT             440

/* Database (22) */
#define METHOD_DB_OPEN              379
#define METHOD_DB_GET               380
#define METHOD_DB_SCAN              381
#define METHOD_DB_WRITE             382
#define METHOD_DB_CLEAR             383
#define METHOD_DB_USAGE             384
#define METHOD_DB_COMPACT           385
#define METHOD_DB_OPTIMIZE          386
#define METHOD_DB_CLOSE             387
#define METHOD_DB_DESTROY           388
#define METHOD_DB_LIST              389
#define METHOD_DB_GET_MANY          2838
#define METHOD_DB_OPEN_READ_ONLY    2950

/* Storage (52) */
#define METHOD_STORAGE_CLEAR_PROD   213
#define METHOD_STORAGE_GET          214
#define METHOD_STORAGE_PRODUCTION   215
#define METHOD_STORAGE_REMOVE       216
#define METHOD_STORAGE_SET          217

/* DeviceInfo (24) */
#define METHOD_DEVINFO_CONSTANTS    114
#define METHOD_DEVINFO_SET_TEXT_ZOOM 1699

/* Crypto (20) */
#define METHOD_CRYPTO_DECRYPT       453
#define METHOD_CRYPTO_DROP_KEY      454
#define METHOD_CRYPTO_GENERATE_KEY  455

/* AppState (9) */
#define METHOD_APPSTATE_EXIT        78
#define METHOD_APPSTATE_HIDE        79
#define METHOD_APPSTATE_RESTART     80
#define METHOD_APPSTATE_SET_BACK    81
#define METHOD_APPSTATE_SET_HOME    82
#define METHOD_APPSTATE_SET_REDUCE  83
#define METHOD_APPSTATE_SET_THEME   84

/* RnStrings (1403) */
#define METHOD_STRINGS_LOAD         1404
#define METHOD_STRINGS_ASSETS       1405
#define METHOD_STRINGS_SET_LOCALE   1406
#define METHOD_STRINGS_COMPOSE      1407
#define METHOD_STRINGS_PLAN         1864
#define METHOD_STRINGS_PACK_LOCALE  2183

/* UIManager (59) */
#define METHOD_UI_BATCH_EVENTS      238
#define METHOD_UI_WARM_UP           1428

/* Timing (57) */
#define METHOD_TIMING_CLEAR         234
#define METHOD_TIMING_SET           235

/* Clipboard (17) */
#define METHOD_CLIP_GET_STRING      104
#define METHOD_CLIP_SET_ITEM        105
#define METHOD_CLIP_SET_STRING      106

/* Data (21) */
#define METHOD_DATA_READ            112
#define METHOD_DATA_INSTALL_LANG    462

/* ------------------------------------------------------------------ */
/* Host dispatch event IDs                                            */
/* ------------------------------------------------------------------ */

#define EVENT_ACCESS                294
#define EVENT_ACCESSIBILITY_SVC     295
#define EVENT_ACCOUNT_SHORTCUT      296
#define EVENT_ADVERTISING_ID        297
#define EVENT_AGE_SIGNALS           298
#define EVENT_APP                   299
#define EVENT_APP_ATTEST            300
#define EVENT_APP_ICON              301
#define EVENT_APP_INACTIVE          302
#define EVENT_APPEARANCE            303
#define EVENT_APPSFLYER             304
#define EVENT_ART_PROFILE           305
#define EVENT_BACKGROUND_SYNC       306
#define EVENT_BACKGROUND_UPLOADS    307
#define EVENT_BATCH                 308
#define EVENT_BROWSER               309
#define EVENT_CACHE_SIZE            310
#define EVENT_CHANNEL_STATES        311
#define EVENT_CONNECTED             312
#define EVENT_CONTACTS              313
#define EVENT_CROPPED               314
#define EVENT_CRYPTO                315
#define EVENT_FOLD_SEAM             316
#define EVENT_FONT_SCALE            317
#define EVENT_FRAME                 318
#define EVENT_FRAME_TIMES           319
#define EVENT_GOOGLE_PLAY_BILLING   320
#define EVENT_HTTP                  321
#define EVENT_IMAGE_LOAD            322
#define EVENT_IMAGE_WANTED          323
#define EVENT_IOS_ATTRIBUTION       324
#define EVENT_LIBRARY               325
#define EVENT_LIBRARY_CHANGED       326
#define EVENT_LINK                  327
#define EVENT_MARKED                328
#define EVENT_MEMORY                329
#define EVENT_METRICKIT_PAYLOAD     330
#define EVENT_NETWORK               331
#define EVENT_PASSKEY               332
#define EVENT_PERMISSION            333
#define EVENT_PICKED                334
#define EVENT_PIXELS                335
#define EVENT_PLAY_FINISHED         336
#define EVENT_PUSH                  337
#define EVENT_READ                  338
#define EVENT_RECORD_PERMISSION     339
#define EVENT_RECORDED              340
#define EVENT_REDUCE_MOTION         341
#define EVENT_RESOLUTION            342
#define EVENT_SAVED                 343
#define EVENT_SCANNER               344
#define EVENT_SCENE                 345
#define EVENT_SCREEN_READER         346
#define EVENT_SCREENSHOT            347
#define EVENT_SHARE                 348
#define EVENT_SHARE_APP_CLICKED     349
#define EVENT_SHARE_STAGED          350
#define EVENT_SILENT_MODE           351
#define EVENT_SMS_CONSENT           352
#define EVENT_STALL                 353
#define EVENT_STORAGE_DIAGNOSTICS   354
#define EVENT_STOREKIT              355
#define EVENT_STOREKIT_CAN_PAY      356
#define EVENT_STOREKIT_CLEARED      357
#define EVENT_STOREKIT_MANAGED      358
#define EVENT_STOREKIT_PENDING      359
#define EVENT_STOREKIT_PRODUCTS     360
#define EVENT_STOREKIT_PURCHASE     361
#define EVENT_STOREKIT_PURCHASES    362
#define EVENT_STOREKIT_STOREFRONT   363
#define EVENT_SYSTEM_OVERLAY        364
#define EVENT_TELEMETRY             365
#define EVENT_THERMAL_STATE         366
#define EVENT_TIME_CHANGED          367
#define EVENT_TIMER                 368
#define EVENT_TOKEN                 369
#define EVENT_TRACKING              370
#define EVENT_TRANSCODE             371
#define EVENT_TRANSCODE_PROGRESS    372
#define EVENT_TURN_STATS            373
#define EVENT_UPDATES               374
#define EVENT_UPLOAD                375
#define EVENT_VOICE                 376
#define EVENT_WEBFRAME              377
#define EVENT_WS                    378

/* ------------------------------------------------------------------ */
/* Bridge — 3-method API (called from JNI shim)                       */
/* ------------------------------------------------------------------ */

/* invoke([B)[B: parse binary frame, route to module handler.
 * Returns a GenArray* byte array (kind-2 reply) or NULL. */
jobject bridge_invoke(JNIEnv *env, const uint8_t *frame, size_t len);

/* applyOps([BI)V: walk ops batch, forward to sink. */
void bridge_apply_ops(JNIEnv *env, const uint8_t *ops, size_t len);

/* log(I,String)V */
void bridge_log(JNIEnv *env, int level, const char *msg);

/* ------------------------------------------------------------------ */
/* Module handler (binary wire protocol)                              */
/* ------------------------------------------------------------------ */

/* Handler receives parsed frame header; returns byte array reply or NULL.
 * The reply is a GenArray* allocated via jni_new_byte_array + copy. */
typedef jobject (*bridge_module_handler_fn)(
    JNIEnv *env,
    const FrameHdr *hdr,
    void *ctx
);

/* Register a module handler. Returns 0 ok, -1 full. */
int bridge_register_module(uint16_t module_id, bridge_module_handler_fn fn, void *ctx);

/* ------------------------------------------------------------------ */
/* Sinks — host hooks into bridge traffic                             */
/* ------------------------------------------------------------------ */

/* Invoke sink: intercepts all kind-1 frames before module dispatch.
 * If set, its return replaces the module handler's. */
void bridge_set_invoke_sink(jobject (*fn)(JNIEnv *, const FrameHdr *, void *),
                            void *ctx);

/* Apply-ops sink: receives validated ops batches for the renderer. */
void bridge_set_apply_sink(void (*fn)(const uint8_t *ops, size_t len, void *ctx),
                           void *ctx);

/* Stats */
void bridge_stats(unsigned long *invokes, unsigned long *batches,
                  unsigned long *ops, int *version_seen);

/* Initialize the bridge. Call once before loading the .so. */
void bridge_init(void);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_BRIDGE_H */
