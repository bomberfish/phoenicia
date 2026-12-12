/*
 * wp_media.cpp — the phone's pictures and files (see wp_media.h).
 *
 * Library:  KnownFolders::PicturesLibrary, newest first (needs the
 *           picturesLibrary capability; without it the answer is "denied").
 * Picker:   FileOpenPicker.  On the phone it does not return: the app is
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

/* Registers a file and fills its record.  Runs on a worker thread (it
   waits for the file's properties).  False if the size cannot be had. */
static bool describe(StorageFile^ file, wp_media_file_t *out)
{
    memset(out, 0, sizeof(*out));
    try {
        auto basic = create_task(file->GetBasicPropertiesAsync()).get();
        out->size = (int64_t)basic->Size;
        std::string name = utf8(file->Name);
        strncpy_s(out->name, sizeof(out->name), name.c_str(), _TRUNCATE);
        const char *mime = mime_of(name);
        strncpy_s(out->mime, sizeof(out->mime), mime, _TRUNCATE);
        if (strncmp(mime, "image/", 6) == 0) {
            try {
                auto img = create_task(file->Properties->GetImagePropertiesAsync()).get();
                out->width = (int32_t)img->Width;
                out->height = (int32_t)img->Height;
            } catch (Exception^) {
            }
        }

        wchar_t stamp[40];
        _snwprintf_s(stamp, _countof(stamp), _TRUNCATE, L"@%lld", (long long)basic->DateModified.UniversalTime);
        std::wstring key = std::wstring(file->Path->Data()) + stamp;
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

extern "C" void wp_media_library(int32_t id, int max, wp_media_files_cb cb, void *ctx)
{
    if (max <= 0) max = 51;
    create_task([id, max, cb, ctx]() {
        std::vector<wp_media_file_t> out;
        const char *status = "granted";
        try {
            /* The phone has no query options (E_NOTIMPL): ask the library
               for its files by date, and where even that is refused, for
               all of them, sorted here. */
            IVectorView<StorageFile^>^ found = nullptr;
            bool by_date = true;
            try {
                found = create_task(KnownFolders::PicturesLibrary->GetFilesAsync(
                            CommonFileQuery::OrderByDate, 0, (unsigned)max * 2)).get();
            } catch (Exception^) {
                by_date = false;
                found = create_task(KnownFolders::PicturesLibrary->GetFilesAsync(
                            CommonFileQuery::OrderByName)).get();
            }
            std::vector<StorageFile^> pictures;
            for (unsigned i = 0; found && i < found->Size; i++) {
                StorageFile^ f = found->GetAt(i);
                if (strncmp(mime_of(utf8(f->Name)), "image/", 6) == 0)
                    pictures.push_back(f);
            }
            if (!by_date)
                std::sort(pictures.begin(), pictures.end(), [](StorageFile^ a, StorageFile^ b) {
                    return a->DateCreated.UniversalTime > b->DateCreated.UniversalTime;
                });
            for (size_t i = 0; i < pictures.size() && (int)out.size() < max; i++) {
                wp_media_file_t rec;
                if (describe(pictures[i], &rec))
                    out.push_back(rec);
            }
            {
                char lb[120];
                _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[media] library: %u file(s) found, %d listed%s",
                            found ? found->Size : 0, (int)out.size(), by_date ? "" : " (sorted here)");
                host_log(lb);
            }
        } catch (Exception^ e) {
            char lb[120];
            _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[media] library not readable (hr=%08x)", (unsigned)e->HResult);
            host_log(lb);
            status = "denied";
        } catch (...) {
            status = "denied";
        }
        cb(id, status, out.empty() ? NULL : out.data(), (int)out.size(), NULL, ctx);
    });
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
