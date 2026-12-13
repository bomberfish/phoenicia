#include "msvc_compat.h"
/*
 * Host module: DeviceInfo (24)
 * Returns device constants using binary wire protocol.
 *
 * DeviceInfo.constants (method 114) is one object of tagged values keyed by
 * prop id, in the order the Android host writes them (a5.java).  Optional
 * fields are left out when the phone didn't report a value, so the field
 * count is taken from what was actually written.
 *
 * Every field value is a tagged wire value; the doubles must go out with
 * ww_real (tag 5 + 8 bytes).  Writing the bare 8 bytes made the guest
 * reject the whole reply ("the reply is malformed").
 *
 * The device, OS and locale details come from wp_sysinfo on the phone;
 * the macOS dev build sends the fallbacks below.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>

#include "apk_assets.h"

extern void host_log(const char *msg);

#ifdef _WIN32
#include "wp_sysinfo.h"
#endif

/* Lumia 1020: 768x1280 physical pixels at scale factor 2, so the XAML
 * window is 384x640 logical units.  The guest wants logical units plus the
 * density (as phoenix-qt sends: window size and devicePixelRatio). */
#define SCREEN_W  384.0
#define SCREEN_H  640.0
#define DENSITY   2.0

/* The guest build these constants describe (Android 359.1, build 359201). */
#define APP_VERSION     "359.1+g423c725"
#define RELEASE_CHANNEL "windowsPhoneRelease"
/* Package identity name from Package.appxmanifest. */
#define BUNDLE_ID       "Phoenicia"
/* There is no Android API level on the phone; send the lowest level the
 * guest supports (the APK's minSdkVersion) so no Android-only path that
 * checks for a newer level switches on. */
#define API_LEVEL       24

static const char *g_capabilities[] = {
    "DeviceInfo",
    "MediaPicker",
    "Networking",
    "Orientation",
    "Storage",
    "Timing",
    "WebSocket",
};
#define NUM_CAPS (sizeof(g_capabilities) / sizeof(g_capabilities[0]))

/* Fields are written to a scratch buffer and counted, then put behind the
 * object header once the count is known. */
typedef struct {
    WireWriter w;
    int32_t n;
} Fields;

static void f_key(Fields *f, uint16_t key)
{
    ww_u16(&f->w, key);
    f->n++;
}

static void f_str(Fields *f, uint16_t key, const char *v)
{
    f_key(f, key);
    ww_string_c(&f->w, v ? v : "");
}

/* Left out when empty. */
static void f_opt_str(Fields *f, uint16_t key, const char *v)
{
    if (v && v[0]) f_str(f, key, v);
}

static void f_real(Fields *f, uint16_t key, double v)
{
    f_key(f, key);
    ww_real(&f->w, v);
}

static void f_int(Fields *f, uint16_t key, int32_t v)
{
    f_key(f, key);
    ww_integer(&f->w, v);
}

static void f_long(Fields *f, uint16_t key, int64_t v)
{
    f_key(f, key);
    ww_long_integer(&f->w, v);
}

static void f_bool(Fields *f, uint16_t key, int v)
{
    f_key(f, key);
    ww_bool(&f->w, v);
}

static const char *or_default(const char *v, const char *fallback)
{
    return (v && v[0]) ? v : fallback;
}

static jobject handle_constants(JNIEnv *env, const FrameHdr *hdr)
{
    Fields f;
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    jobject result;
    size_t i;

    const char *manufacturer = "", *brand = "", *model = "", *product = "";
    const char *device = "", *device_name = "", *soc = "", *ram = "", *cpu = "";
    const char *os_version = "8.10", *timezone = "Etc/UTC", *locale = "en-US";
    const char *format_locale = "", *short_date = "", *vendor_id = "";
    const char *net_type = "", *provider = "", *cell_gen = "";
    const char *const *langs = NULL;
    const char *one_lang[1];
    int nlangs = 0, utc_offset = 0, reduce_motion = 0;
    double font_scale = 1.0;
    double screen_w = SCREEN_W, screen_h = SCREEN_H, density = DENSITY;
#ifdef _WIN32
    const char *lang_ptrs[WP_SYSINFO_MAX_LANGS];
    const wp_sysinfo_t *si = wp_sysinfo();
    if (si) {
        manufacturer = si->manufacturer;
        brand = si->brand;
        model = si->model;
        product = si->product;
        device = si->device;
        device_name = si->device_name;
        soc = si->soc;
        ram = si->ram_gb;
        cpu = si->cpu_ghz;
        os_version = or_default(si->os_version, os_version);
        timezone = or_default(si->timezone, timezone);
        utc_offset = si->utc_offset_secs;
        locale = or_default(si->locale, locale);
        format_locale = si->format_locale;
        short_date = si->short_date;
        vendor_id = si->vendor_id;
        net_type = si->network_type;
        provider = si->service_provider;
        cell_gen = si->cellular_gen;
        reduce_motion = si->reduce_motion;
        if (si->font_scale > 0) font_scale = si->font_scale;
        /* Windows 10 Mobile phones are not all a Lumia 1020: there the
           window as measured is sent, if the measurement is believable.
           On Windows Phone 8.1 the constants go out as they always have. */
        if (si->nt_major >= 10 &&
            si->window_w >= 240 && si->window_w <= 2000 &&
            si->window_h >= 320 && si->window_h <= 4000 &&
            si->window_scale >= 1.0 && si->window_scale <= 8.0) {
            screen_w = si->window_w;
            screen_h = si->window_h;
            density = si->window_scale;
        }
        for (i = 0; i < (size_t)si->nlanguages && i < WP_SYSINFO_MAX_LANGS; i++)
            lang_ptrs[i] = si->languages[i];
        nlangs = (int)i;
        langs = lang_ptrs;
    }
#endif
    if (nlangs == 0) {
        one_lang[0] = locale;
        langs = one_lang;
        nlangs = 1;
    }

    ww_init(&f.w);
    f.n = 0;

    f_str(&f, 638, "production");                       /* env */
    f_str(&f, 640, "windows");                          /* os */
    f_str(&f, 641, "native");                           /* variant */
    f_str(&f, 642, "prod");                             /* otaChannel */
    f_str(&f, 643, or_default(device, "WindowsPhone")); /* device */
    f_str(&f, 644, or_default(model, "Windows Phone")); /* model */
    f_str(&f, 646, or_default(brand, "unknown"));       /* deviceBrand */
    f_str(&f, 647, or_default(product, "unknown"));     /* deviceProduct */
    f_str(&f, 648, or_default(manufacturer, "unknown")); /* deviceManufacturer */
    f_real(&f, 649, screen_w < screen_h ? screen_w : screen_h); /* smallestScreenWidth */
    f_int(&f, 650, 0);                                  /* mediaPerformanceClass */
    f_opt_str(&f, 651, soc);                            /* socName */
    f_opt_str(&f, 652, ram);                            /* ramSize, GiB */
    f_opt_str(&f, 653, cpu);                            /* maxCpuFreq, GHz */
    f_str(&f, 654, os_version);                         /* osVersion */
    f_int(&f, 1418, API_LEVEL);                         /* apiLevel */

    f_key(&f, 656);                                     /* callPlatform */
    ww_object(&f.w, 4);
    ww_u16(&f.w, 633); ww_bool(&f.w, 0);
    ww_u16(&f.w, 634); ww_bool(&f.w, 0);
    ww_u16(&f.w, 635); ww_bool(&f.w, 0);
    ww_u16(&f.w, 636); ww_bool(&f.w, 1);

    f_str(&f, 657, APP_VERSION);                        /* appVersion */
    f_long(&f, 659, 1);                                 /* versionCode */
    f_str(&f, 660, RELEASE_CHANNEL);                    /* releaseChannel */
    f_long(&f, 661, 1);                                 /* buildNumber */
    f_opt_str(&f, 665, vendor_id);                      /* vendorId */
    f_str(&f, 1079, BUNDLE_ID);                         /* bundleId */
    f_str(&f, 668, timezone);                           /* timezone */
    f_int(&f, 669, utc_offset);                         /* utcOffsetSecs */
    f_str(&f, 670, locale);                             /* locale */

    f_key(&f, 2425);                                    /* languages */
    ww_u8(&f.w, 7);
    ww_i32(&f.w, nlangs);
    for (i = 0; i < (size_t)nlangs; i++)
        ww_string_c(&f.w, langs[i]);

    f_str(&f, 1599, or_default(format_locale, locale)); /* formatLocale */
    f_opt_str(&f, 3080, short_date);                    /* shortDatePattern */
    f_real(&f, 671, density);                           /* density */
    f_bool(&f, 672, 0);                                 /* headless */
    f_bool(&f, 583, si ? si->dark : 1);                 /* dark: the phone's theme */
    f_real(&f, 674, screen_w);                          /* screenWidth */
    f_real(&f, 675, screen_h);                          /* screenHeight */
    f_real(&f, 676, font_scale);                        /* fontScale */
    f_real(&f, 4545, 1.0);                              /* animatorScale */
    f_bool(&f, 677, reduce_motion);                     /* reduceMotion */
    f_bool(&f, 678, 0);                                 /* screenReader */
    f_bool(&f, 679, 0);                                 /* accessibilityService */

    f_key(&f, 4551);                                    /* a11yFeatures */
    ww_object(&f.w, 2);
    ww_u16(&f.w, 4549); ww_bool(&f.w, 0);
    ww_u16(&f.w, 4550); ww_bool(&f.w, 0);

    f_opt_str(&f, 681, net_type);                       /* networkType */
    f_opt_str(&f, 682, provider);                       /* serviceProvider */
    f_opt_str(&f, 683, cell_gen);                       /* cellularGeneration */

    /* "Data" is said only when the guest's time zone rules are in the
       store: with it the guest asks for its data files by name (Data.read
       in host_stubs.c), without it it does not ask and shows times in UTC. */
    {
        /* "Voice" (and that the host feeds the microphone's level while a
           voice message is recorded) is said when the media engine is in
           use (host_voice.c).  Without it the guest takes the host to have
           no voice at all: the button that joins a voice channel is
           pressed and nothing follows, not even a line in the log. */
        extern int host_voice_usable(void);
        int with_data = apk_assets_has_data("tzdb.bin");
        int with_voice = host_voice_usable();
        f_key(&f, 565);                                 /* capabilities */
        ww_u8(&f.w, 7);
        ww_i32(&f.w, (int32_t)NUM_CAPS + (with_data ? 1 : 0) + (with_voice ? 2 : 0));
        if (with_data) ww_string_c(&f.w, "Data");
        if (with_voice) {
            ww_string_c(&f.w, "Voice");
            ww_string_c(&f.w, "VoiceLevelFeed");
        }
        for (i = 0; i < NUM_CAPS; i++)
            ww_string_c(&f.w, g_capabilities[i]);
        host_log(with_data ? "[deviceinfo] time zone rules are in the store: the guest may ask for its data files"
                           : "[deviceinfo] no time zone rules in the store yet: times will show in UTC");
    }

    f_opt_str(&f, 4560, device_name);                   /* deviceName */

    ww_init(&w);
    ww_object(&w, f.n);
    ww_raw(&w, f.w.buf, f.w.len);
    ww_free(&f.w);

    args = ww_take(&w, &args_len);
    result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
    free(args);
    return result;
}

static jobject deviceinfo_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;

    if (hdr->method == 114)
        return handle_constants(env, hdr);

    /* setTextZoom (1699) and others: no reply needed */
    return NULL;
}

void host_deviceinfo_register(void)
{
    bridge_register_module(24, deviceinfo_handler, NULL);
}
