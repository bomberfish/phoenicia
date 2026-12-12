/*
 * setup_sources.cpp — HTTP-range and picked-file sources for apk_extract.
 *
 * The APK tracker answers /download/<build>/<split> with a 302 to
 * play.googleapis.com, which 302s again to a *.gvt1.com URL.  Only that
 * last URL honours Range (206 + Content-Range; suffix ranges get 416), so
 * redirects are followed by hand and every read is an explicit range
 * against the final URL.  These calls block: run them off the UI thread.
 */
#include "pch.h"
#include "setup_sources.h"

#include <ppltasks.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

using namespace concurrency;
using namespace Platform;
using namespace Windows::Foundation;
using namespace Windows::Storage::Streams;
using namespace Windows::Web::Http;
using namespace Windows::Web::Http::Filters;

namespace PhoeniciaSetup
{

static const wchar_t kTracker[] = L"https://tracker.vendetta.rocks/tracker/download/";

std::string Narrow(String^ s)
{
    if (!s || s->Length() == 0) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s->Data(), s->Length(), NULL, 0, NULL, NULL);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s->Data(), s->Length(), &out[0], n, NULL, NULL);
    return out;
}

static String^ Widen(const std::string &s)
{
    if (s.empty()) return ref new String();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return ref new String(w.c_str(), (unsigned)w.size());
}

static void say(const ApkxSink *sink, int level, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!sink || !sink->log) return;
    va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    sink->log(sink->ctx, level, buf);
}

static std::string describe(Exception^ ex)
{
    char head[32];
    _snprintf(head, sizeof(head), "0x%08x", (unsigned)ex->HResult);
    head[sizeof(head) - 1] = 0;
    std::string m = Narrow(ex->Message);
    for (size_t i = 0; i < m.size(); i++) if (m[i] == '\r' || m[i] == '\n') m[i] = ' ';
    while (!m.empty() && m[m.size() - 1] == ' ') m.erase(m.size() - 1);
    return m.empty() ? std::string(head) : std::string(head) + " " + m;
}

static String^ header(HttpResponseMessage^ r, String^ name)
{
    if (r->Headers->HasKey(name)) return r->Headers->Lookup(name);
    if (r->Content && r->Content->Headers->HasKey(name)) return r->Content->Headers->Lookup(name);
    return nullptr;
}

/* "bytes 0-0/71686076" -> start and total. */
static bool parse_content_range(String^ v, uint64_t *start, uint64_t *total)
{
    unsigned long long a = 0, b = 0, t = 0;
    std::string s = Narrow(v);
    if (sscanf(s.c_str(), "bytes %llu-%llu/%llu", &a, &b, &t) != 3) return false;
    *start = a;
    *total = t;
    return true;
}

HttpRangeSource::HttpRangeSource(const ApkxSink *sink, ReadProgress progress)
    : m_sink(sink), m_progress(progress), m_size(0), m_status(0)
{
    auto filter = ref new HttpBaseProtocolFilter();
    filter->AllowAutoRedirect = false;
    /* 70 MB of APK has no business in the WinINet cache. */
    filter->CacheControl->ReadBehavior = HttpCacheReadBehavior::MostRecent;
    filter->CacheControl->WriteBehavior = HttpCacheWriteBehavior::NoCache;
    m_client = ref new HttpClient(filter);
}

ApkxSource HttpRangeSource::Source()
{
    ApkxSource s;
    s.read = ReadThunk;
    s.ctx = this;
    s.size = m_size;
    return s;
}

int HttpRangeSource::Resolve(const char *build, const char *split)
{
    m_build = build;
    m_split = split;
    std::wstring start(kTracker);
    String^ url = ref new String(start.c_str()) + Widen(m_build) + L"/" + Widen(m_split);

    for (int hop = 0; hop < 6; hop++) {
        HttpResponseMessage^ resp;
        int tries;
        for (tries = 0; ; tries++) {
            try {
                auto msg = ref new HttpRequestMessage(HttpMethod::Get, ref new Uri(url));
                /* The tracker ignores Range or rejects it with 405, so only
                   ask for a byte once we are off the tracker. */
                if (hop > 0) msg->Headers->TryAppendWithoutValidation(L"Range", L"bytes=0-0");
                resp = create_task(m_client->SendRequestAsync(msg,
                           HttpCompletionOption::ResponseHeadersRead)).get();
            } catch (Exception^ ex) {
                if (tries < 2) {
                    say(m_sink, APKX_WARN, "request failed (%s); retrying", describe(ex).c_str());
                    Sleep(1000 * (tries + 1));
                    continue;
                }
                say(m_sink, APKX_ERROR, "could not reach the download server: %s", describe(ex).c_str());
                return -1;
            }
            m_status = (int)resp->StatusCode;
            /* A fresh tracker redirect can pick another CDN host. */
            if (m_status == 503 && tries < 3) {
                say(m_sink, APKX_WARN, "server busy (503); retrying");
                Sleep(500 << tries);
                continue;
            }
            break;
        }

        if (m_status >= 300 && m_status < 400) {
            Uri^ loc = resp->Headers->Location;
            if (!loc) {
                say(m_sink, APKX_ERROR, "redirect %d without a Location", m_status);
                return -1;
            }
            say(m_sink, APKX_INFO, "redirect %d to %s", m_status, Narrow(loc->Host).c_str());
            url = loc->AbsoluteUri;
            continue;
        }
        if (m_status == 206) {
            uint64_t s = 0, total = 0;
            String^ cr = header(resp, L"Content-Range");
            if (!cr || !parse_content_range(cr, &s, &total) || total == 0) {
                say(m_sink, APKX_ERROR, "no usable Content-Range in the reply");
                return -1;
            }
            m_url = url;
            m_size = total;
            say(m_sink, APKX_INFO, "%s.apk: %.1f MB, range requests supported",
                split, total / 1048576.0);
            return 0;
        }
        if (m_status == 404) {
            say(m_sink, APKX_ERROR, "%s is not available for build %s (404)", split, build);
            return -1;
        }
        say(m_sink, APKX_ERROR, "unexpected HTTP %d from %s", m_status, Narrow(ref new String(url->Data())).substr(0, 60).c_str());
        return -1;
    }
    say(m_sink, APKX_ERROR, "too many redirects");
    return -1;
}

int HttpRangeSource::ReadThunk(void *ctx, uint64_t off, uint32_t len, uint8_t *dst)
{
    return static_cast<HttpRangeSource *>(ctx)->Read(off, len, dst);
}

int HttpRangeSource::Read(uint64_t off, uint32_t len, uint8_t *dst)
{
    for (int attempt = 0; attempt < 4; attempt++) {
        if (m_sink->cancel && *m_sink->cancel) return -1;
        int r = ReadOnce(off, len, dst);
        if (r == 0) return 0;
        if (attempt == 3) break;
        /* The CDN URL is signed and expires; get a fresh one. */
        if (r == 2 || attempt >= 1) {
            say(m_sink, APKX_WARN, "getting a fresh download link");
            uint64_t old = m_size;
            if (Resolve(m_build.c_str(), m_split.c_str()) != 0) return -1;
            if (m_size != old) {
                say(m_sink, APKX_ERROR, "the file changed size on the server");
                return -1;
            }
        } else {
            Sleep(1500);
        }
        say(m_sink, APKX_WARN, "retrying the read at %llu", (unsigned long long)off);
    }
    return -1;
}

/* 0 ok, 1 transient failure, 2 the URL looks stale. */
int HttpRangeSource::ReadOnce(uint64_t off, uint32_t len, uint8_t *dst)
{
    if (len == 0) return 0;
    try {
        auto msg = ref new HttpRequestMessage(HttpMethod::Get, ref new Uri(m_url));
        wchar_t range[64];
        _snwprintf(range, 64, L"bytes=%llu-%llu", (unsigned long long)off,
                   (unsigned long long)(off + len - 1));
        range[63] = 0;
        msg->Headers->TryAppendWithoutValidation(L"Range", ref new String(range));
        auto resp = create_task(m_client->SendRequestAsync(msg,
                        HttpCompletionOption::ResponseHeadersRead)).get();
        m_status = (int)resp->StatusCode;
        if (m_status == 403 || m_status == 410 || (m_status >= 300 && m_status < 400)) {
            say(m_sink, APKX_WARN, "HTTP %d for a range read", m_status);
            return 2;
        }
        if (m_status == 200 && !(off == 0 && len == m_size)) {
            say(m_sink, APKX_WARN, "server ignored the range (HTTP 200)");
            return 2;
        }
        if (m_status != 206 && m_status != 200) {
            say(m_sink, APKX_WARN, "HTTP %d for a range read", m_status);
            return 1;
        }
        if (m_status == 206) {
            uint64_t s = 0, total = 0;
            String^ cr = header(resp, L"Content-Range");
            if (!cr || !parse_content_range(cr, &s, &total) || s != off) {
                say(m_sink, APKX_WARN, "reply covers the wrong range");
                return 1;
            }
        }

        auto input = create_task(resp->Content->ReadAsInputStreamAsync()).get();
        uint32_t got = 0;
        while (got < len) {
            if (m_sink->cancel && *m_sink->cancel) return 1;
            uint32_t want = len - got < 65536 ? len - got : 65536;
            auto buf = ref new Buffer(want);
            auto filled = create_task(input->ReadAsync(buf, want, InputStreamOptions::Partial)).get();
            uint32_t n = filled->Length;
            if (n == 0) break;
            auto reader = DataReader::FromBuffer(filled);
            reader->ReadBytes(ArrayReference<uint8_t>(dst + got, n));
            got += n;
            if (m_progress) m_progress(got);
        }
        if (got != len) {
            say(m_sink, APKX_WARN, "connection closed after %u of %u bytes", got, len);
            return 1;
        }
        return 0;
    } catch (Exception^ ex) {
        say(m_sink, APKX_WARN, "range read failed: %s", describe(ex).c_str());
        return 1;
    }
}

StreamSource::StreamSource(IRandomAccessStream^ stream, const ApkxSink *sink)
    : m_stream(stream), m_sink(sink)
{
}

ApkxSource StreamSource::Source()
{
    ApkxSource s;
    s.read = ReadThunk;
    s.ctx = this;
    s.size = m_stream->Size;
    return s;
}

int StreamSource::ReadThunk(void *ctx, uint64_t off, uint32_t len, uint8_t *dst)
{
    StreamSource *self = static_cast<StreamSource *>(ctx);
    try {
        auto input = self->m_stream->GetInputStreamAt(off);
        uint32_t got = 0;
        while (got < len) {
            uint32_t want = len - got < (1u << 20) ? len - got : (1u << 20);
            auto buf = ref new Buffer(want);
            auto filled = create_task(input->ReadAsync(buf, want, InputStreamOptions::None)).get();
            uint32_t n = filled->Length;
            if (n == 0) break;
            DataReader::FromBuffer(filled)->ReadBytes(ArrayReference<uint8_t>(dst + got, n));
            got += n;
        }
        if (got != len) {
            say(self->m_sink, APKX_ERROR, "file ended early (%u of %u bytes at %llu)",
                got, len, (unsigned long long)off);
            return -1;
        }
        return 0;
    } catch (Exception^ ex) {
        say(self->m_sink, APKX_ERROR, "could not read the file: %s", describe(ex).c_str());
        return -1;
    }
}

} // namespace PhoeniciaSetup
