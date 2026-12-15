/*
 * SetupPage — first-launch screen that fills the resource store with
 * Discord's drawables, image size tables and fonts, either downloaded
 * (range requests against the APK tracker's CDN) or read from APKs the
 * user picks.  The work runs on the thread pool; the UI is updated through
 * the page's dispatcher.
 */
#include "pch.h"
#include "SetupPage.xaml.h"
#include "MainPage.xaml.h"
#include "setup_app.h"
#include "setup_sources.h"

extern "C" {
#include "apk_assets.h"
#include "setup_install.h"
}

#include <ppltasks.h>
#include <stdarg.h>
#include <time.h>
#include <vector>

/* Debug: write BMPs of the page to LocalFolder (setup_snap_NN.bmp). */
/* #define SETUP_SNAPSHOTS */
/* Debug: press "download" by itself a few seconds after the page shows. */
/* #define SETUP_AUTOSTART */

using namespace Phoenicia;
using namespace PhoeniciaSetup;
using namespace concurrency;
using namespace Platform;
using namespace Windows::ApplicationModel::Activation;
using namespace Windows::Foundation;
using namespace Windows::Foundation::Collections;
using namespace Windows::Graphics::Display;
using namespace Windows::Storage;
using namespace Windows::Storage::Pickers;
using namespace Windows::UI;
using namespace Windows::UI::Core;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Documents;
using namespace Windows::UI::Xaml::Media;

extern "C" void host_log(const char *msg);

static String^ W(const std::string &s)
{
    if (s.empty()) return ref new String();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return ref new String(w.c_str(), (unsigned)w.size());
}

static std::string fmt(const char *f, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, f);
    _vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    return buf;
}

namespace Phoenicia
{
    /* State shared between the page and its worker. */
    struct SetupRun
    {
        volatile long cancel;
        ApkxSink sink;
        CoreDispatcher^ disp;
        WeakReference page;
        std::string store, density;
        bool files;
        IVectorView<StorageFile^>^ picked;

        /* progress of the current phase */
        std::wstring phase;
        uint64_t done, total;
        volatile LONG64 inflight;
        ULONGLONG last_post;
        std::string last_error;

        SetupRun() : cancel(0), files(false), done(0), total(0), inflight(0), last_post(0)
        {
            memset(&sink, 0, sizeof(sink));
        }
    };
}

/* ---- worker -> UI ---- */

static void post_log(SetupRun *r, int level, const std::string &msg)
{
    host_log(("[setup] " + msg).c_str());
    if (level == APKX_ERROR) r->last_error = msg;
    WeakReference wr = r->page;
    r->disp->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([wr, level, msg]() {
        auto p = wr.Resolve<SetupPage>();
        if (p) p->Log(level, msg);
    }));
}

static void post_status(SetupRun *r, const std::wstring &status, const std::wstring &detail, double frac)
{
    WeakReference wr = r->page;
    String^ s = ref new String(status.c_str());
    String^ d = ref new String(detail.c_str());
    r->disp->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([wr, s, d, frac]() {
        auto p = wr.Resolve<SetupPage>();
        if (p) p->SetStatus(s, d, frac);
    }));
}

static std::wstring mb_detail(SetupRun *r, uint64_t done)
{
    wchar_t b[96];
    _snwprintf(b, 96, L"%.1f of %.1f MB %ls", done / 1048576.0, r->total / 1048576.0,
               r->files ? L"read" : L"downloaded");
    b[95] = 0;
    return b;
}

static void post_progress(SetupRun *r, bool force)
{
    ULONGLONG now = GetTickCount64();
    if (!force && now - r->last_post < 120) return;
    r->last_post = now;
    if (r->total == 0) return;
    uint64_t d = r->done + (uint64_t)r->inflight;
    if (d > r->total) d = r->total;
    post_status(r, r->phase, mb_detail(r, d), (double)d / (double)r->total);
}

static void sink_log(void *ctx, int level, const char *msg)
{
    post_log(static_cast<SetupRun *>(ctx), level, msg);
}

static void sink_progress(void *ctx, const char *status, uint64_t done, uint64_t total)
{
    SetupRun *r = static_cast<SetupRun *>(ctx);
    r->inflight = 0;
    r->done = done;
    r->total = total;
    if (total == 0) {
        post_status(r, r->phase, W(std::string(status) + "\xE2\x80\xA6")->Data(), -1);
        return;
    }
    post_progress(r, true);
}

/* ---- worker ---- */

static void begin_phase(SetupRun *r, const wchar_t *phase, const wchar_t *detail)
{
    r->phase = phase;
    r->total = 0;
    r->done = 0;
    r->inflight = 0;
    post_status(r, r->phase, detail, -1);
}

static int fetch_split(SetupRun *r, const char *split, const wchar_t *phase, SetupState *st)
{
    std::wstring resolving = std::wstring(L"finding ") + W(split)->Data() + L".apk\u2026";
    begin_phase(r, phase, resolving.c_str());
    HttpRangeSource http(&r->sink, [r](uint64_t got) {
        r->inflight = (LONG64)got;
        post_progress(r, false);
    });
    if (http.Resolve(SETUP_BUILD, split) != 0) return -1;
    ApkxSource src = http.Source();
    std::string label = std::string(split) + ".apk";
    return setup_install_zip(&src, label.c_str(), &r->sink, r->store.c_str(), 1, st);
}

static int run_download(SetupRun *r, std::string *err)
{
    SetupState st;
    setup_state_load(r->store.c_str(), &st);
    setup_reset_complete(r->store.c_str());

    if (st.base_done) {
        post_log(r, APKX_INFO, "base resources are already stored");
    } else if (fetch_split(r, "base", L"Downloading base resources", &st) != 0) {
        *err = r->cancel ? "" : "Couldn't download the base resources";
        return -1;
    }

    if (st.density_done && r->density == st.density) {
        post_log(r, APKX_INFO, fmt("%s images are already stored", st.density));
    } else {
        std::string split = "config." + r->density;
        std::wstring phase = L"Downloading " + std::wstring(W(r->density)->Data()) + L" images";
        if (st.density_done)
            post_log(r, APKX_INFO, fmt("replacing the stored %s images with %s", st.density, r->density.c_str()));
        if (fetch_split(r, split.c_str(), phase.c_str(), &st) != 0) {
            *err = r->cancel ? "" : "Couldn't download the " + r->density + " images";
            return -1;
        }
    }

    if (st.libs_done) {
        post_log(r, APKX_INFO, "Discord's libraries are already stored");
    } else if (fetch_split(r, "config.armeabi_v7a", L"Downloading Discord's core", &st) != 0) {
        *err = r->cancel ? "" : "Couldn't download Discord's core";
        return -1;
    }

    if (setup_finish(r->store.c_str(), &st, "download") != 0) {
        *err = "Couldn't finish the resource store";
        return -1;
    }
    return 0;
}

static int run_files(SetupRun *r, std::string *err)
{
    SetupState st;
    unsigned i, n = r->picked ? r->picked->Size : 0, ok = 0;
    setup_state_load(r->store.c_str(), &st);
    setup_reset_complete(r->store.c_str());

    for (i = 0; i < n && !r->cancel; i++) {
        StorageFile^ f = r->picked->GetAt(i);
        std::string name = Narrow(f->Name);
        std::wstring phase = L"Reading " + std::wstring(f->Name->Data());
        begin_phase(r, phase.c_str(), L"reading the zip directory\u2026");
        try {
            auto stream = create_task(f->OpenReadAsync()).get();
            post_log(r, APKX_INFO, fmt("%s: %.1f MB", name.c_str(), stream->Size / 1048576.0));
            StreamSource ss(stream, &r->sink);
            ApkxSource src = ss.Source();
            if (setup_install_zip(&src, name.c_str(), &r->sink, r->store.c_str(), 0, &st) == 0)
                ok++;
        } catch (Exception^ ex) {
            post_log(r, APKX_ERROR, fmt("could not open %s (0x%08x)", name.c_str(), (unsigned)ex->HResult));
        }
    }
    if (r->cancel) return -1;
    if (st.stamp_mismatch)
        post_log(r, APKX_WARN, "these files are not build " SETUP_BUILD "; some images may be wrong or missing");
    if (!st.base_done || !st.density_done || !st.libs_done) {
        if (!st.base_done) post_log(r, APKX_ERROR, "still missing the base APK (base.apk)");
        if (!st.density_done)
            post_log(r, APKX_ERROR, "still missing a density split (config.hdpi or config.xxhdpi)");
        if (!st.libs_done)
            post_log(r, APKX_ERROR, "still missing Discord's libraries (config.armeabi_v7a.apk)");
        *err = ok ? "Some resources are still missing" : "Those files didn't have the resources";
        return -1;
    }
    if (setup_finish(r->store.c_str(), &st, "files") != 0) {
        *err = "Couldn't finish the resource store";
        return -1;
    }
    return 0;
}

/* ---- snapshots (debug) ---- */

#ifdef SETUP_SNAPSHOTS
static void put_le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void snapshot(int n)
{
    auto content = dynamic_cast<UIElement^>(Window::Current->Content);
    if (!content) return;
    auto rtb = ref new Imaging::RenderTargetBitmap();
    create_task(rtb->RenderAsync(content)).then([rtb]() {
        return rtb->GetPixelsAsync();
    }).then([rtb, n](task<Windows::Storage::Streams::IBuffer^> t) {
        try {
            auto buf = t.get();
            std::vector<uint8_t> px(buf->Length);
            if (px.empty()) return;
            Windows::Storage::Streams::DataReader::FromBuffer(buf)->ReadBytes(
                ArrayReference<uint8_t>(px.data(), (unsigned)px.size()));
            int w = rtb->PixelWidth, h = rtb->PixelHeight;
            uint8_t hdr[54];
            memset(hdr, 0, sizeof(hdr));
            hdr[0] = 'B'; hdr[1] = 'M';
            put_le(hdr + 2, 54 + (uint32_t)w * h * 4, 4);
            put_le(hdr + 10, 54, 4);
            put_le(hdr + 14, 40, 4);
            put_le(hdr + 18, (uint32_t)w, 4);
            put_le(hdr + 22, (uint32_t)(-h), 4);
            put_le(hdr + 26, 1, 2);
            put_le(hdr + 28, 32, 2);
            std::string path = Narrow(ApplicationData::Current->LocalFolder->Path) +
                               fmt("\\setup_snap_%02d.bmp", n);
            FILE *f = fopen(path.c_str(), "wb");
            if (!f) return;
            fwrite(hdr, 1, sizeof(hdr), f);
            fwrite(px.data(), 1, (size_t)w * h * 4, f);
            fclose(f);
            host_log(fmt("[setup] snapshot %d: %dx%d", n, w, h).c_str());
        } catch (...) {
            host_log("[setup] snapshot failed");
        }
    });
}

static void snapshot_after(int n, int ms)
{
    auto timer = ref new DispatcherTimer();
    TimeSpan ts;
    ts.Duration = (long long)ms * 10000;
    timer->Interval = ts;
    timer->Tick += ref new EventHandler<Object^>([timer, n](Object^, Object^) {
        timer->Stop();
        snapshot(n);
    });
    timer->Start();
}
static int s_snap_n;
#define SNAP(ms) snapshot_after(++s_snap_n, (ms))
#else
#define SNAP(ms) ((void)0)
#endif

/* ---- page ---- */

SetupPage::SetupPage()
    : m_lastAction(Action::None), m_failAction(Action::None), m_state(UiState::Choice),
      m_loaded(false), m_left(false)
{
    InitializeComponent();
    m_store = std::string(apk_assets_root());
    /* Without Discord's libraries there is nothing to skip to. */
    {
        SetupState st;
        setup_state_load(m_store.c_str(), &st);
        if (!st.libs_done) SkipLink->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
    }
    Loaded += ref new RoutedEventHandler(this, &SetupPage::OnLoaded);
    DetectDensity();
}

void SetupPage::OnLoaded(Object^ sender, RoutedEventArgs^ e)
{
    if (m_loaded) return;
    m_loaded = true;
    SNAP(1500);
    if (m_files) {
        StartRun(Action::Files);
        return;
    }
#ifdef SETUP_AUTOSTART
    {
        auto timer = ref new DispatcherTimer();
        TimeSpan ts;
        ts.Duration = 40000000;
        timer->Interval = ts;
        WeakReference wr(this);
        timer->Tick += ref new EventHandler<Object^>([timer, wr](Object^, Object^) {
            timer->Stop();
            auto p = wr.Resolve<SetupPage>();
            if (p && p->m_state == UiState::Choice) p->StartRun(Action::Download);
        });
        timer->Start();
    }
#endif
}

void SetupPage::DetectDensity()
{
    double dpix = 0, dpiy = 0, scale = 0;
    int rscale = 0;
    try {
        auto di = DisplayInformation::GetForCurrentView();
        dpix = di->RawDpiX;
        dpiy = di->RawDpiY;
        scale = di->RawPixelsPerViewPixel;
        rscale = (int)di->ResolutionScale;
    } catch (Exception^) {
    }
    double dpi = dpix > dpiy ? dpix : dpiy;
    /* config.hdpi carries the 2x (xhdpi) drawables and config.xxhdpi the
       3x ones: 2x is exact for a 2.0-scale screen like the 1020's. */
    bool hd = (dpi <= 0 || dpi < 360) && (scale <= 0 || scale <= 2.01);
    if (dpi <= 0 && scale > 2.01) hd = false;
    m_density = hd ? "hdpi" : "xxhdpi";

    auto bounds = Window::Current->Bounds;
    int pw = (int)(bounds.Width * (scale > 0 ? scale : 1) + 0.5);
    int ph = (int)(bounds.Height * (scale > 0 ? scale : 1) + 0.5);
    std::string m = fmt("screen: raw dpi %.0f x %.0f, %.2f px per view px, ResolutionScale %d, %d x %d px; choosing %s",
                        dpix, dpiy, scale, rscale, pw, ph, m_density.c_str());
    host_log(("[setup] " + m).c_str());
    Log(APKX_INFO, m);

    wchar_t b[160];
    if (dpi > 0)
        _snwprintf(b, 160, L"%.0f dpi, %d \u00D7 %d, %.1f\u00D7 scale", dpi, pw, ph, scale);
    else
        _snwprintf(b, 160, L"%d \u00D7 %d, %.1f\u00D7 scale", pw, ph, scale);
    b[159] = 0;
    DensityText->Text = ref new String(b);

    if (hd) HdpiRadio->IsChecked = true;
    else XxhdpiRadio->IsChecked = true;
}

void SetupPage::OnDensityChecked(Object^ sender, RoutedEventArgs^ e)
{
    bool hd = HdpiRadio->IsChecked && HdpiRadio->IsChecked->Value;
    m_density = hd ? "hdpi" : "xxhdpi";
    DensityDetail->Text = hd ? L"2\u00D7 images, 4.5 MB extra" : L"3\u00D7 images, 6.5 MB extra";
}

void SetupPage::ShowState(UiState s)
{
    m_state = s;
    bool choice = s == UiState::Choice;
    ChoicePanel->Visibility = choice ? Windows::UI::Xaml::Visibility::Visible : Windows::UI::Xaml::Visibility::Collapsed;
    RunPanel->Visibility = choice ? Windows::UI::Xaml::Visibility::Collapsed : Windows::UI::Xaml::Visibility::Visible;
    ActionPanel->Visibility = Windows::UI::Xaml::Visibility::Visible;
    if (s == UiState::Running) {
        PrimaryAction->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
        Grid::SetColumn(SecondaryAction, 0);
        SecondaryAction->Margin = Thickness(2.5, 0, 9.5, 0);
        SecondaryAction->Content = L"cancel";
        SecondaryAction->IsEnabled = true;
        Progress->Visibility = Windows::UI::Xaml::Visibility::Visible;
        StatusText->Foreground = ref new SolidColorBrush(Colors::White);
    } else if (s == UiState::Failed) {
        PrimaryAction->Visibility = Windows::UI::Xaml::Visibility::Visible;
        PrimaryAction->Content = L"retry";
        Grid::SetColumn(SecondaryAction, 1);
        SecondaryAction->Margin = Thickness(9.5, 0, 2.5, 0);
        SecondaryAction->Content = L"back";
        SecondaryAction->IsEnabled = true;
        Progress->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
    }
}

void SetupPage::Log(int level, const std::string &msg)
{
    time_t t = time(NULL);
    struct tm lt;
    localtime_s(&lt, &t);
    wchar_t ts[16];
    _snwprintf(ts, 16, L"%02d:%02d:%02d  ", lt.tm_hour, lt.tm_min, lt.tm_sec);
    ts[15] = 0;

    if (LogText->Inlines->Size > 0)
        LogText->Inlines->Append(ref new LineBreak());
    auto stamp = ref new Run();
    stamp->Text = ref new String(ts);
    stamp->Foreground = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0x6D, 0x6F, 0x78));
    LogText->Inlines->Append(stamp);
    auto run = ref new Run();
    run->Text = W(msg);
    if (level == APKX_ERROR)
        run->Foreground = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0xF2, 0x3F, 0x43));
    else if (level == APKX_WARN)
        run->Foreground = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0xF0, 0xB2, 0x32));
    LogText->Inlines->Append(run);

    if (RunPanel->Visibility == Windows::UI::Xaml::Visibility::Visible) {
        LogScroll->UpdateLayout();
        LogScroll->ChangeView(nullptr, LogScroll->ScrollableHeight, nullptr, true);
    }
}

void SetupPage::SetStatus(String^ status, String^ detail, double fraction)
{
    if (m_state != UiState::Running) return;
    StatusText->Text = status;
    DetailText->Text = detail;
    if (fraction < 0) {
        Progress->IsIndeterminate = true;
    } else {
        Progress->IsIndeterminate = false;
        Progress->Value = fraction;
    }
}

void SetupPage::StartRun(Action a)
{
    if (m_state == UiState::Running) return;
    m_lastAction = a;

    auto run = std::make_shared<SetupRun>();
    run->disp = Dispatcher;
    run->page = WeakReference(this);
    run->store = m_store;
    run->density = m_density;
    run->files = a == Action::Files;
    run->picked = m_files;
    run->sink.log = sink_log;
    run->sink.progress = sink_progress;
    run->sink.cancel = &run->cancel;
    run->sink.ctx = run.get();
    m_run = run;
    m_files = nullptr;

    ShowState(UiState::Running);
    StatusText->Text = a == Action::Files ? L"Reading your files" : L"Starting";
    DetailText->Text = L"";
    Progress->IsIndeterminate = true;
    Log(APKX_INFO, a == Action::Files
        ? fmt("reading %u picked file(s) into %s", run->picked ? run->picked->Size : 0, m_store.c_str())
        : fmt("downloading build %s base + config.%s + config.armeabi_v7a into %s", SETUP_BUILD,
              m_density.c_str(), m_store.c_str()));
    SNAP(4000);
    SNAP(12000);

    create_task([run, a]() {
        std::string err;
        int r;
        try {
            r = a == Action::Files ? run_files(run.get(), &err) : run_download(run.get(), &err);
        } catch (Exception^ ex) {
            post_log(run.get(), APKX_ERROR, fmt("unexpected error 0x%08x", (unsigned)ex->HResult));
            err = "Setup hit an unexpected error";
            r = -1;
        } catch (...) {
            err = "Setup hit an unexpected error";
            r = -1;
        }
        if (run->cancel) r = 1;
        WeakReference wr = run->page;
        String^ msg = W(err);
        run->disp->RunAsync(CoreDispatcherPriority::Normal, ref new DispatchedHandler([wr, r, msg]() {
            auto p = wr.Resolve<SetupPage>();
            if (p) p->RunFinished(r, msg);
        }));
    });
}

void SetupPage::RunFinished(int result, String^ message)
{
    auto run = m_run;
    m_run.reset();
    if (result == 0) {
        Log(APKX_INFO, "resources are ready");
        StatusText->Text = L"Done";
        DetailText->Text = L"";
        Progress->IsIndeterminate = false;
        Progress->Value = 1;
        ActionPanel->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
        SNAP(200);
        /* A moment on "Done" so the full bar registers. */
        auto timer = ref new DispatcherTimer();
        TimeSpan ts;
        ts.Duration = 6000000;
        timer->Interval = ts;
        WeakReference wr(this);
        timer->Tick += ref new EventHandler<Object^>([timer, wr](Object^, Object^) {
            timer->Stop();
            auto p = wr.Resolve<SetupPage>();
            if (p) p->Finish();
        });
        timer->Start();
        return;
    }
    if (result > 0) {
        Log(APKX_WARN, "cancelled; files fetched so far are kept and reused next time");
        ShowState(UiState::Choice);
        return;
    }
    ShowState(UiState::Failed);
    StatusText->Text = message->Length() ? message : L"Setup didn't finish";
    StatusText->Foreground = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0xF2, 0x3F, 0x43));
    DetailText->Text = run && !run->last_error.empty() ? W(run->last_error) : L"";
    if (m_lastAction == Action::Files) {
        PrimaryAction->Content = L"choose files";
    }
    SNAP(300);
}

void SetupPage::OnDownloadClick(Object^ sender, RoutedEventArgs^ e)
{
    StartRun(Action::Download);
}

void SetupPage::OnChooseClick(Object^ sender, RoutedEventArgs^ e)
{
    PickFiles();
}

void SetupPage::PickFiles()
{
    try {
        auto picker = ref new FileOpenPicker();
        picker->ViewMode = PickerViewMode::List;
        picker->SuggestedStartLocation = PickerLocationId::Downloads;
        picker->FileTypeFilter->Append(L".apk");
        picker->FileTypeFilter->Append(L".apks");
        picker->FileTypeFilter->Append(L".xapk");
        picker->FileTypeFilter->Append(L".zip");
        picker->ContinuationData->Insert(L"phoenicia", L"setup");
        picker->ContinuationData->Insert(L"density", W(m_density));
        Log(APKX_INFO, "opening the file picker");
        picker->PickMultipleFilesAndContinue();
    } catch (Exception^ ex) {
        Log(APKX_ERROR, fmt("could not open the file picker (0x%08x)", (unsigned)ex->HResult));
    }
}

void SetupPage::ContinueWithFiles(IVectorView<StorageFile^>^ files, ValueSet^ data)
{
    if (data && data->HasKey(L"density")) {
        auto d = dynamic_cast<String^>(data->Lookup(L"density"));
        if (d && (d == L"hdpi" || d == L"xxhdpi")) {
            m_density = Narrow(d);
            if (m_density == "hdpi") HdpiRadio->IsChecked = true;
            else XxhdpiRadio->IsChecked = true;
        }
    }
    if (!files || files->Size == 0) {
        Log(APKX_INFO, "no files picked");
        return;
    }
    if (m_state == UiState::Running) {
        Log(APKX_WARN, "already busy; ignoring the picked files");
        return;
    }
    m_files = files;
    if (m_loaded) StartRun(Action::Files);
}

void SetupPage::OnSkipClick(Object^ sender, RoutedEventArgs^ e)
{
    host_log("[setup] skipped");
    if (m_run) m_run->cancel = 1;
    LeaveForMain();
}

void SetupPage::OnPrimaryActionClick(Object^ sender, RoutedEventArgs^ e)
{
    if (m_lastAction == Action::Files) PickFiles();
    else StartRun(Action::Download);
}

void SetupPage::OnSecondaryActionClick(Object^ sender, RoutedEventArgs^ e)
{
    if (m_state == UiState::Running) {
        if (m_run) {
            m_run->cancel = 1;
            SecondaryAction->IsEnabled = false;
            StatusText->Text = L"Cancelling";
        }
        return;
    }
    ShowState(UiState::Choice);
}

void SetupPage::Finish()
{
    apk_assets_reload();
    LeaveForMain();
}

void SetupPage::LeaveForMain()
{
    if (m_left) return;
    m_left = true;
    auto frame = this->Frame;
    if (frame) {
        frame->Navigate(MainPage::typeid);
        frame->BackStack->Clear();
    }
    StartPhoenixHost();
}

#include "src\setup\SetupPage.g.hpp"
