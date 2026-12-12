/*
 * setup_sources.h — random-access ApkxSources for the setup screen:
 * HTTP Range requests against the CDN URL the APK tracker redirects to,
 * and a picked file's stream.  All calls block; use them off the UI thread.
 */
#pragma once

#include "apk_extract.h"

#include <functional>
#include <string>

namespace PhoeniciaSetup
{
    /* Bytes of the read in flight so far (for a smooth progress bar). */
    typedef std::function<void(uint64_t received)> ReadProgress;

    class HttpRangeSource
    {
    public:
        HttpRangeSource(const ApkxSink *sink, ReadProgress progress);

        /* Follow the tracker's redirects for <build>/<split> to the final
           URL and learn the file size.  0 on success. */
        int Resolve(const char *build, const char *split);

        ApkxSource Source();
        uint64_t Size() const { return m_size; }

        /* Last HTTP status seen, for error messages. */
        int LastStatus() const { return m_status; }

    private:
        static int ReadThunk(void *ctx, uint64_t off, uint32_t len, uint8_t *dst);
        int Read(uint64_t off, uint32_t len, uint8_t *dst);
        int ReadOnce(uint64_t off, uint32_t len, uint8_t *dst);

        const ApkxSink *m_sink;
        ReadProgress m_progress;
        Windows::Web::Http::HttpClient^ m_client;
        std::string m_build, m_split;
        Platform::String^ m_url;
        uint64_t m_size;
        int m_status;
    };

    class StreamSource
    {
    public:
        StreamSource(Windows::Storage::Streams::IRandomAccessStream^ stream, const ApkxSink *sink);
        ApkxSource Source();

    private:
        static int ReadThunk(void *ctx, uint64_t off, uint32_t len, uint8_t *dst);
        Windows::Storage::Streams::IRandomAccessStream^ m_stream;
        const ApkxSink *m_sink;
    };

    std::string Narrow(Platform::String^ s);
}
