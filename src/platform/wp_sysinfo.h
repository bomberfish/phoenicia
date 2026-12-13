#ifndef WP_SYSINFO_H
#define WP_SYSINFO_H

#ifdef __cplusplus
extern "C" {
#endif

#define WP_SYSINFO_MAX_LANGS 8

/* Device and OS details for DeviceInfo.constants.  Strings are empty when
 * the phone did not report a value. */
typedef struct {
    char os_version[64];     /* "8.10.14234.375" */
    char manufacturer[64];   /* "NOKIA" */
    char brand[64];          /* "Nokia" */
    char model[64];          /* "Lumia 1020" */
    char product[96];        /* "RM-875_eu_euro1_xxx" */
    char device[64];         /* "RM-875" */
    char device_name[96];    /* the user's name for the phone */
    char soc[96];            /* "Qualcomm MSM8960" */
    char ram_gb[16];         /* "1.83", total RAM in GiB like Android */
    char cpu_ghz[16];        /* "1.50", max CPU clock in GHz */
    char timezone[96];       /* IANA id */
    int  utc_offset_secs;
    char locale[32];         /* BCP-47 tag of the display language */
    char format_locale[32];  /* BCP-47 tag of the regional format */
    char short_date[48];     /* short date pattern, "M/d/yyyy" */
    char languages[WP_SYSINFO_MAX_LANGS][32];
    int  nlanguages;
    char vendor_id[40];      /* random UUID kept in LocalFolder */
    char network_type[16];   /* "wifi", "cellular", "ethernet", "other" */
    char service_provider[64]; /* mobile operator, cellular only */
    char cellular_gen[8];    /* "2g", "3g", "4g" */
    double font_scale;       /* 1.0 unless the text size setting is raised */
    int  dark;
    int  reduce_motion;
    /* The kernel's major version: 6 on Windows Phone 8.1, 10 on Windows 10
       Mobile, 0 if it could not be read (treated as 8.1). */
    int  nt_major;
    /* The app's window in view pixels and the screen pixels per view pixel,
       as measured at start; 0 when not known. */
    double window_w, window_h, window_scale;
} wp_sysinfo_t;

/* Collect the details.  Call once on the UI thread (it uses WinRT) after
 * phoenix_host_set_data_path and before the host starts. */
void wp_sysinfo_init(void);

/* The collected details, or NULL when wp_sysinfo_init has not run. */
const wp_sysinfo_t *wp_sysinfo(void);

/* Read the phone's light/dark theme again (it can change while the app is
   suspended).  Returns 1 for dark.  UI thread. */
int wp_sysinfo_refresh_dark(void);

#ifdef __cplusplus
}
#endif

#endif
