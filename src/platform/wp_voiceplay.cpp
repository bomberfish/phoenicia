/*
 * wp_voiceplay.cpp — playing a voice message (see wp_voiceplay.h).
 *
 * The player is a MediaElement, which only plays while it is in the page:
 * one of no size is put into the page's own panel the first time.  Its
 * source is the decoded WAV in the app's local folder.
 *
 * Everything about the player happens on the UI thread; fetching the
 * message's bytes and decoding them happen on a worker.
 */
#include "pch.h"
#include "wp_voiceplay.h"
#include "wp_media.h"

#include <string>
#include <vector>
#include <ppltasks.h>

using namespace concurrency;
using namespace Platform;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::Storage::Streams;
using namespace Windows::UI::Core;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;

extern "C" void host_log(const char *msg);

static wp_voiceplay_event_cb  s_on_event;
static wp_voiceplay_decode_cb s_decode;

static MediaElement^    s_player;
static DispatcherTimer^ s_tick;
static std::string      s_id;           /* the message loaded or loading; empty for none */
static bool             s_loaded;       /* the player has it */
static bool             s_playing;
static int              s_seek_to = -1; /* where to start once it opens */
static int              s_serial;       /* goes up with every new message: a load that finishes late is dropped */
static int              s_number;       /* the WAV files take turns, five of them */

static void on_ui(DispatchedHandler^ what)
{
    try {
        Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher->RunAsync(
            CoreDispatcherPriority::Normal, what);
    } catch (...) {
    }
}

static int ms_of(TimeSpan t) { return (int)(t.Duration / 10000); }

static void tell(const char *state, const char *reason = NULL)
{
    if (!s_on_event || s_id.empty()) return;
    int pos = 0, dur = 0;
    try {
        if (s_player && s_loaded) {
            pos = ms_of(s_player->Position);
            Duration d = s_player->NaturalDuration;
            if (d.HasTimeSpan) dur = ms_of(d.TimeSpan);
        }
    } catch (...) {
    }
    s_on_event(s_id.c_str(), state, pos, dur, reason);
}

/* The message goes; state is what the guest is told of it, NULL for nothing. */
static void unload(const char *state)
{
    if (s_id.empty()) return;
    if (s_tick) s_tick->Stop();
    if (state) tell(state);
    try {
        if (s_player) {
            s_player->Stop();
            s_player->Source = nullptr;
        }
    } catch (...) {
    }
    s_id.clear();
    s_loaded = false;
    s_playing = false;
    s_serial++;
}

static bool make_player()
{
    if (s_player) return true;
    try {
        auto frame = dynamic_cast<Frame^>(Window::Current->Content);
        auto page = frame ? dynamic_cast<Page^>(frame->Content) : nullptr;
        auto panel = page ? dynamic_cast<Panel^>(page->Content) : nullptr;
        if (!panel) return false;
        s_player = ref new MediaElement();
        s_player->Width = 0;
        s_player->Height = 0;
        s_player->AutoPlay = false;
        s_player->AudioCategory = Windows::UI::Xaml::Media::AudioCategory::ForegroundOnlyMedia;
        s_player->MediaOpened += ref new RoutedEventHandler([](Object^, RoutedEventArgs^) {
            s_loaded = true;
            try {
                if (s_seek_to > 0) {
                    TimeSpan at;
                    at.Duration = (long long)s_seek_to * 10000;
                    s_player->Position = at;
                }
                s_player->Play();
            } catch (...) {
            }
            s_playing = true;
            tell("playing");
            if (s_tick) s_tick->Start();
        });
        s_player->MediaEnded += ref new RoutedEventHandler([](Object^, RoutedEventArgs^) {
            unload("ended");
        });
        s_player->MediaFailed += ref new ExceptionRoutedEventHandler([](Object^, ExceptionRoutedEventArgs^ e) {
            char reason[200] = "the player could not play it";
            try {
                if (e && e->ErrorMessage)
                    WideCharToMultiByte(CP_UTF8, 0, e->ErrorMessage->Data(), -1, reason, sizeof(reason), NULL, NULL);
            } catch (...) {
            }
            reason[sizeof(reason) - 1] = 0;
            if (!s_id.empty()) {
                if (s_on_event) s_on_event(s_id.c_str(), "error", 0, 0, reason);
                unload(NULL);
            }
        });
        panel->Children->Append(s_player);

        s_tick = ref new DispatcherTimer();
        TimeSpan every;
        every.Duration = 200 * 10000;
        s_tick->Interval = every;
        s_tick->Tick += ref new EventHandler<Object^>([](Object^, Object^) {
            if (s_playing) tell("playing");
        });
        return true;
    } catch (...) {
        s_player = nullptr;
        return false;
    }
}

/* The message's bytes: from the file behind a handle, or from its URL. */
static std::vector<uint8_t> fetch(const std::string &source)
{
    std::vector<uint8_t> bytes;
    IBuffer^ buf = nullptr;
    if (source.compare(0, 4, "http") == 0) {
        std::wstring wide(source.begin(), source.end());
        auto client = ref new Windows::Web::Http::HttpClient();
        buf = create_task(client->GetBufferAsync(ref new Uri(ref new String(wide.c_str())))).get();
    } else {
        StorageFile^ file = wp_media_storage_file(source.c_str());
        if (file) buf = create_task(FileIO::ReadBufferAsync(file)).get();
    }
    if (buf && buf->Length > 0 && buf->Length <= 32u * 1024 * 1024) {
        bytes.resize(buf->Length);
        DataReader::FromBuffer(buf)->ReadBytes(ArrayReference<uint8_t>(bytes.data(), (unsigned)bytes.size()));
    }
    return bytes;
}

extern "C" void wp_voiceplay_init(wp_voiceplay_event_cb on_event, wp_voiceplay_decode_cb decode)
{
    s_on_event = on_event;
    s_decode = decode;
}

extern "C" void wp_voiceplay_start(const char *id, const char *source, int position_ms, const char *wav_local)
{
    std::string sid = id ? id : "", src = source ? source : "", local = wav_local ? wav_local : "";
    on_ui(ref new DispatchedHandler([sid, src, position_ms, local]() {
        if (sid.empty()) return;
        if (sid == s_id && s_loaded) {
            /* the one that is loaded: on from where it is, or from where asked */
            try {
                if (position_ms >= 0) {
                    TimeSpan at;
                    at.Duration = (long long)position_ms * 10000;
                    s_player->Position = at;
                }
                s_player->Play();
            } catch (...) {
            }
            s_playing = true;
            tell("playing");
            if (s_tick) s_tick->Start();
            return;
        }
        unload("stopped");
        if (!make_player()) {
            if (s_on_event) s_on_event(sid.c_str(), "error", 0, 0, "no player");
            return;
        }
        s_id = sid;
        s_seek_to = position_ms;
        int serial = ++s_serial;
        int number = s_number++ % 5;
        create_task([src, number]() -> bool {
            std::vector<uint8_t> bytes = fetch(src);
            /* a voice message is an Ogg file: anything else is not handed on */
            if (bytes.size() < 4 || memcmp(bytes.data(), "OggS", 4) != 0) return false;
            return s_decode && s_decode(bytes.data(), bytes.size(), number) != 0;
        }).then([sid, serial, number, local](task<bool> done) {
            bool ok = false;
            try { ok = done.get(); } catch (...) { }
            if (serial != s_serial) return;         /* another message since, or stopped */
            if (!ok) {
                if (s_on_event) s_on_event(sid.c_str(), "error", 0, 0, "the voice message could not be decoded");
                unload(NULL);
                return;
            }
            try {
                wchar_t rel[200], uri[260];
                std::wstring wlocal(local.begin(), local.end());
                _snwprintf_s(rel, _countof(rel), _TRUNCATE, wlocal.c_str(), number);
                for (wchar_t *p = rel; *p; p++) if (*p == L'\\') *p = L'/';
                _snwprintf_s(uri, _countof(uri), _TRUNCATE, L"ms-appdata:///local/%s", rel);
                s_player->Source = ref new Uri(ref new String(uri));
            } catch (...) {
                if (s_on_event) s_on_event(sid.c_str(), "error", 0, 0, "the player would not take the file");
                unload(NULL);
            }
        }, task_continuation_context::use_current());
    }));
}

extern "C" void wp_voiceplay_pause(const char *id)
{
    std::string sid = id ? id : "";
    on_ui(ref new DispatchedHandler([sid]() {
        if (sid != s_id || !s_loaded || !s_playing) return;
        try { s_player->Pause(); } catch (...) { }
        s_playing = false;
        if (s_tick) s_tick->Stop();
        tell("paused");
    }));
}

extern "C" void wp_voiceplay_seek(const char *id, int position_ms)
{
    std::string sid = id ? id : "";
    on_ui(ref new DispatchedHandler([sid, position_ms]() {
        if (sid != s_id || !s_loaded) return;
        try {
            TimeSpan at;
            at.Duration = (long long)(position_ms > 0 ? position_ms : 0) * 10000;
            s_player->Position = at;
        } catch (...) {
        }
        tell(s_playing ? "playing" : "paused");
    }));
}

extern "C" void wp_voiceplay_stop(const char *id)
{
    std::string sid = id ? id : "";
    on_ui(ref new DispatchedHandler([sid]() {
        if (sid != s_id) return;
        unload("stopped");
    }));
}
