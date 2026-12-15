/*
 * settings.cpp — Phoenicia's own settings and the page that shows them.
 *
 * The page is built in code and shown over the guest's UI, in MainPage's
 * overlay panel: a standard Windows Phone settings page (title, header,
 * switches and a slider) in the phone's theme.  It opens from the
 * "Phoenicia Settings" row that Azimuth adds at the top of Discord's own
 * settings screen, and the back button closes it.
 */
#include "pch.h"
#include "settings.h"
#include "azimuth.h"
#include "wp_haptics.h"
#include "wp_clipboard.h"

#include <math.h>
#include <string>
#include <vector>

using namespace Platform;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;

extern "C" void host_log(const char *msg);

static volatile LONG s_discord_font = 0;
static volatile LONG s_phone_accent = 1;
static volatile LONG s_rounding = 3;
static volatile LONG s_system_emoji = 1;
static volatile LONG s_avatars_follow = 0;
static volatile LONG s_haptics = 1;
static volatile LONG s_voice = -1;      /* not read yet */
static volatile LONG s_egl = -1;        /* not read yet */
static volatile LONG s_links_browser = 0;
static volatile LONG s_no_gift = 0;
static uint32_t      s_accent_argb = 0xFF5865F2;

/* Where the choices are kept.  (Earlier builds used "discordFont" and
   "phoneAccent", with the opposite defaults; those are left unread, so a
   phone that only ever ran them starts from the defaults below.) */
#define KEY_DISCORD_FONT "typeface.discord"     /* as first asked: "Discord typeface" */
#define KEY_SYSTEM_FONT  "typeface.system"      /* as asked now: "System font" */
#define KEY_PHONE_ACCENT "accent.phone"
#define KEY_ROUNDING     "corners.rounding"
#define KEY_SYSTEM_EMOJI "emoji.system"
#define KEY_AVATARS_FOLLOW "avatars.follow"
#define KEY_HAPTICS "haptics.on"
#define KEY_VOICE "voice.engine"
#define KEY_EGL "video.egl"
#define KEY_LINKS_BROWSER "links.browser"
#define KEY_NO_GIFT "composer.nogift"

static Panel^     s_overlay;
static UIElement^ s_view;       /* the settings page while it is open */

extern "C" int phx_setting_discord_font(void) { return s_discord_font != 0; }
extern "C" int phx_setting_phone_accent(void) { return s_phone_accent != 0; }
extern "C" int phx_setting_rounding(void)     { return (int)s_rounding; }
extern "C" int phx_setting_system_emoji(void) { return s_system_emoji != 0; }
extern "C" int phx_setting_avatars_follow(void) { return s_avatars_follow != 0; }
extern "C" int phx_setting_no_gift(void) { return s_no_gift != 0; }
extern "C" uint32_t phx_accent_argb(void)     { return s_accent_argb; }

static bool read_flag(String^ key, bool fallback)
{
    try {
        auto values = ApplicationData::Current->LocalSettings->Values;
        if (values->HasKey(key)) {
            auto boxed = dynamic_cast<IBox<bool>^>(values->Lookup(key));
            if (boxed) return boxed->Value;
        }
    } catch (Exception^) {
    }
    return fallback;
}

static void write_flag(String^ key, bool value)
{
    try {
        ApplicationData::Current->LocalSettings->Values->Insert(key, PropertyValue::CreateBoolean(value));
    } catch (Exception^) {
    }
}

/* Asked by the host while it loads the guest, which may be before the
   settings as a whole are read: so it reads its own. */
extern "C" int phx_setting_voice(void)
{
    if (s_voice < 0) InterlockedExchange(&s_voice, read_flag(KEY_VOICE, true) ? 1 : 0);
    return s_voice > 0;
}

static void set_links_browser(bool on)
{
    InterlockedExchange(&s_links_browser, on ? 1 : 0);
    write_flag(KEY_LINKS_BROWSER, on);
}

/* ---- a line of text over the page for a moment ---- */

static Border^          s_notice;
static DispatcherTimer^ s_notice_timer;

static void notice_show(String^ text)
{
    if (!s_overlay) return;
    if (!s_notice) {
        auto label = ref new TextBlock();
        label->FontSize = 18;
        label->Foreground = ref new SolidColorBrush(Colors::White);
        label->TextWrapping = TextWrapping::Wrap;
        label->TextAlignment = TextAlignment::Center;
        s_notice = ref new Border();
        s_notice->Child = label;
        s_notice->Background = ref new SolidColorBrush(ColorHelper::FromArgb(0xF0, 0x1F, 0x1F, 0x1F));
        s_notice->Padding = Thickness(16, 10, 16, 10);
        s_notice->Margin = Thickness(24, 0, 24, 96);
        s_notice->HorizontalAlignment = HorizontalAlignment::Center;
        s_notice->VerticalAlignment = VerticalAlignment::Bottom;
        s_notice->IsHitTestVisible = false;
        s_notice_timer = ref new DispatcherTimer();
        TimeSpan shown;
        shown.Duration = 2200 * 10000LL;
        s_notice_timer->Interval = shown;
        s_notice_timer->Tick += ref new EventHandler<Object^>([](Object^, Object^) {
            unsigned idx = 0;
            s_notice_timer->Stop();
            if (s_overlay && s_notice && s_overlay->Children->IndexOf(s_notice, &idx))
                s_overlay->Children->RemoveAt(idx);
        });
    }
    safe_cast<TextBlock^>(s_notice->Child)->Text = text;
    unsigned idx = 0;
    if (!s_overlay->Children->IndexOf(s_notice, &idx)) s_overlay->Children->Append(s_notice);
    s_notice_timer->Stop();
    s_notice_timer->Start();
}

static String^ widen_utf8(const char *s)
{
    if (!s || !*s) return ref new String();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 1) return ref new String();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return ref new String(w.c_str());
}

extern "C" void phx_notice(const char *utf8)
{
    if (!s_overlay) return;
    String^ text = widen_utf8(utf8);
    s_overlay->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([text]() { notice_show(text); }));
}

/* A link the guest wants opened outside the app.  The phone's own browser
   is Internet Explorer 11, which today's web mostly turns away, so by
   default a web link is copied instead, to be pasted into a browser that
   works; the switch sends it to the phone's browser.  Anything that is
   not a web link (mail, telephone, another app's scheme) goes to whatever
   the phone has for it. */
extern "C" void phx_open_link(const char *utf8)
{
    if (!utf8 || !*utf8 || !s_overlay) return;
    bool web = _strnicmp(utf8, "http://", 7) == 0 || _strnicmp(utf8, "https://", 8) == 0;
    if (web && !s_links_browser) {
        wp_clipboard_set_text(utf8, strlen(utf8));
        phx_notice("Link copied");
        return;
    }
    String^ link = widen_utf8(utf8);
    s_overlay->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([link]() {
            try {
                Windows::System::Launcher::LaunchUriAsync(ref new Uri(link));
            } catch (Exception^) {
                notice_show("That link could not be opened");
            }
        }));
}

/* Kept, and used from the next launch: the engine is set up while the
   guest is loaded, or not at all. */
static void set_voice(bool on)
{
    InterlockedExchange(&s_voice, on ? 1 : 0);
    write_flag(KEY_VOICE, on);
}

/* Video through OpenGL (ANGLE): read once, when the guest is loaded. */
extern "C" int phx_setting_egl(void)
{
    if (s_egl < 0) InterlockedExchange(&s_egl, read_flag(KEY_EGL, false) ? 1 : 0);
    return s_egl > 0;
}

static void set_egl(bool on)
{
    write_flag(KEY_EGL, on);       /* from the next launch */
}

static int read_int(String^ key, int fallback)
{
    try {
        auto values = ApplicationData::Current->LocalSettings->Values;
        if (values->HasKey(key)) {
            auto boxed = dynamic_cast<IBox<int>^>(values->Lookup(key));
            if (boxed) return boxed->Value;
        }
    } catch (Exception^) {
    }
    return fallback;
}

static void write_int(String^ key, int value)
{
    try {
        ApplicationData::Current->LocalSettings->Values->Insert(key, PropertyValue::CreateInt32(value));
    } catch (Exception^) {
    }
}

static Style^ theme_style(String^ key)
{
    try {
        return dynamic_cast<Style^>(Application::Current->Resources->Lookup(key));
    } catch (Exception^) {
        return nullptr;
    }
}

static Brush^ theme_brush(String^ key)
{
    try {
        return dynamic_cast<Brush^>(Application::Current->Resources->Lookup(key));
    } catch (Exception^) {
        return nullptr;
    }
}

/* A toggle switch with a line of explanation under it. */
static void add_toggle(StackPanel^ list, String^ header, String^ detail, bool on,
                       void (*changed)(bool))
{
    auto toggle = ref new ToggleSwitch();
    toggle->Header = header;
    toggle->IsOn = on;
    toggle->Toggled += ref new RoutedEventHandler(
        [changed](Object^ sender, RoutedEventArgs^) {
            auto t = dynamic_cast<ToggleSwitch^>(sender);
            if (t) changed(t->IsOn);
        });
    list->Children->Append(toggle);

    auto text = ref new TextBlock();
    text->Text = detail;
    text->TextWrapping = TextWrapping::Wrap;
    if (auto st = theme_style("ControlContextualInfoTextBlockStyle")) text->Style = st;
    if (auto mid = theme_brush("PhoneMidBrush")) text->Foreground = mid;
    text->Margin = Thickness(0, -6, 0, 28);
    list->Children->Append(text);
}

/* A slider with a few named stops: its header with the current stop's
   name beside it, the slider, and a line of explanation.

   The slider is drawn here rather than being the phone's Slider: that one,
   in a page that scrolls, lost its drags to the scrolling (only a tap on
   a stop moved it) and showed its track without the accent colour.  This
   one is the phone's look -- a bar, the part up to the thumb in the
   accent colour, a mark at each stop -- and takes the finger for itself
   from the moment it goes down on it, so a drag along it moves the thumb
   from stop to stop. */
struct Steps {
    int count, chosen;
    Grid^ box;
    Windows::UI::Xaml::Shapes::Rectangle^ fill;
    Windows::UI::Xaml::Shapes::Rectangle^ thumb;
    std::vector<Windows::UI::Xaml::Shapes::Rectangle^> ticks;
    TextBlock^ current;
    const wchar_t *const *names;
    void (*changed)(int);
};

#define STEPS_THUMB 12.0       /* the thumb's width; the stops sit inside the bar by half of it */

static double steps_x(const Steps *st, int stop)
{
    double w = st->box->ActualWidth - STEPS_THUMB;
    if (w < 1 || st->count < 2) return STEPS_THUMB / 2;
    return STEPS_THUMB / 2 + w * stop / (st->count - 1);
}

static void steps_draw(Steps *st)
{
    double x = steps_x(st, st->chosen);
    st->fill->Width = x > 0 ? x : 0;
    st->thumb->Margin = Thickness(x - STEPS_THUMB / 2, 0, 0, 0);
    for (int i = 0; i < (int)st->ticks.size(); i++)
        st->ticks[i]->Margin = Thickness(steps_x(st, i) - 1, 0, 0, 0);
}

static void steps_pick(Steps *st, double px)
{
    double w = st->box->ActualWidth - STEPS_THUMB;
    if (w < 1 || st->count < 2) return;
    int stop = (int)floor((px - STEPS_THUMB / 2) / w * (st->count - 1) + 0.5);
    if (stop < 0) stop = 0;
    if (stop > st->count - 1) stop = st->count - 1;
    if (stop == st->chosen) return;
    st->chosen = stop;
    st->current->Text = ref new String(st->names[stop]);
    steps_draw(st);
    st->changed(stop);
}

static void add_steps(StackPanel^ list, String^ header, String^ detail,
                      const wchar_t *const *names, int count, int chosen, void (*changed)(int))
{
    using Windows::UI::Xaml::Shapes::Rectangle;
    if (chosen < 0 || chosen >= count) chosen = 0;

    auto head = ref new Grid();
    auto title = ref new TextBlock();
    title->Text = header;
    if (auto st = theme_style("ControlHeaderTextBlockStyle")) title->Style = st;
    auto current = ref new TextBlock();
    current->Text = ref new String(names[chosen]);
    if (auto st = theme_style("ControlHeaderTextBlockStyle")) current->Style = st;
    if (auto accent = theme_brush("PhoneAccentBrush")) current->Foreground = accent;
    current->HorizontalAlignment = HorizontalAlignment::Right;
    head->Children->Append(title);
    head->Children->Append(current);
    list->Children->Append(head);

    Brush^ accent = theme_brush("PhoneAccentBrush");
    Brush^ bar = theme_brush("PhoneChromeBrush");
    Brush^ fore = theme_brush("PhoneForegroundBrush");
    Brush^ mid = theme_brush("PhoneMidBrush");
    if (!accent) accent = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0x58, 0x65, 0xF2));
    if (!bar) bar = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0x33, 0x33, 0x33));
    if (!fore) fore = ref new SolidColorBrush(Colors::White);
    if (!mid) mid = ref new SolidColorBrush(ColorHelper::FromArgb(0xFF, 0x99, 0x99, 0x99));

    Steps *st = new Steps();     /* lives as long as the page's handlers, which is the app's life at most */
    st->count = count;
    st->chosen = chosen;
    st->names = names;
    st->changed = changed;
    st->current = current;
    st->box = ref new Grid();
    st->box->Height = 52;
    st->box->Margin = Thickness(0, 4, 0, 10);
    st->box->Background = ref new SolidColorBrush(Colors::Transparent);   /* the whole of it takes the finger */
    /* its own drags: not the page's scrolling */
    st->box->ManipulationMode = Windows::UI::Xaml::Input::ManipulationModes::TranslateX;

    auto track = ref new Rectangle();
    track->Height = 12;
    track->Fill = bar;
    track->Margin = Thickness(STEPS_THUMB / 2, 0, STEPS_THUMB / 2, 0);
    track->VerticalAlignment = VerticalAlignment::Center;
    st->box->Children->Append(track);
    for (int i = 0; i < count; i++) {
        auto tick = ref new Rectangle();
        tick->Width = 2;
        tick->Height = 8;
        tick->Fill = mid;
        tick->HorizontalAlignment = HorizontalAlignment::Left;
        tick->VerticalAlignment = VerticalAlignment::Bottom;
        st->box->Children->Append(tick);
        st->ticks.push_back(tick);
    }
    st->fill = ref new Rectangle();
    st->fill->Height = 12;
    st->fill->Fill = accent;
    st->fill->HorizontalAlignment = HorizontalAlignment::Left;
    st->fill->VerticalAlignment = VerticalAlignment::Center;
    st->box->Children->Append(st->fill);
    st->thumb = ref new Rectangle();
    st->thumb->Width = STEPS_THUMB;
    st->thumb->Height = 30;
    st->thumb->Fill = fore;
    st->thumb->HorizontalAlignment = HorizontalAlignment::Left;
    st->thumb->VerticalAlignment = VerticalAlignment::Center;
    st->box->Children->Append(st->thumb);

    st->box->SizeChanged += ref new SizeChangedEventHandler(
        [st](Object^, SizeChangedEventArgs^) { steps_draw(st); });
    st->box->PointerPressed += ref new Windows::UI::Xaml::Input::PointerEventHandler(
        [st](Object^, Windows::UI::Xaml::Input::PointerRoutedEventArgs^ e) {
            e->Handled = true;
            try { st->box->CapturePointer(e->Pointer); } catch (Exception^) { }
            steps_pick(st, e->GetCurrentPoint(st->box)->Position.X);
        });
    st->box->PointerMoved += ref new Windows::UI::Xaml::Input::PointerEventHandler(
        [st](Object^, Windows::UI::Xaml::Input::PointerRoutedEventArgs^ e) {
            if (!e->Pointer->IsInContact) return;
            e->Handled = true;
            steps_pick(st, e->GetCurrentPoint(st->box)->Position.X);
        });
    st->box->PointerReleased += ref new Windows::UI::Xaml::Input::PointerEventHandler(
        [st](Object^, Windows::UI::Xaml::Input::PointerRoutedEventArgs^ e) {
            e->Handled = true;
            try { st->box->ReleasePointerCapture(e->Pointer); } catch (Exception^) { }
        });
    list->Children->Append(st->box);

    auto text = ref new TextBlock();
    text->Text = detail;
    text->TextWrapping = TextWrapping::Wrap;
    if (auto ts = theme_style("ControlContextualInfoTextBlockStyle")) text->Style = ts;
    if (mid) text->Foreground = mid;
    text->Margin = Thickness(0, -6, 0, 28);
    list->Children->Append(text);
}

/* The slider goes from square to round; the stored values are older
   than "none", which is why it is 3. */
static const int s_rounding_order[] = { 3, 0, 1, 2 };

static void set_rounding(int choice)
{
    if (choice < 0 || choice > 3) return;
    int mode = s_rounding_order[choice];
    InterlockedExchange(&s_rounding, mode);
    write_int(KEY_ROUNDING, mode);
    azimuth_restyle();
}

static void set_haptics(bool on)
{
    InterlockedExchange(&s_haptics, on ? 1 : 0);
    write_flag(KEY_HAPTICS, on);
    wp_haptics_enable(on ? 1 : 0);
    if (on) wp_haptic("effectClick");       /* what it feels like */
}

static void set_avatars_follow(bool on)
{
    InterlockedExchange(&s_avatars_follow, on ? 1 : 0);
    write_flag(KEY_AVATARS_FOLLOW, on);
    azimuth_restyle();
}

static void set_no_gift(bool on)
{
    InterlockedExchange(&s_no_gift, on ? 1 : 0);
    write_flag(KEY_NO_GIFT, on);
    azimuth_restyle();
}

static void set_system_emoji(bool on)
{
    InterlockedExchange(&s_system_emoji, on ? 1 : 0);
    write_flag(KEY_SYSTEM_EMOJI, on);
    azimuth_restyle();
}

static void set_system_font(bool on)
{
    InterlockedExchange(&s_discord_font, on ? 0 : 1);
    write_flag(KEY_SYSTEM_FONT, on);
    azimuth_restyle();
}

static void set_phone_accent(bool on)
{
    InterlockedExchange(&s_phone_accent, on ? 1 : 0);
    write_flag(KEY_PHONE_ACCENT, on);
    azimuth_restyle();
}

static void open_view(void)
{
    if (s_view || !s_overlay) return;

    auto root = ref new Grid();
    Brush^ page_bg = theme_brush("PhoneBackgroundBrush");
    root->Background = page_bg ? page_bg : ref new SolidColorBrush(Colors::Black);
    auto r0 = ref new RowDefinition();
    r0->Height = GridLength(1, GridUnitType::Auto);
    auto r1 = ref new RowDefinition();
    r1->Height = GridLength(1, GridUnitType::Star);
    root->RowDefinitions->Append(r0);
    root->RowDefinitions->Append(r1);

    /* the standard page header */
    auto head = ref new StackPanel();
    head->Margin = Thickness(19, 0, 0, 0);
    auto title = ref new TextBlock();
    title->Text = "PHOENICIA";
    if (auto st = theme_style("TitleTextBlockStyle")) title->Style = st;
    title->Margin = Thickness(0, 12, 0, 0);
    auto header = ref new TextBlock();
    header->Text = "settings";
    if (auto st = theme_style("HeaderTextBlockStyle")) header->Style = st;
    header->Margin = Thickness(0, -6.5, 0, 26.5);
    head->Children->Append(title);
    head->Children->Append(header);
    Grid::SetRow(head, 0);
    root->Children->Append(head);

    auto scroll = ref new ScrollViewer();
    scroll->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;
    auto list = ref new StackPanel();
    list->Margin = Thickness(19, 0, 19, 24);
    add_toggle(list, "System font",
               "On, text is set in Segoe WP, like the rest of the phone. Off, in gg sans, as in Discord's own apps.",
               s_discord_font == 0, set_system_font);
    add_toggle(list, "Phone accent colour",
               "On, your phone's accent colour takes the place of Discord's blurple on buttons, badges and highlights.",
               s_phone_accent != 0, set_phone_accent);
    add_toggle(list, "Phone emoji",
               "On, emoji are drawn in the phone's own style where it has them, and as Discord's (Twemoji) where it does not. Off, always as Discord's.",
               s_system_emoji != 0, set_system_emoji);
    static const wchar_t *const rounding[] = { L"none", L"less", L"as Discord draws them", L"more" };
    int chosen = 0;
    for (int i = 0; i < 4; i++)
        if (s_rounding_order[i] == (int)s_rounding) chosen = i;
    add_steps(list, "Rounded corners",
               "How round the corners of cards, buttons and pictures are. With less or more, circles and pills stay as they are; with none, everything is square.",
               rounding, 4, chosen, set_rounding);
    add_toggle(list, "Vibration",
               "On, the phone gives a short buzz where Discord's own apps give haptic feedback: a long press, a swipe to reply reaching its mark, a switch flipped. Switching it on gives one buzz as a sample.",
               s_haptics != 0, set_haptics);
    add_toggle(list, "Avatars follow the corners",
               "Off, profile pictures stay round whatever is chosen above. On, they take that setting too, and avatar decorations, which are drawn to sit around a round picture, are left out where it makes the pictures less than round.",
               s_avatars_follow != 0, set_avatars_follow);
    add_toggle(list, "Open links in the browser",
               "Off, tapping a web link copies it, to be pasted into a browser of your choosing: the phone's own, Internet Explorer, no longer opens much of the web. On, links go to the phone's browser.",
               s_links_browser != 0, set_links_browser);
    add_toggle(list, "Hide the gift button",
               "On, the gift button in the message box is not shown. Off, it is there as in Discord's own apps.",
               s_no_gift != 0, set_no_gift);
    add_toggle(list, "Voice",
               "On, Discord's own voice engine is started with the app, for voice channels and calls: the microphone, the speaker, video, and end-to-end encryption. Calls last while the app is on screen. Off, voice channels cannot be joined and the app starts a little lighter. Takes effect the next time the app is opened.",
               phx_setting_voice() != 0, set_voice);
    add_toggle(list, "Video through OpenGL (untested)",
               "On, video the engine draws itself (screen shares) goes through OpenGL ES, as on Android, translated to Direct3D by ANGLE. Needs ANGLE's libEGL.dll and libGLESv2.dll for Windows Phone 8.1 in the app package; without them, or with this off, screen shares are drawn by the app directly. Untested. Takes effect the next time the app is opened.",
               phx_setting_egl() != 0, set_egl);
    scroll->Content = list;
    Grid::SetRow(scroll, 1);
    root->Children->Append(scroll);

    s_overlay->Children->Append(root);
    s_view = root;
}

extern "C" void phx_settings_set(int discord_font, int phone_accent)
{
    if (!s_overlay) return;
    s_overlay->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([discord_font, phone_accent]() {
            InterlockedExchange(&s_discord_font, discord_font ? 1 : 0);
            InterlockedExchange(&s_phone_accent, phone_accent ? 1 : 0);
            write_flag(KEY_SYSTEM_FONT, discord_font == 0);
            write_flag(KEY_PHONE_ACCENT, phone_accent != 0);
            azimuth_restyle();
        }));
}

extern "C" void phx_settings_open(void)
{
    if (!s_overlay) return;
    if (s_overlay->Dispatcher->HasThreadAccess) {
        open_view();
        return;
    }
    s_overlay->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([]() {
            try { open_view(); } catch (...) { host_log("[settings] could not open"); }
        }));
}

extern "C" int phx_settings_back(void)
{
    if (!s_view) return 0;
    unsigned int idx = 0;
    if (s_overlay && s_overlay->Children->IndexOf(s_view, &idx))
        s_overlay->Children->RemoveAt(idx);
    s_view = nullptr;
    return 1;
}

extern "C" void phx_settings_attach(void *page, void *overlay)
{
    (void)page;
    s_overlay = reinterpret_cast<Panel^>(overlay);

    /* the switch is "System font" now; a choice made while it was
       "Discord typeface" still counts, turned round */
    InterlockedExchange(&s_discord_font,
                        read_flag(KEY_SYSTEM_FONT, !read_flag(KEY_DISCORD_FONT, false)) ? 0 : 1);
    InterlockedExchange(&s_phone_accent, read_flag(KEY_PHONE_ACCENT, true) ? 1 : 0);
    InterlockedExchange(&s_system_emoji, read_flag(KEY_SYSTEM_EMOJI, true) ? 1 : 0);
    InterlockedExchange(&s_avatars_follow, read_flag(KEY_AVATARS_FOLLOW, false) ? 1 : 0);
    InterlockedExchange(&s_haptics, read_flag(KEY_HAPTICS, true) ? 1 : 0);
    InterlockedExchange(&s_links_browser, read_flag(KEY_LINKS_BROWSER, false) ? 1 : 0);
    InterlockedExchange(&s_no_gift, read_flag(KEY_NO_GIFT, false) ? 1 : 0);
    wp_haptics_enable(s_haptics != 0);
    {
        int mode = read_int(KEY_ROUNDING, 3);
        InterlockedExchange(&s_rounding, mode >= 0 && mode <= 3 ? mode : 3);
    }
    if (auto accent = dynamic_cast<SolidColorBrush^>(theme_brush("PhoneAccentBrush"))) {
        Color c = accent->Color;
        s_accent_argb = 0xFF000000u | ((uint32_t)c.R << 16) | ((uint32_t)c.G << 8) | c.B;
    }
}
