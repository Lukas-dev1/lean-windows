// image.cpp - picture conversions through the Windows Imaging Component and GDI.
#include "doc.h"
#include <windows.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <algorithm>
#include <vector>

#pragma comment(lib, "windowscodecs")
#pragma comment(lib, "ole32")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "gdi32")

template <class T> struct Com {
    T *p = nullptr;
    ~Com() { if (p) p->Release(); }
    T **operator&() { return &p; }
    T *operator->() { return p; }
    operator T *() { return p; }
};

static IWICImagingFactory *factory() {
    static IWICImagingFactory *f = [] {
        IWICImagingFactory *x = nullptr;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&x));
        return x;
    }();
    return f;
}

static bool decodeFrame(const std::string &in, Com<IWICBitmapDecoder> &dec, Com<IWICBitmapFrameDecode> &frame) {
    IWICImagingFactory *f = factory();
    if (!f || in.empty()) return false;
    Com<IStream> s;
    s.p = SHCreateMemStream((const BYTE *)in.data(), (UINT)in.size());
    if (!s.p) return false;
    if (FAILED(f->CreateDecoderFromStream(s, nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    return SUCCEEDED(dec->GetFrame(0, &frame));
}

bool imageSize(const std::string &data, int &w, int &h) {
    Com<IWICBitmapDecoder> dec;
    Com<IWICBitmapFrameDecode> frame;
    UINT x = 0, y = 0;
    if (!decodeFrame(data, dec, frame) || FAILED(frame->GetSize(&x, &y))) return false;
    w = (int)x;
    h = (int)y;
    return true;
}

bool toPng(const std::string &in, std::string &png, int &w, int &h) {
    IWICImagingFactory *f = factory();
    Com<IWICBitmapDecoder> dec;
    Com<IWICBitmapFrameDecode> frame;
    if (!decodeFrame(in, dec, frame)) return false;
    UINT x = 0, y = 0;
    frame->GetSize(&x, &y);
    Com<IWICFormatConverter> conv;
    if (FAILED(f->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    Com<IStream> out;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &out))) return false;
    Com<IWICBitmapEncoder> enc;
    Com<IWICBitmapFrameEncode> fe;
    Com<IPropertyBag2> props;
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(out, WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&fe, &props)) || FAILED(fe->Initialize(props)) || FAILED(fe->SetSize(x, y)) ||
        FAILED(fe->SetPixelFormat(&pf)) || FAILED(fe->WriteSource(conv, nullptr)) || FAILED(fe->Commit()) || FAILED(enc->Commit()))
        return false;
    STATSTG stat{};
    out->Stat(&stat, STATFLAG_NONAME);
    LARGE_INTEGER zero{};
    out->Seek(zero, STREAM_SEEK_SET, nullptr);
    png.resize((size_t)stat.cbSize.QuadPart);
    ULONG got = 0;
    if (!png.empty()) out->Read(&png[0], (ULONG)png.size(), &got);
    png.resize(got);
    w = (int)x;
    h = (int)y;
    return got > 0;
}

// RTF \dibitmap data is a packed DIB; add a file header so WIC can read it.
bool dibToPng(const std::string &dib, std::string &png, int &w, int &h) {
    if (dib.size() < sizeof(BITMAPINFOHEADER)) return false;
    const BITMAPINFOHEADER *bi = (const BITMAPINFOHEADER *)dib.data();
    DWORD colors = bi->biClrUsed ? bi->biClrUsed : bi->biBitCount <= 8 ? 1u << bi->biBitCount : 0;
    DWORD masks = bi->biCompression == BI_BITFIELDS && bi->biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0;
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfSize = (DWORD)(sizeof fh + dib.size());
    fh.bfOffBits = (DWORD)(sizeof fh + bi->biSize + masks + colors * 4);
    std::string bmp((const char *)&fh, sizeof fh);
    bmp += dib;
    return toPng(bmp, png, w, h);
}

// Word stores WMF with a 22-byte "placeable" header; RTF stores it bare with the size given
// separately (xExt/yExt in HIMETRIC). Windows converts either to EMF.
bool wmfToEmf(const std::string &wmf, std::string &emf, int xExt, int yExt) {
    const unsigned char *p = (const unsigned char *)wmf.data();
    size_t n = wmf.size();
    METAFILEPICT mp{MM_ANISOTROPIC, xExt, yExt, nullptr};
    if (n > 22 && *(const uint32_t *)p == 0x9AC6CDD7) {
        int16_t l = *(const int16_t *)(p + 6), t = *(const int16_t *)(p + 8), r = *(const int16_t *)(p + 10), b = *(const int16_t *)(p + 12);
        int inch = *(const uint16_t *)(p + 14);
        if (inch <= 0) inch = 1440;
        mp.xExt = (r - l) * 2540 / inch;
        mp.yExt = (b - t) * 2540 / inch;
        p += 22;
        n -= 22;
    }
    HENHMETAFILE h = SetWinMetaFileBits((UINT)n, p, nullptr, mp.xExt > 0 && mp.yExt > 0 ? &mp : nullptr);
    if (!h) return false;
    UINT sz = GetEnhMetaFileBits(h, 0, nullptr);
    emf.resize(sz);
    if (sz) GetEnhMetaFileBits(h, sz, (BYTE *)&emf[0]);
    DeleteEnhMetaFile(h);
    return sz > 0;
}

// RichEdit draws transparent PNG pixels black; this composites the picture onto white for display.
// Returns false (and leaves `out` alone) when the picture has no transparency.
bool flattenAlpha(const std::string &png, std::string &out) {
    IWICImagingFactory *f = factory();
    Com<IWICBitmapDecoder> dec;
    Com<IWICBitmapFrameDecode> frame;
    if (!decodeFrame(png, dec, frame)) return false;
    WICPixelFormatGUID fmt{};
    frame->GetPixelFormat(&fmt);
    Com<IWICComponentInfo> ci;
    Com<IWICPixelFormatInfo2> pi;
    BOOL alpha = FALSE;
    if (FAILED(f->CreateComponentInfo(fmt, &ci)) || FAILED(ci->QueryInterface(IID_PPV_ARGS(&pi))) || FAILED(pi->SupportsTransparency(&alpha)) || !alpha) return false;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    Com<IWICFormatConverter> conv;
    if (FAILED(f->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<BYTE> px((size_t)w * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return false;
    bool any = false;
    for (size_t i = 0; i < px.size(); i += 4) {
        BYTE a = px[i + 3];
        if (a == 255) continue;
        any = true;
        for (int k = 0; k < 3; k++) px[i + k] = (BYTE)std::min(255, px[i + k] + (255 - a));
        px[i + 3] = 255;
    }
    if (!any) return false;
    Com<IWICBitmap> bmp;
    if (FAILED(f->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, (UINT)px.size(), px.data(), &bmp))) return false;
    Com<IStream> s;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &s))) return false;
    Com<IWICBitmapEncoder> enc;
    Com<IWICBitmapFrameEncode> fe;
    Com<IPropertyBag2> props;
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    Com<IWICFormatConverter> to24;
    if (FAILED(f->CreateFormatConverter(&to24)) || FAILED(to24->Initialize(bmp, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(s, WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&fe, &props)) || FAILED(fe->Initialize(props)) || FAILED(fe->SetSize(w, h)) ||
        FAILED(fe->SetPixelFormat(&pf)) || FAILED(fe->WriteSource(to24, nullptr)) || FAILED(fe->Commit()) || FAILED(enc->Commit()))
        return false;
    STATSTG st{};
    s->Stat(&st, STATFLAG_NONAME);
    LARGE_INTEGER zero{};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    out.resize((size_t)st.cbSize.QuadPart);
    ULONG got = 0;
    if (!out.empty()) s->Read(&out[0], (ULONG)out.size(), &got);
    out.resize(got);
    return got > 0;
}
