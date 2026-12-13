/*
 * wp_toast.cpp — toasts and the tile badge (see wp_toast.h).
 *
 * A toast's tag may be 16 characters at most on this phone, and the tags
 * given here are longer (the guest's own, with channel and message ids in
 * them), so a tag is replaced by a hash of itself; all toasts go in one
 * group, by which they can be taken back together.
 */
#include "pch.h"
#include "wp_toast.h"

#include <string>
#include <stdio.h>

using namespace Platform;
using namespace Windows::Data::Xml::Dom;
using namespace Windows::UI::Notifications;

extern "C" void host_log(const char *msg);

static String^ wide(const char *s)
{
    if (!s || !*s) return ref new String();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 1) return ref new String();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return ref new String(w.c_str());
}

static String^ short_tag(const char *tag)
{
    unsigned long long h = 1469598103934665603ULL;     /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *)(tag ? tag : ""); *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    wchar_t out[20];
    _snwprintf_s(out, _countof(out), _TRUNCATE, L"%016llx", h);
    return ref new String(out);
}

static String^ group() { return ref new String(L"phoenicia"); }

static void report(const char *what, Exception^ e)
{
    char lb[120];
    _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[toast] %s failed (hr=%08x)", what, (unsigned)e->HResult);
    host_log(lb);
}

extern "C" void wp_toast_show(const char *tag, const char *title, const char *body, const char *launch)
{
    try {
        XmlDocument^ xml = ToastNotificationManager::GetTemplateContent(ToastTemplateType::ToastText02);
        XmlNodeList^ lines = xml->GetElementsByTagName("text");
        if (lines->Length >= 2) {
            lines->Item(0)->AppendChild(xml->CreateTextNode(wide(title)));
            lines->Item(1)->AppendChild(xml->CreateTextNode(wide(body)));
        }
        if (launch && *launch) {
            auto root = dynamic_cast<XmlElement^>(xml->SelectSingleNode("/toast"));
            if (root) root->SetAttribute("launch", wide(launch));
        }
        auto toast = ref new ToastNotification(xml);
        toast->Tag = short_tag(tag);
        toast->Group = group();
        ToastNotificationManager::CreateToastNotifier()->Show(toast);
    } catch (Exception^ e) {
        report("showing a toast", e);
    }
}

extern "C" void wp_toast_remove(const char *tag)
{
    try {
        if (tag) ToastNotificationManager::History->Remove(short_tag(tag), group());
        else ToastNotificationManager::History->Clear();
    } catch (Exception^ e) {
        report("taking a toast back", e);
    }
}

extern "C" void wp_badge(int count)
{
    try {
        auto updater = BadgeUpdateManager::CreateBadgeUpdaterForApplication();
        if (count <= 0) {
            updater->Clear();
            return;
        }
        XmlDocument^ xml = BadgeUpdateManager::GetTemplateContent(BadgeTemplateType::BadgeNumber);
        auto badge = dynamic_cast<XmlElement^>(xml->SelectSingleNode("/badge"));
        if (!badge) return;
        wchar_t n[16];
        _snwprintf_s(n, _countof(n), _TRUNCATE, L"%d", count > 99 ? 99 : count);
        badge->SetAttribute("value", ref new String(n));
        updater->Update(ref new BadgeNotification(xml));
    } catch (Exception^ e) {
        report("setting the badge", e);
    }
}
