/*
 * wp_h264_probe.cpp - can this phone decode H.264 in hardware for us?
 *
 * A diagnostic, run once a few seconds after start when enabled in
 * App.xaml.cpp; the two clips in probe/ must then be added to the package
 * (WPDiscord.vcxproj, as DeploymentContent).  It lists the H.264 decoders Media Foundation knows
 * (MFTEnumEx, looked up by name: it is outside the phone headers), then
 * decodes the two clips in probe/ (3 s of 360p and 720p, constrained
 * baseline, Annex-B with an AUD before every frame) through each and logs
 * how fast and how late the frames come out and in what format.  Frame 45 of
 * each clip is written as snap_6N.bmp, so the picture can be checked.
 */
#include "pch.h"

#include <vector>
#include <string>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <d3d11.h>
#include <wrl/client.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "d3d11.lib")

using Microsoft::WRL::ComPtr;

extern "C" void host_log(const char *msg);

extern "C" {
WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName);
WINBASEAPI HMODULE WINAPI LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags);
}

static void say(const char *fmt, ...)
{
    char lb[400];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(lb, sizeof(lb), fmt, ap);
    va_end(ap);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static const GUID k_cat_video_decoder =
    { 0xd6c02d4b, 0x6833, 0x45b4, { 0x97, 0x1a, 0x05, 0xa4, 0xb0, 0x4b, 0xab, 0x91 } };
static const GUID k_h264_decoder_clsid =   /* CLSID_CMSH264DecoderMFT */
    { 0x62ce7e72, 0x4c71, 0x4d20, { 0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d } };
static const GUID k_low_latency =          /* MF_LOW_LATENCY / CODECAPI_AVLowLatencyMode */
    { 0x9c27891a, 0xed7a, 0x40e1, { 0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee } };
static const GUID k_friendly_name =        /* MFT_FRIENDLY_NAME_Attribute */
    { 0x314ffbae, 0x5b41, 0x4c95, { 0x9c, 0x19, 0x4e, 0x7d, 0x58, 0x6f, 0xac, 0xe3 } };
static const GUID k_transform_clsid =      /* MFT_TRANSFORM_CLSID_Attribute */
    { 0x6821c42b, 0x65a4, 0x4e82, { 0x99, 0xbc, 0x9a, 0x88, 0x20, 0x5e, 0xcd, 0x0c } };
static const GUID k_transform_flags =      /* MF_TRANSFORM_FLAGS_Attribute */
    { 0x9359bb7e, 0x6275, 0x46c4, { 0xa0, 0x25, 0x1c, 0x01, 0xe4, 0x5f, 0x1a, 0x86 } };
static const GUID k_transform_async =      /* MF_TRANSFORM_ASYNC */
    { 0xf81a699a, 0x649a, 0x497d, { 0x8c, 0x73, 0x29, 0xf8, 0xfe, 0xd6, 0xad, 0x7a } };
static const GUID k_transform_async_unlock = /* MF_TRANSFORM_ASYNC_UNLOCK */
    { 0xe5666d6b, 0x3422, 0x4eb6, { 0xa4, 0x21, 0xda, 0x7d, 0xb1, 0xf8, 0xe2, 0x07 } };
static const GUID k_d3d11_aware =          /* MF_SA_D3D11_AWARE */
    { 0x206b4fc8, 0xfcf9, 0x4c51, { 0xaf, 0xe3, 0x97, 0x64, 0x36, 0x9e, 0x33, 0xa0 } };
static const GUID k_d3d_aware =            /* MF_SA_D3D_AWARE */
    { 0xeaa35c29, 0x775e, 0x488e, { 0x9b, 0x61, 0xb3, 0x28, 0x3e, 0x49, 0x58, 0x3b } };
static const GUID k_sub_h264 =
    { 0x34363248, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID k_sub_nv12 =
    { 0x3231564e, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

/* desktop-only in the phone headers */
struct TypeInfo { GUID major, sub; };            /* MFT_REGISTER_TYPE_INFO */
static const UINT32 k_enum_flag_all = 0x3f;      /* MFT_ENUM_FLAG_ALL */
typedef HRESULT (WINAPI *pfn_MFTEnumEx)(GUID, UINT32, const TypeInfo *, const TypeInfo *,
                                        IMFActivate ***, UINT32 *);

typedef BOOL (WINAPI *pfn_GetProcessTimes)(HANDLE, FILETIME *, FILETIME *, FILETIME *, FILETIME *);
static double cpu_ms(void)
{
    static pfn_GetProcessTimes gpt;
    if (!gpt) {
        HMODULE k = GetModuleHandleW(L"kernelbase.dll");
        if (k) gpt = (pfn_GetProcessTimes)GetProcAddress(k, "GetProcessTimes");
        if (!gpt) return -1;
    }
    FILETIME c, e, kt, ut;
    if (!gpt(GetCurrentProcess(), &c, &e, &kt, &ut)) return -1;
    ULONGLONG k = ((ULONGLONG)kt.dwHighDateTime << 32) | kt.dwLowDateTime;
    ULONGLONG u = ((ULONGLONG)ut.dwHighDateTime << 32) | ut.dwLowDateTime;
    return (double)(k + u) / 10000.0;
}

static double now_ms(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

static void fourcc(const GUID &g, char *out)
{
    DWORD d = g.Data1;
    for (int i = 0; i < 4; i++) {
        char c = (char)((d >> (8 * i)) & 0xff);
        out[i] = (c >= 32 && c < 127) ? c : '?';
    }
    out[4] = 0;
}

/* ---- the clip ---- */

static bool read_clip(const wchar_t *name, std::vector<uint8_t> &out)
{
    std::wstring path = Windows::ApplicationModel::Package::Current->InstalledLocation->Path->Data();
    path += L"\\probe\\";
    path += name;
    HANDLE f = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    FILE_STANDARD_INFO info;
    if (!GetFileInformationByHandleEx(f, FileStandardInfo, &info, sizeof(info))) { CloseHandle(f); return false; }
    out.resize((size_t)info.EndOfFile.QuadPart);
    DWORD got = 0;
    BOOL ok = ReadFile(f, out.data(), (DWORD)out.size(), &got, NULL);
    CloseHandle(f);
    return ok && got == out.size();
}

/* access units: each starts at an AUD (NAL type 9) */
static void split_aus(const std::vector<uint8_t> &b, std::vector<std::pair<size_t, size_t> > &aus)
{
    std::vector<size_t> starts;
    for (size_t i = 0; i + 4 < b.size(); i++) {
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
            size_t sc = (i > 0 && b[i - 1] == 0) ? i - 1 : i;
            if ((b[i + 3] & 0x1f) == 9) starts.push_back(sc);
            i += 2;
        }
    }
    for (size_t k = 0; k < starts.size(); k++)
        aus.push_back(std::make_pair(starts[k], (k + 1 < starts.size() ? starts[k + 1] : b.size()) - starts[k]));
}

/* ---- a frame to a BMP the log pull already fetches ---- */

static void write_bmp_bgra(const wchar_t *name, const uint8_t *src, int pitch, int w, int h);

static void write_bmp(const wchar_t *name, const uint8_t *y, const uint8_t *uv, int pitch, int w, int h)
{
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (int r = 0; r < h; r++) {
        for (int c = 0; c < w; c++) {
            int Y = y[r * pitch + c] - 16;
            int U = uv[(r / 2) * pitch + (c & ~1)] - 128;
            int V = uv[(r / 2) * pitch + (c & ~1) + 1] - 128;
            int R = (298 * Y + 409 * V + 128) >> 8;
            int G = (298 * Y - 100 * U - 208 * V + 128) >> 8;
            int B = (298 * Y + 516 * U + 128) >> 8;
            uint8_t *p = &px[((size_t)r * w + c) * 4];
            p[0] = (uint8_t)(B < 0 ? 0 : B > 255 ? 255 : B);
            p[1] = (uint8_t)(G < 0 ? 0 : G > 255 ? 255 : G);
            p[2] = (uint8_t)(R < 0 ? 0 : R > 255 ? 255 : R);
            p[3] = 255;
        }
    }
    write_bmp_bgra(name, px.data(), w * 4, w, h);
}

static void write_bmp_bgra(const wchar_t *name, const uint8_t *src, int pitch, int w, int h)
{
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (int r = 0; r < h; r++) memcpy(&px[(size_t)r * w * 4], src + (size_t)r * pitch, (size_t)w * 4);
    uint8_t hd[54] = { 0 };
    uint32_t size = 54 + (uint32_t)px.size();
    int32_t hh = -h;
    hd[0] = 'B'; hd[1] = 'M';
    memcpy(hd + 2, &size, 4);
    uint32_t v = 54; memcpy(hd + 10, &v, 4);
    v = 40; memcpy(hd + 14, &v, 4);
    memcpy(hd + 18, &w, 4);
    memcpy(hd + 22, &hh, 4);
    uint16_t s = 1; memcpy(hd + 26, &s, 2);
    s = 32; memcpy(hd + 28, &s, 2);
    v = (uint32_t)px.size(); memcpy(hd + 34, &v, 4);
    std::wstring path = Windows::Storage::ApplicationData::Current->LocalFolder->Path->Data();
    path += L"\\";
    path += name;
    HANDLE f = CreateFile2(path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr;
    WriteFile(f, hd, sizeof(hd), &wr, NULL);
    WriteFile(f, px.data(), (DWORD)px.size(), &wr, NULL);
    CloseHandle(f);
}

/* ---- one decode run ---- */

struct Run {
    IMFTransform *mft;
    bool async;
    ComPtr<IMFMediaEventGenerator> events;
    int w, h;
    UINT32 out_w, out_h;
    LONG stride;
    bool provides;
    DWORD out_size;
    int in_count, out_count;
    std::vector<double> in_at;        /* when frame i went in */
    double lat_sum, lat_max;
    const wchar_t *snap;
    bool snapped;
    bool d3d;
    char out_fmt[8];
    ID3D11Device *dev;
};

static HRESULT pick_output(Run &R)
{
    HRESULT hr;
    char seen[200] = "";
    for (DWORD i = 0;; i++) {
        ComPtr<IMFMediaType> t;
        hr = R.mft->GetOutputAvailableType(0, i, &t);
        if (FAILED(hr)) break;
        GUID sub;
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        char fc[8];
        fourcc(sub, fc);
        if (strlen(seen) < 180) { strcat(seen, fc); strcat(seen, " "); }
        if (sub == k_sub_nv12) {
            hr = R.mft->SetOutputType(0, t.Get(), 0);
            if (FAILED(hr)) { say("[h264] the decoder refused NV12 out (hr=%08lx)", hr); return hr; }
            UINT64 fs = 0;
            t->GetUINT64(MF_MT_FRAME_SIZE, &fs);
            R.out_w = (UINT32)(fs >> 32);
            R.out_h = (UINT32)fs;
            UINT32 st = 0;
            R.stride = SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &st)) ? (LONG)st : (LONG)R.out_w;
            strcpy(R.out_fmt, "NV12");
            MFT_OUTPUT_STREAM_INFO si;
            memset(&si, 0, sizeof(si));
            R.mft->GetOutputStreamInfo(0, &si);
            R.provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                         MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            R.out_size = si.cbSize;
            say("[h264]   output NV12 %ux%u stride %ld, %s, %lu bytes a frame (offered: %s)",
                R.out_w, R.out_h, (long)R.stride, R.provides ? "decoder's own samples" : "our samples",
                (unsigned long)si.cbSize, seen);
            return S_OK;
        }
    }
    if (R.d3d) {
        ComPtr<IMFMediaType> t;
        hr = R.mft->GetOutputAvailableType(0, 0, &t);
        if (SUCCEEDED(hr)) hr = R.mft->SetOutputType(0, t.Get(), 0);
        if (SUCCEEDED(hr)) {
            UINT64 fs = 0;
            t->GetUINT64(MF_MT_FRAME_SIZE, &fs);
            R.out_w = (UINT32)(fs >> 32);
            R.out_h = (UINT32)fs;
            MFT_OUTPUT_STREAM_INFO si;
            memset(&si, 0, sizeof(si));
            R.mft->GetOutputStreamInfo(0, &si);
            R.provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                         MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            R.out_size = si.cbSize;
            say("[h264]   output %s %ux%u, %s (the GPU's own format)", seen, R.out_w, R.out_h,
                R.provides ? "decoder's own samples" : "our samples");
            return S_OK;
        }
    }
    say("[h264]   no NV12 output (offered: %s; hr=%08lx)", seen, hr);
    return MF_E_INVALIDMEDIATYPE;
}

/* A decoded GPU frame through the video processor into BGRA, then read back. */
static void convert_gpu_frame(Run &R, IMFSample *s)
{
    double t0 = now_ms();
    ComPtr<IMFMediaBuffer> buf;
    HRESULT hr = s->GetBufferByIndex(0, &buf);
    ComPtr<IMFDXGIBuffer> db;
    if (SUCCEEDED(hr)) hr = buf.As(&db);
    if (FAILED(hr)) { say("[h264]   the frame is not a GPU buffer (hr=%08lx)", hr); return; }
    ComPtr<ID3D11Texture2D> tex;
    UINT sub = 0;
    hr = db->GetResource(IID_PPV_ARGS(&tex));
    db->GetSubresourceIndex(&sub);
    if (FAILED(hr)) { say("[h264]   no texture (hr=%08lx)", hr); return; }
    D3D11_TEXTURE2D_DESC td;
    tex->GetDesc(&td);
    say("[h264]   GPU frame: format %d, %ux%u, array %u, slice %u, bind %x, misc %x",
        (int)td.Format, td.Width, td.Height, td.ArraySize, sub, td.BindFlags, td.MiscFlags);

    ComPtr<ID3D11DeviceContext> ctx;
    R.dev->GetImmediateContext(&ctx);
    ComPtr<ID3D11VideoDevice> vd;
    ComPtr<ID3D11VideoContext> vc;
    hr = R.dev->QueryInterface(IID_PPV_ARGS(&vd));
    if (SUCCEEDED(hr)) hr = ctx.As(&vc);
    if (FAILED(hr)) { say("[h264]   no D3D11 video device (hr=%08lx)", hr); return; }
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
    memset(&cd, 0, sizeof(cd));
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate.Numerator = 30; cd.InputFrameRate.Denominator = 1;
    cd.InputWidth = R.w; cd.InputHeight = R.h;
    cd.OutputFrameRate = cd.InputFrameRate;
    cd.OutputWidth = R.w; cd.OutputHeight = R.h;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ComPtr<ID3D11VideoProcessorEnumerator> en;
    ComPtr<ID3D11VideoProcessor> vp;
    hr = vd->CreateVideoProcessorEnumerator(&cd, &en);
    if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessor(en.Get(), 0, &vp);
    if (FAILED(hr)) { say("[h264]   no video processor (hr=%08lx)", hr); return; }
    UINT fin = 0, fbgra = 0, fnv12 = 0;
    en->CheckVideoProcessorFormat(td.Format, &fin);
    en->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &fbgra);
    en->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &fnv12);
    say("[h264]   video processor: input format support %x, BGRA %x, NV12 %x", fin, fbgra, fnv12);

    D3D11_TEXTURE2D_DESC od;
    memset(&od, 0, sizeof(od));
    od.Width = R.w; od.Height = R.h; od.MipLevels = 1; od.ArraySize = 1;
    od.Format = DXGI_FORMAT_B8G8R8A8_UNORM; od.SampleDesc.Count = 1;
    od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> out, stage;
    hr = R.dev->CreateTexture2D(&od, NULL, &out);
    od.Usage = D3D11_USAGE_STAGING; od.BindFlags = 0; od.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr)) hr = R.dev->CreateTexture2D(&od, NULL, &stage);
    if (FAILED(hr)) { say("[h264]   no BGRA textures (hr=%08lx)", hr); return; }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv;
    memset(&iv, 0, sizeof(iv));
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    iv.Texture2D.ArraySlice = sub;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov;
    memset(&ov, 0, sizeof(ov));
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> inv;
    ComPtr<ID3D11VideoProcessorOutputView> outv;
    hr = vd->CreateVideoProcessorInputView(tex.Get(), en.Get(), &iv, &inv);
    if (FAILED(hr)) { say("[h264]   no input view (hr=%08lx)", hr); return; }
    hr = vd->CreateVideoProcessorOutputView(out.Get(), en.Get(), &ov, &outv);
    if (FAILED(hr)) { say("[h264]   no output view (hr=%08lx)", hr); return; }
    D3D11_VIDEO_PROCESSOR_STREAM st;
    memset(&st, 0, sizeof(st));
    st.Enable = TRUE;
    st.pInputSurface = inv.Get();
    double t1 = now_ms();
    hr = vc->VideoProcessorBlt(vp.Get(), outv.Get(), 0, 1, &st);
    if (FAILED(hr)) { say("[h264]   VideoProcessorBlt failed (hr=%08lx)", hr); return; }
    ctx->CopyResource(stage.Get(), out.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    hr = ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m);
    double t2 = now_ms();
    if (FAILED(hr)) { say("[h264]   Map failed (hr=%08lx)", hr); return; }
    write_bmp_bgra(R.w > 1000 ? L"snap_64.bmp" : L"snap_63.bmp", (const uint8_t *)m.pData, (int)m.RowPitch, R.w, R.h);
    ctx->Unmap(stage.Get(), 0);
    say("[h264]   converted and read back: setup %.1f ms, blt+copy+map %.1f ms; saved", t1 - t0, t2 - t1);
}

static void got_frame(Run &R, IMFSample *s)
{
    double t = now_ms();
    LONGLONG pts = 0;
    s->GetSampleTime(&pts);
    int idx = (int)(pts / 333333);
    if (idx >= 0 && idx < (int)R.in_at.size()) {
        double lat = t - R.in_at[idx];
        R.lat_sum += lat;
        if (lat > R.lat_max) R.lat_max = lat;
    }
    R.out_count++;
    if (R.d3d && !R.snapped && R.out_count == 45 && R.dev) { R.snapped = true; convert_gpu_frame(R, s); return; }
    if (R.snapped || R.d3d || R.out_count != 45) return;
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(s->ConvertToContiguousBuffer(&buf))) return;
    ComPtr<IMF2DBuffer> b2;
    BYTE *p = NULL;
    LONG pitch = 0;
    if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &pitch))) {
        write_bmp(R.snap, p, p + pitch * R.out_h, pitch, R.w, R.h);
        b2->Unlock2D();
        R.snapped = true;
    } else {
        DWORD len = 0;
        if (SUCCEEDED(buf->Lock(&p, NULL, &len))) {
            pitch = R.stride > 0 ? R.stride : (LONG)R.out_w;
            if (len >= (DWORD)(pitch * R.out_h * 3 / 2)) {
                write_bmp(R.snap, p, p + pitch * R.out_h, pitch, R.w, R.h);
                R.snapped = true;
            }
            buf->Unlock();
        }
    }
}

/* Take every frame that is ready.  S_OK = took one or more or nothing ready. */
static HRESULT drain_sync(Run &R)
{
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob;
        memset(&ob, 0, sizeof(ob));
        ComPtr<IMFSample> mine;
        if (!R.provides) {
            ComPtr<IMFMediaBuffer> mb;
            MFCreateSample(&mine);
            MFCreateMemoryBuffer(R.out_size ? R.out_size : R.out_w * R.out_h * 2, &mb);
            mine->AddBuffer(mb.Get());
            ob.pSample = mine.Get();
        }
        DWORD status = 0;
        HRESULT hr = R.mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            say("[h264]   stream change");
            HRESULT h2 = pick_output(R);
            if (FAILED(h2)) return h2;
            continue;
        }
        if (FAILED(hr)) { say("[h264]   ProcessOutput failed (hr=%08lx)", hr); return hr; }
        if (ob.pSample) {
            got_frame(R, ob.pSample);
            if (R.provides) ob.pSample->Release();
        }
    }
}

static HRESULT feed(Run &R, const std::vector<uint8_t> &clip, const std::pair<size_t, size_t> &au, int i)
{
    ComPtr<IMFSample> s;
    ComPtr<IMFMediaBuffer> b;
    MFCreateSample(&s);
    MFCreateMemoryBuffer((DWORD)au.second, &b);
    BYTE *p = NULL;
    b->Lock(&p, NULL, NULL);
    memcpy(p, &clip[au.first], au.second);
    b->Unlock();
    b->SetCurrentLength((DWORD)au.second);
    s->AddBuffer(b.Get());
    s->SetSampleTime((LONGLONG)i * 333333);
    s->SetSampleDuration(333333);
    R.in_at[i] = now_ms();
    return R.mft->ProcessInput(0, s.Get(), 0);
}

static void run_clip(IMFTransform *mft, bool async, const wchar_t *clip_name, int w, int h,
                     const wchar_t *snap, bool d3d, ID3D11Device *dev = NULL)
{
    std::vector<uint8_t> clip;
    if (!read_clip(clip_name, clip)) { say("[h264] the clip %S is not in the package", clip_name); return; }
    std::vector<std::pair<size_t, size_t> > aus;
    split_aus(clip, aus);

    Run R;
    R.mft = mft; R.async = async; R.w = w; R.h = h; R.out_w = w; R.out_h = h; R.stride = w;
    R.provides = false; R.out_size = 0; R.in_count = 0; R.out_count = 0;
    R.in_at.assign(aus.size(), 0.0);
    R.lat_sum = 0; R.lat_max = 0; R.snap = snap; R.snapped = false; R.d3d = d3d; R.dev = dev;
    strcpy(R.out_fmt, "?");

    say("[h264] %S: %d frames, %dx%d%s", clip_name, (int)aus.size(), w, h, d3d ? ", D3D11 output" : "");

    ComPtr<IMFMediaType> in;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, k_sub_h264);
    in->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h);
    in->SetUINT64(MF_MT_FRAME_RATE, ((UINT64)30 << 32) | 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    HRESULT hr = mft->SetInputType(0, in.Get(), 0);
    if (FAILED(hr)) { say("[h264]   the decoder refused H.264 in (hr=%08lx)", hr); return; }
    if (FAILED(pick_output(R))) return;

    if (async) {
        hr = mft->QueryInterface(IID_PPV_ARGS(&R.events));
        if (FAILED(hr)) { say("[h264]   async without an event generator (hr=%08lx)", hr); return; }
    }

    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    double t0 = now_ms(), c0 = cpu_ms();
    int next = 0;
    hr = S_OK;
    if (!async) {
        while (next < (int)aus.size() && SUCCEEDED(hr)) {
            hr = feed(R, clip, aus[next], next);
            if (hr == MF_E_NOTACCEPTING) { hr = drain_sync(R); continue; }
            if (FAILED(hr)) { say("[h264]   ProcessInput failed at frame %d (hr=%08lx)", next, hr); break; }
            next++;
            hr = drain_sync(R);
        }
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        drain_sync(R);
    } else {
        bool draining = false;
        double give_up = now_ms() + 30000;
        while (now_ms() < give_up) {
            ComPtr<IMFMediaEvent> ev;
            hr = R.events->GetEvent(0, &ev);
            if (FAILED(hr)) { say("[h264]   GetEvent failed (hr=%08lx)", hr); break; }
            MediaEventType type = MEUnknown;
            ev->GetType(&type);
            if (type == METransformNeedInput) {
                if (next < (int)aus.size()) {
                    hr = feed(R, clip, aus[next], next);
                    if (FAILED(hr)) { say("[h264]   ProcessInput failed at frame %d (hr=%08lx)", next, hr); break; }
                    next++;
                } else if (!draining) {
                    draining = true;
                    mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                }
            } else if (type == METransformHaveOutput) {
                MFT_OUTPUT_DATA_BUFFER ob;
                memset(&ob, 0, sizeof(ob));
                DWORD status = 0;
                hr = mft->ProcessOutput(0, 1, &ob, &status);
                if (ob.pEvents) ob.pEvents->Release();
                if (hr == MF_E_TRANSFORM_STREAM_CHANGE) { say("[h264]   stream change"); pick_output(R); continue; }
                if (FAILED(hr)) { say("[h264]   ProcessOutput failed (hr=%08lx)", hr); break; }
                if (ob.pSample) { got_frame(R, ob.pSample); ob.pSample->Release(); }
            } else if (type == METransformDrainComplete) {
                break;
            } else {
                say("[h264]   event %d", (int)type);
            }
        }
    }
    double t = now_ms() - t0, c = cpu_ms() - c0;
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    say("[h264]   %d in, %d out in %d ms (CPU %d ms, all threads): %.1f ms a frame (%.0f fps); latency avg %.1f ms, max %.1f ms%s",
        next, R.out_count, (int)t, (int)c, R.out_count ? t / R.out_count : 0.0,
        t > 0 ? R.out_count * 1000.0 / t : 0.0,
        R.out_count ? R.lat_sum / R.out_count : 0.0, R.lat_max,
        R.snapped ? "; frame 45 saved" : "");
}

/* ---- one decoder ---- */

static void try_decoder(IMFTransform *mft, const char *label)
{
    ComPtr<IMFAttributes> a;
    bool async = false, d3d11 = false, d3d9 = false;
    if (SUCCEEDED(mft->GetAttributes(&a)) && a) {
        UINT32 v = 0;
        if (SUCCEEDED(a->GetUINT32(k_transform_async, &v)) && v) async = true;
        v = 0;
        if (SUCCEEDED(a->GetUINT32(k_d3d11_aware, &v)) && v) d3d11 = true;
        v = 0;
        if (SUCCEEDED(a->GetUINT32(k_d3d_aware, &v)) && v) d3d9 = true;
        if (async) a->SetUINT32(k_transform_async_unlock, TRUE);
        a->SetUINT32(k_low_latency, TRUE);
    }
    say("[h264] decoder %s: %s, D3D11-aware %d, D3D9-aware %d", label, async ? "async" : "sync",
        (int)d3d11, (int)d3d9);
    run_clip(mft, async, L"h264_360.h264", 640, 360, L"snap_61.bmp", false);
    run_clip(mft, async, L"h264_720.h264", 1280, 720, L"snap_62.bmp", false);

    if (d3d11) {
        ComPtr<ID3D11Device> dev;
        D3D_FEATURE_LEVEL fl;
        HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                       D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       NULL, 0, D3D11_SDK_VERSION, &dev, &fl, NULL);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   NULL, 0, D3D11_SDK_VERSION, &dev, &fl, NULL);
            say("[h264] no D3D11 device with video support; plain one: hr=%08lx", hr);
        }
        if (FAILED(hr)) return;
        UINT token = 0;
        ComPtr<IMFDXGIDeviceManager> mgr;
        hr = MFCreateDXGIDeviceManager(&token, &mgr);
        if (SUCCEEDED(hr)) hr = mgr->ResetDevice(dev.Get(), token);
        if (SUCCEEDED(hr)) hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr.Get());
        if (FAILED(hr)) { say("[h264] the decoder took no D3D11 manager (hr=%08lx, level %x)", hr, (int)fl); return; }
        say("[h264] D3D11 device level %x given to the decoder", (int)fl);
        run_clip(mft, async, L"h264_360.h264", 640, 360, NULL, true, dev.Get());
        run_clip(mft, async, L"h264_720.h264", 1280, 720, NULL, true, dev.Get());
        mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
}

/* ---- encoding: our own camera's frames out as H.264 ---- */

static const GUID k_cat_video_encoder =
    { 0xf79eac7d, 0xe545, 0x4387, { 0xbd, 0xee, 0xd6, 0x47, 0xd7, 0xbd, 0xe4, 0x2a } };

static void write_file(const wchar_t *name, const std::vector<uint8_t> &b)
{
    std::wstring path = Windows::Storage::ApplicationData::Current->LocalFolder->Path->Data();
    path += L"\\";
    path += name;
    HANDLE f = CreateFile2(path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr;
    WriteFile(f, b.data(), (DWORD)b.size(), &wr, NULL);
    CloseHandle(f);
}

static void encode_clip(IMFTransform *mft, bool async, int w, int h, UINT32 bitrate, const wchar_t *save)
{
    say("[h264] encode %dx%d at %u kbit/s, %s", w, h, bitrate / 1000, async ? "async" : "sync");
    ComPtr<IMFMediaType> out, in;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, k_sub_h264);
    out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    out->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h);
    out->SetUINT64(MF_MT_FRAME_RATE, ((UINT64)30 << 32) | 1);
    out->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, 66);            /* baseline */
    HRESULT hr = mft->SetOutputType(0, out.Get(), 0);
    if (FAILED(hr)) { say("[h264]   the encoder refused H.264 out (hr=%08lx)", hr); return; }
    char seen[200] = "";
    bool set = false;
    for (DWORD i = 0; !set; i++) {
        ComPtr<IMFMediaType> t;
        if (FAILED(mft->GetInputAvailableType(0, i, &t))) break;
        GUID sub;
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        char fc[8];
        fourcc(sub, fc);
        if (strlen(seen) < 180) { strcat(seen, fc); strcat(seen, " "); }
        if (sub == k_sub_nv12) {
            t->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h);
            t->SetUINT64(MF_MT_FRAME_RATE, ((UINT64)30 << 32) | 1);
            t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            hr = mft->SetInputType(0, t.Get(), 0);
            if (FAILED(hr)) { say("[h264]   the encoder refused NV12 in (hr=%08lx)", hr); return; }
            set = true;
        }
    }
    if (!set) { say("[h264]   no NV12 input (offered: %s)", seen); return; }
    MFT_OUTPUT_STREAM_INFO si;
    memset(&si, 0, sizeof(si));
    mft->GetOutputStreamInfo(0, &si);
    bool provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    ComPtr<IMFMediaEventGenerator> events;
    if (async && FAILED(mft->QueryInterface(IID_PPV_ARGS(&events)))) { say("[h264]   async, no events"); return; }

    std::vector<uint8_t> frame((size_t)w * h * 3 / 2), stream;
    int frames = 90, next = 0, outs = 0;
    auto make_input = [&](int i, IMFSample **ps) {
        /* a moving gradient, so there is something to encode */
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) frame[(size_t)y * w + x] = (uint8_t)((x + y + i * 4) & 0xff);
        for (size_t k = (size_t)w * h; k < frame.size(); k++) frame[k] = (uint8_t)(128 + ((k + i) & 31));
        ComPtr<IMFSample> s;
        ComPtr<IMFMediaBuffer> b;
        MFCreateSample(&s);
        MFCreateMemoryBuffer((DWORD)frame.size(), &b);
        BYTE *p;
        b->Lock(&p, NULL, NULL);
        memcpy(p, frame.data(), frame.size());
        b->Unlock();
        b->SetCurrentLength((DWORD)frame.size());
        s->AddBuffer(b.Get());
        s->SetSampleTime((LONGLONG)i * 333333);
        s->SetSampleDuration(333333);
        *ps = s.Detach();
    };
    auto take = [&](void) -> HRESULT {
        MFT_OUTPUT_DATA_BUFFER ob;
        memset(&ob, 0, sizeof(ob));
        ComPtr<IMFSample> mine;
        if (!provides) {
            ComPtr<IMFMediaBuffer> mb;
            MFCreateSample(&mine);
            MFCreateMemoryBuffer(si.cbSize ? si.cbSize : (DWORD)frame.size(), &mb);
            mine->AddBuffer(mb.Get());
            ob.pSample = mine.Get();
        }
        DWORD status = 0;
        HRESULT r = mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (SUCCEEDED(r) && ob.pSample) {
            ComPtr<IMFMediaBuffer> cb;
            if (SUCCEEDED(ob.pSample->ConvertToContiguousBuffer(&cb))) {
                BYTE *p; DWORD len = 0;
                cb->Lock(&p, NULL, &len);
                stream.insert(stream.end(), p, p + len);
                cb->Unlock();
            }
            outs++;
            if (provides) ob.pSample->Release();
        }
        return r;
    };
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    double t0 = now_ms(), c0 = cpu_ms();
    if (!async) {
        while (next < frames) {
            IMFSample *s = NULL;
            make_input(next, &s);
            hr = mft->ProcessInput(0, s, 0);
            s->Release();
            if (hr == MF_E_NOTACCEPTING) { while (SUCCEEDED(take())) {} continue; }
            if (FAILED(hr)) { say("[h264]   ProcessInput failed at %d (hr=%08lx)", next, hr); break; }
            next++;
            while (SUCCEEDED(take())) {}
        }
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        while (SUCCEEDED(take())) {}
    } else {
        bool draining = false;
        double give_up = now_ms() + 30000;
        while (now_ms() < give_up) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(events->GetEvent(0, &ev))) break;
            MediaEventType type = MEUnknown;
            ev->GetType(&type);
            if (type == METransformNeedInput) {
                if (next < frames) {
                    IMFSample *s = NULL;
                    make_input(next, &s);
                    hr = mft->ProcessInput(0, s, 0);
                    s->Release();
                    if (FAILED(hr)) { say("[h264]   ProcessInput failed at %d (hr=%08lx)", next, hr); break; }
                    next++;
                } else if (!draining) {
                    draining = true;
                    mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                }
            } else if (type == METransformHaveOutput) {
                take();
            } else if (type == METransformDrainComplete) {
                break;
            }
        }
    }
    double t = now_ms() - t0, c = cpu_ms() - c0;
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    say("[h264]   %d in, %d out, %u bytes in %d ms (CPU %d ms): %.1f ms a frame (incl. making the frame)",
        next, outs, (unsigned)stream.size(), (int)t, (int)c, next ? t / next : 0.0);
    if (!stream.empty()) write_file(save, stream);
}

static void probe_encoders(pfn_MFTEnumEx enum_ex)
{
    TypeInfo outt = { MFMediaType_Video, k_sub_h264 };
    IMFActivate **acts = NULL;
    UINT32 n = 0;
    HRESULT hr = enum_ex(k_cat_video_encoder, k_enum_flag_all, NULL, &outt, &acts, &n);
    say("[h264] MFTEnumEx: hr=%08lx, %u H.264 encoder(s)", hr, n);
    for (UINT32 i = 0; i < n; i++) {
        WCHAR *name = NULL;
        UINT32 len = 0;
        acts[i]->GetAllocatedString(k_friendly_name, &name, &len);
        GUID clsid = GUID_NULL;
        acts[i]->GetGUID(k_transform_clsid, &clsid);
        UINT32 flags = 0;
        acts[i]->GetUINT32(k_transform_flags, &flags);
        say("[h264] encoder #%u %S {%08lx-...} flags %x", i, name ? name : L"(no name)",
            (unsigned long)clsid.Data1, flags);
        if (name) CoTaskMemFree(name);
        ComPtr<IMFTransform> mft;
        hr = acts[i]->ActivateObject(IID_PPV_ARGS(&mft));
        if (FAILED(hr)) { say("[h264]   could not be made (hr=%08lx)", hr); }
        else {
            ComPtr<IMFAttributes> a;
            bool async = false, d3d11 = false;
            if (SUCCEEDED(mft->GetAttributes(&a)) && a) {
                UINT32 v = 0;
                if (SUCCEEDED(a->GetUINT32(k_transform_async, &v)) && v) async = true;
                v = 0;
                if (SUCCEEDED(a->GetUINT32(k_d3d11_aware, &v)) && v) d3d11 = true;
                if (async) a->SetUINT32(k_transform_async_unlock, TRUE);
                a->SetUINT32(k_low_latency, TRUE);
            }
            say("[h264]   %s, D3D11-aware %d", async ? "async" : "sync", (int)d3d11);
            encode_clip(mft.Get(), async, 640, 360, 800000, L"enc_360.h264");
            encode_clip(mft.Get(), async, 1280, 720, 2000000, L"enc_720.h264");
        }
        acts[i]->ShutdownObject();
        acts[i]->Release();
    }
    CoTaskMemFree(acts);
}

static void probe(void)
{
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) { say("[h264] MFStartup failed (hr=%08lx)", hr); return; }

    HMODULE mfplat = GetModuleHandleW(L"mfplat.dll");
    if (!mfplat) mfplat = LoadLibraryExW(L"mfplat.dll", NULL, 0);
    pfn_MFTEnumEx enum_ex = mfplat ? (pfn_MFTEnumEx)GetProcAddress(mfplat, "MFTEnumEx") : NULL;
    int tried = 0;
    if (enum_ex) {
        TypeInfo in = { MFMediaType_Video, k_sub_h264 };
        IMFActivate **acts = NULL;
        UINT32 n = 0;
        hr = enum_ex(k_cat_video_decoder, k_enum_flag_all, &in, NULL, &acts, &n);
        say("[h264] MFTEnumEx: hr=%08lx, %u H.264 decoder(s)", hr, n);
        for (UINT32 i = 0; i < n; i++) {
            WCHAR *name = NULL;
            UINT32 len = 0;
            acts[i]->GetAllocatedString(k_friendly_name, &name, &len);
            GUID clsid = GUID_NULL;
            acts[i]->GetGUID(k_transform_clsid, &clsid);
            UINT32 flags = 0;
            acts[i]->GetUINT32(k_transform_flags, &flags);
            char label[200];
            _snprintf(label, sizeof(label), "%S {%08lx-...} flags %x", name ? name : L"(no name)",
                      (unsigned long)clsid.Data1, flags);
            label[sizeof(label) - 1] = 0;
            if (name) CoTaskMemFree(name);
            say("[h264] #%u %s", i, label);
            ComPtr<IMFTransform> mft;
            hr = acts[i]->ActivateObject(IID_PPV_ARGS(&mft));
            if (FAILED(hr)) { say("[h264]   could not be made (hr=%08lx)", hr); }
            else { try_decoder(mft.Get(), label); tried++; }
            acts[i]->ShutdownObject();
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
        probe_encoders(enum_ex);
    } else {
        say("[h264] mfplat has no MFTEnumEx");
    }
    if (!tried) {
        MULTI_QI qi = { &__uuidof(IMFTransform), NULL, S_OK };
        hr = CoCreateInstanceFromApp(k_h264_decoder_clsid, NULL, CLSCTX_INPROC_SERVER, NULL, 1, &qi);
        say("[h264] Microsoft's H.264 decoder by CLSID: hr=%08lx/%08lx", hr, qi.hr);
        if (SUCCEEDED(hr) && SUCCEEDED(qi.hr)) {
            IMFTransform *mft = (IMFTransform *)qi.pItf;
            try_decoder(mft, "CMSH264DecoderMFT");
            mft->Release();
        }
    }
    MFShutdown();
    say("[h264] probe done");
}

extern "C" void wp_h264_probe(void)
{
    using namespace Windows::System::Threading;
    Windows::Foundation::TimeSpan delay;
    delay.Duration = 60000000;      /* 6 s */
    ThreadPoolTimer::CreateTimer(ref new TimerElapsedHandler([](ThreadPoolTimer^) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        try { probe(); } catch (Platform::Exception^ e) { say("[h264] probe threw (hr=%08lx)", e->HResult); }
        catch (...) { say("[h264] probe threw"); }
    }), delay);
}
