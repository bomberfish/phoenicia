/*
 * wp_video.cpp - the phone's hardware H.264 decoder (see wp_video.h).
 *
 * Media Foundation's "Microsoft H264 Video Decoder MFT" is the only H.264
 * decoder the phone lists.  Alone it decodes in software on the CPU; given
 * a D3D11 device (MFT_MESSAGE_SET_D3D_MANAGER) it hands the work to the
 * Snapdragon's video block and gives back texture-array slices in the chip's
 * own format (DXGI 106, "420O").  wp_h264_probe.cpp measured both.
 *
 * One D3D11 device is shared by every decoder and by the conversions here,
 * through a DXGI device manager; the conversions take the device the way
 * Media Foundation does (LockDevice), so they never run under its feet.
 */
#include "pch.h"
#include "wp_video.h"

#include <deque>
#include <map>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <windows.ui.xaml.media.dxinterop.h>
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
    char lb[300];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(lb, sizeof(lb), fmt, ap);
    va_end(ap);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static double now_ms(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* Media Foundation names, some outside the phone headers' partition */
static const GUID k_cat_video_decoder =    /* MFT_CATEGORY_VIDEO_DECODER */
    { 0xd6c02d4b, 0x6833, 0x45b4, { 0x97, 0x1a, 0x05, 0xa4, 0xb0, 0x4b, 0xab, 0x91 } };
struct TypeInfo { GUID major, sub; };     /* MFT_REGISTER_TYPE_INFO, desktop-only in the phone headers */
typedef HRESULT (WINAPI *pfn_MFTEnumEx)(GUID, UINT32, const TypeInfo *, const TypeInfo *,
                                        IMFActivate ***, UINT32 *);
static const GUID k_low_latency =          /* MF_LOW_LATENCY */
    { 0x9c27891a, 0xed7a, 0x40e1, { 0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee } };
static const GUID k_display_aperture =     /* MF_MT_MINIMUM_DISPLAY_APERTURE */
    { 0xd7388766, 0x18fe, 0x48c6, { 0xa1, 0x77, 0xee, 0x89, 0x48, 0x67, 0xc8, 0xc4 } };
static const GUID k_sub_h264 =
    { 0x34363248, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID k_sub_nv12 =
    { 0x3231564e, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

/* ---- the shared device ---- */

static SRWLOCK s_dev_lock = SRWLOCK_INIT;
static bool s_dev_tried;
static ComPtr<ID3D11Device> s_dev;
static ComPtr<IMFDXGIDeviceManager> s_mgr;
static UINT s_token;
static bool s_mf_started;

static bool shared_device(void)
{
    AcquireSRWLockExclusive(&s_dev_lock);
    if (!s_mf_started) {
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        s_mf_started = SUCCEEDED(hr);
        if (!s_mf_started) say("[video] MFStartup failed (hr=%08lx)", hr);
    }
    if (!s_dev_tried && s_mf_started) {
        s_dev_tried = true;
        D3D_FEATURE_LEVEL fl;
        HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                       D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       NULL, 0, D3D11_SDK_VERSION, &s_dev, &fl, NULL);
        if (SUCCEEDED(hr)) hr = MFCreateDXGIDeviceManager(&s_token, &s_mgr);
        if (SUCCEEDED(hr)) hr = s_mgr->ResetDevice(s_dev.Get(), s_token);
        if (FAILED(hr)) {
            say("[video] no D3D11 video device (hr=%08lx): decoding on the CPU", hr);
            s_dev.Reset();
            s_mgr.Reset();
        } else {
            say("[video] D3D11 video device ready (level %x)", (int)fl);
        }
    }
    bool ok = s_mf_started;
    ReleaseSRWLockExclusive(&s_dev_lock);
    return ok;
}

/* The device, held the way Media Foundation holds it, for one conversion. */
struct DeviceHold {
    HANDLE h;
    ComPtr<ID3D11Device> dev;
    DeviceHold() : h(NULL) {
        if (!s_mgr) return;
        if (FAILED(s_mgr->OpenDeviceHandle(&h))) { h = NULL; return; }
        if (FAILED(s_mgr->LockDevice(h, IID_PPV_ARGS(&dev), TRUE))) dev.Reset();
    }
    ~DeviceHold() {
        if (!h) return;
        if (dev) s_mgr->UnlockDevice(h, FALSE);
        s_mgr->CloseDeviceHandle(h);
    }
};

/* ---- a decoder ---- */

struct WpVideoDec {
    ComPtr<IMFActivate> act;
    ComPtr<IMFTransform> mft;
    bool cpu;               /* frames wanted as bytes */
    bool gpu;               /* the decoder writes textures */
    bool provides;
    DWORD out_size;
    int w, h;               /* coded */
    int cl, ct, cr, cb;     /* crop, inclusive */
    LONGLONG seq;
    std::map<LONGLONG, uint64_t> cookies;
    std::deque<WpVideoFrame> ready;
    /* GPU -> NV12 bytes */
    ComPtr<ID3D11VideoProcessorEnumerator> vpe;
    ComPtr<ID3D11VideoProcessor> vp;
    ComPtr<ID3D11Texture2D> rt, stage;
    DXGI_FORMAT rt_format;
    int vp_w, vp_h;
    bool convert_broken;
    /* for the log */
    int frames;
    double feed_ms, convert_ms;
};

static HRESULT set_output(WpVideoDec *d)
{
    HRESULT hr = E_FAIL;
    ComPtr<IMFMediaType> pick;
    for (DWORD i = 0;; i++) {
        ComPtr<IMFMediaType> t;
        if (FAILED(d->mft->GetOutputAvailableType(0, i, &t))) break;
        GUID sub;
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        if (sub == k_sub_nv12 || (d->gpu && !pick)) pick = t;
        if (sub == k_sub_nv12) break;
    }
    if (!pick) return MF_E_INVALIDMEDIATYPE;
    hr = d->mft->SetOutputType(0, pick.Get(), 0);
    if (FAILED(hr)) return hr;
    UINT64 fs = 0;
    pick->GetUINT64(MF_MT_FRAME_SIZE, &fs);
    int nw = (int)(fs >> 32), nh = (int)(UINT32)fs;
    if (nw > 0 && nh > 0) { d->w = nw; d->h = nh; }
    MFVideoArea a;
    UINT32 got = 0;
    if (SUCCEEDED(pick->GetBlob(k_display_aperture, (UINT8 *)&a, sizeof(a), &got)) && got == sizeof(a)
        && a.Area.cx > 0 && a.Area.cy > 0) {
        d->cl = a.OffsetX.value;
        d->ct = a.OffsetY.value;
        d->cr = d->cl + a.Area.cx - 1;
        d->cb = d->ct + a.Area.cy - 1;
    } else {
        d->cl = d->ct = 0;
        d->cr = d->w - 1;
        d->cb = d->h - 1;
    }
    MFT_OUTPUT_STREAM_INFO si;
    memset(&si, 0, sizeof(si));
    d->mft->GetOutputStreamInfo(0, &si);
    d->provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    d->out_size = si.cbSize;
    say("[video] decoder output %dx%d, picture %d,%d-%d,%d, %s", d->w, d->h, d->cl, d->ct, d->cr, d->cb,
        d->gpu ? "on the GPU" : "in memory");
    return S_OK;
}

extern "C" WpVideoDec *wp_video_dec_open(int w, int h, int cpu_output)
{
    if (!shared_device()) return NULL;
    WpVideoDec *d = new WpVideoDec();
    d->cpu = cpu_output != 0;
    d->gpu = false;
    d->w = w > 0 ? w : 1280;
    d->h = h > 0 ? h : 720;
    d->cl = d->ct = 0; d->cr = d->w - 1; d->cb = d->h - 1;
    d->seq = 0;
    d->rt_format = DXGI_FORMAT_UNKNOWN;
    d->vp_w = d->vp_h = 0;
    d->convert_broken = false;
    d->frames = 0;
    d->feed_ms = d->convert_ms = 0;

    /* The decoder is not registered for creation by class id in an app's
       context (REGDB_E_CLASSNOTREG); Media Foundation's own list of
       decoders makes it.  MFTEnumEx is outside the phone headers. */
    static pfn_MFTEnumEx enum_ex;
    if (!enum_ex) {
        HMODULE m = GetModuleHandleW(L"mfplat.dll");
        if (!m) m = LoadLibraryExW(L"mfplat.dll", NULL, 0);
        if (m) enum_ex = (pfn_MFTEnumEx)GetProcAddress(m, "MFTEnumEx");
    }
    HRESULT hr = E_NOTIMPL;
    if (enum_ex) {
        TypeInfo in_t = { MFMediaType_Video, k_sub_h264 };
        IMFActivate **acts = NULL;
        UINT32 n = 0;
        hr = enum_ex(k_cat_video_decoder, 0x3f /* MFT_ENUM_FLAG_ALL */, &in_t, NULL, &acts, &n);
        for (UINT32 i = 0; i < n; i++) {
            if (!d->mft && SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&d->mft)))) d->act = acts[i];
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
        if (SUCCEEDED(hr) && !d->mft) hr = MF_E_TOPO_CODEC_NOT_FOUND;
    }
    if (!d->mft) {
        say("[video] no H.264 decoder (hr=%08lx)", hr);
        delete d;
        return NULL;
    }
    ComPtr<IMFAttributes> a;
    if (SUCCEEDED(d->mft->GetAttributes(&a)) && a) a->SetUINT32(k_low_latency, TRUE);
    if (s_mgr) {
        hr = d->mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)s_mgr.Get());
        d->gpu = SUCCEEDED(hr);
        if (!d->gpu) say("[video] the decoder took no D3D11 device (hr=%08lx): on the CPU", hr);
    }

    ComPtr<IMFMediaType> in;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, k_sub_h264);
    in->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)d->w << 32) | (UINT32)d->h);
    in->SetUINT64(MF_MT_FRAME_RATE, ((UINT64)30 << 32) | 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = d->mft->SetInputType(0, in.Get(), 0);
    if (SUCCEEDED(hr)) hr = set_output(d);
    if (FAILED(hr)) {
        say("[video] the decoder refused the stream (hr=%08lx)", hr);
        wp_video_dec_close(d);
        return NULL;
    }
    d->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    d->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    say("[video] H.264 decoder open, %dx%d, %s, frames %s", w, h, d->gpu ? "hardware" : "software",
        d->cpu ? "read back as NV12" : "kept on the GPU");
    return d;
}

/* A GPU frame to NV12 bytes: video processor to an NV12 (or, failing that,
   BGRA) target, copied to a staging texture and read. */
static bool gpu_to_nv12(WpVideoDec *d, IMFSample *s, WpVideoFrame *f)
{
    if (d->convert_broken) return false;
    double t0 = now_ms();
    ComPtr<IMFMediaBuffer> buf;
    ComPtr<IMFDXGIBuffer> db;
    ComPtr<ID3D11Texture2D> tex;
    UINT sub = 0;
    if (FAILED(s->GetBufferByIndex(0, &buf)) || FAILED(buf.As(&db)) ||
        FAILED(db->GetResource(IID_PPV_ARGS(&tex)))) return false;
    db->GetSubresourceIndex(&sub);

    DeviceHold hold;
    if (!hold.dev) return false;
    ComPtr<ID3D11DeviceContext> ctx;
    hold.dev->GetImmediateContext(&ctx);
    ComPtr<ID3D11VideoDevice> vd;
    ComPtr<ID3D11VideoContext> vc;
    if (FAILED(hold.dev.As(&vd)) || FAILED(ctx.As(&vc))) { d->convert_broken = true; return false; }

    HRESULT hr;
    if (!d->vp || d->vp_w != d->w || d->vp_h != d->h) {
        d->vp.Reset(); d->vpe.Reset(); d->rt.Reset(); d->stage.Reset();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
        memset(&cd, 0, sizeof(cd));
        cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputFrameRate.Numerator = 30; cd.InputFrameRate.Denominator = 1;
        cd.InputWidth = d->w; cd.InputHeight = d->h;
        cd.OutputFrameRate = cd.InputFrameRate;
        cd.OutputWidth = d->w; cd.OutputHeight = d->h;
        cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        hr = vd->CreateVideoProcessorEnumerator(&cd, &d->vpe);
        if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessor(d->vpe.Get(), 0, &d->vp);
        if (FAILED(hr)) { say("[video] no video processor (hr=%08lx)", hr); d->convert_broken = true; return false; }
        D3D11_TEXTURE2D_DESC od;
        memset(&od, 0, sizeof(od));
        od.Width = d->w; od.Height = d->h; od.MipLevels = 1; od.ArraySize = 1;
        od.SampleDesc.Count = 1; od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET;
        DXGI_FORMAT tries[2] = { DXGI_FORMAT_NV12, DXGI_FORMAT_B8G8R8A8_UNORM };
        for (int i = 0; i < 2 && !d->stage; i++) {
            od.Format = tries[i];
            od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET; od.CPUAccessFlags = 0;
            d->rt.Reset();
            if (FAILED(hold.dev->CreateTexture2D(&od, NULL, &d->rt))) continue;
            od.Usage = D3D11_USAGE_STAGING; od.BindFlags = 0; od.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(hold.dev->CreateTexture2D(&od, NULL, &d->stage))) { d->stage.Reset(); continue; }
            d->rt_format = tries[i];
        }
        if (!d->stage) { say("[video] no texture to convert into"); d->convert_broken = true; return false; }
        d->vp_w = d->w; d->vp_h = d->h;
        say("[video] frames read back through %s", d->rt_format == DXGI_FORMAT_NV12 ? "NV12" : "BGRA");
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv;
    memset(&iv, 0, sizeof(iv));
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    iv.Texture2D.ArraySlice = sub;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov;
    memset(&ov, 0, sizeof(ov));
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> inv;
    ComPtr<ID3D11VideoProcessorOutputView> outv;
    hr = vd->CreateVideoProcessorInputView(tex.Get(), d->vpe.Get(), &iv, &inv);
    if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessorOutputView(d->rt.Get(), d->vpe.Get(), &ov, &outv);
    D3D11_VIDEO_PROCESSOR_STREAM st;
    memset(&st, 0, sizeof(st));
    st.Enable = TRUE;
    st.pInputSurface = inv.Get();
    if (SUCCEEDED(hr)) hr = vc->VideoProcessorBlt(d->vp.Get(), outv.Get(), 0, 1, &st);
    if (FAILED(hr)) { say("[video] conversion failed (hr=%08lx)", hr); d->convert_broken = true; return false; }
    ctx->CopyResource(d->stage.Get(), d->rt.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    hr = ctx->Map(d->stage.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) { say("[video] read-back failed (hr=%08lx)", hr); d->convert_broken = true; return false; }

    int stride = (d->w + 15) & ~15;
    size_t ysize = (size_t)stride * d->h;
    f->nv12_size = ysize + ysize / 2;
    f->nv12 = (uint8_t *)malloc(f->nv12_size);
    if (f->nv12) {
        const uint8_t *src = (const uint8_t *)m.pData;
        if (d->rt_format == DXGI_FORMAT_NV12) {
            for (int y = 0; y < d->h; y++) memcpy(f->nv12 + (size_t)y * stride, src + (size_t)y * m.RowPitch, d->w);
            const uint8_t *uv = src + (size_t)m.RowPitch * d->h;
            for (int y = 0; y < d->h / 2; y++)
                memcpy(f->nv12 + ysize + (size_t)y * stride, uv + (size_t)y * m.RowPitch, d->w);
        } else {
            /* BGRA to NV12 (BT.601, studio range) */
            for (int y = 0; y < d->h; y++) {
                const uint8_t *p = src + (size_t)y * m.RowPitch;
                uint8_t *yo = f->nv12 + (size_t)y * stride;
                for (int x = 0; x < d->w; x++, p += 4)
                    yo[x] = (uint8_t)(((66 * p[2] + 129 * p[1] + 25 * p[0] + 128) >> 8) + 16);
            }
            for (int y = 0; y < d->h / 2; y++) {
                const uint8_t *p = src + (size_t)(y * 2) * m.RowPitch;
                uint8_t *uo = f->nv12 + ysize + (size_t)y * stride;
                for (int x = 0; x < d->w / 2; x++, p += 8) {
                    int R = p[2], G = p[1], B = p[0];
                    uo[x * 2] = (uint8_t)(((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128);
                    uo[x * 2 + 1] = (uint8_t)(((112 * R - 94 * G - 18 * B + 128) >> 8) + 128);
                }
            }
        }
    }
    ctx->Unmap(d->stage.Get(), 0);
    f->stride = stride;
    f->slice_height = d->h;
    d->convert_ms += now_ms() - t0;
    return f->nv12 != NULL;
}

/* A software-decoded frame (no GPU) to NV12 bytes. */
static bool mem_to_nv12(WpVideoDec *d, IMFSample *s, WpVideoFrame *f)
{
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(s->ConvertToContiguousBuffer(&buf))) return false;
    ComPtr<IMF2DBuffer> b2;
    BYTE *p = NULL;
    LONG pitch = 0;
    DWORD len = 0;
    bool two = SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &pitch));
    if (!two) {
        if (FAILED(buf->Lock(&p, NULL, &len))) return false;
        pitch = d->w;
    }
    f->stride = pitch;
    f->slice_height = d->h;
    f->nv12_size = (size_t)pitch * d->h * 3 / 2;
    f->nv12 = (uint8_t *)malloc(f->nv12_size);
    if (f->nv12) memcpy(f->nv12, p, f->nv12_size);
    if (two) b2->Unlock2D(); else buf->Unlock();
    return f->nv12 != NULL;
}

static void took(WpVideoDec *d, IMFSample *s)
{
    WpVideoFrame f;
    memset(&f, 0, sizeof(f));
    LONGLONG t = 0;
    s->GetSampleTime(&t);
    std::map<LONGLONG, uint64_t>::iterator it = d->cookies.find(t);
    if (it != d->cookies.end()) {
        f.cookie = it->second;
        d->cookies.erase(d->cookies.begin(), ++it);   /* and any the decoder dropped before it */
    }
    f.width = d->w; f.height = d->h;
    f.crop_left = d->cl; f.crop_top = d->ct; f.crop_right = d->cr; f.crop_bottom = d->cb;
    f.stride = d->w; f.slice_height = d->h;
    if (d->cpu) {
        bool ok = d->gpu ? gpu_to_nv12(d, s, &f) : mem_to_nv12(d, s, &f);
        if (!ok) return;            /* the frame is lost; the engine sees a gap */
    } else {
        s->AddRef();
        f.gpu = s;
    }
    d->frames++;
    d->ready.push_back(f);
}

static HRESULT drain(WpVideoDec *d)
{
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob;
        memset(&ob, 0, sizeof(ob));
        ComPtr<IMFSample> mine;
        if (!d->provides) {
            ComPtr<IMFMediaBuffer> mb;
            MFCreateSample(&mine);
            MFCreateMemoryBuffer(d->out_size ? d->out_size : (DWORD)(d->w * d->h * 3 / 2), &mb);
            mine->AddBuffer(mb.Get());
            ob.pSample = mine.Get();
        }
        DWORD status = 0;
        HRESULT hr = d->mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            hr = set_output(d);
            if (FAILED(hr)) return hr;
            continue;
        }
        if (FAILED(hr)) return hr;
        if (ob.pSample) {
            took(d, ob.pSample);
            if (d->provides) ob.pSample->Release();
        }
    }
}

extern "C" int wp_video_dec_feed(WpVideoDec *d, const uint8_t *au, size_t len, uint64_t cookie)
{
    if (!d || !au || !len) return -1;
    double t0 = now_ms();
    ComPtr<IMFSample> s;
    ComPtr<IMFMediaBuffer> b;
    if (FAILED(MFCreateSample(&s)) || FAILED(MFCreateMemoryBuffer((DWORD)len, &b))) return -1;
    BYTE *p = NULL;
    b->Lock(&p, NULL, NULL);
    memcpy(p, au, len);
    b->Unlock();
    b->SetCurrentLength((DWORD)len);
    s->AddBuffer(b.Get());
    LONGLONG t = ++d->seq * 333333;
    s->SetSampleTime(t);
    s->SetSampleDuration(333333);
    d->cookies[t] = cookie;
    if (d->cookies.size() > 64) d->cookies.erase(d->cookies.begin());
    HRESULT hr = d->mft->ProcessInput(0, s.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        drain(d);
        hr = d->mft->ProcessInput(0, s.Get(), 0);
    }
    if (SUCCEEDED(hr)) hr = drain(d);
    d->feed_ms += now_ms() - t0;
    if (FAILED(hr)) {
        static int told;
        if (told++ < 5) say("[video] decode failed (hr=%08lx)", hr);
        return -1;
    }
    return 0;
}

extern "C" int wp_video_dec_take(WpVideoDec *d, WpVideoFrame *f)
{
    if (!d || d->ready.empty()) return 0;
    *f = d->ready.front();
    d->ready.pop_front();
    return 1;
}

extern "C" void wp_video_dec_release(WpVideoDec *d, WpVideoFrame *f)
{
    (void)d;
    if (!f) return;
    free(f->nv12);
    f->nv12 = NULL;
    if (f->gpu) ((IMFSample *)f->gpu)->Release();
    f->gpu = NULL;
}

extern "C" void wp_video_dec_close(WpVideoDec *d)
{
    if (!d) return;
    if (d->frames)
        say("[video] H.264 decoder closed: %d frames; a frame took %.1f ms to decode and %.1f ms to read back",
            d->frames, (d->feed_ms - d->convert_ms) / d->frames, d->convert_ms / d->frames);
    while (!d->ready.empty()) {
        wp_video_dec_release(d, &d->ready.front());
        d->ready.pop_front();
    }
    if (d->mft) {
        d->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        d->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        d->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        d->mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    d->mft.Reset();
    if (d->act) d->act->ShutdownObject();
    delete d;
}

/* ---- a view: decoded frames shown in a SwapChainPanel ---- */

struct WpVideoView {
    volatile LONG refs;
    SRWLOCK lock;
    ComPtr<IDXGISwapChain1> sc;
    int sc_w, sc_h;                 /* the swap chain's buffers */
    int want_w, want_h;             /* the panel, in pixels */
    float sx, sy;                   /* the panel's composition scale */
    bool scale_told;
    int fit;
    ComPtr<ID3D11VideoProcessorEnumerator> vpe;
    ComPtr<ID3D11VideoProcessor> vp;
    int vp_iw, vp_ih, vp_ow, vp_oh;
    bool broken;
    bool shown;               /* its panel is in the visual tree */
    int frames, dropped;
    double ms;
};

static void view_say_once(WpVideoView *v, const char *what, HRESULT hr)
{
    if (v->broken) return;
    v->broken = true;
    say("[video] a view cannot show video: %s (hr=%08lx)", what, hr);
}

extern "C" WpVideoView *wp_video_view_new(void)
{
    if (!shared_device()) return NULL;
    WpVideoView *v = new WpVideoView();
    v->refs = 1;
    InitializeSRWLock(&v->lock);
    v->sc_w = v->sc_h = v->want_w = v->want_h = 0;
    v->sx = v->sy = 1;
    v->scale_told = false;
    v->fit = 0;
    v->vp_iw = v->vp_ih = v->vp_ow = v->vp_oh = 0;
    v->broken = false;
    v->shown = false;
    v->frames = 0;
    v->dropped = 0;
    v->ms = 0;
    return v;
}

extern "C" void wp_video_view_retain(WpVideoView *v)
{
    if (v) InterlockedIncrement(&v->refs);
}

extern "C" void wp_video_view_release(WpVideoView *v)
{
    if (!v || InterlockedDecrement(&v->refs) != 0) return;
    if (v->frames)
        say("[video] a view closed: %d frames shown, %.1f ms each, %d dropped (no room)",
            v->frames, v->ms / v->frames, v->dropped);
    {
        DeviceHold hold;            /* the swap chain goes with the device held */
        v->vp.Reset();
        v->vpe.Reset();
        v->sc.Reset();
    }
    delete v;
}

/* Black, so a view shows nothing until its first frame. */
static void view_clear(WpVideoView *v, ID3D11Device *dev)
{
    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(v->sc->GetBuffer(0, IID_PPV_ARGS(&bb)))) return;
    if (FAILED(dev->CreateRenderTargetView(bb.Get(), NULL, &rtv))) return;
    dev->GetImmediateContext(&ctx);
    const float black[4] = { 0, 0, 0, 1 };
    ctx->ClearRenderTargetView(rtv.Get(), black);
    v->sc->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
}

static void view_scale(WpVideoView *v)
{
    ComPtr<IDXGISwapChain2> sc2;
    if (FAILED(v->sc.As(&sc2))) return;
    /* the buffers are in pixels; the panel lays out in view pixels */
    DXGI_MATRIX_3X2_F m;
    memset(&m, 0, sizeof(m));
    m._11 = 1.0f / v->sx;
    m._22 = 1.0f / v->sy;
    sc2->SetMatrixTransform(&m);
}

/* The UI thread, with the panel (an ISwapChainPanelNative's IUnknown). */
extern "C" int wp_video_view_attach(WpVideoView *v, void *panel_unknown)
{
    if (!v || !panel_unknown) return -1;
    ComPtr<ISwapChainPanelNative> pn;
    HRESULT hr = ((IUnknown *)panel_unknown)->QueryInterface(IID_PPV_ARGS(&pn));
    if (FAILED(hr)) { view_say_once(v, "the panel has no swap chain interface", hr); return -1; }

    AcquireSRWLockExclusive(&v->lock);
    DeviceHold hold;
    if (!hold.dev) { ReleaseSRWLockExclusive(&v->lock); view_say_once(v, "no device", E_FAIL); return -1; }
    ComPtr<IDXGIDevice> xd;
    ComPtr<IDXGIAdapter> ad;
    ComPtr<IDXGIFactory2> fac;
    hr = hold.dev.As(&xd);
    if (SUCCEEDED(hr)) hr = xd->GetAdapter(&ad);
    if (SUCCEEDED(hr)) hr = ad->GetParent(IID_PPV_ARGS(&fac));
    DXGI_SWAP_CHAIN_DESC1 sd;
    memset(&sd, 0, sizeof(sd));
    sd.Width = v->want_w > 0 ? v->want_w : 16;
    sd.Height = v->want_h > 0 ? v->want_h : 16;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (SUCCEEDED(hr)) {
        hr = fac->CreateSwapChainForComposition(hold.dev.Get(), &sd, NULL, &v->sc);
        if (FAILED(hr)) {
            sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            hr = fac->CreateSwapChainForComposition(hold.dev.Get(), &sd, NULL, &v->sc);
        }
    }
    if (SUCCEEDED(hr)) hr = pn->SetSwapChain(v->sc.Get());
    if (FAILED(hr)) {
        v->sc.Reset();
        ReleaseSRWLockExclusive(&v->lock);
        view_say_once(v, "no swap chain", hr);
        return -1;
    }
    v->sc_w = sd.Width;
    v->sc_h = sd.Height;
    view_scale(v);
    v->scale_told = true;
    view_clear(v, hold.dev.Get());
    ReleaseSRWLockExclusive(&v->lock);
    return 0;
}

/* The panel's size in pixels and its scale, and how the picture fills it
   (fit: all of it, with bars; otherwise it covers the panel, cropped). */
extern "C" void wp_video_view_size(WpVideoView *v, int px_w, int px_h, float sx, float sy, int fit)
{
    if (!v) return;
    AcquireSRWLockExclusive(&v->lock);
    v->want_w = px_w;
    v->want_h = px_h;
    if (sx > 0 && sy > 0 && (sx != v->sx || sy != v->sy)) {
        v->sx = sx;
        v->sy = sy;
        v->scale_told = false;
    }
    v->fit = fit;
    ReleaseSRWLockExclusive(&v->lock);
}

/* The UI thread: the panel is in the visual tree (loaded) or not.  A view
   out of it is not drawn into: nothing would take its frames. */
extern "C" void wp_video_view_shown(WpVideoView *v, int shown)
{
    if (!v) return;
    AcquireSRWLockExclusive(&v->lock);
    v->shown = shown != 0;
    ReleaseSRWLockExclusive(&v->lock);
}

/* The UI thread: the panel is going. */
extern "C" void wp_video_view_detach(WpVideoView *v, void *panel_unknown)
{
    if (!v) return;
    ComPtr<ISwapChainPanelNative> pn;
    if (panel_unknown && SUCCEEDED(((IUnknown *)panel_unknown)->QueryInterface(IID_PPV_ARGS(&pn))))
        pn->SetSwapChain(NULL);
    AcquireSRWLockExclusive(&v->lock);
    {
        DeviceHold hold;
        v->sc.Reset();
    }
    ReleaseSRWLockExclusive(&v->lock);
}

/* Any thread: a frame of a decoder that keeps them on the GPU. */
extern "C" int wp_video_view_present(WpVideoView *v, const WpVideoFrame *f)
{
    if (!v || !f || !f->gpu) return -1;
    double t0 = now_ms();
    ComPtr<IMFMediaBuffer> buf;
    ComPtr<IMFDXGIBuffer> db;
    ComPtr<ID3D11Texture2D> tex;
    UINT sub = 0;
    IMFSample *s = (IMFSample *)f->gpu;
    if (FAILED(s->GetBufferByIndex(0, &buf)) || FAILED(buf.As(&db)) ||
        FAILED(db->GetResource(IID_PPV_ARGS(&tex)))) return -1;
    db->GetSubresourceIndex(&sub);

    AcquireSRWLockExclusive(&v->lock);
    if (!v->sc || v->broken || !v->shown) { ReleaseSRWLockExclusive(&v->lock); return -1; }
    DeviceHold hold;
    HRESULT hr = S_OK;
    if (!hold.dev) { ReleaseSRWLockExclusive(&v->lock); return -1; }
    if (v->want_w > 0 && v->want_h > 0 && (v->want_w != v->sc_w || v->want_h != v->sc_h)) {
        hr = v->sc->ResizeBuffers(2, v->want_w, v->want_h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (FAILED(hr)) { ReleaseSRWLockExclusive(&v->lock); view_say_once(v, "resize", hr); return -1; }
        v->sc_w = v->want_w;
        v->sc_h = v->want_h;
    }
    if (!v->scale_told) { view_scale(v); v->scale_told = true; }

    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VideoDevice> vd;
    ComPtr<ID3D11VideoContext> vc;
    hold.dev->GetImmediateContext(&ctx);
    if (FAILED(hold.dev.As(&vd)) || FAILED(ctx.As(&vc))) {
        ReleaseSRWLockExclusive(&v->lock);
        view_say_once(v, "no video device", E_NOINTERFACE);
        return -1;
    }
    if (!v->vp || v->vp_iw != f->width || v->vp_ih != f->height || v->vp_ow != v->sc_w || v->vp_oh != v->sc_h) {
        v->vp.Reset();
        v->vpe.Reset();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
        memset(&cd, 0, sizeof(cd));
        cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputFrameRate.Numerator = 30; cd.InputFrameRate.Denominator = 1;
        cd.InputWidth = f->width; cd.InputHeight = f->height;
        cd.OutputFrameRate = cd.InputFrameRate;
        cd.OutputWidth = v->sc_w; cd.OutputHeight = v->sc_h;
        cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        hr = vd->CreateVideoProcessorEnumerator(&cd, &v->vpe);
        if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessor(v->vpe.Get(), 0, &v->vp);
        if (FAILED(hr)) { ReleaseSRWLockExclusive(&v->lock); view_say_once(v, "no video processor", hr); return -1; }
        v->vp_iw = f->width; v->vp_ih = f->height; v->vp_ow = v->sc_w; v->vp_oh = v->sc_h;
        D3D11_VIDEO_COLOR bg;
        memset(&bg, 0, sizeof(bg));
        bg.RGBA.A = 1;
        vc->VideoProcessorSetOutputBackgroundColor(v->vp.Get(), FALSE, &bg);
    }

    /* the picture, and where it goes */
    int pw = f->crop_right - f->crop_left + 1, ph = f->crop_bottom - f->crop_top + 1;
    if (pw <= 0 || ph <= 0) { pw = f->width; ph = f->height; }
    RECT src = { f->crop_left, f->crop_top, f->crop_left + pw, f->crop_top + ph };
    RECT dst = { 0, 0, v->sc_w, v->sc_h };
    double sa = (double)pw / ph, da = (double)v->sc_w / v->sc_h;
    if (v->fit) {
        if (sa > da) { int h = (int)(v->sc_w / sa + 0.5); dst.top = (v->sc_h - h) / 2; dst.bottom = dst.top + h; }
        else         { int w = (int)(v->sc_h * sa + 0.5); dst.left = (v->sc_w - w) / 2; dst.right = dst.left + w; }
    } else {
        if (sa > da) { int w = (int)(ph * da + 0.5); src.left += (pw - w) / 2; src.right = src.left + w; }
        else         { int h = (int)(pw / da + 0.5); src.top += (ph - h) / 2; src.bottom = src.top + h; }
    }
    vc->VideoProcessorSetStreamSourceRect(v->vp.Get(), 0, TRUE, &src);
    vc->VideoProcessorSetStreamDestRect(v->vp.Get(), 0, TRUE, &dst);

    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11VideoProcessorInputView> inv;
    ComPtr<ID3D11VideoProcessorOutputView> outv;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv;
    memset(&iv, 0, sizeof(iv));
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    iv.Texture2D.ArraySlice = sub;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov;
    memset(&ov, 0, sizeof(ov));
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    hr = v->sc->GetBuffer(0, IID_PPV_ARGS(&bb));
    if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessorInputView(tex.Get(), v->vpe.Get(), &iv, &inv);
    if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessorOutputView(bb.Get(), v->vpe.Get(), &ov, &outv);
    D3D11_VIDEO_PROCESSOR_STREAM st;
    memset(&st, 0, sizeof(st));
    st.Enable = TRUE;
    st.pInputSurface = inv.Get();
    if (SUCCEEDED(hr)) hr = vc->VideoProcessorBlt(v->vp.Get(), outv.Get(), 0, 1, &st);
    /* Never wait here: the device is held (the decoder needs it too), and a
       panel the compositor is not taking frames from (out of the tree, or
       the UI thread waiting for this very lock) would hold the decoder
       until the engine gave up on it ("decoder call hung").  A frame the
       swap chain has no room for is dropped. */
    if (SUCCEEDED(hr)) hr = v->sc->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        v->dropped++;
        ReleaseSRWLockExclusive(&v->lock);
        return -1;
    }
    if (FAILED(hr)) { ReleaseSRWLockExclusive(&v->lock); view_say_once(v, "draw", hr); return -1; }
    if (v->frames++ == 0)
        say("[video] a view shows its first frame: %dx%d into %dx%d pixels (%s)", pw, ph, v->sc_w, v->sc_h,
            v->fit ? "fit" : "cover");
    v->ms += now_ms() - t0;
    ReleaseSRWLockExclusive(&v->lock);
    return 0;
}

/* ---- for EGL (untested) ----
 * ANGLE renders on a D3D11 device of its own.  What it draws from (a
 * decoded frame) and what it draws into (a tile's window) are BGRA
 * textures made here, on the decoder's device, and shared with it by a
 * share handle: frames are converted into one with the video processor,
 * and a window's texture is copied into the tile's swap chain when the
 * engine swaps. */

struct WpShared {
    ComPtr<ID3D11Texture2D> tex;
    HANDLE share;
    int w, h;
};

extern "C" WpShared *wp_video_shared_new(int w, int h, void **share)
{
    if (w <= 0 || h <= 0 || !shared_device()) return NULL;
    DeviceHold hold;
    if (!hold.dev) return NULL;
    D3D11_TEXTURE2D_DESC d;
    memset(&d, 0, sizeof(d));
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    WpShared *s = new WpShared();
    ComPtr<IDXGIResource> res;
    HRESULT hr = hold.dev->CreateTexture2D(&d, NULL, &s->tex);
    if (SUCCEEDED(hr)) hr = s->tex.As(&res);
    if (SUCCEEDED(hr)) hr = res->GetSharedHandle(&s->share);
    if (FAILED(hr)) {
        static int told;
        if (!told++) say("[egl] no shared %dx%d texture (hr=%08lx)", w, h, hr);
        delete s;
        return NULL;
    }
    s->w = w;
    s->h = h;
    if (share) *share = s->share;
    return s;
}

extern "C" void wp_video_shared_free(WpShared *s)
{
    if (!s) return;
    DeviceHold hold;
    s->tex.Reset();
    delete s;
}

extern "C" void wp_video_shared_size(const WpShared *s, int *w, int *h)
{
    if (w) *w = s ? s->w : 0;
    if (h) *h = s ? s->h : 0;
}

/* A frame kept past its release (an image the engine holds). */
extern "C" void wp_video_frame_hold(const WpVideoFrame *f)
{
    if (f && f->gpu) ((IUnknown *)f->gpu)->AddRef();
}

extern "C" void wp_video_frame_unhold(const WpVideoFrame *f)
{
    if (f && f->gpu) ((IUnknown *)f->gpu)->Release();
}

static SRWLOCK s_conv_lock = SRWLOCK_INIT;
static ComPtr<ID3D11VideoProcessorEnumerator> s_conv_vpe;
static ComPtr<ID3D11VideoProcessor> s_conv_vp;
static int s_conv_iw, s_conv_ih, s_conv_ow, s_conv_oh;

/* The frame's picture, scaled to the whole of the shared texture. */
extern "C" int wp_video_frame_to_shared(const WpVideoFrame *f, WpShared *s)
{
    if (!f || !f->gpu || !s) return -1;
    ComPtr<IMFMediaBuffer> buf;
    ComPtr<IMFDXGIBuffer> db;
    ComPtr<ID3D11Texture2D> tex;
    UINT sub = 0;
    IMFSample *smp = (IMFSample *)f->gpu;
    if (FAILED(smp->GetBufferByIndex(0, &buf)) || FAILED(buf.As(&db)) ||
        FAILED(db->GetResource(IID_PPV_ARGS(&tex)))) return -1;
    db->GetSubresourceIndex(&sub);

    AcquireSRWLockExclusive(&s_conv_lock);
    DeviceHold hold;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VideoDevice> vd;
    ComPtr<ID3D11VideoContext> vc;
    HRESULT hr = hold.dev ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) {
        hold.dev->GetImmediateContext(&ctx);
        hr = hold.dev.As(&vd);
    }
    if (SUCCEEDED(hr)) hr = ctx.As(&vc);
    if (SUCCEEDED(hr) && (!s_conv_vp || s_conv_iw != f->width || s_conv_ih != f->height ||
                          s_conv_ow != s->w || s_conv_oh != s->h)) {
        s_conv_vp.Reset();
        s_conv_vpe.Reset();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
        memset(&cd, 0, sizeof(cd));
        cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputFrameRate.Numerator = 30; cd.InputFrameRate.Denominator = 1;
        cd.InputWidth = f->width; cd.InputHeight = f->height;
        cd.OutputFrameRate = cd.InputFrameRate;
        cd.OutputWidth = s->w; cd.OutputHeight = s->h;
        cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        hr = vd->CreateVideoProcessorEnumerator(&cd, &s_conv_vpe);
        if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessor(s_conv_vpe.Get(), 0, &s_conv_vp);
        if (SUCCEEDED(hr)) {
            s_conv_iw = f->width; s_conv_ih = f->height; s_conv_ow = s->w; s_conv_oh = s->h;
        } else {
            s_conv_vp.Reset();
            s_conv_vpe.Reset();
        }
    }
    ComPtr<ID3D11VideoProcessorInputView> inv;
    ComPtr<ID3D11VideoProcessorOutputView> outv;
    if (SUCCEEDED(hr)) {
        int pw = f->crop_right - f->crop_left + 1, ph = f->crop_bottom - f->crop_top + 1;
        if (pw <= 0 || ph <= 0) { pw = f->width; ph = f->height; }
        RECT src = { f->crop_left, f->crop_top, f->crop_left + pw, f->crop_top + ph };
        RECT dst = { 0, 0, s->w, s->h };
        vc->VideoProcessorSetStreamSourceRect(s_conv_vp.Get(), 0, TRUE, &src);
        vc->VideoProcessorSetStreamDestRect(s_conv_vp.Get(), 0, TRUE, &dst);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv;
        memset(&iv, 0, sizeof(iv));
        iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        iv.Texture2D.ArraySlice = sub;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov;
        memset(&ov, 0, sizeof(ov));
        ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        hr = vd->CreateVideoProcessorInputView(tex.Get(), s_conv_vpe.Get(), &iv, &inv);
        if (SUCCEEDED(hr)) hr = vd->CreateVideoProcessorOutputView(s->tex.Get(), s_conv_vpe.Get(), &ov, &outv);
    }
    if (SUCCEEDED(hr)) {
        D3D11_VIDEO_PROCESSOR_STREAM st;
        memset(&st, 0, sizeof(st));
        st.Enable = TRUE;
        st.pInputSurface = inv.Get();
        hr = vc->VideoProcessorBlt(s_conv_vp.Get(), outv.Get(), 0, 1, &st);
    }
    /* ANGLE reads it from its own device: it has to be written by then */
    if (SUCCEEDED(hr)) ctx->Flush();
    ReleaseSRWLockExclusive(&s_conv_lock);
    if (FAILED(hr)) {
        static int told;
        if (!told++) say("[egl] a frame was not converted for GL (hr=%08lx)", hr);
        return -1;
    }
    return 0;
}

/* A window's texture, drawn by ANGLE, into the view: the engine swapped. */
extern "C" int wp_video_view_present_shared(WpVideoView *v, WpShared *s)
{
    if (!v || !s) return -1;
    AcquireSRWLockExclusive(&v->lock);
    if (!v->sc || v->broken || !v->shown) { ReleaseSRWLockExclusive(&v->lock); return -1; }
    DeviceHold hold;
    if (!hold.dev) { ReleaseSRWLockExclusive(&v->lock); return -1; }
    HRESULT hr = S_OK;
    if (v->want_w > 0 && v->want_h > 0 && (v->want_w != v->sc_w || v->want_h != v->sc_h)) {
        hr = v->sc->ResizeBuffers(2, v->want_w, v->want_h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (SUCCEEDED(hr)) { v->sc_w = v->want_w; v->sc_h = v->want_h; }
    }
    if (!v->scale_told) { view_scale(v); v->scale_told = true; }
    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11DeviceContext> ctx;
    if (SUCCEEDED(hr)) hr = v->sc->GetBuffer(0, IID_PPV_ARGS(&bb));
    if (SUCCEEDED(hr)) {
        hold.dev->GetImmediateContext(&ctx);
        D3D11_BOX box = { 0, 0, 0, (UINT)(s->w < v->sc_w ? s->w : v->sc_w), (UINT)(s->h < v->sc_h ? s->h : v->sc_h), 1 };
        ctx->CopySubresourceRegion(bb.Get(), 0, 0, 0, 0, s->tex.Get(), 0, &box);
        hr = v->sc->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { v->dropped++; hr = S_OK; }
        else if (SUCCEEDED(hr) && v->frames++ == 0)
            say("[egl] a view shows its first GL frame: %dx%d", s->w, s->h);
    }
    ReleaseSRWLockExclusive(&v->lock);
    if (FAILED(hr)) { view_say_once(v, "GL present", hr); return -1; }
    return 0;
}
