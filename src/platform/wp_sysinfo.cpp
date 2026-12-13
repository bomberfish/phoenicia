/*
 * wp_sysinfo.cpp — device, OS and locale details for DeviceInfo.constants.
 *
 * Collected once on the UI thread before the host starts (some of the WinRT
 * classes used here want the UI thread).  Every source is optional: a value
 * that can't be read stays empty and host_deviceinfo.c leaves the field out
 * or sends a constant.
 *
 * Sources:
 *   - HKLM\SYSTEM\Versions                      OS build (8.10.14234.375)
 *   - HKLM\SYSTEM\Platform\DeviceTargetingInfo  model, RM code, SoC
 *   - EasClientDeviceInformation                manufacturer, product, name
 *   - GlobalMemoryStatusEx / NtPowerInformation  RAM, max CPU clock
 *   - Calendar, GlobalizationPreferences, NLS    time zone, languages, locale
 *   - NetworkInformation                        connection type, operator
 *   - UISettings, Application                   text scale, motion, theme
 *
 * The registry functions and GlobalMemoryStatusEx are hidden from the phone
 * SDK headers (desktop partition), so they are looked up at run time.
 */
#include "pch.h"
#include "wp_sysinfo.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

using namespace Platform;

extern "C" void host_log(const char *msg);

static wp_sysinfo_t s_info;
static int s_ready;

/* ---- string helpers ---- */

static void put_utf8(char *out, size_t cap, const wchar_t *w, int wlen)
{
    int n;
    out[0] = 0;
    if (!w || cap == 0) return;
    n = WideCharToMultiByte(CP_UTF8, 0, w, wlen, out, (int)cap - 1, NULL, NULL);
    if (n < 0) n = 0;
    out[n] = 0;
    /* wlen == -1 counts the terminator */
    if (n > 0 && out[n - 1] == 0) n--;
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) out[--n] = 0;
}

static void put_pstr(char *out, size_t cap, String^ s)
{
    out[0] = 0;
    if (s == nullptr || s->Length() == 0) return;
    put_utf8(out, cap, s->Data(), (int)s->Length());
}

static void copy_str(char *out, size_t cap, const char *s)
{
    if (!s) { out[0] = 0; return; }
    strncpy(out, s, cap - 1);
    out[cap - 1] = 0;
}

/* ---- run-time lookups of functions the SDK headers hide ---- */

/* In WindowsPhoneCore.lib, but outside the headers' app partition. */
extern "C" {
WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName);
WINBASEAPI HMODULE WINAPI LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile,
                                         DWORD dwFlags);
}

static FARPROC find_proc(const wchar_t *const *dlls, const char *name)
{
    int i;
    for (i = 0; dlls[i]; i++) {
        HMODULE h = GetModuleHandleW(dlls[i]);
        if (!h) h = LoadLibraryExW(dlls[i], NULL, 0);
        if (h) {
            FARPROC p = GetProcAddress(h, name);
            if (p) return p;
        }
    }
    return NULL;
}

static const wchar_t *const k_reg_dlls[] = {
    L"kernelbase.dll", L"advapi32.dll", L"advapi32legacy.dll", NULL
};
static const wchar_t *const k_kernel_dlls[] = {
    L"kernelbase.dll", L"kernel32.dll", L"kernel32legacy.dll", NULL
};

typedef LONG (WINAPI *pfn_RegOpenKeyExW)(HKEY, LPCWSTR, DWORD, DWORD, HKEY *);
typedef LONG (WINAPI *pfn_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD,
                                            LPBYTE, LPDWORD);
typedef LONG (WINAPI *pfn_RegCloseKey)(HKEY);

static pfn_RegOpenKeyExW    s_RegOpenKeyExW;
static pfn_RegQueryValueExW s_RegQueryValueExW;
static pfn_RegCloseKey      s_RegCloseKey;

#define SI_HKLM      ((HKEY)(ULONG_PTR)((LONG)0x80000002))
#define SI_KEY_READ  0x20019
#define SI_REG_SZ        1
#define SI_REG_EXPAND_SZ 2
#define SI_REG_DWORD     4

/* Last registry error (0 when every read worked), for the log line. */
static LONG s_reg_err;

static HKEY reg_open(const wchar_t *path)
{
    HKEY k = NULL;
    LONG r;
    if (!s_RegOpenKeyExW) return NULL;
    r = s_RegOpenKeyExW(SI_HKLM, path, 0, SI_KEY_READ, &k);
    if (r != 0) { s_reg_err = r; return NULL; }
    return k;
}

static void reg_close(HKEY k)
{
    if (k && s_RegCloseKey) s_RegCloseKey(k);
}

/* REG_SZ as UTF-8, REG_DWORD as decimal.  Empty on any failure. */
static int reg_str(HKEY k, const wchar_t *name, char *out, size_t cap)
{
    BYTE buf[512];
    DWORD type = 0, size = sizeof(buf) - sizeof(wchar_t);
    LONG r;
    out[0] = 0;
    if (!k || !s_RegQueryValueExW) return 0;
    r = s_RegQueryValueExW(k, name, NULL, &type, buf, &size);
    if (r != 0) { s_reg_err = r; return 0; }
    if (type == SI_REG_SZ || type == SI_REG_EXPAND_SZ) {
        buf[size] = 0;
        buf[size + 1] = 0;
        put_utf8(out, cap, (const wchar_t *)buf, -1);
    } else if (type == SI_REG_DWORD && size >= 4) {
        DWORD v;
        memcpy(&v, buf, 4);
        _snprintf(out, cap, "%lu", (unsigned long)v);
        out[cap - 1] = 0;
    }
    return out[0] != 0;
}

/* ---- which Windows this is ----
 * The package is a Windows Phone 8.1 one (NT 6.3) and Windows 10 Mobile
 * (NT 10.0) runs it too.  GetVersionEx is not in the phone's headers and
 * tells old apps an old version anyway; RtlGetVersion says what the kernel
 * is.  The second opinion is the kernel's own page of shared data, which is
 * mapped read-only at the same address in every process of every NT:
 * NtMajorVersion and NtMinorVersion sit at 0x26C and 0x270 in it (and, from
 * NT 10 on, NtBuildNumber at 0x260).  Zero when neither could be read,
 * which is then treated as 8.1. */
typedef struct {
    ULONG size, major, minor, build, platform;
    WCHAR csd[128];
} si_osver;
typedef LONG (WINAPI *pfn_RtlGetVersion)(si_osver *);

static unsigned s_nt_major, s_nt_minor, s_nt_build;

static void read_nt_version(void)
{
    static const wchar_t *const ntdll[] = { L"ntdll.dll", NULL };
    pfn_RtlGetVersion rgv = (pfn_RtlGetVersion)find_proc(ntdll, "RtlGetVersion");
    unsigned shared_major = 0, shared_minor = 0, shared_build = 0;
    char line[200];

    if (rgv) {
        si_osver v;
        memset(&v, 0, sizeof(v));
        v.size = sizeof(v);
        if (rgv(&v) == 0) {
            s_nt_major = v.major;
            s_nt_minor = v.minor;
            s_nt_build = v.build;
        }
    }
    __try {
        shared_major = *(const volatile ULONG *)(ULONG_PTR)0x7FFE026C;
        shared_minor = *(const volatile ULONG *)(ULONG_PTR)0x7FFE0270;
        if (shared_major >= 10)
            shared_build = *(const volatile ULONG *)(ULONG_PTR)0x7FFE0260;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        shared_major = shared_minor = shared_build = 0;
    }
    /* A version lie can only make RtlGetVersion say less than the truth. */
    if (shared_major > s_nt_major && shared_major < 100) {
        s_nt_major = shared_major;
        s_nt_minor = shared_minor;
        s_nt_build = shared_build;
    }

    _snprintf(line, sizeof(line),
              "[deviceinfo] kernel: NT %u.%u build %u (RtlGetVersion %s, shared data says %u.%u): %s",
              s_nt_major, s_nt_minor, s_nt_build, rgv ? "found" : "absent",
              shared_major, shared_minor,
              s_nt_major >= 10 ? "Windows 10 Mobile" : "Windows Phone 8.1");
    line[sizeof(line) - 1] = 0;
    host_log(line);
}

/* ---- OS build: MajorVersion.MinorVersion.QFELevel.BuildNumber ---- */

/* Windows 10 Mobile: "10.0.<build>.<update revision>".  Only reached when
   the 8.1 key below gave nothing and the kernel is NT 10. */
static void read_os_version_10(void)
{
    char build[16] = "", ubr[16] = "";
    HKEY k = reg_open(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion");
    if (k) {
        reg_str(k, L"CurrentBuildNumber", build, sizeof(build));
        reg_str(k, L"UBR", ubr, sizeof(ubr));
        reg_close(k);
    }
    if (!build[0] && s_nt_build)
        _snprintf(build, sizeof(build), "%u", s_nt_build);
    build[sizeof(build) - 1] = 0;
    if (build[0] && ubr[0])
        _snprintf(s_info.os_version, sizeof(s_info.os_version),
                  "%u.%u.%s.%s", s_nt_major, s_nt_minor, build, ubr);
    else if (build[0])
        _snprintf(s_info.os_version, sizeof(s_info.os_version),
                  "%u.%u.%s", s_nt_major, s_nt_minor, build);
    else
        _snprintf(s_info.os_version, sizeof(s_info.os_version),
                  "%u.%u", s_nt_major, s_nt_minor);
    s_info.os_version[sizeof(s_info.os_version) - 1] = 0;
}

static void read_os_version(void)
{
    char major[16], minor[16], qfe[16], build[16];
    HKEY k = reg_open(L"SYSTEM\\Versions");
    if (k) {
        reg_str(k, L"MajorVersion", major, sizeof(major));
        reg_str(k, L"MinorVersion", minor, sizeof(minor));
        reg_str(k, L"QFELevel", qfe, sizeof(qfe));
        if (!qfe[0]) reg_str(k, L"ParentBranchBuild", qfe, sizeof(qfe));
        reg_str(k, L"BuildNumber", build, sizeof(build));
        reg_close(k);
        if (major[0] && minor[0] && qfe[0] && build[0])
            _snprintf(s_info.os_version, sizeof(s_info.os_version),
                      "%s.%s.%s.%s", major, minor, qfe, build);
        else if (major[0] && minor[0])
            _snprintf(s_info.os_version, sizeof(s_info.os_version),
                      "%s.%s", major, minor);
        s_info.os_version[sizeof(s_info.os_version) - 1] = 0;
    }
    /* Windows 10 Mobile keeps its build elsewhere, if the 8.1 key is gone. */
    if (!s_info.os_version[0] && s_nt_major >= 10)
        read_os_version_10();
    /* Every other phone this package installs on (OSMinVersion 6.3.1) runs 8.1. */
    if (!s_info.os_version[0])
        copy_str(s_info.os_version, sizeof(s_info.os_version), "8.10");
}

/* ---- device identity ---- */

static void make_brand(const char *mfr)
{
    /* Android's Build.BRAND is a lowercase vendor name. */
    size_t i;
    if (!mfr[0]) return;
    if (_strnicmp(mfr, "Microsoft", 9) == 0) {
        copy_str(s_info.brand, sizeof(s_info.brand), "microsoft");
        return;
    }
    copy_str(s_info.brand, sizeof(s_info.brand), mfr);
    for (i = 0; s_info.brand[i]; i++) {
        char c = s_info.brand[i];
        if (c >= 'A' && c <= 'Z') s_info.brand[i] = (char)(c - 'A' + 'a');
    }
}

static void make_soc(const char *ver)
{
    /* PhoneSOCVersion is the Qualcomm part number: "8960" on a Lumia 1020. */
    if (!ver[0]) return;
    if (ver[0] >= '0' && ver[0] <= '9')
        _snprintf(s_info.soc, sizeof(s_info.soc), "Qualcomm MSM%s", ver);
    else
        _snprintf(s_info.soc, sizeof(s_info.soc), "%s", ver);
    s_info.soc[sizeof(s_info.soc) - 1] = 0;
}

static void read_device(void)
{
    char soc[32] = "";
    HKEY k = reg_open(L"SYSTEM\\Platform\\DeviceTargetingInfo");
    if (k) {
        reg_str(k, L"PhoneManufacturer", s_info.manufacturer, sizeof(s_info.manufacturer));
        reg_str(k, L"PhoneModelName", s_info.model, sizeof(s_info.model));
        reg_str(k, L"PhoneManufacturerModelName", s_info.product, sizeof(s_info.product));
        reg_str(k, L"PhoneHardwareVariant", s_info.device, sizeof(s_info.device));
        reg_str(k, L"PhoneSOCVersion", soc, sizeof(soc));
        reg_close(k);
    }

    try {
        auto eas = ref new Windows::Security::ExchangeActiveSyncProvisioning::EasClientDeviceInformation();
        if (!s_info.manufacturer[0])
            put_pstr(s_info.manufacturer, sizeof(s_info.manufacturer), eas->SystemManufacturer);
        if (!s_info.product[0])
            put_pstr(s_info.product, sizeof(s_info.product), eas->SystemProductName);
        put_pstr(s_info.device_name, sizeof(s_info.device_name), eas->FriendlyName);
    } catch (Exception^) {
    } catch (...) {
    }

    /* "RM-875_eu_euro1_231" -> device "RM-875" */
    if (!s_info.device[0] && s_info.product[0]) {
        char *us;
        copy_str(s_info.device, sizeof(s_info.device), s_info.product);
        us = strchr(s_info.device, '_');
        if (us) *us = 0;
    }
    if (!s_info.model[0])
        copy_str(s_info.model, sizeof(s_info.model),
                 s_info.product[0] ? s_info.product : "Windows Phone");
    make_brand(s_info.manufacturer);

    if (!soc[0]) {
        HKEY cpu = reg_open(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0");
        if (cpu) {
            char name[96];
            if (reg_str(cpu, L"ProcessorNameString", name, sizeof(name)))
                copy_str(s_info.soc, sizeof(s_info.soc), name);
            reg_close(cpu);
        }
    } else {
        make_soc(soc);
    }
}

/* ---- memory and CPU ---- */

typedef struct {
    DWORD dwLength;
    DWORD dwMemoryLoad;
    unsigned long long ullTotalPhys;
    unsigned long long ullAvailPhys;
    unsigned long long ullTotalPageFile;
    unsigned long long ullAvailPageFile;
    unsigned long long ullTotalVirtual;
    unsigned long long ullAvailVirtual;
    unsigned long long ullAvailExtendedVirtual;
} si_memstatus;
typedef BOOL (WINAPI *pfn_GlobalMemoryStatusEx)(si_memstatus *);

typedef struct {
    ULONG Number, MaxMhz, CurrentMhz, MhzLimit, MaxIdleState, CurrentIdleState;
} si_ppi;
typedef LONG (WINAPI *pfn_NtPowerInformation)(int, PVOID, ULONG, PVOID, ULONG);

static void read_hardware(void)
{
    pfn_GlobalMemoryStatusEx gms =
        (pfn_GlobalMemoryStatusEx)find_proc(k_kernel_dlls, "GlobalMemoryStatusEx");
    static const wchar_t *const ntdll[] = { L"ntdll.dll", NULL };
    pfn_NtPowerInformation npi =
        (pfn_NtPowerInformation)find_proc(ntdll, "NtPowerInformation");
    SYSTEM_INFO si;
    unsigned long max_mhz = 0;

    if (gms) {
        si_memstatus ms;
        memset(&ms, 0, sizeof(ms));
        ms.dwLength = sizeof(ms);
        if (gms(&ms) && ms.ullTotalPhys)
            _snprintf(s_info.ram_gb, sizeof(s_info.ram_gb), "%.2f",
                      (double)ms.ullTotalPhys / 1073741824.0);
    }

    memset(&si, 0, sizeof(si));
    GetNativeSystemInfo(&si);
    if (npi && si.dwNumberOfProcessors > 0 && si.dwNumberOfProcessors <= 64) {
        si_ppi ppi[64];
        ULONG n = si.dwNumberOfProcessors;
        memset(ppi, 0, sizeof(ppi));
        /* ProcessorInformation = 11 */
        if (npi(11, NULL, 0, ppi, (ULONG)(n * sizeof(si_ppi))) == 0) {
            ULONG i;
            for (i = 0; i < n; i++)
                if (ppi[i].MaxMhz > max_mhz) max_mhz = ppi[i].MaxMhz;
        }
    }
    if (!max_mhz) {
        HKEY cpu = reg_open(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0");
        if (cpu) {
            char mhz[16];
            if (reg_str(cpu, L"~MHz", mhz, sizeof(mhz)))
                max_mhz = strtoul(mhz, NULL, 10);
            reg_close(cpu);
        }
    }
    if (max_mhz)
        _snprintf(s_info.cpu_ghz, sizeof(s_info.cpu_ghz), "%.2f", max_mhz / 1000.0);
}

/* ---- time zone ---- */

/* Fallback when Calendar has no IANA id: the common Windows zone keys. */
static const struct { const char *win, *iana; } k_zones[] = {
    { "UTC", "Etc/UTC" },
    { "GMT Standard Time", "Europe/London" },
    { "Greenwich Standard Time", "Atlantic/Reykjavik" },
    { "W. Europe Standard Time", "Europe/Berlin" },
    { "Romance Standard Time", "Europe/Paris" },
    { "Central Europe Standard Time", "Europe/Budapest" },
    { "Central European Standard Time", "Europe/Warsaw" },
    { "E. Europe Standard Time", "Europe/Chisinau" },
    { "FLE Standard Time", "Europe/Kiev" },
    { "GTB Standard Time", "Europe/Bucharest" },
    { "Russian Standard Time", "Europe/Moscow" },
    { "Turkey Standard Time", "Europe/Istanbul" },
    { "Israel Standard Time", "Asia/Jerusalem" },
    { "South Africa Standard Time", "Africa/Johannesburg" },
    { "Arabian Standard Time", "Asia/Dubai" },
    { "India Standard Time", "Asia/Kolkata" },
    { "SE Asia Standard Time", "Asia/Bangkok" },
    { "China Standard Time", "Asia/Shanghai" },
    { "Singapore Standard Time", "Asia/Singapore" },
    { "Taipei Standard Time", "Asia/Taipei" },
    { "Tokyo Standard Time", "Asia/Tokyo" },
    { "Korea Standard Time", "Asia/Seoul" },
    { "AUS Eastern Standard Time", "Australia/Sydney" },
    { "E. Australia Standard Time", "Australia/Brisbane" },
    { "W. Australia Standard Time", "Australia/Perth" },
    { "New Zealand Standard Time", "Pacific/Auckland" },
    { "Hawaiian Standard Time", "Pacific/Honolulu" },
    { "Alaskan Standard Time", "America/Anchorage" },
    { "Pacific Standard Time", "America/Los_Angeles" },
    { "Mountain Standard Time", "America/Denver" },
    { "US Mountain Standard Time", "America/Phoenix" },
    { "Central Standard Time", "America/Chicago" },
    { "Canada Central Standard Time", "America/Regina" },
    { "Eastern Standard Time", "America/New_York" },
    { "Atlantic Standard Time", "America/Halifax" },
    { "Newfoundland Standard Time", "America/St_Johns" },
    { "Central Standard Time (Mexico)", "America/Mexico_City" },
    { "SA Pacific Standard Time", "America/Bogota" },
    { "E. South America Standard Time", "America/Sao_Paulo" },
    { "Argentina Standard Time", "America/Argentina/Buenos_Aires" },
};

static void read_timezone(void)
{
    DYNAMIC_TIME_ZONE_INFORMATION dtz;
    DWORD r;

    try {
        auto cal = ref new Windows::Globalization::Calendar();
        put_pstr(s_info.timezone, sizeof(s_info.timezone), cal->GetTimeZone());
    } catch (Exception^) {
    } catch (...) {
    }

    memset(&dtz, 0, sizeof(dtz));
    r = GetDynamicTimeZoneInformation(&dtz);
    if (r != TIME_ZONE_ID_INVALID) {
        LONG bias = dtz.Bias;
        if (r == TIME_ZONE_ID_DAYLIGHT) bias += dtz.DaylightBias;
        else bias += dtz.StandardBias;
        s_info.utc_offset_secs = -bias * 60;
        if (!s_info.timezone[0]) {
            char key[128];
            size_t i;
            put_utf8(key, sizeof(key), dtz.TimeZoneKeyName, -1);
            for (i = 0; i < sizeof(k_zones) / sizeof(k_zones[0]); i++)
                if (strcmp(key, k_zones[i].win) == 0) {
                    copy_str(s_info.timezone, sizeof(s_info.timezone), k_zones[i].iana);
                    break;
                }
        }
    }
    if (!s_info.timezone[0] && s_info.utc_offset_secs == 0)
        copy_str(s_info.timezone, sizeof(s_info.timezone), "Etc/UTC");
}

/* ---- languages and regional format ---- */

static void read_locale(void)
{
    wchar_t wbuf[LOCALE_NAME_MAX_LENGTH];

    try {
        auto langs = Windows::System::UserProfile::GlobalizationPreferences::Languages;
        unsigned i;
        for (i = 0; i < langs->Size && s_info.nlanguages < WP_SYSINFO_MAX_LANGS; i++) {
            char *slot = s_info.languages[s_info.nlanguages];
            put_pstr(slot, sizeof(s_info.languages[0]), langs->GetAt(i));
            if (slot[0]) s_info.nlanguages++;
        }
    } catch (Exception^) {
    } catch (...) {
    }

    if (GetUserDefaultLocaleName(wbuf, LOCALE_NAME_MAX_LENGTH) > 0)
        put_utf8(s_info.format_locale, sizeof(s_info.format_locale), wbuf, -1);

    if (s_info.nlanguages > 0)
        copy_str(s_info.locale, sizeof(s_info.locale), s_info.languages[0]);
    else if (s_info.format_locale[0])
        copy_str(s_info.locale, sizeof(s_info.locale), s_info.format_locale);
    else
        copy_str(s_info.locale, sizeof(s_info.locale), "en-US");
    if (s_info.nlanguages == 0) {
        copy_str(s_info.languages[0], sizeof(s_info.languages[0]), s_info.locale);
        s_info.nlanguages = 1;
    }
    if (!s_info.format_locale[0])
        copy_str(s_info.format_locale, sizeof(s_info.format_locale), s_info.locale);

    /* Windows short date patterns use the same letters as Java's
       SimpleDateFormat for the numeric forms ("M/d/yyyy", "dd.MM.yyyy"). */
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SSHORTDATE,
                        wbuf, LOCALE_NAME_MAX_LENGTH) > 0)
        put_utf8(s_info.short_date, sizeof(s_info.short_date), wbuf, -1);
}

/* ---- network ---- */

static void read_network(void)
{
    using namespace Windows::Networking::Connectivity;
    try {
        ConnectionProfile^ p = NetworkInformation::GetInternetConnectionProfile();
        if (p == nullptr) return;
        unsigned iana = 0;
        if (p->NetworkAdapter != nullptr)
            iana = p->NetworkAdapter->IanaInterfaceType;
        if (p->IsWwanConnectionProfile || iana == 243 || iana == 244) {
            copy_str(s_info.network_type, sizeof(s_info.network_type), "cellular");
            put_pstr(s_info.service_provider, sizeof(s_info.service_provider), p->ProfileName);
            auto d = p->WwanConnectionProfileDetails;
            if (d != nullptr) {
                unsigned dc = (unsigned)d->GetCurrentDataClass();
                const char *gen = NULL;
                if (dc & (unsigned)WwanDataClass::LteAdvanced)
                    gen = "4g";
                else if (dc & ((unsigned)WwanDataClass::Umts | (unsigned)WwanDataClass::Hsdpa |
                               (unsigned)WwanDataClass::Hsupa | (unsigned)WwanDataClass::Cdma1xEvdo |
                               (unsigned)WwanDataClass::Cdma1xEvdoRevA |
                               (unsigned)WwanDataClass::Cdma1xEvdoRevB |
                               (unsigned)WwanDataClass::Cdma1xEvdv |
                               (unsigned)WwanDataClass::Cdma3xRtt | (unsigned)WwanDataClass::CdmaUmb))
                    gen = "3g";
                else if (dc & ((unsigned)WwanDataClass::Gprs | (unsigned)WwanDataClass::Edge |
                               (unsigned)WwanDataClass::Cdma1xRtt))
                    gen = "2g";
                if (gen) copy_str(s_info.cellular_gen, sizeof(s_info.cellular_gen), gen);
            }
        } else if (p->IsWlanConnectionProfile || iana == 71) {
            copy_str(s_info.network_type, sizeof(s_info.network_type), "wifi");
        } else if (iana == 6) {
            copy_str(s_info.network_type, sizeof(s_info.network_type), "ethernet");
        } else {
            copy_str(s_info.network_type, sizeof(s_info.network_type), "other");
        }
    } catch (Exception^) {
    } catch (...) {
    }
}

/* ---- display preferences ---- */

static void read_ui(void)
{
    s_info.font_scale = 1.0;
    s_info.dark = 1;
    try {
        auto ui = ref new Windows::UI::ViewManagement::UISettings();
        s_info.reduce_motion = ui->AnimationsEnabled ? 0 : 1;
        double scale = ui->TextScaleFactor;
        if (scale >= 0.5 && scale <= 4.0) s_info.font_scale = scale;
    } catch (Exception^) {
    } catch (...) {
    }
    /* The window and its scale.  host_deviceinfo.c sends the Lumia 1020's
       (384 x 640 at 2) on 8.1 as it always has, and these on Windows 10
       Mobile, whose phones come in other sizes. */
    try {
        auto win = Windows::UI::Xaml::Window::Current;
        if (win != nullptr) {
            s_info.window_w = win->Bounds.Width;
            s_info.window_h = win->Bounds.Height;
        }
        s_info.window_scale = Windows::Graphics::Display::DisplayInformation::GetForCurrentView()
                                  ->RawPixelsPerViewPixel;
    } catch (Exception^) {
    } catch (...) {
    }
    wp_sysinfo_refresh_dark();
}

/* The phone's theme as it is now.  The background brush of the current
   theme says it best; the app's RequestedTheme is the fallback.  UI thread. */
extern "C" int wp_sysinfo_refresh_dark(void)
{
    int dark = s_info.dark;
    try {
        auto app = Windows::UI::Xaml::Application::Current;
        if (app != nullptr) {
            dark = app->RequestedTheme == Windows::UI::Xaml::ApplicationTheme::Dark;
            auto bg = dynamic_cast<Windows::UI::Xaml::Media::SolidColorBrush^>(
                app->Resources->Lookup("PhoneBackgroundBrush"));
            if (bg != nullptr)
                dark = ((int)bg->Color.R + bg->Color.G + bg->Color.B) < 384;
        }
    } catch (Exception^) {
    } catch (...) {
    }
    s_info.dark = dark;
    return dark;
}

/* ---- vendor id: one random UUID per install, kept in LocalFolder ----
 * The file is .dat, not .txt: deploy.sh drops *.txt (logs) from the app
 * data it restores after a reinstall. */

static void read_vendor_id(void)
{
    char path[600];
    FILE *f;
    try {
        String^ dir = Windows::Storage::ApplicationData::Current->LocalFolder->Path;
        put_pstr(path, sizeof(path) - 20, dir);
    } catch (Exception^) {
        path[0] = 0;
    } catch (...) {
        path[0] = 0;
    }
    if (path[0]) {
        strcat(path, "\\vendor_id.dat");
        f = fopen(path, "rb");
        if (f) {
            size_t n = fread(s_info.vendor_id, 1, 36, f);
            fclose(f);
            s_info.vendor_id[n] = 0;
            if (n == 36 && s_info.vendor_id[8] == '-' && s_info.vendor_id[23] == '-')
                return;
            s_info.vendor_id[0] = 0;
        }
    }

    {
        GUID g;
        if (CoCreateGuid(&g) != S_OK) {
            /* CoCreateGuid failing is not expected; a time-based id is
               still unique enough for analytics. */
            memset(&g, 0, sizeof(g));
            g.Data1 = (unsigned long)GetTickCount64();
            g.Data2 = (unsigned short)GetCurrentProcessId();
        }
        _snprintf(s_info.vendor_id, sizeof(s_info.vendor_id),
                  "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  (unsigned long)g.Data1, g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
                  g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
        s_info.vendor_id[sizeof(s_info.vendor_id) - 1] = 0;
    }
    if (path[0]) {
        f = fopen(path, "wb");
        if (f) { fwrite(s_info.vendor_id, 1, strlen(s_info.vendor_id), f); fclose(f); }
    }
}

extern "C" void wp_sysinfo_init(void)
{
    char line[768];

    if (s_ready) return;
    memset(&s_info, 0, sizeof(s_info));

    s_RegOpenKeyExW    = (pfn_RegOpenKeyExW)find_proc(k_reg_dlls, "RegOpenKeyExW");
    s_RegQueryValueExW = (pfn_RegQueryValueExW)find_proc(k_reg_dlls, "RegQueryValueExW");
    s_RegCloseKey      = (pfn_RegCloseKey)find_proc(k_reg_dlls, "RegCloseKey");
    if (!s_RegOpenKeyExW || !s_RegQueryValueExW || !s_RegCloseKey) {
        s_RegOpenKeyExW = NULL;
        s_reg_err = -1;
    }

    read_nt_version();
    s_info.nt_major = (int)s_nt_major;
    read_os_version();
    read_device();
    read_hardware();
    read_timezone();
    read_locale();
    read_network();
    read_ui();
    read_vendor_id();
    s_ready = 1;

    _snprintf(line, sizeof(line), "[deviceinfo] window %.0f x %.0f view px at %.2f px per view px",
              s_info.window_w, s_info.window_h, s_info.window_scale);
    line[sizeof(line) - 1] = 0;
    host_log(line);

    _snprintf(line, sizeof(line),
              "[deviceinfo] %s %s (%s, %s) os %s soc %s ram %s GiB cpu %s GHz "
              "tz %s %+d locale %s/%s net %s%s%s dark %d scale %.2f reg %s(%ld)",
              s_info.manufacturer, s_info.model, s_info.device, s_info.product,
              s_info.os_version,
              s_info.soc[0] ? s_info.soc : "?",
              s_info.ram_gb[0] ? s_info.ram_gb : "?",
              s_info.cpu_ghz[0] ? s_info.cpu_ghz : "?",
              s_info.timezone, s_info.utc_offset_secs,
              s_info.locale, s_info.format_locale,
              s_info.network_type[0] ? s_info.network_type : "none",
              s_info.cellular_gen[0] ? " " : "", s_info.cellular_gen,
              s_info.dark, s_info.font_scale,
              s_reg_err ? "err" : "ok", (long)s_reg_err);
    line[sizeof(line) - 1] = 0;
    host_log(line);
}

extern "C" const wp_sysinfo_t *wp_sysinfo(void)
{
    return s_ready ? &s_info : NULL;
}
