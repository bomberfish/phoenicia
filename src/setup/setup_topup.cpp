/*
 * setup_topup.cpp — data files a resource store made by an earlier version
 * lacks.
 *
 * The store is filled once, by the setup page, with the files that
 * version wanted of Discord's package.  A later version may want more:
 * the guest's time zone rules and locale formats (assets/data/tzdb.bin,
 * intl-locales.bin), without which every time is shown in UTC.  Rather
 * than send the user through setup again, the missing files are fetched
 * here, in the background, from the same package the setup page reads
 * (ranged reads: the package's directory and the two entries, a few
 * hundred kilobytes).  The guest loads them when it starts, so they take
 * effect at the next launch.
 */
#include "pch.h"
#include "apk_assets.h"
#include "apk_extract.h"
#include "setup_install.h"
#include "setup_sources.h"

#include <ppltasks.h>
#include <string>

using namespace PhoeniciaSetup;

extern "C" void host_log(const char *msg);

static const char *const k_data[] = { "tzdb.bin", "intl-locales.bin" };
static volatile long s_cancel;
static volatile long s_running;

static void sink_log(void *, int level, const char *msg)
{
    char lb[300];
    _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[store] %s%s", level == APKX_ERROR ? "error: " : "", msg ? msg : "");
    host_log(lb);
}

static void sink_progress(void *, const char *, uint64_t, uint64_t)
{
}

extern "C" void apk_assets_top_up(void)
{
    bool missing = false;
    for (size_t i = 0; i < _countof(k_data); i++)
        if (!apk_assets_has_data(k_data[i])) missing = true;
    if (!missing || InterlockedExchange(&s_running, 1)) return;

    concurrency::create_task([]() {
        static ApkxSink sink;
        sink.log = sink_log;
        sink.progress = sink_progress;
        sink.cancel = &s_cancel;
        sink.ctx = nullptr;
        int got = 0;
        try {
            host_log("[store] fetching the data files this store lacks");
            HttpRangeSource http(&sink, nullptr);
            if (http.Resolve(SETUP_BUILD, "base") == 0) {
                ApkxSource src = http.Source();
                ApkxZip *zip = apkx_open(&src, &sink);
                if (zip) {
                    for (size_t i = 0; i < _countof(k_data); i++) {
                        if (apk_assets_has_data(k_data[i])) continue;
                        std::string entry = std::string("assets/data/") + k_data[i];
                        size_t len = 0;
                        uint8_t *data = apkx_read_entry(zip, entry.c_str(), &len);
                        if (data && len > 0 && apk_assets_write_data(k_data[i], data, len) == 0) got++;
                        free(data);
                    }
                    apkx_close(zip);
                }
            }
        } catch (...) {
        }
        char lb[120];
        _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[store] %d data file(s) fetched%s", got,
                    got ? ": in use from the next launch" : "");
        host_log(lb);
        InterlockedExchange(&s_running, 0);
    });
}
