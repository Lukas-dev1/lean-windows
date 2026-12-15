// render.cpp - slide rendering: theme colours, inherited text styles, preset geometry, pictures, tables.
#define _USE_MATH_DEFINES
#include "render.h"
#include "../vendor/pugixml.hpp"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_map>

#pragma comment(lib, "d2d1")
#pragma comment(lib, "dwrite")
#pragma comment(lib, "windowscodecs")
#pragma comment(lib, "ole32")

ComPtr<ID2D1Factory1> g_d2d;
ComPtr<IDWriteFactory> g_dw;
ComPtr<IWICImagingFactory> g_wic;
static unsigned g_imageGen = 1;
static std::map<std::string, ComPtr<IWICBitmapSource>> g_images;

bool renderInit() {
    if (g_d2d) return true;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, (void **)g_d2d.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)g_dw.GetAddressOf()))) return false;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic)));
}
void clearImageCache() {
    g_images.clear();
    g_imageGen++;
}

ID2D1SolidColorBrush *Renderer::brush(uint32_t rgb, float alpha) {
    uint64_t key = (uint64_t)rgb << 16 | (uint64_t)(alpha * 1000);
    auto &b = brushes[key];
    if (!b) rt->CreateSolidColorBrush(D2D1::ColorF(rgb, alpha), &b);
    return b.Get();
}

// ---------------- colours ----------------
struct Ctx {
    const Deck &d;
    const Slide &slide;
    const Master *lay, *mas;
    const Theme &th;
    std::map<std::string, std::string> clrMap;
    int slideNo;
};
static Ctx makeCtx(const Deck &d, const Slide &s, int slideNo) {
    const Master *lay = d.layoutOf(s), *mas = d.masterOf(lay);
    Ctx c{d, s, lay, mas, d.themeOf(mas), {}, slideNo};
    if (mas) c.clrMap = mas->clrMap;
    if (lay && !lay->clrMap.empty()) c.clrMap = lay->clrMap;
    if (!s.clrMapOvr.empty()) c.clrMap = s.clrMapOvr;
    return c;
}
static void toHsl(uint32_t c, double &h, double &s, double &l) {
    double r = (c >> 16 & 255) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c & 255) / 255.0;
    double mx = std::max({r, g, b}), mn = std::min({r, g, b});
    l = (mx + mn) / 2;
    if (mx == mn) { h = s = 0; return; }
    double dd = mx - mn;
    s = l > 0.5 ? dd / (2 - mx - mn) : dd / (mx + mn);
    h = mx == r ? (g - b) / dd + (g < b ? 6 : 0) : mx == g ? (b - r) / dd + 2 : (r - g) / dd + 4;
    h /= 6;
}
static uint32_t fromHsl(double h, double s, double l) {
    auto f = [&](double t) {
        double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
        if (t < 0) t += 1;
        if (t > 1) t -= 1;
        double v = t < 1.0 / 6 ? p + (q - p) * 6 * t : t < 0.5 ? q : t < 2.0 / 3 ? p + (q - p) * (2.0 / 3 - t) * 6 : p;
        return (uint32_t)std::clamp((int)lround(v * 255), 0, 255);
    };
    if (s == 0) { uint32_t v = (uint32_t)std::clamp((int)lround(l * 255), 0, 255); return v << 16 | v << 8 | v; }
    return f(h + 1.0 / 3) << 16 | f(h) << 8 | f(h - 1.0 / 3);
}
static double toLin(double v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static double toSrgb(double v) { v = std::clamp(v, 0.0, 1.0); return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1 / 2.4) - 0.055; }
static uint32_t applyMods(uint32_t c, const std::vector<std::pair<std::string, int>> &mods, float &alpha) {
    for (auto &m : mods) {
        double v = m.second / 100000.0;
        if (m.first == "lumMod" || m.first == "lumOff" || m.first == "satMod" || m.first == "satOff" || m.first == "hueOff" || m.first == "hueMod") {
            double h, s, l;
            toHsl(c, h, s, l);
            if (m.first == "lumMod") l *= v;
            else if (m.first == "lumOff") l += v;
            else if (m.first == "satMod") s *= v;
            else if (m.first == "satOff") s += v;
            else if (m.first == "hueMod") h = fmod(h * v, 1.0);
            else h = fmod(h + m.second / 21600000.0 + 1, 1.0);
            c = fromHsl(h, std::clamp(s, 0.0, 1.0), std::clamp(l, 0.0, 1.0));
        } else if (m.first == "tint" || m.first == "shade") {
            uint32_t out = 0;
            for (int sh = 16; sh >= 0; sh -= 8) {
                double lin = toLin((c >> sh & 255) / 255.0);
                lin = m.first == "tint" ? lin * v + (1 - v) : lin * v;
                out |= (uint32_t)lround(toSrgb(lin) * 255) << sh;
            }
            c = out;
        } else if (m.first == "alpha") alpha = (float)v;
        else if (m.first == "alphaMod") alpha *= (float)v;
        else if (m.first == "inv") c ^= 0xFFFFFF;
        else if (m.first == "gray") { int g = (int)((c >> 16 & 255) * 0.3 + (c >> 8 & 255) * 0.59 + (c & 255) * 0.11); c = g << 16 | g << 8 | g; }
    }
    return c;
}
static uint32_t schemeRgb(const Ctx &c, const std::string &name, uint32_t phClr) {
    if (name == "phClr") return phClr;
    std::string n = name;
    if (n == "bg1" || n == "tx1" || n == "bg2" || n == "tx2") {
        auto it = c.clrMap.find(n);
        n = it != c.clrMap.end() ? it->second : n == "bg1" ? "lt1" : n == "tx1" ? "dk1" : n == "bg2" ? "lt2" : "dk2";
    }
    static const char *slots[12] = {"dk1", "lt1", "dk2", "lt2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink"};
    for (int i = 0; i < 12; i++) if (n == slots[i]) return c.th.clr[i];
    if (n == "dark1") return c.th.clr[0];
    if (n == "light1") return c.th.clr[1];
    return 0;
}
static uint32_t color(const Ctx &c, const ColorSpec &s, float &alpha, uint32_t phClr = 0) {
    alpha = 1;
    if (!s.set()) return 0;
    uint32_t base = s.kind == ColorSpec::Rgb ? s.rgb : schemeRgb(c, s.scheme, phClr);
    return applyMods(base, s.mods, alpha);
}

// ---------------- images ----------------
static ComPtr<IWICBitmapSource> metafileImage(const std::vector<uint8_t> &b) {
    HENHMETAFILE emf = nullptr;
    if (b.size() > 44 && *(uint32_t *)b.data() == 1) emf = SetEnhMetaFileBits((UINT)b.size(), b.data());
    else {
        size_t skip = b.size() > 22 && *(uint32_t *)b.data() == 0x9AC6CDD7 ? 22 : 0;   // placeable WMF header
        emf = SetWinMetaFileBits((UINT)(b.size() - skip), b.data() + skip, nullptr, nullptr);
    }
    if (!emf) return nullptr;
    ENHMETAHEADER h{};
    GetEnhMetaFileHeader(emf, sizeof h, &h);
    int w = h.rclBounds.right - h.rclBounds.left + 1, ht = h.rclBounds.bottom - h.rclBounds.top + 1;
    double scale = std::min(1.0, 2000.0 / std::max(1, std::max(w, ht)));
    if (w < 400 && ht < 400) scale = 2;
    w = std::max(1, (int)(w * scale));
    ht = std::max(1, (int)(ht * scale));
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -ht, 1, 32, BI_RGB};
    void *bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ComPtr<IWICBitmap> out;
    if (bm) {
        HGDIOBJ old = SelectObject(dc, bm);
        memset(bits, 0xFF, (size_t)w * ht * 4);
        RECT rc{0, 0, w, ht};
        PlayEnhMetaFile(dc, emf, &rc);
        GdiFlush();
        for (int i = 0; i < w * ht; i++) ((uint8_t *)bits)[i * 4 + 3] = 255;
        SelectObject(dc, old);
        g_wic->CreateBitmapFromHBITMAP(bm, nullptr, WICBitmapIgnoreAlpha, &out);
        DeleteObject(bm);
    }
    DeleteDC(dc);
    DeleteEnhMetaFile(emf);
    return out;
}
static ComPtr<IWICBitmapSource> decodeImage(const std::vector<uint8_t> &bytes) {
    if (bytes.size() > 4 && (*(uint32_t *)bytes.data() == 1 || *(uint32_t *)bytes.data() == 0x9AC6CDD7 || *(uint16_t *)bytes.data() == 1 || *(uint16_t *)bytes.data() == 2))
        if (auto m = metafileImage(bytes)) return m;
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(g_wic->CreateStream(&st)) || FAILED(st->InitializeFromMemory((BYTE *)bytes.data(), (DWORD)bytes.size())) ||
        FAILED(g_wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)) || FAILED(dec->GetFrame(0, &frame)))
        return nullptr;
    ComPtr<IWICBitmapSource> src = frame;
    UINT w, h;
    frame->GetSize(&w, &h);
    const UINT MAXD = 2560;   // big photos are scaled down once, which keeps memory low
    if (w > MAXD || h > MAXD) {
        double s = (double)MAXD / std::max(w, h);
        ComPtr<IWICBitmapScaler> sc;
        if (SUCCEEDED(g_wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(src.Get(), std::max(1u, (UINT)(w * s)), std::max(1u, (UINT)(h * s)), WICBitmapInterpolationModeFant))) src = sc;
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(g_wic->CreateFormatConverter(&conv)) || FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut)))
        return nullptr;
    ComPtr<IWICBitmap> bmp;   // decoded now, so the source bytes may go away
    if (FAILED(g_wic->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, &bmp))) return nullptr;
    return bmp;
}
bool imageSize(const std::vector<uint8_t> &bytes, int &w, int &h) {
    auto src = decodeImage(bytes);
    UINT a = 0, b = 0;
    if (!src || FAILED(src->GetSize(&a, &b))) return false;
    w = a;
    h = b;
    return true;
}
// Duotone: the picture's brightness mapped from the first colour to the second.
static ComPtr<IWICBitmapSource> duotoneImage(IWICBitmapSource *src, uint32_t dark, uint32_t light) {
    UINT w, h;
    src->GetSize(&w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    if (FAILED(src->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return nullptr;
    float d[3] = {(float)(dark & 255), (float)(dark >> 8 & 255), (float)(dark >> 16 & 255)};
    float l[3] = {(float)(light & 255), (float)(light >> 8 & 255), (float)(light >> 16 & 255)};
    for (size_t i = 0; i < px.size(); i += 4) {
        float a = px[i + 3] / 255.f;
        if (a <= 0) continue;
        float lum = (px[i] * 0.114f + px[i + 1] * 0.587f + px[i + 2] * 0.299f) / (255.f * a);
        for (int k = 0; k < 3; k++) px[i + k] = (uint8_t)std::clamp((d[k] + (l[k] - d[k]) * lum) * a, 0.f, 255.f);
    }
    ComPtr<IWICBitmap> out;
    g_wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, (UINT)px.size(), px.data(), &out);
    return out;
}
static ID2D1Bitmap *bitmapFor(Renderer &r, const Deck &d, const std::string &part, const std::vector<uint32_t> &duo = {}) {
    if (r.gen != g_imageGen) { r.bitmaps.clear(); r.gen = g_imageGen; }
    std::string key = part;
    if (duo.size() == 2) { char b[32]; sprintf_s(b, "|%06X|%06X", duo[0], duo[1]); key += b; }
    auto it = r.bitmaps.find(key);
    if (it != r.bitmaps.end()) return it->second.Get();
    auto &src = g_images[key];
    if (!src) {
        auto &base = g_images[part];
        if (!base) {
            auto p = d.parts.find(part);
            if (p != d.parts.end()) base = decodeImage(p->second);
        }
        src = base && duo.size() == 2 ? duotoneImage(base.Get(), duo[0], duo[1]) : base;
    }
    ComPtr<ID2D1Bitmap> bm;
    ComPtr<IWICBitmapSource> use = src;
    UINT w = 0, h = 0;
    if (src && r.maxImage && SUCCEEDED(src->GetSize(&w, &h)) && std::max(w, h) > r.maxImage) {   // thumbnails need little detail
        double s = (double)r.maxImage / std::max(w, h);
        ComPtr<IWICBitmapScaler> sc;
        if (SUCCEEDED(g_wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(src.Get(), std::max(1u, (UINT)(w * s)), std::max(1u, (UINT)(h * s)), WICBitmapInterpolationModeFant))) use = sc;
    }
    if (use) r.rt->CreateBitmapFromWicBitmap(use.Get(), &bm);
    r.bitmaps[key] = bm;
    return bm.Get();
}
static const Rel *relOf(const std::map<std::string, Rel> &rels, const std::string &id) {
    auto it = rels.find(id);
    return it == rels.end() ? nullptr : &it->second;
}

// ---------------- geometry ----------------
D2D1_MATRIX_3X2_F shapeMatrix(const Xfrm &x) {
    float w = pt(x.cx), h = pt(x.cy);
    D2D1_POINT_2F c = D2D1::Point2F(w / 2, h / 2);
    return D2D1::Matrix3x2F::Scale(x.flipH ? -1.f : 1.f, x.flipV ? -1.f : 1.f, c) * D2D1::Matrix3x2F::Rotation(x.rot / 60000.f, c) *
           D2D1::Matrix3x2F::Translation(pt(x.x), pt(x.y));
}
D2D1_MATRIX_3X2_F textMatrix(const Xfrm &x) {
    float w = pt(x.cx), h = pt(x.cy);
    return D2D1::Matrix3x2F::Rotation(x.rot / 60000.f + (x.flipV ? 180.f : 0.f), D2D1::Point2F(w / 2, h / 2)) * D2D1::Matrix3x2F::Translation(pt(x.x), pt(x.y));
}
static double adjv(const Shape &s, const char *name, double def) {
    for (auto &a : s.adj) if (a.first == name) return a.second;
    if (!strcmp(name, "adj1")) for (auto &a : s.adj) if (a.first == "adj") return a.second;
    if (!strcmp(name, "adj")) for (auto &a : s.adj) if (a.first == "adj1") return a.second;
    return def;
}

struct Path {
    std::vector<D2D1_POINT_2F> pts;   // used for polygons
};
class GeoBuilder {
  public:
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    bool open = false;
    GeoBuilder() {
        g_d2d->CreatePathGeometry(&geo);
        geo->Open(&sink);
        sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    }
    void poly(std::initializer_list<D2D1_POINT_2F> p, bool closed = true) { poly(std::vector<D2D1_POINT_2F>(p), closed); }
    void poly(const std::vector<D2D1_POINT_2F> &p, bool closed = true) {
        if (p.empty()) return;
        sink->BeginFigure(p[0], closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        for (size_t i = 1; i < p.size(); i++) sink->AddLine(p[i]);
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        if (!closed) open = true;
    }
    void ellipse(float x, float y, float w, float h) {
        float rx = w / 2, ry = h / 2;
        sink->BeginFigure(D2D1::Point2F(x, y + ry), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x + w, y + ry), D2D1::SizeF(rx, ry), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x, y + ry), D2D1::SizeF(rx, ry), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    }
    // rectangle with per-corner radius (tl, tr, br, bl); negative = snipped corner
    void corners(float w, float h, float tl, float tr, float br, float bl) {
        auto arc = [&](float r, D2D1_POINT_2F to) {
            if (r > 0) sink->AddArc(D2D1::ArcSegment(to, D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
            else sink->AddLine(to);
        };
        float a = fabsf(tl), b = fabsf(tr), c = fabsf(br), d = fabsf(bl);
        sink->BeginFigure(D2D1::Point2F(a, 0), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(w - b, 0));
        arc(tr, D2D1::Point2F(w, b));
        sink->AddLine(D2D1::Point2F(w, h - c));
        arc(br, D2D1::Point2F(w - c, h));
        sink->AddLine(D2D1::Point2F(d, h));
        arc(bl, D2D1::Point2F(0, h - d));
        sink->AddLine(D2D1::Point2F(0, a));
        arc(tl, D2D1::Point2F(a, 0));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    }
    ComPtr<ID2D1PathGeometry> done() {
        sink->Close();
        return geo;
    }
};
static D2D1_POINT_2F P(double x, double y) { return D2D1::Point2F((float)x, (float)y); }
static std::vector<D2D1_POINT_2F> starPts(int n, double inner, double w, double h) {
    std::vector<std::pair<double, double>> u;
    for (int i = 0; i < 2 * n; i++) {
        double a = -M_PI / 2 + i * M_PI / n, r = i % 2 ? inner : 1;
        u.push_back({cos(a) * r, sin(a) * r});
    }
    double mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
    for (auto &p : u) { mnx = std::min(mnx, p.first); mxx = std::max(mxx, p.first); mny = std::min(mny, p.second); mxy = std::max(mxy, p.second); }
    std::vector<D2D1_POINT_2F> out;
    for (auto &p : u) out.push_back(P((p.first - mnx) / (mxx - mnx) * w, (p.second - mny) / (mxy - mny) * h));
    return out;
}

// custom geometry: a small evaluator for guide formulas and path commands
static double guide(const std::string &tok, const std::map<std::string, double> &g) {
    auto it = g.find(tok);
    if (it != g.end()) return it->second;
    return atof(tok.c_str());
}
static void custGeometry(GeoBuilder &b, const std::string &xml, float w, float h) {
    pugi::xml_document d;
    if (!d.load_string(xml.c_str())) return;
    pugi::xml_node root = d.first_child();
    auto local = [](pugi::xml_node n) { const char *s = n.name(), *c = strchr(s, ':'); return std::string(c ? c + 1 : s); };
    auto kid = [&](pugi::xml_node n, const char *name) { for (auto c : n.children()) if (local(c) == name) return c; return pugi::xml_node(); };
    std::map<std::string, double> g{{"w", w}, {"h", h}, {"l", 0}, {"t", 0}, {"r", w}, {"b", h}, {"hc", w / 2}, {"vc", h / 2}, {"wd2", w / 2}, {"hd2", h / 2},
                                    {"wd4", w / 4}, {"hd4", h / 4}, {"ss", std::min(w, h)}, {"ls", std::max(w, h)}, {"cd2", 10800000}, {"cd4", 5400000}, {"3cd4", 16200000}};
    for (auto gd : kid(root, "gdLst").children()) {
        std::string f = gd.attribute("fmla").value(), op;
        std::vector<std::string> t;
        size_t p = 0;
        while (p < f.size()) {
            size_t e = f.find(' ', p);
            if (e == std::string::npos) e = f.size();
            if (e > p) t.push_back(f.substr(p, e - p));
            p = e + 1;
        }
        double v = 0;
        auto a = [&](size_t i) { return i < t.size() ? guide(t[i], g) : 0.0; };
        if (t.empty()) {}
        else if (t[0] == "val") v = a(1);
        else if (t[0] == "*/") v = a(3) ? a(1) * a(2) / a(3) : 0;
        else if (t[0] == "+-") v = a(1) + a(2) - a(3);
        else if (t[0] == "+/") v = a(3) ? (a(1) + a(2)) / a(3) : 0;
        else if (t[0] == "abs") v = fabs(a(1));
        else if (t[0] == "min") v = std::min(a(1), a(2));
        else if (t[0] == "max") v = std::max(a(1), a(2));
        else if (t[0] == "sqrt") v = sqrt(std::max(0.0, a(1)));
        else if (t[0] == "sin") v = a(1) * sin(a(2) / 60000 * M_PI / 180);
        else if (t[0] == "cos") v = a(1) * cos(a(2) / 60000 * M_PI / 180);
        else if (t[0] == "?:") v = a(1) > 0 ? a(2) : a(3);
        else if (t[0] == "pin") v = std::clamp(a(2), a(1), a(3));
        g[gd.attribute("name").value()] = v;
    }
    for (auto pth : kid(root, "pathLst").children()) {
        double pw = pth.attribute("w").as_double(0), ph = pth.attribute("h").as_double(0);
        double sx = pw > 0 ? w / pw : 1, sy = ph > 0 ? h / ph : 1;
        bool filled = strcmp(pth.attribute("fill").value(), "none") != 0;
        bool inFig = false;
        D2D1_POINT_2F cur = P(0, 0), start = cur;
        auto ptOf = [&](pugi::xml_node n) { return P(guide(n.attribute("x").value(), g) * sx, guide(n.attribute("y").value(), g) * sy); };
        auto endFig = [&](bool close) {
            if (inFig) b.sink->EndFigure(close ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            if (inFig && !close) b.open = true;
            inFig = false;
        };
        for (auto c : pth.children()) {
            std::string n = local(c);
            if (n == "moveTo") {
                endFig(false);
                cur = start = ptOf(c.first_child());
                b.sink->BeginFigure(cur, filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
                inFig = true;
                continue;
            }
            if (!inFig) { b.sink->BeginFigure(cur, filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW); inFig = true; }
            if (n == "lnTo") b.sink->AddLine(cur = ptOf(c.first_child()));
            else if (n == "cubicBezTo") {
                std::vector<D2D1_POINT_2F> p;
                for (auto q : c.children()) p.push_back(ptOf(q));
                if (p.size() == 3) b.sink->AddBezier(D2D1::BezierSegment(p[0], p[1], p[2])), cur = p[2];
            } else if (n == "quadBezTo") {
                std::vector<D2D1_POINT_2F> p;
                for (auto q : c.children()) p.push_back(ptOf(q));
                if (p.size() == 2) b.sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(p[0], p[1])), cur = p[1];
            } else if (n == "arcTo") {
                double wr = guide(c.attribute("wR").value(), g) * sx, hr = guide(c.attribute("hR").value(), g) * sy;
                double st = guide(c.attribute("stAng").value(), g) / 60000 * M_PI / 180, sw = guide(c.attribute("swAng").value(), g) / 60000 * M_PI / 180;
                if (wr <= 0 || hr <= 0) continue;
                double cx = cur.x - wr * cos(st), cy = cur.y - hr * sin(st);
                D2D1_POINT_2F end = P(cx + wr * cos(st + sw), cy + hr * sin(st + sw));
                if (fabs(sw) >= 2 * M_PI - 1e-6) {    // full ellipse in two halves
                    D2D1_POINT_2F mid = P(cx + wr * cos(st + sw / 2), cy + hr * sin(st + sw / 2));
                    auto dir = sw > 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE;
                    b.sink->AddArc(D2D1::ArcSegment(mid, D2D1::SizeF((float)wr, (float)hr), 0, dir, D2D1_ARC_SIZE_SMALL));
                    b.sink->AddArc(D2D1::ArcSegment(end, D2D1::SizeF((float)wr, (float)hr), 0, dir, D2D1_ARC_SIZE_SMALL));
                } else
                    b.sink->AddArc(D2D1::ArcSegment(end, D2D1::SizeF((float)wr, (float)hr), 0, sw > 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                                    fabs(sw) > M_PI ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                cur = end;
            } else if (n == "close") { endFig(true); cur = start; }
        }
        endFig(false);
    }
}
static std::unordered_map<std::string, std::pair<ComPtr<ID2D1PathGeometry>, bool>> g_custCache;

// Returns the outline of a shape in its local box (0,0)-(w,h). `ends` gets the end points and directions of open lines.
struct LineEnds { D2D1_POINT_2F a, aFrom, b, bFrom; bool valid = false; };
static ComPtr<ID2D1PathGeometry> geometry(const Shape &s, float w, float h, bool &open, LineEnds &ends) {
    open = false;
    if (!s.custGeom.empty()) {
        char key[64];
        sprintf_s(key, "|%.2f|%.2f", w, h);
        std::string k = s.custGeom + key;
        auto it = g_custCache.find(k);
        if (it == g_custCache.end()) {
            if (g_custCache.size() > 400) g_custCache.clear();
            GeoBuilder b;
            custGeometry(b, s.custGeom, w, h);
            bool o = b.open;
            it = g_custCache.emplace(k, std::make_pair(b.done(), o)).first;
        }
        open = it->second.second;
        return it->second.first;
    }
    GeoBuilder b;
    const std::string &g = s.geom;
    double ss = std::min(w, h);
    auto a = [&](const char *n, double def) { return adjv(s, n, def) / 100000.0; };
    if (g == "line" || g == "straightConnector1") {
        b.poly({P(0, 0), P(w, h)}, false);
        ends = {P(0, 0), P(w, h), P(w, h), P(0, 0), true};
    } else if (g.rfind("bentConnector", 0) == 0) {
        double x1 = w * a("adj1", 50000);
        if (g == "bentConnector2") { b.poly({P(0, 0), P(w, 0), P(w, h)}, false); ends = {P(0, 0), P(w, 0), P(w, h), P(w, 0), true}; }
        else { b.poly({P(0, 0), P(x1, 0), P(x1, h), P(w, h)}, false); ends = {P(0, 0), P(x1, 0), P(w, h), P(x1, h), true}; }
    } else if (g.rfind("curvedConnector", 0) == 0) {
        b.sink->BeginFigure(P(0, 0), D2D1_FIGURE_BEGIN_HOLLOW);
        b.sink->AddBezier(D2D1::BezierSegment(P(w / 2, 0), P(w / 2, h), P(w, h)));
        b.sink->EndFigure(D2D1_FIGURE_END_OPEN);
        b.open = true;
        ends = {P(0, 0), P(w / 2, 0), P(w, h), P(w / 2, h), true};
    } else if (g == "ellipse" || g == "flowChartConnector" || g == "pie" || g == "chord" || g == "teardrop" || g == "donut" || g == "flowChartOr" || g == "flowChartSummingJunction") b.ellipse(0, 0, w, h);
    else if (g == "roundRect" || g == "flowChartAlternateProcess") { double r = ss * a("adj", 16667); b.corners(w, h, (float)r, (float)r, (float)r, (float)r); }
    else if (g == "flowChartTerminator") { float r = (float)ss / 2; b.corners(w, h, r, r, r, r); }
    else if (g == "round1Rect") { float r = (float)(ss * a("adj", 16667)); b.corners(w, h, 0, r, 0, 0); }
    else if (g == "round2SameRect") { float r1 = (float)(ss * a("adj1", 16667)), r2 = (float)(ss * a("adj2", 0)); b.corners(w, h, r1, r1, r2, r2); }
    else if (g == "round2DiagRect") { float r1 = (float)(ss * a("adj1", 16667)), r2 = (float)(ss * a("adj2", 0)); b.corners(w, h, r1, r2, r1, r2); }
    else if (g == "snip1Rect") { float r = (float)(ss * a("adj", 16667)); b.corners(w, h, 0, -r, 0, 0); }
    else if (g == "snip2SameRect") { float r1 = (float)(ss * a("adj1", 16667)), r2 = (float)(ss * a("adj2", 0)); b.corners(w, h, -r1, -r1, -r2, -r2); }
    else if (g == "snip2DiagRect") { float r1 = (float)(ss * a("adj1", 0)), r2 = (float)(ss * a("adj2", 16667)); b.corners(w, h, -r1, -r2, -r1, -r2); }
    else if (g == "triangle" || g == "flowChartExtract") { double x = w * (g == "triangle" ? a("adj", 50000) : 0.5); b.poly({P(x, 0), P(w, h), P(0, h)}); }
    else if (g == "flowChartMerge") b.poly({P(0, 0), P(w, 0), P(w / 2, h)});
    else if (g == "rtTriangle") b.poly({P(0, 0), P(w, h), P(0, h)});
    else if (g == "diamond" || g == "flowChartDecision") b.poly({P(w / 2, 0), P(w, h / 2), P(w / 2, h), P(0, h / 2)});
    else if (g == "parallelogram" || g == "flowChartInputOutput") { double x = g == "parallelogram" ? ss * a("adj", 25000) : w / 5; b.poly({P(x, 0), P(w, 0), P(w - x, h), P(0, h)}); }
    else if (g == "trapezoid") { double x = ss * a("adj", 25000); b.poly({P(0, h), P(x, 0), P(w - x, 0), P(w, h)}); }
    else if (g == "flowChartManualOperation") b.poly({P(0, 0), P(w, 0), P(w * 0.8, h), P(w * 0.2, h)});
    else if (g == "pentagon") b.poly({P(w / 2, 0), P(w, h * 0.382), P(w * 0.809, h), P(w * 0.191, h), P(0, h * 0.382)});
    else if (g == "hexagon") { double x = ss * a("adj", 25000); b.poly({P(x, 0), P(w - x, 0), P(w, h / 2), P(w - x, h), P(x, h), P(0, h / 2)}); }
    else if (g == "octagon") { double x = ss * a("adj", 29289); b.poly({P(x, 0), P(w - x, 0), P(w, x), P(w, h - x), P(w - x, h), P(x, h), P(0, h - x), P(0, x)}); }
    else if (g == "plus") { double x = ss * a("adj", 25000); b.poly({P(x, 0), P(w - x, 0), P(w - x, x), P(w, x), P(w, h - x), P(w - x, h - x), P(w - x, h), P(x, h), P(x, h - x), P(0, h - x), P(0, x), P(x, x)}); }
    else if (g == "star4") b.poly(starPts(4, a("adj", 12500) * 2, w, h));
    else if (g == "star5") b.poly(starPts(5, 0.382, w, h));
    else if (g == "star6") b.poly(starPts(6, 0.577, w, h));
    else if (g == "star8") b.poly(starPts(8, 0.75, w, h));
    else if (g == "star10" || g == "star12" || g == "star16" || g == "star24" || g == "star32") b.poly(starPts(atoi(g.c_str() + 4), 0.8, w, h));
    else if (g == "rightArrow" || g == "leftArrow" || g == "notchedRightArrow") {
        double t = h * a("adj1", 50000) / 2, hx = ss * a("adj2", 50000);
        std::vector<D2D1_POINT_2F> p = {P(0, h / 2 - t), P(w - hx, h / 2 - t), P(w - hx, 0), P(w, h / 2), P(w - hx, h), P(w - hx, h / 2 + t), P(0, h / 2 + t)};
        if (g == "notchedRightArrow") p.push_back(P(hx * h / ss / 4, h / 2));
        if (g == "leftArrow") for (auto &q : p) q.x = w - q.x;
        b.poly(p);
    } else if (g == "upArrow" || g == "downArrow") {
        double t = w * a("adj1", 50000) / 2, hy = ss * a("adj2", 50000);
        std::vector<D2D1_POINT_2F> p = {P(w / 2 - t, h), P(w / 2 - t, hy), P(0, hy), P(w / 2, 0), P(w, hy), P(w / 2 + t, hy), P(w / 2 + t, h)};
        if (g == "downArrow") for (auto &q : p) q.y = h - q.y;
        b.poly(p);
    } else if (g == "leftRightArrow") {
        double t = h * a("adj1", 50000) / 2, hx = ss * a("adj2", 50000);
        b.poly({P(0, h / 2), P(hx, 0), P(hx, h / 2 - t), P(w - hx, h / 2 - t), P(w - hx, 0), P(w, h / 2), P(w - hx, h), P(w - hx, h / 2 + t), P(hx, h / 2 + t), P(hx, h)});
    } else if (g == "chevron") { double x = ss * a("adj", 50000); b.poly({P(0, 0), P(w - x, 0), P(w, h / 2), P(w - x, h), P(0, h), P(x, h / 2)}); }
    else if (g == "homePlate") { double x = ss * a("adj", 50000); b.poly({P(0, 0), P(w - x, 0), P(w, h / 2), P(w - x, h), P(0, h)}); }
    else if (g == "wedgeRectCallout" || g == "wedgeRoundRectCallout" || g == "wedgeEllipseCallout" || g == "cloudCallout") {
        double tx = w / 2 + w * a("adj1", -20833), ty = h / 2 + h * a("adj2", 62500);
        if (g == "wedgeEllipseCallout" || g == "cloudCallout") {
            b.ellipse(0, 0, w, h);
            double ang = atan2(ty - h / 2, tx - w / 2);
            double b1 = ang - 0.25, b2 = ang + 0.25;
            b.poly({P(w / 2 + w / 2 * cos(b1) * 0.9, h / 2 + h / 2 * sin(b1) * 0.9), P(tx, ty), P(w / 2 + w / 2 * cos(b2) * 0.9, h / 2 + h / 2 * sin(b2) * 0.9)});
        } else {
            std::vector<D2D1_POINT_2F> p = {P(0, 0), P(w, 0), P(w, h), P(0, h)};
            bool vertical = fabs(ty - h / 2) / h > fabs(tx - w / 2) / w;
            if (vertical && ty > h) p = {P(0, 0), P(w, 0), P(w, h), P(w * 7 / 12, h), P(tx, ty), P(w * 5 / 12, h), P(0, h)};
            else if (vertical) p = {P(0, 0), P(w * 5 / 12, 0), P(tx, ty), P(w * 7 / 12, 0), P(w, 0), P(w, h), P(0, h)};
            else if (tx > w) p = {P(0, 0), P(w, 0), P(w, h * 5 / 12), P(tx, ty), P(w, h * 7 / 12), P(w, h), P(0, h)};
            else p = {P(0, 0), P(w, 0), P(w, h), P(0, h), P(0, h * 7 / 12), P(tx, ty), P(0, h * 5 / 12)};
            b.poly(p);
        }
    } else if (g == "heart") {
        b.sink->BeginFigure(P(w / 2, h / 4), D2D1_FIGURE_BEGIN_FILLED);
        b.sink->AddBezier(D2D1::BezierSegment(P(w * 0.85, -h / 6), P(w * 1.35, h / 3), P(w / 2, h)));
        b.sink->AddBezier(D2D1::BezierSegment(P(-w * 0.35, h / 3), P(w * 0.15, -h / 6), P(w / 2, h / 4)));
        b.sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    } else if (g == "can") {
        double ry = ss * a("adj", 25000) / 2;
        b.sink->BeginFigure(P(0, ry), D2D1_FIGURE_BEGIN_FILLED);
        b.sink->AddArc(D2D1::ArcSegment(P(w, ry), D2D1::SizeF(w / 2.f, (float)ry), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        b.sink->AddLine(P(w, h - ry));
        b.sink->AddArc(D2D1::ArcSegment(P(0, h - ry), D2D1::SizeF(w / 2.f, (float)ry), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        b.sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        b.ellipse(0, 0, w, (float)ry * 2);
    } else b.poly({P(0, 0), P(w, 0), P(w, h), P(0, h)});   // rect and anything not drawn yet
    open = b.open;
    return b.done();
}

// ---------------- fills and lines ----------------
static ComPtr<ID2D1Brush> fillBrush(Renderer &r, const Ctx &c, const Fill &f, uint32_t phClr, D2D1_RECT_F box) {
    float al;
    if (f.kind == Fill::Solid || f.kind == Fill::Pattern) {
        uint32_t rgb = color(c, f.color, al, phClr);
        return r.brush(rgb, al);
    }
    if (f.kind == Fill::Grad && !f.stops.empty()) {
        std::vector<D2D1_GRADIENT_STOP> st;
        for (auto &s : f.stops) {
            uint32_t rgb = color(c, s.second, al, phClr);
            D2D1_COLOR_F cf = D2D1::ColorF(rgb, al);
            st.push_back({s.first / 100000.f, cf});
        }
        ComPtr<ID2D1GradientStopCollection> coll;
        r.rt->CreateGradientStopCollection(st.data(), (UINT32)st.size(), D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);   // PowerPoint blends in linear light
        float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2, w = box.right - box.left, h = box.bottom - box.top;
        if (f.path) {
            ComPtr<ID2D1RadialGradientBrush> b;
            r.rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy), D2D1::Point2F(0, 0), w * 0.71f, h * 0.71f), coll.Get(), &b);
            return b;
        }
        double ang = f.angle / 60000.0 * M_PI / 180;
        float dx = (float)cos(ang), dy = (float)sin(ang);
        float half = (fabsf(w * dx) + fabsf(h * dy)) / 2;
        ComPtr<ID2D1LinearGradientBrush> b;
        r.rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - dx * half, cy - dy * half), D2D1::Point2F(cx + dx * half, cy + dy * half)), coll.Get(), &b);
        return b;
    }
    return nullptr;
}
struct EffLine { Fill fill; float w = 0; std::string dash, head, tail; uint32_t phClr = 0; bool on = false; };

static Fill effFill(const Ctx &c, const Shape &s, uint32_t &phClr) {
    if (s.fill.kind != Fill::Inherit) return s.fill;
    if (s.ph) {
        const Shape *lp = c.lay ? findPh(c.lay->shapes, s, false) : nullptr;
        if (lp && lp->fill.kind != Fill::Inherit) return lp->fill;
        const Shape *mp = c.mas ? findPh(c.mas->shapes, lp ? *lp : s, true) : nullptr;
        if (mp && mp->fill.kind != Fill::Inherit) return mp->fill;
    }
    if (s.fillRef > 0) {
        float al;
        phClr = color(c, s.fillRefClr, al);
        int idx = s.fillRef >= 1001 ? s.fillRef - 1001 : s.fillRef - 1;
        const auto &list = s.fillRef >= 1001 ? c.th.bgFills : c.th.fills;
        if (idx >= 0 && idx < (int)list.size()) return list[idx];
        Fill f;
        f.kind = Fill::Solid;
        f.color = ColorSpec::fromScheme("phClr");
        return f;
    }
    return Fill{Fill::None};
}
static EffLine effLine(const Ctx &c, const Shape &s) {
    EffLine e;
    const LineSpec *chain[3] = {&s.line, nullptr, nullptr};
    if (s.ph) {
        const Shape *lp = c.lay ? findPh(c.lay->shapes, s, false) : nullptr;
        const Shape *mp = c.mas ? findPh(c.mas->shapes, lp ? *lp : s, true) : nullptr;
        chain[1] = lp ? &lp->line : nullptr;
        chain[2] = mp ? &mp->line : nullptr;
    }
    const LineSpec *theme = nullptr;
    float al;
    if (s.lnRef > 0 && s.lnRef <= (int)c.th.lines.size()) theme = &c.th.lines[s.lnRef - 1];
    LineSpec fallback;
    if (s.lnRef > 0 && !theme) { fallback.present = true; fallback.w = 9525; fallback.fill.kind = Fill::Solid; fallback.fill.color = ColorSpec::fromScheme("phClr"); theme = &fallback; }
    e.phClr = s.lnRef > 0 ? color(c, s.lnRefClr, al) : 0;
    int w = -1;
    e.fill.kind = Fill::Inherit;
    for (auto l : chain) {
        if (!l) continue;
        if (e.fill.kind == Fill::Inherit && l->fill.kind != Fill::Inherit) e.fill = l->fill;
        if (w < 0 && l->w >= 0) w = l->w;
        if (e.dash.empty()) e.dash = l->dash;
        if (e.head.empty()) e.head = l->head;
        if (e.tail.empty()) e.tail = l->tail;
    }
    if (theme) {
        if (e.fill.kind == Fill::Inherit) e.fill = theme->fill;
        if (w < 0) w = theme->w;
        if (e.dash.empty()) e.dash = theme->dash;
    }
    if (e.fill.kind == Fill::Inherit || e.fill.kind == Fill::None) return e;
    e.on = true;
    e.w = w < 0 ? 0.75f : pt(w);
    return e;
}
static ComPtr<ID2D1StrokeStyle> strokeStyle(const std::string &dash, bool round) {
    static std::map<std::string, ComPtr<ID2D1StrokeStyle>> cache;
    std::string key = dash + (round ? "r" : "");
    auto &ss = cache[key];
    if (ss) return ss;
    std::vector<float> d;
    if (dash == "dash") d = {4, 3};
    else if (dash == "sysDash") d = {3, 1};
    else if (dash == "sysDot") d = {1, 1};
    else if (dash == "dot") d = {1, 3};
    else if (dash == "dashDot") d = {4, 3, 1, 3};
    else if (dash == "lgDash") d = {8, 3};
    else if (dash == "lgDashDot") d = {8, 3, 1, 3};
    else if (dash == "lgDashDotDot") d = {8, 3, 1, 3, 1, 3};
    else if (dash == "sysDashDot") d = {3, 1, 1, 1};
    else if (dash == "sysDashDotDot") d = {3, 1, 1, 1, 1, 1};
    auto cap = round ? D2D1_CAP_STYLE_ROUND : D2D1_CAP_STYLE_FLAT;
    D2D1_STROKE_STYLE_PROPERTIES p = D2D1::StrokeStyleProperties(cap, cap, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER_OR_BEVEL, 10, d.empty() ? D2D1_DASH_STYLE_SOLID : D2D1_DASH_STYLE_CUSTOM);
    g_d2d->CreateStrokeStyle(p, d.empty() ? nullptr : d.data(), (UINT32)d.size(), &ss);
    return ss;
}
static void arrowHead(Renderer &r, ID2D1Brush *b, const std::string &type, D2D1_POINT_2F tip, D2D1_POINT_2F from, float lw) {
    if (type.empty()) return;
    float dx = tip.x - from.x, dy = tip.y - from.y, len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-3f) return;
    dx /= len;
    dy /= len;
    float L = std::max(lw * 3, 4.f), W = std::max(lw * 1.5f, 2.f);
    D2D1_POINT_2F base = D2D1::Point2F(tip.x - dx * L, tip.y - dy * L);
    D2D1_POINT_2F l = D2D1::Point2F(base.x - dy * W, base.y + dx * W), rr = D2D1::Point2F(base.x + dy * W, base.y - dx * W);
    if (type == "oval") { r.rt->FillEllipse(D2D1::Ellipse(tip, W, W), b); return; }
    GeoBuilder g;
    if (type == "arrow") {
        g.poly({l, tip, rr}, false);
        auto geo = g.done();
        r.rt->DrawGeometry(geo.Get(), b, lw, strokeStyle("", true).Get());
        return;
    }
    if (type == "diamond") g.poly({tip, l, D2D1::Point2F(tip.x - dx * L * 2, tip.y - dy * L * 2), rr});
    else if (type == "stealth") g.poly({tip, l, D2D1::Point2F(tip.x - dx * L * 0.6f, tip.y - dy * L * 0.6f), rr});
    else g.poly({tip, l, rr});
    auto geo = g.done();
    r.rt->FillGeometry(geo.Get(), b);
}

// ---------------- text ----------------
struct Chain {
    std::vector<const ListStyle *> lists;      // lowest priority first
    std::vector<const BodyProps *> bodies;
    RunProps over;                             // shape style font colour / table style, applied before the shape's own list
    size_t overAt = 0;                         // index in lists before which `over` applies
};
static void overlayRun(RunProps &b, const RunProps &o) {
    if (o.sz) b.sz = o.sz;
    if (o.b >= 0) b.b = o.b;
    if (o.i >= 0) b.i = o.i;
    if (!o.u.empty()) b.u = o.u;
    if (!o.strike.empty()) b.strike = o.strike;
    if (!o.cap.empty()) b.cap = o.cap;
    if (o.baseline) b.baseline = o.baseline;
    if (o.color.set()) b.color = o.color;
    if (!o.latin.empty()) b.latin = o.latin;
}
static void overlayPara(ParaProps &b, const ParaProps &o) {
    if (!o.algn.empty()) b.algn = o.algn;
    if (o.marL >= 0) b.marL = o.marL;
    if (o.indent != INT32_MIN) b.indent = o.indent;
    if (o.bu != ParaProps::BuInherit) { b.bu = o.bu; b.buChar = o.buChar; b.buAuto = o.buAuto; b.buStart = o.buStart; }
    if (!o.buFont.empty()) b.buFont = o.buFont;
    if (o.buClr.set()) b.buClr = o.buClr;
    if (o.buSzPct) b.buSzPct = o.buSzPct;
    if (o.lnSpcPct || o.lnSpcPts) { b.lnSpcPct = o.lnSpcPct; b.lnSpcPts = o.lnSpcPts; }
    if (o.spcBefPts >= 0 || o.spcBefPct >= 0) { b.spcBefPts = o.spcBefPts; b.spcBefPct = o.spcBefPct; }
    if (o.spcAftPts >= 0 || o.spcAftPct >= 0) { b.spcAftPts = o.spcAftPts; b.spcAftPct = o.spcAftPct; }
    if (o.hasDefRPr) overlayRun(b.defRPr, o.defRPr);
}
static void overlayBody(BodyProps &b, const BodyProps &o) {
    if (!o.anchor.empty()) b.anchor = o.anchor;
    if (o.lIns >= 0) b.lIns = o.lIns;
    if (o.tIns >= 0) b.tIns = o.tIns;
    if (o.rIns >= 0) b.rIns = o.rIns;
    if (o.bIns >= 0) b.bIns = o.bIns;
    if (!o.wrap.empty()) b.wrap = o.wrap;
    if (o.fit != BodyProps::FitInherit) { b.fit = o.fit; b.fontScale = o.fontScale; b.lnReduce = o.lnReduce; }
    if (!o.vert.empty()) b.vert = o.vert;
    if (o.rot) b.rot = o.rot;
}
static Chain chainFor(const Ctx &c, const Shape &s) {
    Chain ch;
    ch.lists.push_back(&c.d.defaultText);
    if (s.ph && c.mas) {
        const Shape *lp = c.lay ? findPh(c.lay->shapes, s, false) : nullptr;
        const Shape *mp = findPh(c.mas->shapes, lp ? *lp : s, true);
        std::string t = s.phType.empty() ? (lp ? lp->phType : "") : s.phType;
        if (t == "title" || t == "ctrTitle") ch.lists.push_back(&c.mas->titleStyle);
        else if (t == "dt" || t == "ftr" || t == "sldNum" || t == "hdr") ch.lists.push_back(&c.mas->otherStyle);
        else ch.lists.push_back(&c.mas->bodyStyle);
        if (mp && mp->hasText) { ch.lists.push_back(&mp->text.lst); ch.bodies.push_back(&mp->text.bp); }
        if (lp && lp->hasText) { ch.lists.push_back(&lp->text.lst); ch.bodies.push_back(&lp->text.bp); }
    }
    ch.overAt = ch.lists.size();
    if (s.fontRefClr.set()) ch.over.color = s.fontRefClr;
    if (s.fontRef == "major") ch.over.latin = "+mj-lt";
    ch.lists.push_back(&s.text.lst);
    ch.bodies.push_back(&s.text.bp);
    return ch;
}
// A font as DirectWrite needs it. Office names fonts the GDI way ("Calibri Light" is family Calibri at
// weight 300), and newer Office themes use cloud fonts (Aptos) that Office keeps outside the system font folder.
struct FontRef {
    std::wstring family;
    ComPtr<IDWriteFontCollection> coll;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STRETCH stretch = DWRITE_FONT_STRETCH_NORMAL;
};
static ComPtr<IDWriteFontCollection> systemFonts() {
    static ComPtr<IDWriteFontCollection> sys;
    if (!sys) g_dw->GetSystemFontCollection(&sys);
    return sys;
}
static ComPtr<IDWriteFontCollection> officeCloudFonts() {
    static bool tried = false;
    static ComPtr<IDWriteFontCollection> coll;
    if (tried) return coll;
    tried = true;
    ComPtr<IDWriteFactory5> f5;
    ComPtr<IDWriteFontSetBuilder1> b;
    wchar_t base[MAX_PATH];
    if (FAILED(g_dw.As(&f5)) || FAILED(f5->CreateFontSetBuilder(&b)) || !GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) return coll;
    std::wstring root = std::wstring(base) + L"\\Microsoft\\FontCache\\4\\CloudFonts\\";
    WIN32_FIND_DATAW dirs;
    HANDLE hd = FindFirstFileW((root + L"*").c_str(), &dirs);
    if (hd == INVALID_HANDLE_VALUE) return coll;
    int n = 0;
    do {
        if (!(dirs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || dirs.cFileName[0] == L'.') continue;
        std::wstring dir = root + dirs.cFileName + L"\\";
        WIN32_FIND_DATAW fd;
        HANDLE hf = FindFirstFileW((dir + L"*.tt?").c_str(), &fd);
        if (hf == INVALID_HANDLE_VALUE) continue;
        do {
            ComPtr<IDWriteFontFile> file;
            if (SUCCEEDED(f5->CreateFontFileReference((dir + fd.cFileName).c_str(), nullptr, &file)) && SUCCEEDED(b->AddFontFile(file.Get()))) n++;
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    } while (FindNextFileW(hd, &dirs));
    FindClose(hd);
    ComPtr<IDWriteFontSet> set;
    ComPtr<IDWriteFontCollection1> c1;
    if (n && SUCCEEDED(b->CreateFontSet(&set)) && SUCCEEDED(f5->CreateFontCollectionFromFontSet(set.Get(), &c1))) coll = c1;
    return coll;
}
static bool hasFamily(IDWriteFontCollection *c, const std::wstring &name) {
    UINT32 i;
    BOOL ok = FALSE;
    return c && SUCCEEDED(c->FindFamilyName(name.c_str(), &i, &ok)) && ok;
}
static std::wstring familyName(IDWriteFontFamily *fam) {
    ComPtr<IDWriteLocalizedStrings> names;
    wchar_t buf[128] = L"";
    UINT32 i = 0;
    BOOL ok;
    if (SUCCEEDED(fam->GetFamilyNames(&names))) {
        names->FindLocaleName(L"en-us", &i, &ok);
        names->GetString(ok ? i : 0, buf, 128);
    }
    return buf;
}
static bool win32NameIs(IDWriteFont *font, const std::wstring &name) {
    ComPtr<IDWriteLocalizedStrings> w32;
    BOOL has = FALSE;
    if (FAILED(font->GetInformationalStrings(DWRITE_INFORMATIONAL_STRING_WIN32_FAMILY_NAMES, &w32, &has)) || !has) return false;
    for (UINT32 j = 0, nj = w32->GetCount(); j < nj; j++) {
        wchar_t buf[128] = L"";
        w32->GetString(j, buf, 128);
        if (!_wcsicmp(buf, name.c_str())) return true;
    }
    return false;
}
// "Calibri Light" -> family "Calibri", weight light. GDI knows installed fonts by that name.
static bool fromGdiName(const std::wstring &name, FontRef &out) {
    ComPtr<IDWriteGdiInterop> gi;
    ComPtr<IDWriteFont> font;
    ComPtr<IDWriteFontFamily> fam;
    LOGFONTW lf{};
    wcsncpy_s(lf.lfFaceName, name.c_str(), _TRUNCATE);
    lf.lfCharSet = DEFAULT_CHARSET;
    if (FAILED(g_dw->GetGdiInterop(&gi)) || FAILED(gi->CreateFontFromLOGFONT(&lf, &font)) || !win32NameIs(font.Get(), name) || FAILED(font->GetFontFamily(&fam))) return false;
    out.family = familyName(fam.Get());
    out.weight = font->GetWeight();
    out.stretch = font->GetStretch();
    return true;
}
// The same lookup in a private collection (Office cloud fonts), by scanning it.
static bool fromWin32Name(IDWriteFontCollection *c, const std::wstring &name, FontRef &out) {
    if (!c) return false;
    for (UINT32 f = 0, nf = c->GetFontFamilyCount(); f < nf; f++) {
        ComPtr<IDWriteFontFamily> fam;
        if (FAILED(c->GetFontFamily(f, &fam))) continue;
        for (UINT32 k = 0, nk = fam->GetFontCount(); k < nk; k++) {
            ComPtr<IDWriteFont> font;
            if (FAILED(fam->GetFont(k, &font)) || !win32NameIs(font.Get(), name)) continue;
            out.family = familyName(fam.Get());
            out.weight = font->GetWeight();
            out.stretch = font->GetStretch();
            return true;
        }
    }
    return false;
}
static const FontRef &resolveFont(const std::wstring &name) {
    static std::map<std::wstring, FontRef> cache;
    auto it = cache.find(name);
    if (it != cache.end()) return it->second;
    FontRef r;
    r.family = name;
    auto sys = systemFonts();
    if (hasFamily(sys.Get(), name)) r.coll = sys;
    else if (fromGdiName(name, r)) r.coll = sys;
    else if (auto cloud = officeCloudFonts(); hasFamily(cloud.Get(), name)) r.coll = cloud;
    else if (fromWin32Name(officeCloudFonts().Get(), name, r)) r.coll = officeCloudFonts();
    else r.coll = sys;   // DirectWrite substitutes per character
    return cache[name] = r;
}
static const FontRef &fontOf(const Ctx &c, const std::string &latin) {
    if (latin.empty() || latin == "+mn-lt") return resolveFont(wide(c.th.minor));
    if (latin == "+mj-lt") return resolveFont(wide(c.th.major));
    if (latin[0] == '+') return resolveFont(wide(c.th.minor));
    return resolveFont(wide(latin));
}
static ComPtr<IDWriteTextFormat> textFormat(const FontRef &font, float size, bool bold, bool italic) {
    static std::map<std::wstring, ComPtr<IDWriteTextFormat>> cache;
    wchar_t key[64];
    swprintf_s(key, L"|%.2f|%d%d|%d", size, bold, italic, (int)font.weight);
    auto &f = cache[font.family + key];
    if (!f) {
        if (cache.size() > 500) cache.clear();
        g_dw->CreateTextFormat(font.family.c_str(), font.coll.Get(), bold ? DWRITE_FONT_WEIGHT_BOLD : font.weight, italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                               font.stretch, std::max(size, 0.5f), L"", &f);
        if (f) f->SetIncrementalTabStop(72);
    }
    return f;
}
static ComPtr<IDWriteTextFormat> uiFormat(float size) { return textFormat(resolveFont(L"Segoe UI"), size, false, false); }
static std::wstring autoNumber(const std::string &type, int n) {
    auto roman = [](int v, bool upper) {
        static const std::pair<int, const char *> t[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
        std::wstring s;
        for (auto &p : t) while (v >= p.first) { for (const char *q = p.second; *q; q++) s += upper ? (wchar_t)towupper(*q) : (wchar_t)*q; v -= p.first; }
        return s;
    };
    auto alpha = [](int v, bool upper) { std::wstring s; while (v > 0) { s.insert(s.begin(), (wchar_t)((upper ? L'A' : L'a') + (v - 1) % 26)); v = (v - 1) / 26; } return s; };
    std::wstring core;
    if (type.rfind("alphaLc", 0) == 0) core = alpha(n, false);
    else if (type.rfind("alphaUc", 0) == 0) core = alpha(n, true);
    else if (type.rfind("romanLc", 0) == 0) core = roman(n, false);
    else if (type.rfind("romanUc", 0) == 0) core = roman(n, true);
    else core = std::to_wstring(n);
    if (type.find("ParenBoth") != std::string::npos) return L"(" + core + L")";
    if (type.find("ParenR") != std::string::npos) return core + L")";
    if (type.find("Period") != std::string::npos) return core + L".";
    if (type.find("Minus") != std::string::npos) return L"- " + core + L" -";
    return core;
}

// Lays out a text body inside a w x h box (points).
static void layoutBody(const Ctx &c, const TextBody &tb, const Chain &ch, float w, float h, Renderer *r, LaidText &out) {
    BodyProps bp;
    bp.anchor = "t";
    bp.lIns = bp.rIns = 91440;
    bp.tIns = bp.bIns = 45720;
    bp.wrap = "square";
    bp.fit = BodyProps::FitNone;
    for (auto b : ch.bodies) overlayBody(bp, *b);
    float lI = pt(bp.lIns), tI = pt(bp.tIns), rI = pt(bp.rIns), bI = pt(bp.bIns);
    out.areaL = lI;
    out.areaT = tI;
    out.areaW = std::max(1.f, w - lI - rI);
    out.areaH = h - tI - bI;
    bool wrap = bp.wrap != "none";
    float scale = bp.fit == BodyProps::FitNorm ? bp.fontScale / 100000.f : 1.f;
    float lnRed = bp.fit == BodyProps::FitNorm ? bp.lnReduce / 100000.f : 0.f;
    ParaProps levels[9];
    for (int l = 0; l < 9; l++) {
        ParaProps &p = levels[l];
        p.algn = "l";
        p.marL = 0;
        p.indent = 0;
        p.bu = ParaProps::BuNone;
        p.defRPr.sz = 1800;
        p.defRPr.color = ColorSpec::fromScheme("tx1");
        for (size_t i = 0; i < ch.lists.size(); i++) {
            if (i == ch.overAt) overlayRun(p.defRPr, ch.over);
            if (ch.lists[i]->has[l]) overlayPara(p, ch.lists[i]->lvl[l]);
        }
        if (ch.overAt >= ch.lists.size()) overlayRun(p.defRPr, ch.over);
    }
    std::map<int, std::pair<std::string, int>> counters;   // level -> (scheme, next number)
    float y = 0, maxW = 0;
    out.paras.clear();
    for (size_t pi = 0; pi < tb.paras.size(); pi++) {
        const Para &para = tb.paras[pi];
        int lvl = std::clamp(para.pp.lvl, 0, 8);
        ParaProps eff = levels[lvl];
        overlayPara(eff, para.pp);
        std::wstring text;
        struct R { UINT32 at, len; RunProps rp; };
        std::vector<R> runs;
        for (auto &run : para.runs) {
            RunProps rp = eff.defRPr;
            overlayRun(rp, run.rp);
            std::wstring t = run.text;
            if (run.kind == Run::Field && run.fldType == "slidenum") t = std::to_wstring(c.slideNo);
            if (rp.cap == "all") for (auto &ch2 : t) ch2 = (wchar_t)towupper(ch2);
            runs.push_back({(UINT32)text.size(), (UINT32)t.size(), rp});
            text += t;
        }
        RunProps first = eff.defRPr;
        if (runs.empty()) overlayRun(first, para.endRp);
        else first = runs[0].rp;
        float size = std::max(1.f, first.sz / 100.f * scale);
        bool bullet = (eff.bu == ParaProps::BuChar || eff.bu == ParaProps::BuAuto) && !text.empty();
        float marL = pt(std::max(0, eff.marL)), indent = pt(eff.indent == INT32_MIN ? 0 : eff.indent);
        float x0 = bullet ? marL : std::max(0.f, marL + indent);
        float lw = std::max(1.f, out.areaW - x0);
        auto fmt = textFormat(fontOf(c, first.latin), size, first.b == 1, first.i == 1);
        LaidPara lp;
        lp.len = (int)text.size();
        g_dw->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt.Get(), lw, 100000, &lp.lay);
        if (!lp.lay) continue;
        auto *L = lp.lay.Get();
        L->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        L->SetTextAlignment(eff.algn == "ctr" ? DWRITE_TEXT_ALIGNMENT_CENTER : eff.algn == "r" ? DWRITE_TEXT_ALIGNMENT_TRAILING : eff.algn == "just" || eff.algn == "dist" ? DWRITE_TEXT_ALIGNMENT_JUSTIFIED : DWRITE_TEXT_ALIGNMENT_LEADING);
        for (auto &run : runs) {
            DWRITE_TEXT_RANGE rg{run.at, run.len};
            if (!run.len) continue;
            float sz = std::max(1.f, run.rp.sz / 100.f * scale * (run.rp.baseline ? 0.65f : 1.f));
            const FontRef &font = fontOf(c, run.rp.latin);
            L->SetFontCollection(font.coll.Get(), rg);
            L->SetFontFamilyName(font.family.c_str(), rg);
            L->SetFontSize(sz, rg);
            L->SetFontWeight(run.rp.b == 1 ? DWRITE_FONT_WEIGHT_BOLD : font.weight, rg);
            L->SetFontStretch(font.stretch, rg);
            L->SetFontStyle(run.rp.i == 1 ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, rg);
            L->SetUnderline(!run.rp.u.empty() && run.rp.u != "none", rg);
            L->SetStrikethrough(!run.rp.strike.empty() && run.rp.strike != "noStrike", rg);
            if (r) {
                float al;
                uint32_t rgb = color(c, run.rp.color, al);
                L->SetDrawingEffect(r->brush(rgb, al), rg);
            }
        }
        float pct = (eff.lnSpcPct ? eff.lnSpcPct / 100000.f : 1.f) - lnRed;
        ComPtr<IDWriteTextLayout3> L3;
        if (eff.lnSpcPts > 0) {
            float hgt = eff.lnSpcPts / 100.f * scale;
            L->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, hgt, hgt * 0.8f);
        } else if (fabsf(pct - 1) > 0.001f && SUCCEEDED(lp.lay.As(&L3))) {
            DWRITE_LINE_SPACING ls{};
            ls.method = DWRITE_LINE_SPACING_METHOD_PROPORTIONAL;
            ls.height = std::max(0.1f, pct);
            ls.baseline = std::max(0.1f, pct);
            L3->SetLineSpacing(&ls);
        }
        DWRITE_TEXT_METRICS m{};
        L->GetMetrics(&m);
        auto spacing = [&](int pts, int pctv) { return pts >= 0 ? pts / 100.f : pctv >= 0 ? pctv / 100000.f * size * 1.2f : 0.f; };
        if (pi > 0) y += spacing(eff.spcBefPts, eff.spcBefPct);
        lp.x = x0;
        lp.y = y;
        y += m.height;
        y += spacing(eff.spcAftPts, eff.spcAftPct);
        maxW = std::max(maxW, x0 + m.widthIncludingTrailingWhitespace);
        // numbering continues across paragraphs of the same level and scheme
        if (bullet) {
            std::wstring b;
            FontRef bfont = fontOf(c, first.latin);
            if (eff.bu == ParaProps::BuAuto) {
                auto &ct = counters[lvl];
                if (ct.first != eff.buAuto) ct = {eff.buAuto, eff.buStart};
                b = autoNumber(eff.buAuto, ct.second++);
            } else {
                b = eff.buChar.empty() ? L"\x2022" : eff.buChar;
                if (!eff.buFont.empty() && eff.buFont[0] != '+') bfont = resolveFont(wide(eff.buFont));
            }
            for (auto it = counters.begin(); it != counters.end();) it = it->first > lvl ? counters.erase(it) : std::next(it);
            float bsz = size * (eff.buSzPct ? eff.buSzPct / 100000.f : 1.f);
            auto bf = textFormat(bfont, bsz, false, false);
            g_dw->CreateTextLayout(b.c_str(), (UINT32)b.size(), bf.Get(), 1000, 1000, &lp.bullet);
            if (lp.bullet) {
                lp.bullet->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                if (r) {
                    float al;
                    uint32_t rgb = color(c, eff.buClr.set() ? eff.buClr : first.color, al);
                    lp.bullet->SetDrawingEffect(r->brush(rgb, al), DWRITE_TEXT_RANGE{0, (UINT32)b.size()});
                }
                DWRITE_LINE_METRICS lm[1], bm[1];
                UINT32 n;
                L->GetLineMetrics(lm, 1, &n);
                lp.bullet->GetLineMetrics(bm, 1, &n);
                lp.bx = std::max(0.f, marL + indent);
                lp.by = lm[0].baseline - bm[0].baseline;
            }
        } else if (!text.empty()) counters.erase(lvl);
        out.paras.push_back(lp);
    }
    float dy = bp.anchor == "ctr" ? (out.areaH - y) / 2 : bp.anchor == "b" ? out.areaH - y : 0;
    for (auto &p : out.paras) {
        p.x += lI;
        p.y += tI + dy;
        p.bx += lI;
        p.by += p.y;
    }
    out.contentH = y + tI + bI;
    out.contentW = maxW + lI + rI;
}
static void drawLaid(Renderer &r, const LaidText &t, uint32_t fallbackRgb) {
    for (auto &p : t.paras) {
        r.rt->DrawTextLayout(D2D1::Point2F(p.x, p.y), p.lay.Get(), r.brush(fallbackRgb), D2D1_DRAW_TEXT_OPTIONS_NONE);
        if (p.bullet) r.rt->DrawTextLayout(D2D1::Point2F(p.bx, p.by), p.bullet.Get(), r.brush(fallbackRgb), D2D1_DRAW_TEXT_OPTIONS_NONE);
    }
}

bool layoutShapeText(const Deck &d, const Slide &s, const Shape &sh, LaidText &out, int slideNo) {
    if (!sh.hasText) return false;
    Ctx c = makeCtx(d, s, slideNo);
    Xfrm x = effXfrm(d, s, sh);
    layoutBody(c, sh.text, chainFor(c, sh), pt(x.cx), pt(x.cy), nullptr, out);
    return true;
}

BodyProps effectiveBody(const Deck &d, const Slide &s, const Shape &sh) {
    Ctx c = makeCtx(d, s, 1);
    Chain ch = chainFor(c, sh);
    BodyProps bp;
    bp.anchor = "t";
    bp.lIns = bp.rIns = 91440;
    bp.tIns = bp.bIns = 45720;
    bp.wrap = "square";
    bp.fit = BodyProps::FitNone;
    for (auto b : ch.bodies) overlayBody(bp, *b);
    return bp;
}
ParaProps effectivePara(const Deck &d, const Slide &s, const Shape &sh, const ParaProps &own) {
    Ctx c = makeCtx(d, s, 1);
    Chain ch = chainFor(c, sh);
    int lvl = std::clamp(own.lvl, 0, 8);
    ParaProps p;
    p.algn = "l";
    p.marL = 0;
    p.indent = 0;
    p.bu = ParaProps::BuNone;
    p.defRPr.sz = 1800;
    p.defRPr.color = ColorSpec::fromScheme("tx1");
    for (size_t i = 0; i < ch.lists.size(); i++) {
        if (i == ch.overAt) overlayRun(p.defRPr, ch.over);
        if (ch.lists[i]->has[lvl]) overlayPara(p, ch.lists[i]->lvl[lvl]);
    }
    if (ch.overAt >= ch.lists.size()) overlayRun(p.defRPr, ch.over);
    overlayPara(p, own);
    p.lvl = lvl;
    return p;
}
RunProps effectiveRun(const Deck &d, const Slide &s, const Shape &sh, int lvl, const RunProps &own) {
    ParaProps pp;
    pp.lvl = lvl;
    RunProps r = effectivePara(d, s, sh, pp).defRPr;
    overlayRun(r, own);
    return r;
}
uint32_t resolveColor(const Deck &d, const Slide &s, const ColorSpec &cs) {
    Ctx c = makeCtx(d, s, 1);
    float a;
    return color(c, cs, a);
}
std::wstring resolvedFontName(const Deck &d, const Slide &s, const std::string &latin) {
    Ctx c = makeCtx(d, s, 1);
    if (latin.empty() || latin == "+mn-lt" || (latin[0] == '+' && latin != "+mj-lt")) return wide(c.th.minor);
    if (latin == "+mj-lt") return wide(c.th.major);
    return wide(latin);
}

static std::wstring promptFor(const Ctx &c, const Shape &s) {
    const Shape *lp = c.lay ? findPh(c.lay->shapes, s, false) : nullptr;
    if (lp && lp->raw.find("hasCustomPrompt=\"1\"") != std::string::npos && lp->hasText) return lp->text.plain();
    std::string t = s.phType.empty() && lp ? lp->phType : s.phType;
    if (t == "title" || t == "ctrTitle") return L"Click to add title";
    if (t == "subTitle") return L"Click to add subtitle";
    if (t == "dt" || t == "ftr" || t == "sldNum" || t == "hdr") return L"";
    if (t == "pic") return L"Picture";
    if (t == "chart") return L"Chart";
    if (t == "tbl") return L"Table";
    return L"Click to add text";
}

// ---------------- shapes ----------------
static Xfrm childToParent(const Xfrm &k, const Xfrm &g) {
    Xfrm o = k;
    double sx = g.chcx ? (double)g.cx / g.chcx : 1, sy = g.chcy ? (double)g.cy / g.chcy : 1;
    double x = g.x + (k.x - g.chx) * sx, y = g.y + (k.y - g.chy) * sy, w = k.cx * sx, h = k.cy * sy;
    double cx = x + w / 2, cy = y + h / 2, gcx = g.x + g.cx / 2.0, gcy = g.y + g.cy / 2.0;
    if (g.flipH) cx = 2 * gcx - cx;
    if (g.flipV) cy = 2 * gcy - cy;
    double a = g.rot / 60000.0 * M_PI / 180, dx = cx - gcx, dy = cy - gcy;
    cx = gcx + dx * cos(a) - dy * sin(a);
    cy = gcy + dx * sin(a) + dy * cos(a);
    o.cx = (EMU)w;
    o.cy = (EMU)h;
    o.x = (EMU)(cx - w / 2);
    o.y = (EMU)(cy - h / 2);
    o.flipH = k.flipH != g.flipH;
    o.flipV = k.flipV != g.flipV;
    o.rot = ((o.flipH != o.flipV ? -k.rot : k.rot) + g.rot) % 21600000;
    o.set = true;
    return o;
}

static void drawShape(Renderer &r, const Ctx &c, const Shape &s, const Xfrm &xf, const D2D1_MATRIX_3X2_F &base, bool onSlide);

// A picture (or picture fill) stretched over dst, or tiled; `fx` carries recolouring and transparency.
static void drawPicture(Renderer &r, const Ctx &c, const std::map<std::string, Rel> &rels, const Fill &fx, uint32_t phClr, const int crop[4], D2D1_RECT_F dst, ID2D1Geometry *clip) {
    const Rel *rel = relOf(rels, fx.blipRel);
    if (!rel) return;
    std::vector<uint32_t> duo;
    float al;
    for (auto &cs : fx.duotone) duo.push_back(color(c, cs, al, phClr));
    ID2D1Bitmap *bm = bitmapFor(r, c.d, rel->target, duo);
    if (!bm) return;
    float opacity = fx.alpha / 100000.f;
    D2D1_SIZE_F sz = bm->GetSize();
    if (clip) r.rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip), nullptr);
    if (fx.tile) {
        ComPtr<ID2D1BitmapBrush> br;
        r.rt->CreateBitmapBrush(bm, D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR), &br);
        if (br) {
            br->SetTransform(D2D1::Matrix3x2F::Scale(0.75f * fx.tileSx / 100000.f, 0.75f * fx.tileSy / 100000.f) * D2D1::Matrix3x2F::Translation(dst.left, dst.top));
            br->SetOpacity(opacity);
            r.rt->FillRectangle(dst, br.Get());
        }
    } else {
        D2D1_RECT_F src = D2D1::RectF(sz.width * crop[0] / 100000.f, sz.height * crop[1] / 100000.f, sz.width * (1 - crop[2] / 100000.f), sz.height * (1 - crop[3] / 100000.f));
        ComPtr<ID2D1DeviceContext> dc;
        if (SUCCEEDED(r.rt->QueryInterface(IID_PPV_ARGS(&dc)))) dc->DrawBitmap(bm, dst, opacity, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, src, nullptr);
        else r.rt->DrawBitmap(bm, dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
    }
    if (clip) r.rt->PopLayer();
}

static void drawTable(Renderer &r, const Ctx &c, const Shape &s, const Xfrm &xf, const D2D1_MATRIX_3X2_F &base) {
    const Table &t = *s.table;
    r.rt->SetTransform(shapeMatrix(xf) * base);
    std::vector<float> xs{0};
    for (EMU w : t.cols) xs.push_back(xs.back() + pt(w));
    bool styled = !t.styleId.empty();
    float al;
    uint32_t accent = c.th.clr[4], white = color(c, ColorSpec::fromScheme("lt1"), al), dark = color(c, ColorSpec::fromScheme("dk1"), al);
    auto tint = [](uint32_t rgb, double f) {
        float a;
        return applyMods(rgb, {{"tint", (int)(f * 100000)}}, a);
    };
    // row heights grow to fit their text
    std::vector<float> rh;
    std::vector<std::vector<LaidText>> laid(t.rows.size());
    for (size_t ri = 0; ri < t.rows.size(); ri++) {
        float h = ri < t.rowH.size() ? pt(t.rowH[ri]) : 20;
        laid[ri].resize(t.rows[ri].size());
        for (size_t ci = 0; ci < t.rows[ri].size() && ci + 1 < xs.size(); ci++) {
            const TableCell &cell = t.rows[ri][ci];
            if (cell.hMerge || cell.vMerge) continue;
            float w = xs[std::min(xs.size() - 1, ci + cell.gridSpan)] - xs[ci];
            Chain ch;
            ch.lists = {&c.d.defaultText, &cell.tx.lst};
            ch.overAt = 1;
            ch.over.sz = 1800;
            if (styled) ch.over.color = ColorSpec::fromRgb(ri == 0 && t.firstRow ? white : dark);
            if (styled && ri == 0 && t.firstRow) ch.over.b = 1;
            BodyProps cellBp;
            cellBp.lIns = cell.marL; cellBp.rIns = cell.marR; cellBp.tIns = cell.marT; cellBp.bIns = cell.marB;
            cellBp.anchor = cell.anchor.empty() ? "t" : cell.anchor;
            ch.bodies = {&cellBp};
            layoutBody(c, cell.tx, ch, w, 0, &r, laid[ri][ci]);
            if (cell.rowSpan == 1) h = std::max(h, laid[ri][ci].contentH);
        }
        rh.push_back(h);
    }
    std::vector<float> ys{0};
    for (float h : rh) ys.push_back(ys.back() + h);
    for (size_t ri = 0; ri < t.rows.size(); ri++)
        for (size_t ci = 0; ci < t.rows[ri].size() && ci + 1 < xs.size(); ci++) {
            const TableCell &cell = t.rows[ri][ci];
            if (cell.hMerge || cell.vMerge) continue;
            D2D1_RECT_F rc = D2D1::RectF(xs[ci], ys[ri], xs[std::min(xs.size() - 1, ci + cell.gridSpan)], ys[std::min(ys.size() - 1, ri + cell.rowSpan)]);
            if (cell.fill.kind == Fill::Solid || cell.fill.kind == Fill::Grad) {
                if (auto b = fillBrush(r, c, cell.fill, 0, rc)) r.rt->FillRectangle(rc, b.Get());
            } else if (styled && cell.fill.kind != Fill::None) {
                bool header = ri == 0 && t.firstRow;
                bool band = t.bandRow && !header && ((ri - (t.firstRow ? 1 : 0)) % 2 == 0);
                r.rt->FillRectangle(rc, r.brush(header ? accent : band ? tint(accent, 0.4) : tint(accent, 0.2)));
            }
            // text: re-anchor vertically in the final cell height
            LaidText &lt = laid[ri][ci];
            float extra = (rc.bottom - rc.top) - lt.contentH;
            float dy = cell.anchor == "ctr" ? extra / 2 : cell.anchor == "b" ? extra : 0;
            r.rt->SetTransform(D2D1::Matrix3x2F::Translation(rc.left, rc.top + std::max(0.f, dy)) * shapeMatrix(xf) * base);
            drawLaid(r, lt, dark);
            r.rt->SetTransform(shapeMatrix(xf) * base);
            if (styled) r.rt->DrawRectangle(rc, r.brush(white), 1);
            D2D1_POINT_2F p[4][2] = {{{rc.left, rc.top}, {rc.left, rc.bottom}}, {{rc.left, rc.top}, {rc.right, rc.top}},
                                     {{rc.right, rc.top}, {rc.right, rc.bottom}}, {{rc.left, rc.bottom}, {rc.right, rc.bottom}}};
            for (int k = 0; k < 4; k++) {
                const LineSpec &l = cell.border[k];
                if (!l.present || l.fill.kind != Fill::Solid) continue;
                uint32_t rgb = color(c, l.fill.color, al);
                r.rt->DrawLine(p[k][0], p[k][1], r.brush(rgb, al), l.w >= 0 ? std::max(0.5f, pt(l.w)) : 1.f);
            }
        }
}

static void drawObjectBox(Renderer &r, const Xfrm &xf, const D2D1_MATRIX_3X2_F &base, const wchar_t *label) {
    r.rt->SetTransform(shapeMatrix(xf) * base);
    D2D1_RECT_F rc = D2D1::RectF(0, 0, pt(xf.cx), pt(xf.cy));
    r.rt->FillRectangle(rc, r.brush(0xF2F2F2));
    r.rt->DrawRectangle(rc, r.brush(0xBFBFBF), 1);
    auto f = uiFormat(std::clamp(pt(xf.cy) / 8, 8.f, 20.f));
    ComPtr<IDWriteTextLayout> l;
    g_dw->CreateTextLayout(label, (UINT32)wcslen(label), f.Get(), rc.right, rc.bottom, &l);
    l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    r.rt->DrawTextLayout(D2D1::Point2F(0, 0), l.Get(), r.brush(0x7F7F7F));
}

static void drawShape(Renderer &r, const Ctx &c, const Shape &s, const Xfrm &xf, const D2D1_MATRIX_3X2_F &base, bool onSlide) {
    if (s.kind == Shape::Group) {
        for (auto &k : s.kids) drawShape(r, c, k, k.xf.set ? childToParent(k.xf, xf) : k.xf, base, false);
        return;
    }
    if (s.kind == Shape::Alt) {
        if (!s.kids.empty()) drawShape(r, c, s.kids[0], s.kids[0].xf, base, onSlide);
        return;
    }
    if (s.kind == Shape::Frame) {
        if (s.table) drawTable(r, c, s, xf, base);
        else if (s.frameKind == "dgm" && !s.kids.empty()) {
            D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Translation(pt(xf.x), pt(xf.y)) * base;
            for (auto &k : s.kids) drawShape(r, c, k, k.xf, m, false);
        } else drawObjectBox(r, xf, base, s.frameKind == "chart" ? L"Chart" : s.frameKind == "dgm" ? L"SmartArt" : L"Embedded object");
        return;
    }
    float w = pt(xf.cx), h = pt(xf.cy);
    D2D1_MATRIX_3X2_F m = shapeMatrix(xf) * base;
    r.rt->SetTransform(m);
    bool open;
    LineEnds ends;
    auto geo = geometry(s, w, h, open, ends);
    uint32_t phClr = 0;
    Fill f = effFill(c, s, phClr);
    D2D1_RECT_F box = D2D1::RectF(0, 0, w, h);
    bool emptyPh = onSlide && s.ph && s.kind == Shape::Sp && (!s.hasText || s.text.empty());
    static const int noCrop[4] = {};
    if (f.kind == Fill::Blip) drawPicture(r, c, s.fill.kind == Fill::Blip ? s.rels : c.th.rels, f, phClr, noCrop, box, geo.Get());
    else if (!open && f.kind != Fill::None)
        if (auto b = fillBrush(r, c, f, phClr, box)) r.rt->FillGeometry(geo.Get(), b.Get());
    if (s.kind == Shape::Pic) drawPicture(r, c, s.rels, s.blip, 0, s.crop, box, s.geom == "rect" && s.custGeom.empty() ? nullptr : geo.Get());
    EffLine l = effLine(c, s);
    if (l.on) {
        ComPtr<ID2D1Brush> lb = fillBrush(r, c, l.fill, l.phClr, box);
        if (lb) {
            float lw = std::max(l.w, 0.5f);
            r.rt->DrawGeometry(geo.Get(), lb.Get(), lw, strokeStyle(l.dash, false).Get());
            if (ends.valid) {
                arrowHead(r, lb.Get(), l.head, ends.a, ends.aFrom, lw);
                arrowHead(r, lb.Get(), l.tail, ends.b, ends.bFrom, lw);
            }
        }
    } else if (emptyPh && r.editView && s.phType != "dt" && s.phType != "ftr" && s.phType != "sldNum") {
        static ComPtr<ID2D1StrokeStyle> dotted;
        if (!dotted) {
            float dash[] = {2, 2};
            g_d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10, D2D1_DASH_STYLE_CUSTOM), dash, 2, &dotted);
        }
        D2D1_MATRIX_3X2_F full = m;
        float sx = sqrtf(full._11 * full._11 + full._12 * full._12);
        r.rt->DrawRectangle(box, r.brush(0xA0A0A0), 1 / std::max(sx, 0.01f), dotted.Get());
    }
    if (s.hasText && s.kind == Shape::Sp) {
        const TextBody *tb = &s.text;
        TextBody prompt;
        if (emptyPh) {
            if (!r.editView || r.editing == &s) tb = nullptr;
            else {
                std::wstring p = promptFor(c, s);
                if (p.empty()) tb = nullptr;
                else {
                    prompt = s.text;
                    if (prompt.paras.empty()) prompt.paras.emplace_back();
                    prompt.paras.resize(1);
                    RunProps rp = prompt.paras[0].endRp;
                    prompt.paras[0].runs.clear();
                    Run run;
                    run.text = p;
                    run.rp = rp;
                    prompt.paras[0].runs.push_back(run);
                    tb = &prompt;
                }
            }
        }
        if (tb) {
            LaidText lt;
            layoutBody(c, *tb, chainFor(c, s), w, h, &r, lt);
            r.rt->SetTransform(textMatrix(xf) * base);
            drawLaid(r, lt, 0);
        }
    }
}

static void drawBackground(Renderer &r, const Ctx &c, const D2D1_MATRIX_3X2_F &base) {
    struct Src { const Fill *fill; int ref; const ColorSpec *refClr; const std::map<std::string, Rel> *rels; };
    std::vector<Src> srcs;
    if (c.slide.hasBg) srcs.push_back({&c.slide.bg, c.slide.bgRef, &c.slide.bgRefClr, &c.slide.rels});
    if (c.lay) srcs.push_back({&c.lay->bg, c.lay->bgRef, &c.lay->bgRefClr, &c.lay->rels});
    if (c.mas) srcs.push_back({&c.mas->bg, c.mas->bgRef, &c.mas->bgRefClr, &c.mas->rels});
    r.rt->SetTransform(base);
    D2D1_RECT_F rc = D2D1::RectF(0, 0, pt(c.d.cx), pt(c.d.cy));
    r.rt->FillRectangle(rc, r.brush(0xFFFFFF));
    for (auto &s : srcs) {
        Fill f = *s.fill;
        uint32_t phClr = 0;
        const std::map<std::string, Rel> *rels = s.rels;
        if (f.kind == Fill::Inherit && s.ref > 0) {
            rels = &c.th.rels;   // theme fills name pictures in the theme part
            float al;
            phClr = color(c, *s.refClr, al);
            int idx = s.ref >= 1001 ? s.ref - 1001 : s.ref - 1;
            const auto &list = s.ref >= 1001 ? c.th.bgFills : c.th.fills;
            if (idx >= 0 && idx < (int)list.size()) f = list[idx];
            else { f.kind = Fill::Solid; f.color = ColorSpec::fromScheme("phClr"); }
        }
        if (f.kind == Fill::Inherit) continue;
        if (f.kind == Fill::Blip) {
            static const int crop[4] = {};
            drawPicture(r, c, *rels, f, phClr, crop, rc, nullptr);
        } else if (auto b = fillBrush(r, c, f, phClr, rc)) r.rt->FillRectangle(rc, b.Get());
        return;
    }
}

void drawSlide(Renderer &r, const Deck &d, const Slide &s, int slideNo, const D2D1_MATRIX_3X2_F &base) {
    Ctx c = makeCtx(d, s, slideNo);
    drawBackground(r, c, base);
    if (s.showMasterSp) {
        if (c.mas && (!c.lay || c.lay->showMasterSp))
            for (auto &sh : c.mas->shapes) if (!sh.ph) drawShape(r, c, sh, sh.xf, base, false);
        if (c.lay)
            for (auto &sh : c.lay->shapes) if (!sh.ph) drawShape(r, c, sh, sh.xf, base, false);
    }
    for (auto &sh : s.shapes) drawShape(r, c, sh, effXfrm(d, s, sh), base, true);
    r.rt->SetTransform(base);
}

bool renderSlidePng(const Deck &d, int index, const std::wstring &path, int width) {
    if (index < 0 || index >= (int)d.slides.size()) return false;
    int height = (int)lround((double)width * d.cy / d.cx);
    ComPtr<IWICBitmap> bmp;
    if (FAILED(g_wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) return false;
    ComPtr<ID2D1RenderTarget> rt;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(g_d2d->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt))) return false;
    Renderer r;
    r.reset(rt.Get());
    rt->BeginDraw();
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    float sc = width / pt(d.cx);
    drawSlide(r, d, *d.slides[index], index + 1, D2D1::Matrix3x2F::Scale(sc, sc));
    if (FAILED(rt->EndDraw())) return false;
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(g_wic->CreateStream(&st)) || FAILED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&fr, nullptr)) || FAILED(fr->Initialize(nullptr)) || FAILED(fr->WriteSource(bmp.Get(), nullptr)) || FAILED(fr->Commit()) || FAILED(enc->Commit()))
        return false;
    return true;
}
