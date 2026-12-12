/*
 * settings.cpp — Phoenicia's own settings and the page that shows them.
 *
 * The page is built in code and shown over the guest's UI, in MainPage's
 * overlay panel: a standard Windows Phone settings page (title, header, a
 * list of toggle switches) on black.  It opens from the app bar, which
 * stays minimised to its ellipsis while Discord is on screen.
 */
#include "pch.h"
#include "settings.h"
#include "azimuth.h"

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
static volatile LONG s_rounding = 0;
static uint32_t      s_accent_argb = 0xFF5865F2;

/* Where the choices are kept.  (Earlier builds used "discordFont" and
   "phoneAccent", with the opposite defaults; those are left unread, so a
   phone that only ever ran them starts from the defaults below.) */
#define KEY_DISCORD_FONT "typeface.discord"
#define KEY_PHONE_ACCENT "accent.phone"
#define KEY_ROUNDING     "corners.rounding"

static Page^      s_page;
static Panel^     s_overlay;
static UIElement^ s_view;       /* the settings page while it is open */

extern "C" int phx_setting_discord_font(void) { return s_discord_font != 0; }
extern "C" int phx_setting_phone_accent(void) { return s_phone_accent != 0; }
extern "C" int phx_setting_rounding(void)     { return (int)s_rounding; }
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

/* A choice of a few, with a line of explanation under it. */
static void add_choice(StackPanel^ list, String^ header, String^ detail,
                       const wchar_t *const *options, int count, int chosen, void (*changed)(int))
{
    auto box = ref new ComboBox();
    box->Header = header;
    for (int i = 0; i < count; i++)
        box->Items->Append(ref new String(options[i]));
    box->SelectedIndex = chosen >= 0 && chosen < count ? chosen : 0;
    box->SelectionChanged += ref new SelectionChangedEventHandler(
        [changed](Object^ sender, SelectionChangedEventArgs^) {
            auto b = dynamic_cast<ComboBox^>(sender);
            if (b && b->SelectedIndex >= 0) changed(b->SelectedIndex);
        });
    list->Children->Append(box);

    auto text = ref new TextBlock();
    text->Text = detail;
    text->TextWrapping = TextWrapping::Wrap;
    if (auto st = theme_style("ControlContextualInfoTextBlockStyle")) text->Style = st;
    if (auto mid = theme_brush("PhoneMidBrush")) text->Foreground = mid;
    text->Margin = Thickness(0, 0, 0, 28);
    list->Children->Append(text);
}

static void set_rounding(int mode)
{
    if (mode < 0 || mode > 2) return;
    InterlockedExchange(&s_rounding, mode);
    write_int(KEY_ROUNDING, mode);
    azimuth_restyle();
}

static void set_discord_font(bool on)
{
    InterlockedExchange(&s_discord_font, on ? 1 : 0);
    write_flag(KEY_DISCORD_FONT, on);
    azimuth_restyle();
}

static void set_phone_accent(bool on)
{
    InterlockedExchange(&s_phone_accent, on ? 1 : 0);
    write_flag(KEY_PHONE_ACCENT, on);
    azimuth_restyle();
}

static void show_bar(bool show)
{
    if (s_page && s_page->BottomAppBar)
        s_page->BottomAppBar->Visibility = show ? Visibility::Visible : Visibility::Collapsed;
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
    add_toggle(list, "Discord typeface",
               "On, text is set in gg sans, as in Discord's own apps. Off, in Segoe WP, like the rest of the phone.",
               s_discord_font != 0, set_discord_font);
    add_toggle(list, "Phone accent colour",
               "On, your phone's accent colour takes the place of Discord's blurple on buttons, badges and highlights.",
               s_phone_accent != 0, set_phone_accent);
    static const wchar_t *const rounding[] = { L"less", L"as Discord draws them", L"more" };
    add_choice(list, "Rounded corners",
               "How round the corners of cards, buttons and pictures are. Circles and pills stay as they are.",
               rounding, 3, (int)s_rounding, set_rounding);
    scroll->Content = list;
    Grid::SetRow(scroll, 1);
    root->Children->Append(scroll);

    s_overlay->Children->Append(root);
    s_view = root;
    show_bar(false);
}

extern "C" void phx_settings_set(int discord_font, int phone_accent)
{
    if (!s_overlay) return;
    s_overlay->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([discord_font, phone_accent]() {
            InterlockedExchange(&s_discord_font, discord_font ? 1 : 0);
            InterlockedExchange(&s_phone_accent, phone_accent ? 1 : 0);
            write_flag(KEY_DISCORD_FONT, discord_font != 0);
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
    show_bar(true);
    return 1;
}

extern "C" void phx_settings_attach(void *page, void *overlay)
{
    s_page = reinterpret_cast<Page^>(page);
    s_overlay = reinterpret_cast<Panel^>(overlay);

    InterlockedExchange(&s_discord_font, read_flag(KEY_DISCORD_FONT, false) ? 1 : 0);
    InterlockedExchange(&s_phone_accent, read_flag(KEY_PHONE_ACCENT, true) ? 1 : 0);
    {
        int mode = read_int(KEY_ROUNDING, 0);
        InterlockedExchange(&s_rounding, mode >= 0 && mode <= 2 ? mode : 0);
    }
    if (auto accent = dynamic_cast<SolidColorBrush^>(theme_brush("PhoneAccentBrush"))) {
        Color c = accent->Color;
        s_accent_argb = 0xFF000000u | ((uint32_t)c.R << 16) | ((uint32_t)c.G << 8) | c.B;
    }

    /* the app bar: only its ellipsis shows until it is pulled up */
    try {
        auto bar = ref new CommandBar();
        bar->ClosedDisplayMode = AppBarClosedDisplayMode::Minimal;
        bar->RequestedTheme = ElementTheme::Dark;
        bar->Background = ref new SolidColorBrush(Colors::Black);
        auto item = ref new AppBarButton();
        item->Label = "settings";
        item->Click += ref new RoutedEventHandler([](Object^, RoutedEventArgs^) {
            try { open_view(); } catch (...) { host_log("[settings] could not open"); }
        });
        bar->SecondaryCommands->Append(item);
        s_page->BottomAppBar = bar;
    } catch (...) {
        host_log("[settings] no app bar");
    }
}
