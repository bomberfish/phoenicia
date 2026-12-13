/*
 * wp_audio.cpp — microphone and speaker through WASAPI (see wp_audio.h).
 *
 * WASAPI is the one audio API a Windows Phone 8.1 app has that gives small
 * blocks of PCM at a steady pace, in both directions.  On the phone it is
 * shared mode only and locked to the mixer's own format (44.1 or 48 kHz,
 * 16-bit or float, one or two channels), with no conversion offered: so
 * each stream is opened in whatever GetMixFormat says and converted here
 * to and from mono 16-bit at the rate the caller asked for.
 *
 * The conversion is linear interpolation.  That is good enough for speech
 * between 48 kHz and 44.1 kHz; going down to 16 kHz it lets some aliasing
 * through, and a proper low-pass belongs here if that is ever heard.
 *
 * A stream for a call is opened on the communications device with the
 * communications category, which is what routes it to the earpiece and
 * gives it priority (the routing also wants ID_CAP_VOIP in
 * WindowsPhoneReservedAppInfo.xml).  The system does no echo cancelling:
 * that is the voice engine's.
 *
 * Each stream has a thread of its own that waits on the stream's event.
 * What was opened (rates, channels, buffer) is logged, once per start.
 */
#include "pch.h"
#include "wp_audio.h"

#include <vector>
#include <math.h>
#include <string.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#pragma comment(lib, "mmdevapi.lib")

using namespace Microsoft::WRL;
using namespace Platform;
using namespace Windows::Media::Devices;

extern "C" void host_log(const char *msg);

static void say(const char *fmt, long a = 0, long b = 0, long c = 0, long d = 0)
{
    char lb[240];
    _snprintf(lb, sizeof(lb), fmt, a, b, c, d);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* ---- opening a device ---- */

class Activated : public RuntimeClass<RuntimeClassFlags<ClassicCom>, FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    Activated() : hr(E_FAIL), done(CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS)) { }
    ~Activated() { if (done) CloseHandle(done); }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation *op)
    {
        HRESULT result = E_FAIL;
        ComPtr<IUnknown> unk;
        hr = op->GetActivateResult(&result, &unk);
        if (SUCCEEDED(hr)) hr = result;
        if (SUCCEEDED(hr) && unk) hr = unk.As(&client);
        SetEvent(done);
        return S_OK;
    }
    HRESULT hr;
    HANDLE done;
    ComPtr<IAudioClient2> client;
};

static HRESULT activate_here(String^ id, ComPtr<Activated> handler)
{
    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    return ActivateAudioInterfaceAsync(id->Data(), __uuidof(IAudioClient2), nullptr, handler.Get(), &op);
}

/* The client for the default microphone or speaker.  Asked for on the
   calling thread first; some systems want the request made on the UI
   thread, so that is tried next. */
static HRESULT open_client(bool capture, int purpose, ComPtr<IAudioClient2> &out)
{
    String^ id;
    try {
        /* Playback is a communications stream on the communications endpoint:
           a live communications stream makes Windows duck every other
           ("Other") playback, which once silenced the call.  As a
           communications stream it is the call, not something ducked by it.
           AudioRoutingManager then puts it on the loudspeaker or the earpiece
           (see set_audio_route).  A call's microphone is one too. */
        AudioDeviceRole role = (!capture || purpose == WP_AUDIO_CALL)
                                   ? AudioDeviceRole::Communications : AudioDeviceRole::Default;
        id = capture ? MediaDevice::GetDefaultAudioCaptureId(role) : MediaDevice::GetDefaultAudioRenderId(role);
    } catch (Exception^ e) {
        return e->HResult;
    }
    if (id == nullptr || id->Length() == 0) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    ComPtr<Activated> handler = Make<Activated>();
    if (!handler || !handler->done) return E_OUTOFMEMORY;
    HRESULT hr = activate_here(id, handler);
    if (FAILED(hr)) {
        say("[audio] opening on this thread was refused (hr=%08lx): asking on the UI thread", hr);
        HANDLE asked = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
        HRESULT *result = &hr;
        try {
            auto dispatcher = Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher;
            dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
                ref new Windows::UI::Core::DispatchedHandler([id, handler, result, asked]() {
                    *result = activate_here(id, handler);
                    SetEvent(asked);
                }));
            WaitForSingleObjectEx(asked, 5000, FALSE);
        } catch (...) {
            hr = E_FAIL;
        }
        if (asked) CloseHandle(asked);
        if (FAILED(hr)) return hr;
    }
    if (WaitForSingleObjectEx(handler->done, 5000, FALSE) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    if (FAILED(handler->hr)) return handler->hr;
    out = handler->client;
    return out ? S_OK : E_NOINTERFACE;
}

/* ---- formats ---- */

struct Format {
    int rate, channels, bits;
    bool is_float;
};

static bool read_format(const WAVEFORMATEX *wf, Format &f)
{
    f.rate = (int)wf->nSamplesPerSec;
    f.channels = wf->nChannels;
    f.bits = wf->wBitsPerSample;
    f.is_float = false;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        f.is_float = true;
    } else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE *we = (const WAVEFORMATEXTENSIBLE *)wf;
        /* the first field of the sub-format GUID is the plain format tag */
        f.is_float = we->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
        if (!f.is_float && we->SubFormat.Data1 != WAVE_FORMAT_PCM) return false;
    } else if (wf->wFormatTag != WAVE_FORMAT_PCM) {
        return false;
    }
    if (f.is_float) return f.bits == 32;
    return f.bits == 16 || f.bits == 32;
}

/* One frame of the device's format as a mono float. */
static inline float frame_in(const BYTE *p, const Format &f)
{
    float sum = 0;
    for (int c = 0; c < f.channels; c++) {
        if (f.is_float) sum += ((const float *)p)[c];
        else if (f.bits == 16) sum += ((const int16_t *)p)[c] / 32768.0f;
        else sum += ((const int32_t *)p)[c] / 2147483648.0f;
    }
    return sum / f.channels;
}

static inline void frame_out(BYTE *p, const Format &f, float v)
{
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    for (int c = 0; c < f.channels; c++) {
        if (f.is_float) ((float *)p)[c] = v;
        else if (f.bits == 16) ((int16_t *)p)[c] = (int16_t)(v * 32767.0f);
        else ((int32_t *)p)[c] = (int32_t)(v * 2147483647.0f);
    }
}

/* Linear interpolation from one rate to another, a block at a time. */
struct Resampler {
    double step;        /* input samples per output sample */
    double at;          /* where the next output sample falls, in input samples past `last` */
    float last;         /* the input sample before the block being fed */
    Resampler() : step(1), at(0), last(0) { }
    void set(int from, int to) { step = (double)from / (double)to; at = 0; last = 0; }
    void feed(const float *in, int n, std::vector<float> &out)
    {
        /* the block is in[0..n-1], and in[-1] is `last` */
        while (at < n) {
            int i = (int)at;                /* between in[i-1] and in[i] */
            float a = i == 0 ? last : in[i - 1], b = in[i];
            float t = (float)(at - i);
            out.push_back(a + (b - a) * t);
            at += step;
        }
        at -= n;
        if (n > 0) last = in[n - 1];
    }
};

/* ---- a stream ---- */

struct Stream {
    bool capture;
    volatile LONG running;
    HANDLE thread, wake;
    ComPtr<IAudioClient2> client;
    ComPtr<IAudioCaptureClient> in;
    ComPtr<IAudioRenderClient> out;
    Format dev;
    int rate;                       /* the caller's */
    UINT32 buffer_frames;
    wp_audio_capture_cb on_capture;
    wp_audio_render_cb on_render;
    void *ctx;
    Resampler rs;
    std::vector<float> pending;     /* capture: at the caller's rate; render: at the device's */
    UINT32 target_frames;           /* render: how much is kept queued on the device */
    /* glitch counts since the last report: render ran dry, capture lost
       data, and the slowest turn (which is mostly the engine's callback) */
    LONG dry, lost, turns;
    double slowest_ms;
    LARGE_INTEGER last_report;
    Stream() : capture(false), running(0), thread(NULL), wake(NULL), rate(0), buffer_frames(0),
               on_capture(NULL), on_render(NULL), ctx(NULL), target_frames(0),
               dry(0), lost(0), turns(0), slowest_ms(0) { last_report.QuadPart = 0; }
};

static Stream s_cap, s_ren;

static CRITICAL_SECTION s_lock;
static volatile LONG s_lock_state;      /* 0 none, 1 being made, 2 ready */

static void lock(void)
{
    if (s_lock_state != 2) {
        if (InterlockedCompareExchange(&s_lock_state, 1, 0) == 0) {
            InitializeCriticalSectionEx(&s_lock, 0, 0);
            InterlockedExchange(&s_lock_state, 2);
        } else {
            while (s_lock_state != 2) Sleep(0);
        }
    }
    EnterCriticalSection(&s_lock);
}

static void unlock(void) { LeaveCriticalSection(&s_lock); }

static void capture_turn(Stream &S)
{
    UINT32 packet = 0;
    std::vector<float> mono;
    int block = S.rate / 100;
    while (SUCCEEDED(S.in->GetNextPacketSize(&packet)) && packet > 0) {
        BYTE *data = NULL;
        UINT32 frames = 0;
        DWORD flags = 0;
        if (FAILED(S.in->GetBuffer(&data, &frames, &flags, NULL, NULL))) break;
        if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) S.lost++;
        mono.resize(frames);
        int stride = S.dev.channels * (S.dev.bits / 8);
        for (UINT32 i = 0; i < frames; i++)
            mono[i] = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : frame_in(data + i * stride, S.dev);
        S.in->ReleaseBuffer(frames);
        S.rs.feed(mono.data(), (int)frames, S.pending);
        while ((int)S.pending.size() >= block) {
            int16_t pcm[480];
            for (int i = 0; i < block; i++) {
                float v = S.pending[i];
                if (v > 1.0f) v = 1.0f;
                if (v < -1.0f) v = -1.0f;
                pcm[i] = (int16_t)(v * 32767.0f);
            }
            S.pending.erase(S.pending.begin(), S.pending.begin() + block);
            if (S.on_capture) S.on_capture(pcm, block, S.ctx);
        }
    }
}

static void render_turn(Stream &S)
{
    UINT32 padding = 0;
    if (FAILED(S.client->GetCurrentPadding(&padding))) return;
    /* Kept topped up to target_frames, not to the whole buffer: the rest of
       the buffer is slack for a late turn, not latency. */
    if (padding == 0) S.dry++;
    UINT32 want = S.target_frames ? S.target_frames : S.buffer_frames;
    if (want > S.buffer_frames) want = S.buffer_frames;
    UINT32 room = want > padding ? want - padding : 0;
    if (room == 0) return;
    int block = S.rate / 100;
    while (S.pending.size() < room) {
        int16_t pcm[480];
        float mono[480];
        if (!S.on_render || !S.on_render(pcm, block, S.ctx)) memset(pcm, 0, sizeof(pcm));
        for (int i = 0; i < block; i++) mono[i] = pcm[i] / 32768.0f;
        S.rs.feed(mono, block, S.pending);
    }
    BYTE *data = NULL;
    if (FAILED(S.out->GetBuffer(room, &data))) return;
    int stride = S.dev.channels * (S.dev.bits / 8);
    for (UINT32 i = 0; i < room; i++) frame_out(data + i * stride, S.dev, S.pending[i]);
    S.out->ReleaseBuffer(room, 0);
    S.pending.erase(S.pending.begin(), S.pending.begin() + room);
}

static DWORD WINAPI stream_thread(LPVOID p)
{
    Stream &S = *(Stream *)p;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (S.running) {
        if (WaitForSingleObjectEx(S.wake, 200, FALSE) != WAIT_OBJECT_0) continue;
        if (!S.running) break;
        LARGE_INTEGER t0, t1, f;
        QueryPerformanceCounter(&t0);
        try {
            if (S.capture) capture_turn(S); else render_turn(S);
        } catch (...) {
        }
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&f);
        double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
        if (ms > S.slowest_ms) S.slowest_ms = ms;
        S.turns++;
        if (!S.last_report.QuadPart) S.last_report = t1;
        if (t1.QuadPart - S.last_report.QuadPart > f.QuadPart * 10) {
            char lb[200];
            _snprintf(lb, sizeof(lb), S.capture
                      ? "[audio] microphone, last 10 s: %ld turns, %ld with data lost, slowest %d ms"
                      : "[audio] speaker, last 10 s: %ld turns, %ld ran dry, slowest %d ms",
                      (long)S.turns, (long)(S.capture ? S.lost : S.dry), (int)S.slowest_ms);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
            S.turns = S.lost = S.dry = 0;
            S.slowest_ms = 0;
            S.last_report = t1;
        }
    }
    CoUninitialize();
    return 0;
}

static void stream_close(Stream &S)
{
    if (S.thread) {
        InterlockedExchange(&S.running, 0);
        if (S.wake) SetEvent(S.wake);
        WaitForSingleObjectEx(S.thread, 2000, FALSE);
        CloseHandle(S.thread);
        S.thread = NULL;
    }
    if (S.client) S.client->Stop();
    S.in.Reset();
    S.out.Reset();
    S.client.Reset();
    if (S.wake) { CloseHandle(S.wake); S.wake = NULL; }
    S.pending.clear();
    S.on_capture = NULL;
    S.on_render = NULL;
}

/* Put the call on the loudspeaker (loud) or the earpiece.  Only works while a
   communications stream is running and with ID_CAP_VOIP; it is set after the
   render stream has started, as Microsoft's guidance requires. */
static void set_audio_route(bool loud)
{
    using namespace Windows::Phone::Media::Devices;
    try {
        AudioRoutingManager^ mgr = AudioRoutingManager::GetDefault();
        if (!mgr) { host_log("[audio] no AudioRoutingManager"); return; }
        mgr->SetAudioEndpoint(loud ? AudioRoutingEndpoint::Speakerphone
                                   : AudioRoutingEndpoint::Earpiece);
        char lb[96];
        _snprintf(lb, sizeof(lb), "[audio] route: %s", loud ? "the loudspeaker" : "the earpiece");
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    } catch (Exception^ e) {
        say("[audio] the route could not be set (hr=%08lx)", e->HResult);
    }
}

static int stream_open(Stream &S, bool capture, int rate, int purpose)
{
    const char *what = capture ? "microphone" : "speaker";
    if (rate < 8000 || rate > 48000) return -1;
    S.capture = capture;
    S.rate = rate;

    HRESULT hr = open_client(capture, purpose, S.client);
    if (FAILED(hr)) { say(capture ? "[audio] no microphone (hr=%08lx)" : "[audio] no speaker (hr=%08lx)", hr); return -1; }

    /* the category goes on before the stream is initialised */
    AudioClientProperties props;
    memset(&props, 0, sizeof(props));
    props.cbSize = sizeof(props);
    /* Playback is Communications (see open_client), and so is a call's
       microphone: while a communications stream plays, the phone hands an
       Other capture stream about a second of sound and then only zeros. */
    props.eCategory = (!capture || purpose == WP_AUDIO_CALL) ? AudioCategory_Communications : AudioCategory_Other;
    hr = S.client->SetClientProperties(&props);
    if (FAILED(hr)) say("[audio] the stream's category was not taken (hr=%08lx)", hr);

    WAVEFORMATEX *wf = NULL;
    hr = S.client->GetMixFormat(&wf);
    if (FAILED(hr) || !wf) { say("[audio] no mix format (hr=%08lx)", hr); return -1; }
    bool known = read_format(wf, S.dev);
    {
        char lb[200];
        _snprintf(lb, sizeof(lb), "[audio] %s: the phone's format is %d Hz, %d channel(s), %d-bit %s%s",
                  what, S.dev.rate, S.dev.channels, S.dev.bits, S.dev.is_float ? "float" : "integer",
                  known ? "" : " (not one this code converts)");
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    if (!known) { CoTaskMemFree(wf); return -1; }

    /* The engine's callbacks run on this stream's thread, so the buffer is
       what absorbs a slow one; at 20 ms the phone clicked whenever one ran
       long.  The microphone gets 200 ms, which costs nothing (it is read as
       soon as it has data).  The speaker gets 200 ms too but is kept only
       60 ms full (render_turn): that is its latency, and the rest is slack. */
    hr = S.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 2000000, 0, wf, NULL);
    CoTaskMemFree(wf);
    if (FAILED(hr)) { say("[audio] the stream would not initialise (hr=%08lx)", hr); return -1; }

    S.wake = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
    if (!S.wake || FAILED(S.client->SetEventHandle(S.wake))) return -1;
    S.client->GetBufferSize(&S.buffer_frames);
    S.target_frames = (UINT32)(S.dev.rate * 60 / 1000);
    S.dry = S.lost = S.turns = 0;
    S.slowest_ms = 0;
    S.last_report.QuadPart = 0;
    hr = capture ? S.client->GetService(__uuidof(IAudioCaptureClient), &S.in)
                 : S.client->GetService(__uuidof(IAudioRenderClient), &S.out);
    if (FAILED(hr)) { say("[audio] no stream service (hr=%08lx)", hr); return -1; }

    if (capture) S.rs.set(S.dev.rate, rate); else S.rs.set(rate, S.dev.rate);
    S.pending.clear();
    InterlockedExchange(&S.running, 1);
    /* The callbacks may be guest code, which is built for Linux and does
       not probe its stack: the two megabytes are committed up front (it is
       the commit size, as given here), not grown a guard page at a time. */
    S.thread = CreateThread(NULL, 2 * 1024 * 1024, stream_thread, &S, 0, NULL);
    if (!S.thread) return -1;
    hr = S.client->Start();
    if (FAILED(hr)) { say("[audio] the stream would not start (hr=%08lx)", hr); return -1; }
    {
        char lb[200];
        _snprintf(lb, sizeof(lb), "[audio] %s running: buffer %u frames (%u ms), given to the caller as %d Hz mono, %s",
                  what, (unsigned)S.buffer_frames, (unsigned)(S.buffer_frames * 1000 / (S.dev.rate ? S.dev.rate : 1)),
                  rate, purpose == WP_AUDIO_CALL ? "as a call's audio" : "as media");
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    /* loud by default (WP_AUDIO_MEDIA), the earpiece when the guest asked for
       it (WP_AUDIO_CALL); the microphone leaves the route alone */
    if (!capture) set_audio_route(purpose != WP_AUDIO_CALL);
    return 0;
}

extern "C" int wp_audio_capture_start(int rate, int purpose, wp_audio_capture_cb cb, void *ctx)
{
    int r;
    lock();
    stream_close(s_cap);
    s_cap.on_capture = cb;
    s_cap.ctx = ctx;
    r = stream_open(s_cap, true, rate, purpose);
    if (r != 0) stream_close(s_cap);
    unlock();
    return r;
}

extern "C" void wp_audio_capture_stop(void)
{
    lock();
    stream_close(s_cap);
    unlock();
}

extern "C" int wp_audio_render_start(int rate, int purpose, wp_audio_render_cb cb, void *ctx)
{
    int r;
    lock();
    stream_close(s_ren);
    s_ren.on_render = cb;
    s_ren.ctx = ctx;
    r = stream_open(s_ren, false, rate, purpose);
    if (r != 0) stream_close(s_ren);
    unlock();
    return r;
}

extern "C" void wp_audio_render_stop(void)
{
    lock();
    stream_close(s_ren);
    unlock();
}

extern "C" void wp_audio_stop_all(void)
{
    lock();
    stream_close(s_cap);
    stream_close(s_ren);
    unlock();
}
