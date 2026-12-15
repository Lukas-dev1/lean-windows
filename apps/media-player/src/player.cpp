#include "player.h"
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "oleaut32.lib")

using Microsoft::WRL::ComPtr;

const wchar_t* iconFontName() {
    static const wchar_t* name = [] {
        ComPtr<IDWriteFactory> f;
        ComPtr<IDWriteFontCollection> c;
        UINT32 i;
        BOOL exists = FALSE;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)f.GetAddressOf())) &&
            SUCCEEDED(f->GetSystemFontCollection(&c)))
            c->FindFamilyName(L"Segoe Fluent Icons", &i, &exists);
        return exists ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    }();
    return name;
}

namespace {

// Forwards engine events to the window. Lives as long as the engine holds it.
class Notify : public IMFMediaEngineNotify {
    LONG ref = 1;
    HWND hwnd;
    Player* player;
public:
    Notify(HWND h, Player* p) : hwnd(h), player(p) {}
    STDMETHODIMP QueryInterface(REFIID iid, void** pp) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEngineNotify)) {
            *pp = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *pp = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = InterlockedDecrement(&ref);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP EventNotify(DWORD ev, DWORD_PTR p1, DWORD p2) override {
        if (ev == MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE) {
            SetEvent((HANDLE)p1);
            return S_OK;
        }
        if (ev == MF_MEDIA_ENGINE_EVENT_ERROR) player->onEngineError((unsigned short)p1, (long)p2);
        if (ev == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY || ev == MF_MEDIA_ENGINE_EVENT_SEEKED ||
            ev == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA || ev == MF_MEDIA_ENGINE_EVENT_FORMATCHANGE ||
            ev == MF_MEDIA_ENGINE_EVENT_FRAMESTEPCOMPLETED)
            player->invalidate();
        PostMessageW(hwnd, WM_APP_MEDIA, ev, (LPARAM)(LONG)p2);
        return S_OK;
    }
};

D2D1_COLOR_F rgba(UINT rgb, float a = 1.f) {
    return D2D1::ColorF(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

}  // namespace

struct Player::Impl {
    HWND video = nullptr, notify = nullptr;
    // Direct3D / Media Foundation
    ComPtr<ID3D11Device> dev;
    ComPtr<IMFDXGIDeviceManager> mgr;
    UINT resetToken = 0;
    ComPtr<IMFMediaEngineClassFactory> factory;
    std::mutex engineLock;                 // guards `engine` (the pointer, not the object)
    ComPtr<IMFMediaEngine> engine;
    ComPtr<IMFMediaEngineEx> engineEx;
    bool mfStarted = false;
    double volume = 1, rate = 1;
    std::atomic<double> seekTarget{ 0 };   // where the last seek went, for position() while seeking
    bool muted = false;
    // render thread objects
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID2D1Factory1> d2d;
    ComPtr<ID2D1Device> d2dDev;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1Bitmap1> target;
    ComPtr<IDWriteFactory> dw;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<ID2D1Bitmap> cover;
    UINT bufW = 0, bufH = 0;
    HANDLE thread = nullptr, wake = nullptr;
    std::atomic<bool> quit{ false }, dirty{ true }, resizePending{ true };
    // drawing state, guarded by `state`
    std::mutex state;
    ViewMode mode = ViewMode::Message;
    std::vector<Cue> cues;
    bool subsOn = true;
    std::wstring toast;
    ULONGLONG toastUntil = 0;
    std::wstring msgGlyph, msgTitle, msgDetail;
    std::wstring audioTitle, audioDetail;
    ComPtr<IWICBitmap> coverSrc;
    bool coverChanged = false;
    // last drawn, render thread only
    std::wstring shownSub, shownToast;
    std::wstring dumpPath;   // guarded by `state`
    // the current subtitle, outlined once into a bitmap and reused every frame
    std::wstring subText;
    float subSize = 0, subMaxW = 0;
    ComPtr<ID2D1Bitmap1> subBmp;

    ComPtr<IMFMediaEngine> eng() {
        std::lock_guard<std::mutex> g(engineLock);
        return engine;
    }
};

bool Player::init(HWND video, HWND notify) {
    m = new Impl;
    m->video = video;
    m->notify = notify;
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return false;
    m->mfStarted = true;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                   D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3 };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, ARRAYSIZE(levels),
                                   D3D11_SDK_VERSION, &m->dev, nullptr, nullptr);
    if (FAILED(hr))   // no usable GPU: software rendering and decoding still work
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags & ~D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, &m->dev, nullptr, nullptr);
    if (FAILED(hr)) return false;
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(m->dev.As(&mt))) mt->SetMultithreadProtected(TRUE);   // the engine uses the device from its own threads
    if (FAILED(MFCreateDXGIDeviceManager(&m->resetToken, &m->mgr)) || FAILED(m->mgr->ResetDevice(m->dev.Get(), m->resetToken)))
        return false;
    if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m->factory))))
        return false;

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> dxgiFactory;
    m->dev.As(&dxgiDev);
    dxgiDev->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&dxgiFactory));
    RECT rc;
    GetClientRect(video, &rc);
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = (UINT)std::max<LONG>(rc.right, 8);
    sd.Height = (UINT)std::max<LONG>(rc.bottom, 8);
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 1;
    // Blt model on purpose: it honours child-window clipping, so the control bar can sit over the
    // picture in full screen.
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    if (FAILED(dxgiFactory->CreateSwapChainForHwnd(m->dev.Get(), video, &sd, nullptr, nullptr, &m->swap))) return false;
    dxgiFactory->MakeWindowAssociation(video, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    m->bufW = sd.Width;
    m->bufH = sd.Height;
    m->resizePending = false;

    D2D1_FACTORY_OPTIONS fo = {};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)m->d2d.GetAddressOf())) ||
        FAILED(m->d2d->CreateDevice(dxgiDev.Get(), &m->d2dDev)) ||
        FAILED(m->d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m->dc)))
        return false;
    m->dc->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    m->dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    m->dc->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &m->brush);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)m->dw.GetAddressOf());
    if (!createEngine()) return false;

    m->wake = CreateEventW(nullptr, FALSE, TRUE, nullptr);
    m->thread = CreateThread(nullptr, 0, threadProc, this, 0, nullptr);
    return m->thread != nullptr;
}

bool Player::createEngine() {
    ComPtr<IMFAttributes> attr;
    if (FAILED(MFCreateAttributes(&attr, 4))) return false;
    Notify* n = new Notify(m->notify, this);
    attr->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, n);
    n->Release();
    attr->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, m->mgr.Get());
    attr->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    attr->SetUINT32(MF_MEDIA_ENGINE_AUDIO_CATEGORY, 11 /* AudioCategory_Media */);
    ComPtr<IMFMediaEngine> e;
    if (FAILED(m->factory->CreateInstance(0, attr.Get(), &e))) return false;
    ComPtr<IMFMediaEngineEx> ex;
    e.As(&ex);
    e->SetVolume(m->volume * m->volume);
    e->SetMuted(m->muted);
    e->SetDefaultPlaybackRate(m->rate);
    std::lock_guard<std::mutex> g(m->engineLock);
    m->engine = e;
    m->engineEx = ex;
    return true;
}

void Player::shutdown() {
    if (!m) return;
    m->quit = true;
    if (m->thread) {
        SetEvent(m->wake);
        WaitForSingleObject(m->thread, 3000);
        CloseHandle(m->thread);
    }
    if (m->wake) CloseHandle(m->wake);
    {
        std::lock_guard<std::mutex> g(m->engineLock);
        if (m->engine) m->engine->Shutdown();
        m->engine.Reset();
        m->engineEx.Reset();
    }
    bool mf = m->mfStarted;
    delete m;
    m = nullptr;
    if (mf) MFShutdown();
}

bool Player::open(const std::wstring& path) {
    unload();
    if (!createEngine()) return false;
    m_errCode = 0;
    m_errHr = 0;
    m_frames = 0;
    auto e = m ? m->eng() : nullptr;
    ComPtr<IMFMediaEngineEx> ex;
    e.As(&ex);
    e->SetAutoPlay(FALSE);
    e->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
    HRESULT hr = E_FAIL;
    BSTR url = SysAllocString(path.c_str());
    // A byte stream copes with any path (#, %, long and Unicode names) where a URL might not.
    ComPtr<IMFByteStream> bs;
    if (ex && SUCCEEDED(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, path.c_str(), &bs)))
        hr = ex->SetSourceFromByteStream(bs.Get(), url);
    if (FAILED(hr)) hr = e->SetSource(url);
    SysFreeString(url);
    invalidate();
    return SUCCEEDED(hr);
}

void Player::unload() {
    ComPtr<IMFMediaEngine> old;
    {
        std::lock_guard<std::mutex> g(m->engineLock);
        old = m->engine;
        m->engine.Reset();
        m->engineEx.Reset();
    }
    // A fresh engine per file is the reliable way to release the file and every decoder.
    if (old) old->Shutdown();
    {
        std::lock_guard<std::mutex> g(m->state);
        m->cues.clear();
    }
    invalidate();
}

bool Player::loaded() const {
    auto e = m ? m->eng() : nullptr;
    return e && e->GetReadyState() >= MF_MEDIA_ENGINE_READY_HAVE_METADATA;
}
void Player::play() {
    if (auto e = m ? m->eng() : nullptr) e->Play();
}
void Player::pause() {
    if (auto e = m ? m->eng() : nullptr) e->Pause();
}
bool Player::paused() const {
    auto e = m ? m->eng() : nullptr;
    return !e || e->IsPaused();
}
bool Player::ended() const {
    auto e = m ? m->eng() : nullptr;
    return e && e->IsEnded();
}
double Player::position() const {
    auto e = m ? m->eng() : nullptr;
    if (!e) return 0;
    // While a seek is running the engine still reports the old time; repeated key presses must add up.
    return e->IsSeeking() ? m->seekTarget.load() : e->GetCurrentTime();
}
double Player::duration() const {
    auto e = m ? m->eng() : nullptr;
    double d = e ? e->GetDuration() : 0;
    return std::isfinite(d) ? d : 0;
}
void Player::seek(double s, bool approximate) {
    auto e = m ? m->eng() : nullptr;
    if (!e) return;
    double d = duration();
    if (s < 0) s = 0;
    if (d > 0 && s > d) s = d;
    m->seekTarget = s;
    ComPtr<IMFMediaEngineEx> ex;
    if (approximate && SUCCEEDED(e.As(&ex))) ex->SetCurrentTimeEx(s, MF_MEDIA_ENGINE_SEEK_MODE_APPROXIMATE);
    else e->SetCurrentTime(s);
    invalidate();
}
void Player::frameStep(bool forward) {
    auto e = m ? m->eng() : nullptr;
    ComPtr<IMFMediaEngineEx> ex;
    if (e && SUCCEEDED(e.As(&ex))) {
        if (!e->IsPaused()) e->Pause();
        ex->FrameStep(forward);
        invalidate();
    }
}
void Player::setVolume(double v) {
    m->volume = std::clamp(v, 0.0, 1.0);
    if (auto e = m ? m->eng() : nullptr) e->SetVolume(m->volume * m->volume);
}
void Player::setMuted(bool mu) {
    m->muted = mu;
    if (auto e = m ? m->eng() : nullptr) e->SetMuted(mu);
}
void Player::setRate(double r) {
    m->rate = r;
    if (auto e = m ? m->eng() : nullptr) {
        e->SetDefaultPlaybackRate(r);
        e->SetPlaybackRate(r);
    }
}
double Player::rate() const { return m->rate; }
bool Player::hasVideo() const {
    auto e = m ? m->eng() : nullptr;
    return e && e->HasVideo();
}
bool Player::hasAudio() const {
    auto e = m ? m->eng() : nullptr;
    return e && e->HasAudio();
}
bool Player::videoSize(unsigned& w, unsigned& h, double& par) const {
    auto e = m ? m->eng() : nullptr;
    DWORD cx = 0, cy = 0, ax = 1, ay = 1;
    if (!e || FAILED(e->GetNativeVideoSize(&cx, &cy)) || !cx || !cy) return false;
    if (FAILED(e->GetVideoAspectRatio(&ax, &ay)) || !ax || !ay) ax = ay = 1;
    w = cx;
    h = cy;
    // The engine reports the picture aspect ratio (16:9 for anamorphic 720x576 too); turn it into a pixel aspect.
    par = ((double)ax / ay) / ((double)cx / cy);
    return true;
}

bool fileHasVideoStream(const std::wstring& path) {
    ComPtr<IMFAttributes> a;
    ComPtr<IMFSourceReader> r;
    ComPtr<IMFMediaType> t;
    MFCreateAttributes(&a, 1);
    if (a) a->SetUINT32(MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, TRUE);
    return SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &r)) &&
           SUCCEEDED(r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &t));
}

void Player::setMode(ViewMode md) {
    { std::lock_guard<std::mutex> g(m->state); m->mode = md; }
    invalidate();
}
void Player::setSubtitles(std::vector<Cue> c) {
    { std::lock_guard<std::mutex> g(m->state); m->cues = std::move(c); }
    invalidate();
}
void Player::setSubtitlesVisible(bool on) {
    { std::lock_guard<std::mutex> g(m->state); m->subsOn = on; }
    invalidate();
}
void Player::showToast(const std::wstring& t) {
    {
        std::lock_guard<std::mutex> g(m->state);
        m->toast = t;
        m->toastUntil = GetTickCount64() + 1400;
    }
    invalidate();
}
void Player::setMessage(const std::wstring& glyph, const std::wstring& title, const std::wstring& detail) {
    {
        std::lock_guard<std::mutex> g(m->state);
        m->msgGlyph = glyph;
        m->msgTitle = title;
        m->msgDetail = detail;
    }
    invalidate();
}
void Player::setAudioInfo(const std::wstring& title, const std::wstring& detail, IWICBitmap* cover) {
    {
        std::lock_guard<std::mutex> g(m->state);
        m->audioTitle = title;
        m->audioDetail = detail;
        m->coverSrc = cover;
        m->coverChanged = true;
    }
    invalidate();
}
void Player::resized() {
    if (!m) return;
    m->resizePending = true;
    invalidate();
}
void Player::dumpNextFrame(const std::wstring& path) {
    { std::lock_guard<std::mutex> g(m->state); m->dumpPath = path; }
    invalidate();
}

namespace {
void saveBmp(ID3D11Device* dev, ID3D11Texture2D* tex, const std::wstring& path) {
    D3D11_TEXTURE2D_DESC d;
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &st))) return;
    dev->GetImmediateContext(&ctx);
    ctx->CopyResource(st.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = { sizeof ih };
    ih.biWidth = (LONG)d.Width;
    ih.biHeight = -(LONG)d.Height;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    DWORD row = d.Width * 4;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + row * d.Height;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD put;
        WriteFile(f, &fh, sizeof fh, &put, nullptr);
        WriteFile(f, &ih, sizeof ih, &put, nullptr);
        for (UINT y = 0; y < d.Height; y++) {
            BYTE* p = (BYTE*)map.pData + (size_t)y * map.RowPitch;
            for (UINT x = 0; x < d.Width; x++) p[x * 4 + 3] = 255;
            WriteFile(f, p, row, &put, nullptr);
        }
        CloseHandle(f);
    }
    ctx->Unmap(st.Get(), 0);
}
}  // namespace

void Player::invalidate() {
    if (!m) return;
    m->dirty = true;
    if (m->wake) SetEvent(m->wake);
}

DWORD WINAPI Player::threadProc(void* p) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Player*>(p)->renderLoop();
    CoUninitialize();
    return 0;
}

namespace {

ComPtr<IDWriteTextLayout> layout(IDWriteFactory* dw, const std::wstring& s, const wchar_t* font, float size,
                                 DWRITE_FONT_WEIGHT weight, float maxW, DWRITE_TEXT_ALIGNMENT align) {
    ComPtr<IDWriteTextFormat> f;
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(dw->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                    L"", &f)))
        return l;
    f->SetTextAlignment(align);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f.Get(), std::max(maxW, 1.f), 10000.f, &l);
    return l;
}

float textHeight(IDWriteTextLayout* l) {
    DWRITE_TEXT_METRICS tm{};
    if (l) l->GetMetrics(&tm);
    return tm.height;
}

}  // namespace

void Player::renderLoop() {
    Impl& s = *m;
    while (!s.quit) {
        auto e = s.eng();
        ViewMode mode;
        bool subsOn, haveCues;
        {
            std::lock_guard<std::mutex> g(s.state);
            mode = s.mode;
            subsOn = s.subsOn;
            haveCues = !s.cues.empty();
        }
        if (IsIconic(GetAncestor(s.video, GA_ROOT))) {   // minimised: nothing to show, sound keeps playing
            WaitForSingleObject(s.wake, 100);
            s.dirty = true;
            continue;
        }
        bool videoMode = mode == ViewMode::Video && e;
        LONGLONG pts = -1;
        bool newFrame = videoMode && e->OnVideoStreamTick(&pts) == S_OK;
        bool toastExpired = !s.shownToast.empty() && GetTickCount64() >= s.toastUntil;
        bool subChange = false;
        if (!videoMode && haveCues && subsOn && e && !e->IsPaused()) {
            std::lock_guard<std::mutex> g(s.state);
            subChange = subtitleAt(s.cues, e->GetCurrentTime()) != s.shownSub;
        }
        if (newFrame || s.dirty.exchange(false) || toastExpired || subChange) {
            if (s.resizePending.exchange(false)) {
                RECT rc;
                GetClientRect(s.video, &rc);
                UINT w = (UINT)std::max<LONG>(rc.right, 8), h = (UINT)std::max<LONG>(rc.bottom, 8);
                if (w != s.bufW || h != s.bufH) {
                    s.dc->SetTarget(nullptr);
                    s.target.Reset();
                    s.back.Reset();
                    if (SUCCEEDED(s.swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) {
                        s.bufW = w;
                        s.bufH = h;
                    }
                }
            }
            if (!s.target) {
                ComPtr<IDXGISurface> surf;
                s.swap->GetBuffer(0, IID_PPV_ARGS(&s.back));
                s.back.As(&surf);
                D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                if (surf) s.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &s.target);
            }
            if (!s.target) {
                Sleep(50);
                continue;
            }
            const float W = (float)s.bufW, H = (float)s.bufH;
            const float k = GetDpiForWindow(s.video) / 96.f;
            FitRect fit{ 0, 0, W, H };
            if (videoMode) {
                unsigned vw, vh;
                double par;
                if (videoSize(vw, vh, par)) fit = fitInside(W, H, vw, vh, par);
                // The engine keeps the aspect ratio inside dst and paints the bars with `border` itself.
                RECT dst = { 0, 0, (LONG)s.bufW, (LONG)s.bufH };
                MFARGB border = { 0, 0, 0, 255 };
                if (SUCCEEDED(e->TransferVideoFrame(s.back.Get(), nullptr, &dst, &border)) && newFrame) m_frames = m_frames + 1;
            }

            std::wstring sub, toast, glyph, title, detail;
            {
                std::lock_guard<std::mutex> g(s.state);
                if (subsOn && !s.cues.empty() && e) {
                    double t = pts >= 0 ? pts / 1e7 : e->GetCurrentTime();
                    sub = subtitleAt(s.cues, t);
                }
                if (GetTickCount64() < s.toastUntil) toast = s.toast;
                if (mode == ViewMode::Message) {
                    glyph = s.msgGlyph;
                    title = s.msgTitle;
                    detail = s.msgDetail;
                } else if (mode == ViewMode::Audio) {
                    title = s.audioTitle;
                    detail = s.audioDetail;
                    if (s.coverChanged) {
                        s.cover.Reset();
                        if (s.coverSrc) s.dc->CreateBitmapFromWicBitmap(s.coverSrc.Get(), nullptr, &s.cover);
                        s.coverChanged = false;
                    }
                }
            }
            s.shownSub = sub;
            s.shownToast = toast;

            ID2D1SolidColorBrush* br = s.brush.Get();
            // subtitle geometry; its outlined bitmap is rebuilt only when the text or size changes
            float subSize = 0, subMaxW = 0, subX = 0, subBottom = 0;
            if (!sub.empty()) {
                float fh = (float)(mode == ViewMode::Video ? fit.h : H);
                subSize = std::floor(std::clamp(fh * 0.055f, 14 * k, 64 * k));
                subMaxW = std::floor((float)(mode == ViewMode::Video ? fit.w : W) * 0.9f);
                subX = (float)(mode == ViewMode::Video ? fit.x : 0) + ((float)(mode == ViewMode::Video ? fit.w : W) - subMaxW) / 2;
                subBottom = (float)(mode == ViewMode::Video ? fit.y + fit.h : H) - subSize * 0.9f;
                if (!s.subBmp || sub != s.subText || subSize != s.subSize || subMaxW != s.subMaxW) {
                    s.subBmp.Reset();
                    s.subText = sub;
                    s.subSize = subSize;
                    s.subMaxW = subMaxW;
                    ComPtr<IDWriteTextLayout> l = layout(s.dw.Get(), sub, L"Segoe UI", subSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, subMaxW, DWRITE_TEXT_ALIGNMENT_CENTER);
                    float o = std::max(1.f, subSize / 14), pad = std::ceil(o) + 1;
                    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    UINT bw = (UINT)(subMaxW + 2 * pad), bh = (UINT)(std::ceil(textHeight(l.Get())) + 2 * pad);
                    if (l && SUCCEEDED(s.dc->CreateBitmap(D2D1::SizeU(bw, bh), nullptr, 0, bp, &s.subBmp))) {
                        s.dc->SetTarget(s.subBmp.Get());
                        s.dc->BeginDraw();
                        s.dc->Clear(D2D1::ColorF(0, 0, 0, 0));
                        br->SetColor(rgba(0x000000, 0.9f));
                        for (int dx = -1; dx <= 1; dx++)
                            for (int dy = -1; dy <= 1; dy++)
                                if (dx || dy) s.dc->DrawTextLayout(D2D1::Point2F(pad + dx * o, pad + dy * o), l.Get(), br);
                        br->SetColor(rgba(0xFFFFFF));
                        s.dc->DrawTextLayout(D2D1::Point2F(pad, pad), l.Get(), br);
                        s.dc->EndDraw();
                    }
                }
            }
            bool overlay = !videoMode || !sub.empty() || !toast.empty();
            HRESULT hr = S_OK;
            if (overlay) {
            s.dc->SetTarget(s.target.Get());
            s.dc->BeginDraw();
            if (!videoMode) s.dc->Clear(rgba(mode == ViewMode::Video ? 0x000000 : 0x141414));
            if (mode == ViewMode::Message || mode == ViewMode::Audio) {
                float boxW = std::min(W - 40 * k, 640 * k);
                float y;
                ComPtr<IDWriteTextLayout> lt = layout(s.dw.Get(), title, L"Segoe UI", 20 * k, DWRITE_FONT_WEIGHT_SEMI_BOLD, boxW, DWRITE_TEXT_ALIGNMENT_CENTER);
                ComPtr<IDWriteTextLayout> ld = layout(s.dw.Get(), detail, L"Segoe UI", 13.5f * k, DWRITE_FONT_WEIGHT_NORMAL, boxW, DWRITE_TEXT_ALIGNMENT_CENTER);
                float th = textHeight(lt.Get()), dh = detail.empty() ? 0 : textHeight(ld.Get());
                if (mode == ViewMode::Audio) {
                    float art = std::floor(std::min({ H - th - dh - 72 * k, W - 48 * k, 360 * k }));
                    if (art < 48 * k) art = 0;
                    float total = art + (art ? 20 * k : 0) + th + 6 * k + dh;
                    y = std::floor((H - total) / 2);
                    D2D1_RECT_F ar = D2D1::RectF(std::floor((W - art) / 2), y, std::floor((W - art) / 2) + art, y + art);
                    if (art) {
                        if (s.cover) {
                            D2D1_SIZE_F cs = s.cover->GetSize();
                            FitRect cf = fitInside(art, art, cs.width, cs.height);
                            D2D1_RECT_F r = D2D1::RectF(ar.left + (float)cf.x, ar.top + (float)cf.y, ar.left + (float)(cf.x + cf.w),
                                                        ar.top + (float)(cf.y + cf.h));
                            s.dc->DrawBitmap(s.cover.Get(), r, 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                        } else {
                            br->SetColor(rgba(0x262626));
                            s.dc->FillRoundedRectangle(D2D1::RoundedRect(ar, 10 * k, 10 * k), br);
                            ComPtr<IDWriteTextLayout> note = layout(s.dw.Get(), L"\xE8D6", iconFontName(), art * 0.4f, DWRITE_FONT_WEIGHT_NORMAL, art, DWRITE_TEXT_ALIGNMENT_CENTER);
                            br->SetColor(rgba(0xF43F5E));
                            if (note) s.dc->DrawTextLayout(D2D1::Point2F(ar.left, ar.top + (art - textHeight(note.Get())) / 2), note.Get(), br);
                        }
                        y += art + 20 * k;
                    }
                } else {
                    ComPtr<IDWriteTextLayout> lg = layout(s.dw.Get(), glyph, iconFontName(), 44 * k, DWRITE_FONT_WEIGHT_NORMAL, boxW, DWRITE_TEXT_ALIGNMENT_CENTER);
                    float gh = glyph.empty() ? 0 : textHeight(lg.Get());
                    float total = gh + (gh ? 14 * k : 0) + th + 6 * k + dh;
                    y = std::floor((H - total) / 2);
                    if (gh) {
                        br->SetColor(rgba(0xF43F5E));
                        s.dc->DrawTextLayout(D2D1::Point2F((W - boxW) / 2, y), lg.Get(), br);
                        y += gh + 14 * k;
                    }
                }
                br->SetColor(rgba(0xF2F2F2));
                if (lt) s.dc->DrawTextLayout(D2D1::Point2F((W - boxW) / 2, y), lt.Get(), br);
                y += th + 6 * k;
                br->SetColor(rgba(0xA3A3A3));
                if (ld && dh) s.dc->DrawTextLayout(D2D1::Point2F((W - boxW) / 2, y), ld.Get(), br);
            }
            if (!sub.empty() && s.subBmp) {
                // Size follows the picture height, like TV subtitles; the dark outline keeps it readable.
                D2D1_SIZE_F bs = s.subBmp->GetSize();
                float pad = std::ceil(std::max(1.f, subSize / 14)) + 1;
                float x = std::floor(subX - pad), y = std::floor(subBottom - (bs.height - 2 * pad) - pad);
                s.dc->DrawBitmap(s.subBmp.Get(), D2D1::RectF(x, y, x + bs.width, y + bs.height), 1.f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }
            if (!toast.empty()) {
                ComPtr<IDWriteTextLayout> l = layout(s.dw.Get(), toast, L"Segoe UI", 15 * k, DWRITE_FONT_WEIGHT_SEMI_BOLD, W, DWRITE_TEXT_ALIGNMENT_LEADING);
                if (l) {
                    DWRITE_TEXT_METRICS tm{};
                    l->GetMetrics(&tm);
                    D2D1_RECT_F r = D2D1::RectF(16 * k, 16 * k, 16 * k + tm.width + 24 * k, 16 * k + tm.height + 14 * k);
                    br->SetColor(rgba(0x000000, 0.65f));
                    s.dc->FillRoundedRectangle(D2D1::RoundedRect(r, 6 * k, 6 * k), br);
                    br->SetColor(rgba(0xFFFFFF));
                    s.dc->DrawTextLayout(D2D1::Point2F(r.left + 12 * k, r.top + 7 * k), l.Get(), br);
                }
            }
            hr = s.dc->EndDraw();
            s.dc->SetTarget(nullptr);
            }
            if (hr == D2DERR_RECREATE_TARGET) {
                s.target.Reset();
                s.subBmp.Reset();
            }
            std::wstring dump;
            {
                std::lock_guard<std::mutex> g(s.state);
                dump.swap(s.dumpPath);
            }
            if (!dump.empty()) saveBmp(s.dev.Get(), s.back.Get(), dump);
            s.swap->Present(0, 0);
            continue;
        }
        if (videoMode && !e->IsPaused()) {
            // Wake once per display refresh to pick up the next frame on time.
            LARGE_INTEGER t0, t1, f;
            QueryPerformanceCounter(&t0);
            HRESULT fl = DwmFlush();
            QueryPerformanceCounter(&t1);
            QueryPerformanceFrequency(&f);
            if (FAILED(fl) || (t1.QuadPart - t0.QuadPart) * 1000 < f.QuadPart) Sleep(4);   // no vsync to wait on
            if (WaitForSingleObject(s.wake, 0) == WAIT_OBJECT_0) s.dirty = true;
        } else {
            DWORD timeout = INFINITE;
            if (!s.shownToast.empty()) timeout = 50;
            if (!videoMode && haveCues && subsOn && e && !e->IsPaused()) timeout = 50;
            if (videoMode) timeout = 250;  // paused: seeks and frame steps wake us through events; this is a safety net
            WaitForSingleObject(s.wake, timeout);
        }
    }
}
