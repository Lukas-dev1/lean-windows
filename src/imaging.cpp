// Windows Imaging Component side: decoding, saving with edits, clipboard, metadata, thumbnails.
#include "app.h"

#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodecsdk.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)std::towlower(c);
    return s;
}
static std::wstring extOf(const std::wstring& path) {
    size_t dot = path.rfind(L'.'), slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return L"";
    return lower(path.substr(dot));
}

ComPtr<IWICImagingFactory> newWicFactory() {
    ComPtr<IWICImagingFactory> f;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    return f;
}

const Codecs& codecs() {
    static const Codecs c = [] {
        Codecs r;
        auto f = newWicFactory();
        ComPtr<IEnumUnknown> en;
        if (f && SUCCEEDED(f->CreateComponentEnumerator(WICDecoder, WICComponentEnumerateDefault, &en))) {
            ComPtr<IUnknown> u;
            ULONG got = 0;
            while (en->Next(1, &u, &got) == S_OK && got) {
                ComPtr<IWICBitmapDecoderInfo> di;
                if (SUCCEEDED(u.As(&di))) {
                    UINT len = 0;
                    di->GetFileExtensions(0, nullptr, &len);
                    std::wstring s(len, L'\0');
                    if (len && SUCCEEDED(di->GetFileExtensions(len, s.data(), &len))) {
                        s.resize(wcslen(s.c_str()));
                        size_t p = 0;
                        while (p < s.size()) {
                            size_t q = s.find(L',', p);
                            if (q == std::wstring::npos) q = s.size();
                            std::wstring e = lower(s.substr(p, q - p));
                            while (!e.empty() && e[0] == L' ') e.erase(0, 1);
                            if (e.size() > 1 && e[0] == L'.' && std::find(r.exts.begin(), r.exts.end(), e) == r.exts.end())
                                r.exts.push_back(e);
                            p = q + 1;
                        }
                    }
                }
                u.Reset();
            }
        }
        auto has = [&](const wchar_t* e) { return std::find(r.exts.begin(), r.exts.end(), e) != r.exts.end(); };
        r.heic = has(L".heic");
        r.avif = has(L".avif");
        r.webp = has(L".webp");
        r.raw = has(L".cr2") || has(L".nef") || has(L".arw") || has(L".dng");
        for (auto& e : r.exts) r.filterSpec += (r.filterSpec.empty() ? L"*" : L";*") + e;
        return r;
    }();
    return c;
}

bool readFile(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart < (1ll << 32);
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        size_t done = 0;
        while (ok && done < out.size()) {
            DWORD got = 0, want = (DWORD)std::min<size_t>(out.size() - done, 1 << 26);
            ok = ReadFile(h, out.data() + done, want, &got, nullptr) && got;
            done += got;
        }
    }
    CloseHandle(h);
    return ok;
}

static std::wstring formatName(const GUID& c) {
    struct {
        const GUID* g;
        const wchar_t* n;
    } names[] = { { &GUID_ContainerFormatJpeg, L"JPEG" }, { &GUID_ContainerFormatPng, L"PNG" }, { &GUID_ContainerFormatGif, L"GIF" },
                  { &GUID_ContainerFormatBmp, L"BMP" },   { &GUID_ContainerFormatTiff, L"TIFF" }, { &GUID_ContainerFormatIco, L"ICO" },
                  { &GUID_ContainerFormatWebp, L"WebP" }, { &GUID_ContainerFormatHeif, L"HEIF" }, { &GUID_ContainerFormatWmp, L"JPEG XR" },
                  { &GUID_ContainerFormatDds, L"DDS" },   { &GUID_ContainerFormatAdng, L"DNG" },  { &GUID_ContainerFormatRaw, L"Camera RAW" } };
    for (auto& n : names)
        if (*n.g == c) return n.n;
    return L"Picture";
}

static std::wstring errorText(HRESULT hr, const std::wstring& path) {
    std::wstring e = extOf(path);
    if (hr == WINCODEC_ERR_COMPONENTNOTFOUND) {
        if (e == L".heic" || e == L".heif" || e == L".hif")
            return L"Windows can't decode HEIC pictures on this PC yet.\nInstall “HEIF Image Extensions” (and “HEVC Video Extensions”) from the Microsoft Store.";
        if (e == L".avif") return L"Windows can't decode AVIF pictures on this PC yet.\nInstall “AV1 Video Extension” from the Microsoft Store.";
        if (e == L".webp") return L"Windows can't decode WebP pictures on this PC yet.\nInstall “WebP Image Extensions” from the Microsoft Store.";
        return L"Windows has no decoder for this kind of file.\nCamera RAW files need “Raw Image Extension” from the Microsoft Store.";
    }
    wchar_t buf[64];
    swprintf(buf, 64, L"\n(error 0x%08lX)", (unsigned long)hr);
    return std::wstring(L"This file couldn't be opened. It may be damaged, or it isn't a picture.") + buf;
}

static int readOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> q;
    if (FAILED(frame->GetMetadataQueryReader(&q))) return 1;
    for (const wchar_t* name : { L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}", L"System.Photo.Orientation" }) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(q->GetMetadataByName(name, &v))) {
            unsigned o = v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI4 ? v.ulVal : v.vt == VT_UI1 ? v.bVal : 0;
            PropVariantClear(&v);
            if (o >= 1 && o <= 8) return (int)o;
        }
    }
    return 1;
}

static bool supportsAlpha(IWICImagingFactory* f, const GUID& pf) {
    ComPtr<IWICComponentInfo> ci;
    ComPtr<IWICPixelFormatInfo2> pi;
    BOOL t = FALSE;
    if (SUCCEEDED(f->CreateComponentInfo(pf, &ci)) && SUCCEEDED(ci.As(&pi))) pi->SupportsTransparency(&t);
    return t != FALSE;
}

static HRESULT openDecoder(IWICImagingFactory* f, const std::vector<uint8_t>& bytes, ComPtr<IWICStream>& st, ComPtr<IWICBitmapDecoder>& dec) {
    HRESULT hr = f->CreateStream(&st);
    if (SUCCEEDED(hr)) hr = st->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size());
    if (SUCCEEDED(hr)) hr = f->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec);
    return hr;
}

static HRESULT firstFrame(IWICBitmapDecoder* dec, const GUID& container, ComPtr<IWICBitmapFrameDecode>& frame) {
    UINT n = 1, best = 0;
    dec->GetFrameCount(&n);
    if (container == GUID_ContainerFormatIco && n > 1) {  // largest icon size
        UINT bestArea = 0;
        for (UINT i = 0; i < n; i++) {
            ComPtr<IWICBitmapFrameDecode> fr;
            UINT w = 0, h = 0;
            if (SUCCEEDED(dec->GetFrame(i, &fr)) && SUCCEEDED(fr->GetSize(&w, &h)) && w * h > bestArea) bestArea = w * h, best = i;
        }
    }
    return dec->GetFrame(best, &frame);
}

static HRESULT copyOut(IWICBitmapSource* s, Pixels& out) {
    UINT w = 0, h = 0;
    HRESULT hr = s->GetSize(&w, &h);
    if (FAILED(hr)) return hr;
    out.w = (int)w, out.h = (int)h;
    out.px.resize((size_t)w * h * 4);
    return s->CopyPixels(nullptr, w * 4, (UINT)out.px.size(), out.px.data());
}

static ComPtr<IWICBitmapSource> toFormat(IWICImagingFactory* f, IWICBitmapSource* s, const GUID& pf) {
    WICPixelFormatGUID cur;
    s->GetPixelFormat(&cur);
    if (cur == pf) return s;
    ComPtr<IWICFormatConverter> c;
    if (FAILED(f->CreateFormatConverter(&c)) || FAILED(c->Initialize(s, pf, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return nullptr;
    return c;
}

// Converts an embedded colour profile to sRGB. Returns the source unchanged when there is none.
static ComPtr<IWICBitmapSource> withProfile(IWICImagingFactory* f, IWICBitmapFrameDecode* frame, IWICBitmapSource* src, bool alpha, bool& applied) {
    applied = false;
    UINT n = 0;
    if (!frame || FAILED(frame->GetColorContexts(0, nullptr, &n)) || !n) return src;
    std::vector<ComPtr<IWICColorContext>> ctx(n);
    std::vector<IWICColorContext*> raw(n);
    for (UINT i = 0; i < n; i++) f->CreateColorContext(&ctx[i]), raw[i] = ctx[i].Get();
    WICColorContextType t{};
    UINT cs = 0;
    if (FAILED(frame->GetColorContexts(n, raw.data(), &n)) || FAILED(ctx[0]->GetType(&t)) ||
        (t == WICColorContextExifColorSpace && SUCCEEDED(ctx[0]->GetExifColorSpace(&cs)) && cs == 1))
        return src;
    ComPtr<IWICColorContext> srgb;
    ComPtr<IWICColorTransform> ct;
    if (FAILED(f->CreateColorContext(&srgb)) || FAILED(srgb->InitializeFromExifColorSpace(1)) || FAILED(f->CreateColorTransformer(&ct)) ||
        FAILED(ct->Initialize(src, ctx[0].Get(), srgb.Get(), alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR)))
        return src;
    applied = true;
    return ct;
}

// Scales (and colour-converts) src to tw x th and copies it out as premultiplied BGRA.
static HRESULT finish(IWICImagingFactory* f, IWICBitmapFrameDecode* frame, ComPtr<IWICBitmapSource> src, UINT tw, UINT th, bool alpha,
                      bool& profile, Pixels& out) {
    UINT w = 0, h = 0;
    src->GetSize(&w, &h);
    if (tw != w || th != h) {
        ComPtr<IWICBitmapScaler> sc;
        HRESULT hr = f->CreateBitmapScaler(&sc);
        if (SUCCEEDED(hr)) hr = sc->Initialize(src.Get(), tw, th, WICBitmapInterpolationModeHighQualityCubic);
        if (FAILED(hr)) return hr;
        src = sc;
    }
    auto colour = withProfile(f, frame, src.Get(), alpha, profile);  // after scaling: fewer pixels to convert
    auto conv = toFormat(f, colour.Get(), GUID_WICPixelFormat32bppPBGRA);
    HRESULT hr = conv ? copyOut(conv.Get(), out) : E_FAIL;
    if (FAILED(hr) && profile) {  // a profile Windows can't apply: show the picture unconverted
        profile = false;
        conv = toFormat(f, src.Get(), GUID_WICPixelFormat32bppPBGRA);
        hr = conv ? copyOut(conv.Get(), out) : E_FAIL;
    }
    return hr;
}

std::wstring decodeImage(IWICImagingFactory* f, const std::vector<uint8_t>& bytes, const std::wstring& path, int maxW, int maxH,
                         ImageInfo& info, Pixels& out) {
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapDecoder> dec;
    HRESULT hr = openDecoder(f, bytes, st, dec);
    if (FAILED(hr)) return errorText(hr, path);
    dec->GetContainerFormat(&info.container);
    dec->GetFrameCount(&info.frames);
    info.format = formatName(info.container);

    ComPtr<IWICBitmapSource> src;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (info.container == GUID_ContainerFormatGif) {  // compose frame 0 onto the logical screen
        GifAnim a;
        if (!a.open(f, std::vector<uint8_t>(bytes)) || a.step(f) < 0) return errorText(E_FAIL, path);
        info.W = a.canvas.w, info.H = a.canvas.h, info.alpha = true, info.animated = a.count > 1;
        ComPtr<IWICBitmap> bmp;
        hr = f->CreateBitmapFromMemory(info.W, info.H, GUID_WICPixelFormat32bppPBGRA, info.W * 4, info.W * info.H * 4,
                                       (BYTE*)a.canvas.px.data(), &bmp);
        if (FAILED(hr)) return errorText(hr, path);
        src = bmp;
    } else {
        hr = firstFrame(dec.Get(), info.container, frame);
        if (FAILED(hr)) return errorText(hr, path);
        UINT w = 0, h = 0;
        frame->GetSize(&w, &h);
        info.W = (int)w, info.H = (int)h;
        info.exif = readOrientation(frame.Get());
        info.animated = info.container == GUID_ContainerFormatWebp && info.frames > 1;
        WICPixelFormatGUID pf;
        frame->GetPixelFormat(&pf);
        info.alpha = supportsAlpha(f, pf);
        src = frame;
    }
    double s = 1;
    if (maxW > 0 && maxH > 0) {
        int bw = maxW, bh = maxH;
        if (orientSwaps(orientFromExif(info.exif))) std::swap(bw, bh);
        s = std::min(1.0, std::min((double)bw / info.W, (double)bh / info.H));
    }
    UINT tw = std::max(1u, (UINT)std::lround(info.W * s)), th = std::max(1u, (UINT)std::lround(info.H * s));
    hr = finish(f, frame.Get(), src, tw, th, info.alpha, info.profile, out);
    return SUCCEEDED(hr) ? L"" : errorText(hr, path);
}

std::wstring decodeRegion(IWICImagingFactory* f, const std::vector<uint8_t>& bytes, const std::wstring& path, int x, int y, int w, int h,
                          double scale, Pixels& out) {
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    GUID c{};
    HRESULT hr = openDecoder(f, bytes, st, dec);
    if (SUCCEEDED(hr)) hr = dec->GetContainerFormat(&c);
    if (SUCCEEDED(hr)) hr = firstFrame(dec.Get(), c, frame);
    ComPtr<IWICBitmapClipper> clip;
    WICRect r{ x, y, w, h };
    if (SUCCEEDED(hr)) hr = f->CreateBitmapClipper(&clip);
    if (SUCCEEDED(hr)) hr = clip->Initialize(frame.Get(), &r);
    if (FAILED(hr)) return errorText(hr, path);
    WICPixelFormatGUID pf;
    frame->GetPixelFormat(&pf);
    bool profile = false;
    UINT tw = std::max(1u, (UINT)std::lround(w * scale)), th = std::max(1u, (UINT)std::lround(h * scale));
    hr = finish(f, frame.Get(), clip, tw, th, supportsAlpha(f, pf), profile, out);
    return SUCCEEDED(hr) ? L"" : errorText(hr, path);
}
// ---- GIF animation ------------------------------------------------------------------------
static unsigned queryUInt(IWICMetadataQueryReader* q, const wchar_t* name, unsigned def) {
    PROPVARIANT v;
    PropVariantInit(&v);
    if (!q || FAILED(q->GetMetadataByName(name, &v))) return def;
    unsigned r = v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI1 ? v.bVal : v.vt == VT_UI4 ? v.ulVal : def;
    PropVariantClear(&v);
    return r;
}

bool GifAnim::open(IWICImagingFactory* f, std::vector<uint8_t>&& fileBytes) {
    bytes = std::move(fileBytes);
    if (FAILED(openDecoder(f, bytes, stream, dec)) || FAILED(dec->GetFrameCount(&count)) || !count) return false;
    GUID c{};
    dec->GetContainerFormat(&c);
    webp = c == GUID_ContainerFormatWebp;
    ComPtr<IWICMetadataQueryReader> q;
    if (!webp) dec->GetMetadataQueryReader(&q);
    int w = (int)queryUInt(q.Get(), L"/logscrdesc/Width", 0), h = (int)queryUInt(q.Get(), L"/logscrdesc/Height", 0);
    if (w <= 0 || h <= 0) {
        ComPtr<IWICBitmapFrameDecode> fr;
        UINT fw = 0, fh = 0;
        if (FAILED(dec->GetFrame(0, &fr)) || FAILED(fr->GetSize(&fw, &fh))) return false;
        w = (int)fw, h = (int)fh;
    }
    if ((long long)w * h > (1ll << 26)) return false;
    gifReset(canvas, w, h);
    next = 0;
    return true;
}

int GifAnim::step(IWICImagingFactory* f) {
    if (!dec || !count) return -1;
    if (next == 0) gifReset(canvas, canvas.w, canvas.h);
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(dec->GetFrame(next, &fr))) return -1;
    ComPtr<IWICMetadataQueryReader> q;
    fr->GetMetadataQueryReader(&q);
    UINT fw = 0, fh = 0;
    fr->GetSize(&fw, &fh);
    int x = (int)queryUInt(q.Get(), L"/imgdesc/Left", 0), y = (int)queryUInt(q.Get(), L"/imgdesc/Top", 0);
    int delay = (int)queryUInt(q.Get(), L"/grctlext/Delay", 10), disposal = (int)queryUInt(q.Get(), L"/grctlext/Disposal", 0);
    if (webp) {  // whole frames: replace the canvas
        int ms = (int)queryUInt(q.Get(), L"/ANMF/FrameDuration", 100);
        delay = ms > 10 ? (ms + 5) / 10 : 10;
        disposal = 1;
        gifReset(canvas, canvas.w, canvas.h);
    }
    auto conv = toFormat(f, fr.Get(), GUID_WICPixelFormat32bppPBGRA);
    std::vector<uint32_t> px((size_t)fw * fh);
    if (!conv || FAILED(conv->CopyPixels(nullptr, fw * 4, (UINT)px.size() * 4, (BYTE*)px.data()))) return -1;
    gifDraw(canvas, px.data(), x, y, (int)fw, (int)fh, disposal);
    next = (next + 1) % count;
    return gifDelayMs(delay);
}

// ---- saving ----------------------------------------------------------------------------------
static GUID containerForPath(const std::wstring& path) {
    std::wstring e = extOf(path);
    if (e == L".jpg" || e == L".jpeg" || e == L".jpe" || e == L".jfif") return GUID_ContainerFormatJpeg;
    if (e == L".png") return GUID_ContainerFormatPng;
    if (e == L".bmp" || e == L".dib") return GUID_ContainerFormatBmp;
    if (e == L".tif" || e == L".tiff") return GUID_ContainerFormatTiff;
    if (e == L".gif") return GUID_ContainerFormatGif;
    if (e == L".jxr" || e == L".wdp") return GUID_ContainerFormatWmp;
    if (e == L".heic" || e == L".heif") return GUID_ContainerFormatHeif;
    return GUID_NULL;
}

bool canEncode(const std::wstring& path) {
    GUID c = containerForPath(path);
    if (c == GUID_NULL) return false;
    auto f = newWicFactory();
    ComPtr<IWICBitmapEncoder> enc;
    return f && SUCCEEDED(f->CreateEncoder(c, nullptr, &enc));
}

static bool writeAtomic(const std::wstring& dst, const std::wstring& tmp) {
    for (int i = 0; i < 10; i++) {
        if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        Sleep(60);  // a thumbnailer or virus scanner may hold the old file for a moment
    }
    DeleteFileW(tmp.c_str());
    return false;
}

// Builds the edited image. Returns the source, its colour contexts and whether it can carry alpha.
struct Built {
    ComPtr<IWICBitmapSource> src;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;  // null for GIF (composed frame)
    ComPtr<IWICStream> stream;
    GUID container{};
    int exif = 1;
    bool alpha = false;
};

static HRESULT materialize(IWICImagingFactory* f, ComPtr<IWICBitmapSource>& s) {
    ComPtr<IWICBitmap> b;
    HRESULT hr = f->CreateBitmapFromSource(s.Get(), WICBitmapCacheOnLoad, &b);
    if (SUCCEEDED(hr)) s = b;
    return hr;
}

static HRESULT buildEdited(IWICImagingFactory* f, const std::vector<uint8_t>& bytes, const Edit& e, bool flatten, Built& b) {
    HRESULT hr = openDecoder(f, bytes, b.stream, b.dec);
    if (FAILED(hr)) return hr;
    b.dec->GetContainerFormat(&b.container);
    if (b.container == GUID_ContainerFormatGif) {
        ImageInfo info;
        Pixels px;
        if (!decodeImage(f, bytes, L"", 0, 0, info, px).empty()) return E_FAIL;
        ComPtr<IWICBitmap> bmp;
        hr = f->CreateBitmapFromMemory(px.w, px.h, GUID_WICPixelFormat32bppPBGRA, px.w * 4, (UINT)px.px.size(), px.px.data(), &bmp);
        if (FAILED(hr)) return hr;
        b.src = bmp;
        b.alpha = true;
    } else {
        hr = firstFrame(b.dec.Get(), b.container, b.frame);
        if (FAILED(hr)) return hr;
        b.exif = readOrientation(b.frame.Get());
        WICPixelFormatGUID pf;
        b.frame->GetPixelFormat(&pf);
        b.alpha = supportsAlpha(f, pf);
        b.src = b.frame;
    }
    if (e.crop) {
        ComPtr<IWICBitmapClipper> c;
        WICRect r{ e.cx0, e.cy0, e.cx1 - e.cx0, e.cy1 - e.cy0 };
        hr = f->CreateBitmapClipper(&c);
        if (SUCCEEDED(hr)) hr = c->Initialize(b.src.Get(), &r);
        if (FAILED(hr)) return hr;
        b.src = c;
    }
    Orient E = orientThen(orientFromExif(b.exif), e.user);
    WICBitmapTransformOptions steps[2] = { E.flip ? WICBitmapTransformFlipHorizontal : WICBitmapTransformRotate0,
                                           (WICBitmapTransformOptions)(E.rot & 3) };  // Rotate90 == 1 ... Rotate270 == 3
    for (auto opt : steps) {
        if (opt == WICBitmapTransformRotate0) continue;
        ComPtr<IWICBitmapFlipRotator> fr;
        if (FAILED(hr = materialize(f, b.src)) || FAILED(hr = f->CreateBitmapFlipRotator(&fr)) || FAILED(hr = fr->Initialize(b.src.Get(), opt)))
            return hr;
        b.src = fr;
    }
    if (e.rw > 0 && e.rh > 0) {
        ComPtr<IWICBitmapScaler> sc;
        hr = f->CreateBitmapScaler(&sc);
        if (SUCCEEDED(hr)) hr = sc->Initialize(b.src.Get(), (UINT)e.rw, (UINT)e.rh, WICBitmapInterpolationModeHighQualityCubic);
        if (FAILED(hr)) return hr;
        b.src = sc;
    }
    if (e.adjusted() || (flatten && b.alpha)) {
        auto c = toFormat(f, b.src.Get(), GUID_WICPixelFormat32bppBGRA);
        if (!c) return E_FAIL;
        ComPtr<IWICBitmap> bmp;
        hr = f->CreateBitmapFromSource(c.Get(), WICBitmapCacheOnLoad, &bmp);
        if (FAILED(hr)) return hr;
        UINT w = 0, h = 0;
        bmp->GetSize(&w, &h);
        WICRect all{ 0, 0, (INT)w, (INT)h };
        ComPtr<IWICBitmapLock> lock;
        hr = bmp->Lock(&all, WICBitmapLockRead | WICBitmapLockWrite, &lock);
        if (FAILED(hr)) return hr;
        UINT stride = 0, size = 0;
        BYTE* p = nullptr;
        lock->GetStride(&stride);
        lock->GetDataPointer(&size, &p);
        float m[5][4];
        adjustMatrix(e.bright, e.contrast, e.sat, m);
        for (UINT y = 0; y < h; y++) {
            BYTE* row = p + (size_t)y * stride;
            if (e.adjusted()) applyMatrixBGRA(row, w, m);
            if (flatten && b.alpha)
                for (UINT x = 0; x < w; x++) {
                    BYTE* q = row + x * 4;
                    unsigned a = q[3];
                    for (int k = 0; k < 3; k++) q[k] = (BYTE)((q[k] * a + 255 * (255 - a) + 127) / 255);  // over white
                    q[3] = 255;
                }
        }
        lock.Reset();
        b.src = bmp;
    }
    return S_OK;
}

static HRESULT encodeTo(IWICImagingFactory* f, IStream* out, const GUID& container, Built& b, bool copyMeta) {
    ComPtr<IWICBitmapEncoder> enc;
    HRESULT hr = f->CreateEncoder(container, nullptr, &enc);
    if (SUCCEEDED(hr)) hr = enc->Initialize(out, WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> fe;
    ComPtr<IPropertyBag2> props;
    if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&fe, &props);
    if (FAILED(hr)) return hr;
    if (container == GUID_ContainerFormatJpeg && props) {
        PROPBAG2 opt{};
        opt.pstrName = (LPOLESTR)L"ImageQuality";
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = 0.92f;
        props->Write(1, &opt, &v);
    }
    hr = fe->Initialize(props.Get());
    UINT w = 0, h = 0;
    if (SUCCEEDED(hr)) hr = b.src->GetSize(&w, &h);
    if (SUCCEEDED(hr)) hr = fe->SetSize(w, h);
    if (FAILED(hr)) return hr;

    if (b.frame) {
        bool same = false;
        GUID srcC = b.container;
        same = srcC == container;
        if (copyMeta && same) {
            ComPtr<IWICMetadataBlockReader> br;
            ComPtr<IWICMetadataBlockWriter> bw;
            if (SUCCEEDED(b.frame.As(&br)) && SUCCEEDED(fe.As(&bw))) bw->InitializeFromBlockReader(br.Get());
            if (b.exif != 1) {  // the pixels are now upright
                ComPtr<IWICMetadataQueryWriter> qw;
                if (SUCCEEDED(fe->GetMetadataQueryWriter(&qw))) {
                    PROPVARIANT v;
                    PropVariantInit(&v);
                    v.vt = VT_UI2;
                    v.uiVal = 1;
                    qw->SetMetadataByName(container == GUID_ContainerFormatJpeg ? L"/app1/ifd/{ushort=274}" : L"/ifd/{ushort=274}", &v);
                }
            }
        }
        UINT n = 0;
        if (SUCCEEDED(b.frame->GetColorContexts(0, nullptr, &n)) && n) {
            std::vector<ComPtr<IWICColorContext>> ctx(n);
            std::vector<IWICColorContext*> raw(n);
            for (UINT i = 0; i < n; i++) f->CreateColorContext(&ctx[i]), raw[i] = ctx[i].Get();
            if (SUCCEEDED(b.frame->GetColorContexts(n, raw.data(), &n)) && !(copyMeta && same)) fe->SetColorContexts(n, raw.data());
        }
    }

    WICPixelFormatGUID have, want;
    b.src->GetPixelFormat(&have);
    want = have;
    hr = fe->SetPixelFormat(&want);
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapSource> s = b.src;
    if (want != have) {
        ComPtr<IWICFormatConverter> c;
        hr = f->CreateFormatConverter(&c);
        if (FAILED(hr)) return hr;
        if (want == GUID_WICPixelFormat8bppIndexed) {
            ComPtr<IWICPalette> pal;
            hr = f->CreatePalette(&pal);
            if (SUCCEEDED(hr)) hr = pal->InitializeFromBitmap(b.src.Get(), 256, b.alpha);
            if (SUCCEEDED(hr)) hr = c->Initialize(b.src.Get(), want, WICBitmapDitherTypeErrorDiffusion, pal.Get(), 0, WICBitmapPaletteTypeCustom);
            if (SUCCEEDED(hr)) hr = fe->SetPalette(pal.Get());
        } else {
            hr = c->Initialize(b.src.Get(), want, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
        }
        if (FAILED(hr)) return hr;
        s = c;
    }
    hr = fe->WriteSource(s.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = fe->Commit();
    if (SUCCEEDED(hr)) hr = enc->Commit();
    return hr;
}

std::wstring saveImage(const std::wstring& src, const std::wstring& dst, const Edit& e) {
    GUID dstC = containerForPath(dst);
    if (dstC == GUID_NULL) return L"Bildvy can't save this file type. Choose JPEG, PNG, BMP, TIFF or GIF.";
    std::vector<uint8_t> bytes;
    if (!readFile(src, bytes)) return L"The original file couldn't be read.";
    auto f = newWicFactory();
    if (!f) return L"Windows Imaging Component is unavailable.";
    std::wstring tmp = dst + L".bildvy-tmp";

    // Lossless path: a rotated or flipped JPEG only needs a new EXIF orientation.
    if (dstC == GUID_ContainerFormatJpeg && !e.pixels()) {
        ComPtr<IWICStream> st;
        ComPtr<IWICBitmapDecoder> dec;
        GUID c{};
        if (SUCCEEDED(openDecoder(f.Get(), bytes, st, dec)) && SUCCEEDED(dec->GetContainerFormat(&c)) && c == GUID_ContainerFormatJpeg) {
            ComPtr<IWICBitmapFrameDecode> fr;
            int exif = SUCCEEDED(dec->GetFrame(0, &fr)) ? readOrientation(fr.Get()) : 1;
            fr.Reset(), dec.Reset(), st.Reset();
            std::vector<uint8_t> out = bytes;
            if (jpegSetOrientation(out, orientToExif(orientThen(orientFromExif(exif), e.user)))) {
                HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h == INVALID_HANDLE_VALUE) return L"Bildvy couldn't write to that folder.";
                DWORD wrote = 0;
                bool ok = WriteFile(h, out.data(), (DWORD)out.size(), &wrote, nullptr) && wrote == out.size() && FlushFileBuffers(h);
                CloseHandle(h);
                if (!ok) {
                    DeleteFileW(tmp.c_str());
                    return L"The file couldn't be written. Is the disk full?";
                }
                return writeAtomic(dst, tmp) ? L"" : L"The file is in use by another program, so it couldn't be replaced.";
            }
        }
    }

    Built b;
    HRESULT hr = buildEdited(f.Get(), bytes, e, dstC == GUID_ContainerFormatJpeg, b);
    if (FAILED(hr)) return L"The picture couldn't be prepared for saving.";
    ComPtr<IWICStream> out;
    hr = f->CreateStream(&out);
    if (SUCCEEDED(hr)) hr = out->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) return L"Bildvy couldn't write to that folder.";
    hr = encodeTo(f.Get(), out.Get(), dstC, b, true);
    out.Reset();
    b = {};
    if (FAILED(hr)) {
        DeleteFileW(tmp.c_str());
        wchar_t buf[96];
        swprintf(buf, 96, L"The picture couldn't be encoded in that format (error 0x%08lX).", (unsigned long)hr);
        return buf;
    }
    return writeAtomic(dst, tmp) ? L"" : L"The file is in use by another program, so it couldn't be replaced.";
}

// ---- clipboard ---------------------------------------------------------------------------------
std::wstring copyToClipboard(HWND owner, const std::wstring& path, const Edit& e) {
    std::vector<uint8_t> bytes;
    if (!readFile(path, bytes)) return L"The file couldn't be read.";
    auto f = newWicFactory();
    Built b;
    if (!f || FAILED(buildEdited(f.Get(), bytes, e, false, b))) return L"The picture couldn't be copied.";
    auto bgra = toFormat(f.Get(), b.src.Get(), GUID_WICPixelFormat32bppBGRA);
    Pixels px;
    if (!bgra || FAILED(copyOut(bgra.Get(), px))) return L"The picture couldn't be copied.";

    // CF_DIBV5, bottom-up with straight alpha.
    size_t img = px.px.size();
    HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + img);
    if (!dib) return L"Not enough memory to copy the picture.";
    auto* hdr = (BITMAPV5HEADER*)GlobalLock(dib);
    *hdr = {};
    hdr->bV5Size = sizeof(BITMAPV5HEADER);
    hdr->bV5Width = px.w;
    hdr->bV5Height = px.h;
    hdr->bV5Planes = 1;
    hdr->bV5BitCount = 32;
    hdr->bV5Compression = BI_BITFIELDS;
    hdr->bV5SizeImage = (DWORD)img;
    hdr->bV5RedMask = 0x00FF0000, hdr->bV5GreenMask = 0x0000FF00, hdr->bV5BlueMask = 0x000000FF, hdr->bV5AlphaMask = 0xFF000000;
    hdr->bV5CSType = LCS_sRGB;
    hdr->bV5Intent = LCS_GM_IMAGES;
    BYTE* dstp = (BYTE*)(hdr + 1);
    for (int y = 0; y < px.h; y++) memcpy(dstp + (size_t)(px.h - 1 - y) * px.w * 4, px.px.data() + (size_t)y * px.w * 4, (size_t)px.w * 4);
    GlobalUnlock(dib);

    // PNG keeps transparency for Office, browsers and most editors.
    HGLOBAL png = nullptr;
    ComPtr<IStream> ms;
    if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, FALSE, &ms))) {
        Built pb;
        ComPtr<IWICBitmap> bmp;
        if (SUCCEEDED(f->CreateBitmapFromMemory(px.w, px.h, GUID_WICPixelFormat32bppBGRA, px.w * 4, (UINT)img, px.px.data(), &bmp))) {
            pb.src = bmp;
            pb.alpha = true;
            if (SUCCEEDED(encodeTo(f.Get(), ms.Get(), GUID_ContainerFormatPng, pb, false))) GetHGlobalFromStream(ms.Get(), &png);
        }
    }
    if (!OpenClipboard(owner)) {
        GlobalFree(dib);
        if (png) GlobalFree(png);
        return L"The clipboard is busy. Try again.";
    }
    EmptyClipboard();
    SetClipboardData(CF_DIBV5, dib);
    if (png) SetClipboardData(RegisterClipboardFormatW(L"PNG"), png);
    CloseClipboard();
    return L"";
}

// ---- information panel ---------------------------------------------------------------------------
static std::wstring propText(IPropertyStore* ps, REFPROPERTYKEY key) {
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring r;
    if (SUCCEEDED(ps->GetValue(key, &v)) && v.vt != VT_EMPTY) {
        PWSTR s = nullptr;
        if (SUCCEEDED(PSFormatForDisplayAlloc(key, v, PDFF_DEFAULT, &s)) && s) {
            r = s;
            CoTaskMemFree(s);
        }
    }
    PropVariantClear(&v);
    while (!r.empty() && (r.back() == L' ' || r.back() == 0)) r.pop_back();
    // Strip the invisible direction marks some property formatters insert.
    std::erase_if(r, [](wchar_t c) { return c == 0x200E || c == 0x200F || c == 0x202A || c == 0x202C; });
    return r;
}

static bool gpsValue(IPropertyStore* ps, REFPROPERTYKEY dms, REFPROPERTYKEY ref, double& out) {
    PROPVARIANT v, r;
    PropVariantInit(&v);
    PropVariantInit(&r);
    bool ok = false;
    if (SUCCEEDED(ps->GetValue(dms, &v)) && v.vt == (VT_VECTOR | VT_R8) && v.cadbl.cElems == 3) {
        wchar_t refc = L'N';
        if (SUCCEEDED(ps->GetValue(ref, &r)) && r.vt == VT_LPWSTR && r.pwszVal) refc = r.pwszVal[0];
        out = dmsToDecimal(v.cadbl.pElems[0], v.cadbl.pElems[1], v.cadbl.pElems[2], refc);
        ok = true;
    }
    PropVariantClear(&v);
    PropVariantClear(&r);
    return ok;
}

std::vector<InfoRow> readInfo(const std::wstring& path, const ImageInfo& info) {
    std::vector<InfoRow> rows;
    size_t slash = path.find_last_of(L"\\/");
    rows.push_back({ L"File name", path.substr(slash + 1) });
    rows.push_back({ L"Folder", slash == std::wstring::npos ? L"" : path.substr(0, slash) });
    ComPtr<IPropertyStore> ps;
    SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&ps));
    if (ps) {
        auto taken = propText(ps.Get(), PKEY_Photo_DateTaken);
        if (!taken.empty()) rows.push_back({ L"Date taken", taken });
    }
    bool sw = orientSwaps(orientFromExif(info.exif));
    int w = sw ? info.H : info.W, h = sw ? info.W : info.H;
    wchar_t dec[4] = L".";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, dec, 4);
    wchar_t buf[128];
    swprintf(buf, 128, L"%d \x00D7 %d  (%.1f MP)", w, h, w * (double)h / 1e6);
    std::wstring dims = buf;
    for (auto& c : dims)
        if (c == L'.') c = dec[0];
    rows.push_back({ L"Dimensions", dims });
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        rows.push_back({ L"File size", formatBytes(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow, dec[0]) });
    std::wstring type = info.format;
    if (info.animated) {
        swprintf(buf, 128, L", animated, %u frames", info.frames);
        type += buf;
    }
    rows.push_back({ L"Type", type });
    if (info.profile) rows.push_back({ L"Colour", L"Embedded profile, shown as sRGB" });
    if (!ps) return rows;
    auto make = propText(ps.Get(), PKEY_Photo_CameraManufacturer), model = propText(ps.Get(), PKEY_Photo_CameraModel);
    if (!model.empty() && !make.empty() && _wcsnicmp(model.c_str(), make.c_str(), std::min<size_t>(make.size(), 5)) == 0) make.clear();
    std::wstring cam = make.empty() ? model : model.empty() ? make : make + L" " + model;
    if (!cam.empty()) rows.push_back({ L"Camera", cam });
    auto lens = propText(ps.Get(), PKEY_Photo_LensModel);
    if (!lens.empty()) rows.push_back({ L"Lens", lens });
    std::wstring expo;
    for (auto* k : { &PKEY_Photo_FNumber, &PKEY_Photo_ExposureTime, &PKEY_Photo_ISOSpeed, &PKEY_Photo_FocalLength }) {
        auto t = propText(ps.Get(), *k);
        if (t.empty()) continue;
        if (k == &PKEY_Photo_ISOSpeed && t.find(L"ISO") == std::wstring::npos) t = L"ISO " + t;
        expo += (expo.empty() ? L"" : L"  \x00B7  ") + t;
    }
    if (!expo.empty()) rows.push_back({ L"Exposure", expo });
    double lat = 0, lon = 0;
    if (gpsValue(ps.Get(), PKEY_GPS_Latitude, PKEY_GPS_LatitudeRef, lat) && gpsValue(ps.Get(), PKEY_GPS_Longitude, PKEY_GPS_LongitudeRef, lon))
        rows.push_back({ L"Location", formatCoordinate(lat, true) + L"   " + formatCoordinate(lon, false) });
    auto mod = propText(ps.Get(), PKEY_DateModified);
    if (!mod.empty()) rows.push_back({ L"Modified", mod });
    return rows;
}

// ---- thumbnails ---------------------------------------------------------------------------------
// Decoded with WIC rather than the shell's thumbnail cache: that machinery costs ~17 MB of memory.
bool makeThumbnail(IWICImagingFactory* f, const std::wstring& path, int size, Pixels& out) {
    std::vector<uint8_t> bytes;
    ImageInfo info;
    if (!readFile(path, bytes) || !decodeImage(f, bytes, path, size, size, info, out).empty()) return false;
    Orient o = orientFromExif(info.exif);
    if (o == Orient{}) return true;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(f->CreateBitmapFromMemory(out.w, out.h, GUID_WICPixelFormat32bppPBGRA, out.w * 4, (UINT)out.px.size(), out.px.data(), &bmp))) return false;
    ComPtr<IWICBitmapSource> s = bmp;
    WICBitmapTransformOptions steps[2] = { o.flip ? WICBitmapTransformFlipHorizontal : WICBitmapTransformRotate0, (WICBitmapTransformOptions)(o.rot & 3) };
    for (auto opt : steps) {
        if (opt == WICBitmapTransformRotate0) continue;
        ComPtr<IWICBitmapFlipRotator> fr;
        if (FAILED(materialize(f, s)) || FAILED(f->CreateBitmapFlipRotator(&fr)) || FAILED(fr->Initialize(s.Get(), opt))) return false;
        s = fr;
    }
    Pixels r;
    if (FAILED(copyOut(s.Get(), r))) return false;
    out = std::move(r);
    return true;
}