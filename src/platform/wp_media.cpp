/*
 * wp_media.cpp — the phone's pictures and files (see wp_media.h).
 *
 * Library:  KnownFolders::PicturesLibrary, newest first (needs the
 *           picturesLibrary capability; without it the answer is "denied").
 *           The phone lists it by date one way only, oldest first (see
 *           list_library), so the newest are read from the end.
 * Picker:  FileOpenPicker.  On the phone it does not return: the app is
 *           suspended, and the files come back through App::OnActivated
 *           (wp_media_continue).
 * Reading:  through the StorageFile; a library or picked file cannot be
 *           opened by path from inside the app container.
 */
#include "pch.h"
#include "wp_media.h"

#include <map>
#include <string>
#include <vector>
#include <algorithm>
#include <ppltasks.h>

using namespace Platform;
using namespace Platform::Collections;
using namespace Windows::Foundation;
using namespace Windows::Foundation::Collections;
using namespace Windows::Storage;
using namespace Windows::Storage::Pickers;
using namespace Windows::Storage::Search;
using namespace Windows::Storage::Streams;
using namespace concurrency;

extern "C" void host_log(const char *msg);

static CRITICAL_SECTION s_cs;
static volatile LONG    s_cs_state;     /* 0 none, 1 being made, 2 ready */
static void lock(void)
{
    if (s_cs_state != 2) {
        if (InterlockedCompareExchange(&s_cs_state, 1, 0) == 0) {
            InitializeCriticalSectionEx(&s_cs, 0, 0);
            InterlockedExchange(&s_cs_state, 2);
        } else {
            while (s_cs_state != 2) { }
        }
    }
    EnterCriticalSection(&s_cs);
}
static void unlock(void) { LeaveCriticalSection(&s_cs); }

/* handle -> file, and "path@modified" -> handle so that a library picture
   keeps its handle from one listing to the next */
static std::map<std::string, StorageFile^> s_files;
static std::map<std::wstring, std::string> s_known;
static unsigned s_next = 1;

/* What a file's basic properties say.  Times as WinRT has them: 100 ns
   units since 1601, UTC; 0 for none. */
struct Basics {
    bool    ok;
    int64_t size;
    int64_t modified;
    int64_t dated;          /* the "item date": for a photo, when it was taken */
};

/* A picture of the library, as it was last listed. */
struct LibItem {
    wp_media_file_t rec;
    StorageFile^    file;
    std::wstring    key;    /* its key in s_known */
    int64_t         dated;
};

/* The library as it was last listed, newest first.  The drawer asks for it
   every time it opens: it is answered from here, and the phone is asked
   again behind the answer. */
static std::vector<LibItem> s_lib;
static bool      s_lib_valid;
static bool      s_lib_whole;       /* these are all the pictures there are */
static int       s_lib_want;        /* how many were asked for */
static ULONGLONG s_lib_tick;        /* when it was listed */
static bool      s_lib_checking;    /* being listed again, behind an answer */
#define LIB_FRESH_MS 5000           /* a listing this new is not made again */

static wp_media_changed_cb s_watch_cb;
static void               *s_watch_ctx;

/* the pick in flight */
static struct {
    int               active;
    int32_t           id;
    int               max;
    wp_media_files_cb cb;
    void             *ctx;
} s_pick;

static std::string utf8(String^ s)
{
    if (!s || s->Length() == 0) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s->Data(), (int)s->Length(), NULL, 0, NULL, NULL);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s->Data(), (int)s->Length(), &out[0], n, NULL, NULL);
    return out;
}

static const char *mime_of(const std::string &name)
{
    static const struct { const char *ext, *mime; } table[] = {
        { ".jpg", "image/jpeg" }, { ".jpeg", "image/jpeg" }, { ".png", "image/png" },
        { ".gif", "image/gif" }, { ".bmp", "image/bmp" }, { ".webp", "image/webp" },
        { ".mp4", "video/mp4" }, { ".mov", "video/quicktime" }, { ".wmv", "video/x-ms-wmv" },
        { ".3gp", "video/3gpp" }, { ".mp3", "audio/mpeg" }, { ".m4a", "audio/mp4" },
        { ".wav", "audio/wav" }, { ".ogg", "audio/ogg" }, { ".txt", "text/plain" },
        { ".pdf", "application/pdf" }, { ".zip", "application/zip" },
    };
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        std::string ext = name.substr(dot);
        for (size_t i = 0; i < ext.size(); i++)
            if (ext[i] >= 'A' && ext[i] <= 'Z') ext[i] += 32;
        for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++)
            if (ext == table[i].ext) return table[i].mime;
    }
    return "application/octet-stream";
}

/* The key a file's handle is remembered under: the same file, unchanged,
   keeps its handle. */
static std::wstring key_of(StorageFile^ file, int64_t modified)
{
    wchar_t stamp[40];
    _snwprintf_s(stamp, _countof(stamp), _TRUNCATE, L"@%lld", (long long)modified);
    String^ where = file->Path;
    if (!where || where->Length() == 0) where = file->Name;
    std::wstring key;
    if (where && where->Length() > 0) key.assign(where->Data(), where->Length());
    return key + stamp;
}

/* Registers a file and fills its record, all but the picture's size in
   pixels, from what is already known of it. */
static void fill_record(StorageFile^ file, const Basics &b, wp_media_file_t *out, std::wstring *key_out)
{
    memset(out, 0, sizeof(*out));
    out->size = b.size;
    std::string name = utf8(file->Name);
    strncpy_s(out->name, sizeof(out->name), name.c_str(), _TRUNCATE);
    strncpy_s(out->mime, sizeof(out->mime), mime_of(name), _TRUNCATE);

    std::wstring key = key_of(file, b.modified);
    lock();
    auto known = s_known.find(key);
    if (known != s_known.end() && s_files.count(known->second)) {
        strncpy_s(out->handle, sizeof(out->handle), known->second.c_str(), _TRUNCATE);
    } else {
        _snprintf_s(out->handle, sizeof(out->handle), _TRUNCATE, "picked://p%u", s_next++);
        s_files[out->handle] = file;
        s_known[key] = out->handle;
    }
    unlock();
    if (key_out) *key_out = key;
}

/* Registers a file and fills its record.  Runs on a worker thread (it
   waits for the file's properties).  False if the size cannot be had. */
static bool describe(StorageFile^ file, wp_media_file_t *out)
{
    memset(out, 0, sizeof(*out));
    try {
        auto basic = create_task(file->GetBasicPropertiesAsync()).get();
        Basics b;
        b.ok = true;
        b.size = (int64_t)basic->Size;
        b.modified = basic->DateModified.UniversalTime;
        b.dated = 0;
        fill_record(file, b, out, NULL);
        if (strncmp(out->mime, "image/", 6) == 0) {
            try {
                auto img = create_task(file->Properties->GetImagePropertiesAsync()).get();
                out->width = (int32_t)img->Width;
                out->height = (int32_t)img->Height;
            } catch (Exception^) {
            }
        }
        return true;
    } catch (Exception^) {
        return false;
    } catch (...) {
        return false;
    }
}

static void describe_all(IVectorView<StorageFile^>^ files, int max, std::vector<wp_media_file_t> &out)
{
    unsigned n = files ? files->Size : 0;
    for (unsigned i = 0; i < n && (max <= 0 || (int)out.size() < max); i++) {
        wp_media_file_t rec;
        if (describe(files->GetAt(i), &rec))
            out.push_back(rec);
    }
}

/* The basic properties of many files, a few asked for at a time: asked one
   after the other, each waits for the one before it, and a listing was
   mostly that wait. */
static void basics_of(const std::vector<StorageFile^> &files, std::vector<Basics> &out)
{
    const size_t at_once = 8;
    Basics none;
    memset(&none, 0, sizeof(none));
    out.assign(files.size(), none);
    for (size_t from = 0; from < files.size(); from += at_once) {
        size_t to = from + at_once < files.size() ? from + at_once : files.size();
        std::vector<task<Windows::Storage::FileProperties::BasicProperties^>> asked;
        std::vector<size_t> which;
        for (size_t i = from; i < to; i++) {
            try {
                asked.push_back(create_task(files[i]->GetBasicPropertiesAsync()));
                which.push_back(i);
            } catch (...) {
            }
        }
        /* each one is waited for, whatever the others did: a task whose
           failure nobody looks at ends the program */
        for (size_t k = 0; k < asked.size(); k++) {
            try {
                auto basic = asked[k].get();
                Basics &b = out[which[k]];
                b.size = (int64_t)basic->Size;
                b.modified = basic->DateModified.UniversalTime;
                b.dated = basic->ItemDate.UniversalTime;
                b.ok = true;
            } catch (...) {
            }
        }
    }
}

/* The date a picture is listed by: when it was taken, or failing that when
   its file was last written. */
static int64_t date_of(const Basics &b)
{
    return b.dated > 0 ? b.dated : b.modified;
}

/* "2026-12-12 03:21" (UTC) of a WinRT time, for the log; "?" for none. */
static void stamp_of(int64_t t, char *out, size_t cap)
{
    if (t <= 0) {
        strncpy_s(out, cap, "?", _TRUNCATE);
        return;
    }
    int64_t secs = t / 10000000;                    /* since 1601-01-01 */
    int64_t z = secs / 86400 - 134774 + 719468;     /* days since 0000-03-01 */
    int minute = (int)(secs % 86400 / 60);
    int64_t era = z / 146097;
    int doe = (int)(z - era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    int day = doy - (153 * mp + 2) / 5 + 1;
    int month = mp < 10 ? mp + 3 : mp - 9;
    int year = (int)(era * 400) + yoe + (month <= 2 ? 1 : 0);
    _snprintf_s(out, cap, _TRUNCATE, "%04d-%02d-%02d %02d:%02d", year, month, day, minute / 60, minute % 60);
}

static bool is_picture(StorageFile^ file)
{
    return strncmp(mime_of(utf8(file->Name)), "image/", 6) == 0;
}

/* The newest pictures of the library, at most want, newest first; what was
   found, in which order and how long it took goes to the log.  Throws what
   the system throws when the library cannot be read.

   What the phone offers is one deep listing of the pictures library, "by
   date" (GetFilesAsync with CommonFileQuery::OrderByDate; it leaves out the
   full-size copy a Lumia keeps beside each photo).  Query options, which
   could ask for another order, are not implemented on it (E_NOTIMPL).  On
   the desktop and on Windows 10 that listing is newest first; on the phone
   it is oldest first: so Microsoft's page on the phone's media libraries
   shows it, and so the grid showed it.  A StorageFile's DateCreated was
   tried as a key to sort by, and the grid stayed oldest first, so nothing
   is sorted by it now.

   So the listing's own order is kept, and only the end to read from is
   chosen: a few files across the listing are asked for their dates, and
   unless those run newest to oldest with one voice, the newest are at the
   end.  For a library larger than one request the end is found by the
   listing's count; where the phone will not count, all of it is listed. */
static void list_library(int want, std::vector<LibItem> &out)
{
    ULONGLONG t0 = GetTickCount64();
    StorageFolder^ lib = KnownFolders::PicturesLibrary;
    unsigned window = (unsigned)want * 2;       /* some may not be pictures the guest takes */
    if (window < 200) window = 200;

    std::vector<StorageFile^> chosen;           /* newest first */
    const char *how = "all of it";
    unsigned seen = 0;
    int up = 0, down = 0;
    bool newest_first = false;

    IVectorView<StorageFile^>^ head = nullptr;
    try {
        head = create_task(lib->GetFilesAsync(CommonFileQuery::OrderByDate, 0, window)).get();
    } catch (Exception^) {
        head = nullptr;
    }
    unsigned ms_listed = (unsigned)(GetTickCount64() - t0);

    if (head == nullptr) {
        /* No listing by date at all: every file by name, sorted here by the
           one date a file has without being asked. */
        auto all = create_task(lib->GetFilesAsync(CommonFileQuery::OrderByName)).get();
        std::vector<std::pair<int64_t, StorageFile^>> dated;
        seen = all ? all->Size : 0;
        for (unsigned i = 0; i < seen; i++) {
            StorageFile^ f = all->GetAt(i);
            if (is_picture(f))
                dated.push_back(std::pair<int64_t, StorageFile^>(f->DateCreated.UniversalTime, f));
        }
        std::stable_sort(dated.begin(), dated.end(),
            [](const std::pair<int64_t, StorageFile^> &a, const std::pair<int64_t, StorageFile^> &b) {
                return a.first > b.first;
            });
        for (size_t i = 0; i < dated.size() && (int)chosen.size() < want; i++)
            chosen.push_back(dated[i].second);
        how = "no listing by date: by name, sorted here by creation date";
        newest_first = true;
    } else {
        seen = head->Size;
        bool whole = seen < window;

        /* which way do the dates run? */
        if (seen >= 2) {
            std::vector<StorageFile^> probe;
            unsigned steps = seen < 8 ? seen : 8;
            for (unsigned i = 0; i < steps; i++)
                probe.push_back(head->GetAt((unsigned)((uint64_t)i * (seen - 1) / (steps - 1))));
            std::vector<Basics> dates;
            basics_of(probe, dates);
            int64_t before = 0;
            for (size_t i = 0; i < dates.size(); i++) {
                int64_t at = dates[i].ok ? date_of(dates[i]) : 0;
                if (at <= 0) continue;
                if (before > 0 && at > before) up++;
                if (before > 0 && at < before) down++;
                before = at;
            }
            newest_first = down > 0 && up == 0;
        }

        IVectorView<StorageFile^>^ from = head;     /* the stretch that holds the newest */
        if (!newest_first && !whole) {
            /* the newest are past what was fetched */
            from = nullptr;
            try {
                auto query = lib->CreateFileQuery(CommonFileQuery::OrderByDate);
                unsigned count = create_task(query->GetItemCountAsync()).get();
                if (count > window) {
                    auto tail = create_task(lib->GetFilesAsync(CommonFileQuery::OrderByDate,
                                                               count - window, window)).get();
                    /* and is it another stretch than the first? */
                    if (tail != nullptr && tail->Size > 0 &&
                        String::CompareOrdinal(tail->GetAt(0)->Path, head->GetAt(0)->Path) != 0) {
                        from = tail;
                        seen = count;
                        how = "its end, by the listing's count";
                    }
                }
            } catch (...) {
                from = nullptr;
            }
            if (from == nullptr) {
                from = create_task(lib->GetFilesAsync(CommonFileQuery::OrderByDate)).get();
                seen = from ? from->Size : 0;
                how = "all of it, as the phone gave no count";
            }
        } else if (!whole) {
            how = "its start";
        }

        unsigned n = from ? from->Size : 0;
        for (unsigned k = 0; k < n && (int)chosen.size() < want; k++) {
            StorageFile^ f = from->GetAt(newest_first ? k : n - 1 - k);
            if (is_picture(f))
                chosen.push_back(f);
        }
    }

    unsigned ms_chosen = (unsigned)(GetTickCount64() - t0);

    /* The size is all the grid needs of a picture.  Its width and height
       are left out: the phone finds them by opening the file, one file at
       a time, and Leyline leaves them out too when it has none. */
    std::vector<Basics> basics;
    basics_of(chosen, basics);
    for (size_t i = 0; i < chosen.size(); i++) {
        if (!basics[i].ok) continue;            /* no size: not listed, as in Leyline */
        try {
            LibItem item;
            fill_record(chosen[i], basics[i], &item.rec, &item.key);
            item.file = chosen[i];
            item.dated = date_of(basics[i]);
            out.push_back(item);
        } catch (...) {
        }
    }

    char first[24] = "?", last[24] = "?", made[24] = "?", lb[480];
    if (!out.empty()) {
        stamp_of(out.front().dated, first, sizeof(first));
        stamp_of(out.back().dated, last, sizeof(last));
        try {
            stamp_of(out.front().file->DateCreated.UniversalTime, made, sizeof(made));
        } catch (...) {
        }
    }
    _snprintf_s(lb, sizeof(lb), _TRUNCATE,
                "[media] library: %d picture(s) listed newest first, of %u file(s) (%s); "
                "the phone's order by date is %s (%d up, %d down); "
                "first %.40s %s (file made %s), last %.40s %s; %u ms (the listing %u, its order %u, the sizes %u)",
                (int)out.size(), seen, how,
                head == nullptr ? "not had" : newest_first ? "newest first" : "oldest first", up, down,
                out.empty() ? "-" : out.front().rec.name, first, made,
                out.empty() ? "-" : out.back().rec.name, last,
                (unsigned)(GetTickCount64() - t0), ms_listed, ms_chosen - ms_listed,
                (unsigned)(GetTickCount64() - t0) - ms_chosen);
    host_log(lb);
}

/* The listing just made becomes the kept one.  True if it shows other
   pictures than the kept one did. */
static bool keep_listing(const std::vector<LibItem> &now, int want)
{
    lock();
    bool changed = !s_lib_valid || now.size() != s_lib.size();
    for (size_t i = 0; !changed && i < now.size(); i++)
        changed = now[i].key != s_lib[i].key;
    s_lib = now;
    s_lib_valid = true;
    s_lib_want = want;
    s_lib_whole = (int)now.size() < want;
    s_lib_tick = GetTickCount64();
    unlock();
    return changed;
}

extern "C" void wp_media_library(int32_t id, int max, wp_media_files_cb cb, void *ctx)
{
    if (max <= 0) max = 51;
    create_task([id, max, cb, ctx]() {
        std::vector<wp_media_file_t> out;
        bool kept = false;
        int check = 0;                  /* list again, for this many */
        unsigned age = 0;

        lock();
        if (s_lib_valid && (s_lib_want >= max || s_lib_whole)) {
            kept = true;
            for (size_t i = 0; i < s_lib.size() && (int)out.size() < max; i++) {
                LibItem &item = s_lib[i];
                if (!s_files.count(item.rec.handle)) {
                    /* the guest released it since: it is listed under a
                       new handle, as a released picture is in Leyline */
                    _snprintf_s(item.rec.handle, sizeof(item.rec.handle), _TRUNCATE, "picked://p%u", s_next++);
                    s_files[item.rec.handle] = item.file;
                    s_known[item.key] = item.rec.handle;
                }
                out.push_back(item.rec);
            }
            age = (unsigned)(GetTickCount64() - s_lib_tick);
            if (!s_lib_checking && age >= LIB_FRESH_MS) {
                s_lib_checking = true;
                check = s_lib_want;
            }
        }
        unlock();

        if (kept) {
            char lb[120];
            _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[media] library: %d picture(s) from the listing kept %u ms ago%s",
                        (int)out.size(), age, check ? ", listing again behind it" : "");
            host_log(lb);
            cb(id, "granted", out.empty() ? NULL : out.data(), (int)out.size(), NULL, ctx);
            if (!check) return;

            /* The phone is asked again, now that the guest has its answer;
               if the pictures are other ones, whoever watches is told and
               asks anew. */
            bool changed = false;
            try {
                std::vector<LibItem> now;
                list_library(check, now);
                changed = keep_listing(now, check);
            } catch (...) {
            }
            lock();
            s_lib_checking = false;
            wp_media_changed_cb tell = s_watch_cb;
            void *tell_ctx = s_watch_ctx;
            unlock();
            if (changed) {
                host_log(tell ? "[media] library: it has changed, the guest is told"
                              : "[media] library: it has changed, nobody watches");
                if (tell) tell(tell_ctx);
            }
            return;
        }

        const char *status = "granted";
        try {
            std::vector<LibItem> now;
            list_library(max, now);
            keep_listing(now, max);
            for (size_t i = 0; i < now.size(); i++)
                out.push_back(now[i].rec);
        } catch (Exception^ e) {
            char lb[120];
            _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[media] library not readable (hr=%08x)", (unsigned)e->HResult);
            host_log(lb);
            status = "denied";
            out.clear();
        } catch (...) {
            status = "denied";
            out.clear();
        }
        cb(id, status, out.empty() ? NULL : out.data(), (int)out.size(), NULL, ctx);
    });
}

/* The library is listed ahead of its first use, a little after the app has
   started and on a thread of the pool: the listing takes the phone some
   seconds, and they are better spent before the photo drawer is opened
   than while the user looks at an empty one. */
extern "C" void wp_media_prewarm(void)
{
    static volatile LONG s_once;
    if (InterlockedExchange(&s_once, 1)) return;
    create_task([]() {
        /* not while the app is still starting */
        HANDLE never = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
        if (never) {
            WaitForSingleObjectEx(never, 8000, FALSE);
            CloseHandle(never);
        }
        lock();
        bool need = !s_lib_valid && !s_lib_checking;
        if (need) s_lib_checking = true;
        unlock();
        if (!need) return;
        try {
            std::vector<LibItem> now;
            list_library(100, now);
            keep_listing(now, 100);
        } catch (...) {
        }
        lock();
        s_lib_checking = false;
        unlock();
    });
}

extern "C" void wp_media_watch(wp_media_changed_cb cb, void *ctx)
{
    lock();
    s_watch_cb = cb;
    s_watch_ctx = ctx;
    unlock();
}

extern "C" void wp_media_library_stale(void)
{
    lock();
    s_lib_valid = false;
    unlock();
}

extern "C" void wp_media_pick(int32_t id, const char *kind, int max, wp_media_files_cb cb, void *ctx)
{
    std::string k = kind ? kind : "";
    lock();
    int busy = s_pick.active;
    if (!busy) {
        s_pick.active = 1;
        s_pick.id = id;
        s_pick.max = max > 0 ? max : 10;
        s_pick.cb = cb;
        s_pick.ctx = ctx;
    }
    unlock();
    if (busy) {
        cb(id, NULL, NULL, 0, "a picker is already open", ctx);
        return;
    }
    try {
        auto dispatcher = Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher;
        dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
            ref new Windows::UI::Core::DispatchedHandler([id, k, max, cb, ctx]() {
                try {
                    auto picker = ref new FileOpenPicker();
                    picker->ContinuationData->Insert("phoenicia.pick", id);
                    if (k == "files") {
                        picker->ViewMode = PickerViewMode::List;
                        picker->SuggestedStartLocation = PickerLocationId::DocumentsLibrary;
                        picker->FileTypeFilter->Append("*");
                    } else {
                        picker->ViewMode = PickerViewMode::Thumbnail;
                        picker->SuggestedStartLocation = PickerLocationId::PicturesLibrary;
                        picker->FileTypeFilter->Append(".jpg");
                        picker->FileTypeFilter->Append(".jpeg");
                        picker->FileTypeFilter->Append(".png");
                        picker->FileTypeFilter->Append(".gif");
                        picker->FileTypeFilter->Append(".bmp");
                        if (k != "images") {
                            picker->FileTypeFilter->Append(".mp4");
                            picker->FileTypeFilter->Append(".mov");
                            picker->FileTypeFilter->Append(".wmv");
                        }
                    }
                    host_log("[media] opening the system picker");
                    if (max == 1) picker->PickSingleFileAndContinue();
                    else picker->PickMultipleFilesAndContinue();
                } catch (...) {
                    lock();
                    s_pick.active = 0;
                    unlock();
                    cb(id, NULL, NULL, 0, "the picker could not be opened", ctx);
                }
            }));
    } catch (...) {
        lock();
        s_pick.active = 0;
        unlock();
        cb(id, NULL, NULL, 0, "the picker could not be opened", ctx);
    }
}

bool wp_media_continue(IVectorView<StorageFile^>^ files, ValueSet^ data)
{
    if (!data || !data->HasKey("phoenicia.pick"))
        return false;
    lock();
    int active = s_pick.active;
    int32_t id = s_pick.id;
    int max = s_pick.max;
    wp_media_files_cb cb = s_pick.cb;
    void *ctx = s_pick.ctx;
    s_pick.active = 0;
    s_lib_valid = false;        /* the picker has the camera in it: there may be a new photo */
    unlock();
    if (!active) {
        /* the app was closed while the picker was up: nobody is waiting */
        host_log("[media] picked files arrived with no request waiting");
        return true;
    }
    create_task([files, id, max, cb, ctx]() {
        std::vector<wp_media_file_t> out;
        describe_all(files, max, out);
        char lb[80];
        _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[media] picked %d file(s)", (int)out.size());
        host_log(lb);
        cb(id, NULL, out.empty() ? NULL : out.data(), (int)out.size(), NULL, ctx);
    });
    return true;
}

StorageFile^ wp_media_storage_file(const char *handle)
{
    StorageFile^ file = nullptr;
    lock();
    auto it = s_files.find(handle ? handle : "");
    if (it != s_files.end()) file = it->second;
    unlock();
    return file;
}

extern "C" void wp_media_describe(int32_t id, const char **handles, int n, wp_media_files_cb cb, void *ctx)
{
    auto list = std::make_shared<std::vector<std::string>>();
    for (int i = 0; i < n; i++)
        if (handles[i]) list->push_back(handles[i]);
    create_task([id, list, cb, ctx]() {
        std::vector<wp_media_file_t> out;
        for (size_t i = 0; i < list->size(); i++) {
            StorageFile^ file = wp_media_storage_file((*list)[i].c_str());
            wp_media_file_t rec;
            if (file && describe(file, &rec))
                out.push_back(rec);
        }
        cb(id, NULL, out.empty() ? NULL : out.data(), (int)out.size(), NULL, ctx);
    });
}

extern "C" void wp_media_read(int32_t id, const char *handle, int64_t offset, int64_t max_bytes,
                              wp_media_read_cb cb, void *ctx)
{
    StorageFile^ file = wp_media_storage_file(handle);
    if (!file) {
        cb(id, NULL, 0, 0, "no file for that handle", ctx);
        return;
    }
    create_task([file, id, offset, max_bytes, cb, ctx]() {
        try {
            auto stream = create_task(file->OpenReadAsync()).get();
            uint64_t size = stream->Size;
            uint64_t from = offset > 0 ? (uint64_t)offset : 0;
            uint64_t want = from < size ? size - from : 0;
            if (offset < 0 || max_bytes == 0) want = 0;
            if (max_bytes > 0 && (uint64_t)max_bytes < want) want = (uint64_t)max_bytes;
            if (want > 0x7fffffffu) {
                cb(id, NULL, 0, (int64_t)size, "the file is too large", ctx);
                return;
            }
            std::vector<uint8_t> bytes((size_t)want);
            if (want > 0) {
                auto reader = ref new DataReader(stream->GetInputStreamAt(from));
                unsigned got = create_task(reader->LoadAsync((unsigned)want)).get();
                if (got < bytes.size()) bytes.resize(got);
                if (got > 0)
                    reader->ReadBytes(ArrayReference<uint8_t>(bytes.data(), got));
            }
            cb(id, bytes.empty() ? NULL : bytes.data(), bytes.size(), (int64_t)size, NULL, ctx);
        } catch (Exception^) {
            cb(id, NULL, 0, 0, "read failed", ctx);
        } catch (...) {
            cb(id, NULL, 0, 0, "read failed", ctx);
        }
    });
}

/* A file of the app's own becomes a handle (a recorded voice message, to
   be uploaded like a picked file).  Waits for the file: worker threads
   only.  0, or -1 if the file cannot be had.  The caller's thread may be
   one the system's storage calls cannot be made on (a plain thread of the
   host's), so they are made on a pool thread and waited for. */
extern "C" int wp_media_adopt(const wchar_t *path, char *handle_out, size_t cap, int64_t *size_out)
{
    HANDLE done = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
    std::wstring where = path ? path : L"";
    std::string handle;
    int64_t size = 0;
    int result = -1;
    if (!done) return -1;
    create_task([&]() {
        try {
            StorageFile^ file = create_task(StorageFile::GetFileFromPathAsync(ref new String(where.c_str()))).get();
            auto basic = create_task(file->GetBasicPropertiesAsync()).get();
            char name[40];
            size = (int64_t)basic->Size;
            lock();
            _snprintf_s(name, sizeof(name), _TRUNCATE, "picked://p%u", s_next++);
            s_files[name] = file;
            unlock();
            handle = name;
            result = 0;
        } catch (...) {
        }
        SetEvent(done);
    });
    WaitForSingleObjectEx(done, INFINITE, FALSE);
    CloseHandle(done);
    if (result == 0) {
        strncpy_s(handle_out, cap, handle.c_str(), _TRUNCATE);
        if (size_out) *size_out = size;
    }
    return result;
}

extern "C" void wp_media_release(const char *handle)
{
    if (!handle) return;
    lock();
    s_files.erase(handle);
    for (auto it = s_known.begin(); it != s_known.end(); ) {
        if (it->second == handle) it = s_known.erase(it);
        else ++it;
    }
    unlock();
}
