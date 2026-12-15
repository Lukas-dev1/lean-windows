// Document core: opening/saving, writing placed items into the PDF, artwork, images -> PDF.
#include "app.h"
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>

// ---------------------------------------------------------------- matrices
Mat matMul(const Mat& m, const Mat& n) {
    return {m.a * n.a + m.b * n.c, m.a * n.b + m.b * n.d, m.c * n.a + m.d * n.c,
            m.c * n.b + m.d * n.d, m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f};
}
Mat matInv(const Mat& m) {
    double det = m.a * m.d - m.b * m.c;
    if (det == 0) return {};
    return {m.d / det, -m.b / det, -m.c / det, m.a / det, (m.c * m.f - m.d * m.e) / det, (m.b * m.e - m.a * m.f) / det};
}
void matApply(const Mat& m, double x, double y, double& ox, double& oy) {
    ox = m.a * x + m.c * y + m.e;
    oy = m.b * x + m.d * y + m.f;
}

// ---------------------------------------------------------------- strings
std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
std::wstring fromUtf16(const unsigned short* p, size_t n) {
    std::wstring w(reinterpret_cast<const wchar_t*>(p), n);
    while (!w.empty() && w.back() == 0) w.pop_back();
    return w;
}
std::wstring todayText() {
    wchar_t buf[80];
    if (!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, nullptr, nullptr, buf, 80, nullptr)) return L"";
    return buf;
}

// ---------------------------------------------------------------- artwork
std::shared_ptr<Art> artCheck() {
    auto a = std::make_shared<Art>();
    a->w = a->h = 14;
    Shape s;
    s.width = 2.2f;
    s.segs = {{'M', {2.2f}, {7.6f}}, {'L', {5.6f}, {11.2f}}, {'L', {11.8f}, {2.8f}}};
    a->shapes.push_back(s);
    return a;
}
std::shared_ptr<Art> artCross() {
    auto a = std::make_shared<Art>();
    a->w = a->h = 14;
    Shape s;
    s.width = 2.2f;
    s.segs = {{'M', {3}, {3}}, {'L', {11}, {11}}, {'M', {11}, {3}}, {'L', {3}, {11}}};
    a->shapes.push_back(s);
    return a;
}

std::shared_ptr<Art> artFromStrokes(const std::vector<std::vector<Pt>>& strokes, float scale, float penWidth, COLORREF color) {
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (auto& s : strokes)
        for (auto& p : s) x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
    if (x0 > x1) return nullptr;
    float pad = penWidth;  // room for the round pen ends
    auto a = std::make_shared<Art>();
    a->color = color;
    a->w = (x1 - x0 + 2 * pad) * scale;
    a->h = (y1 - y0 + 2 * pad) * scale;
    auto P = [&](Pt p) { return Pt{(p.x - x0 + pad) * scale, (p.y - y0 + pad) * scale}; };
    Shape sh;
    sh.width = penWidth * scale;
    for (auto& s : strokes) {
        // drop points closer than half a unit, then smooth with quadratic curves through the midpoints
        std::vector<Pt> p;
        for (auto& q : s)
            if (p.empty() || std::hypot(q.x - p.back().x, q.y - p.back().y) >= 0.5f) p.push_back(q);
        if (p.empty()) continue;
        Pt s0 = P(p[0]);
        sh.segs.push_back({'M', {s0.x}, {s0.y}});
        if (p.size() == 1) {  // a dot
            sh.segs.push_back({'L', {s0.x + 0.01f}, {s0.y}});
            continue;
        }
        if (p.size() == 2) {
            Pt e = P(p[1]);
            sh.segs.push_back({'L', {e.x}, {e.y}});
            continue;
        }
        Pt prev = s0;
        for (size_t i = 1; i + 1 < p.size(); i++) {
            Pt c = P(p[i]), n = P(p[i + 1]);
            Pt end = i + 2 == p.size() ? n : Pt{(c.x + n.x) / 2, (c.y + n.y) / 2};
            Pt c1{prev.x + 2.f / 3 * (c.x - prev.x), prev.y + 2.f / 3 * (c.y - prev.y)};
            Pt c2{end.x + 2.f / 3 * (c.x - end.x), end.y + 2.f / 3 * (c.y - end.y)};
            sh.segs.push_back({'C', {c1.x, c2.x, end.x}, {c1.y, c2.y, end.y}});
            prev = end;
        }
    }
    if (sh.segs.empty()) return nullptr;
    a->shapes.push_back(std::move(sh));
    return a;
}

std::shared_ptr<Art> artFromText(const std::wstring& text, const std::wstring& font, COLORREF color) {
    if (text.empty()) return nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT f = CreateFontW(-72, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, 0, ANTIALIASED_QUALITY, 0, font.c_str());
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    BeginPath(dc);
    TextOutW(dc, 0, 0, text.c_str(), (int)text.size());
    EndPath(dc);
    int n = GetPath(dc, nullptr, nullptr, 0);
    std::vector<POINT> pt(std::max(n, 0));
    std::vector<BYTE> ty(std::max(n, 0));
    if (n > 0) GetPath(dc, pt.data(), ty.data(), n);
    SelectObject(dc, old);
    DeleteObject(f);
    DeleteDC(dc);
    if (n <= 0) return nullptr;
    long x0 = LONG_MAX, y0 = LONG_MAX, x1 = LONG_MIN, y1 = LONG_MIN;
    for (auto& p : pt) x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
    const float pad = 2, scale = 0.5f;  // 72 px glyphs -> 36 pt
    auto a = std::make_shared<Art>();
    a->color = color;
    a->w = (x1 - x0 + 2 * pad) * scale;
    a->h = (y1 - y0 + 2 * pad) * scale;
    auto X = [&](long v) { return (v - x0 + pad) * scale; };
    auto Y = [&](long v) { return (v - y0 + pad) * scale; };
    Shape sh;
    sh.fill = true;
    for (int i = 0; i < n;) {
        BYTE t = ty[i] & ~PT_CLOSEFIGURE;
        bool close = ty[i] & PT_CLOSEFIGURE;
        if (t == PT_MOVETO) {
            sh.segs.push_back({'M', {X(pt[i].x)}, {Y(pt[i].y)}});
            i++;
        } else if (t == PT_LINETO) {
            sh.segs.push_back({'L', {X(pt[i].x)}, {Y(pt[i].y)}});
            i++;
        } else if (t == PT_BEZIERTO && i + 2 < n) {
            close = ty[i + 2] & PT_CLOSEFIGURE;
            sh.segs.push_back({'C', {X(pt[i].x), X(pt[i + 1].x), X(pt[i + 2].x)}, {Y(pt[i].y), Y(pt[i + 1].y), Y(pt[i + 2].y)}});
            i += 3;
        } else {
            i++;
        }
        if (close) sh.segs.push_back({'Z', {}, {}});
    }
    a->shapes.push_back(std::move(sh));
    return a;
}

static IWICImagingFactory* wic() {
    static IWICImagingFactory* f = nullptr;
    if (!f) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    return f;
}
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() { return p; }
    operator T*() { return p; }
};

static int exifOrientation(IWICBitmapFrameDecode* fr) {
    Com<IWICMetadataQueryReader> q;
    if (FAILED(fr->GetMetadataQueryReader(&q))) return 1;
    PROPVARIANT v;
    PropVariantInit(&v);
    int o = 1;
    static const wchar_t* const names[] = {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"};
    for (const wchar_t* name : names) {
        if (SUCCEEDED(q->GetMetadataByName(name, &v))) {
            if (v.vt == VT_UI2) o = v.uiVal;
            PropVariantClear(&v);
            break;
        }
    }
    return o >= 1 && o <= 8 ? o : 1;
}

// Decodes an image file to straight-alpha BGRA with EXIF orientation applied, at most maxDim per side.
static bool decodeImage(const std::wstring& file, int maxDim, int& w, int& h, std::vector<BYTE>& px) {
    IWICImagingFactory* f = wic();
    if (!f) return false;
    Com<IWICBitmapDecoder> dec;
    Com<IWICBitmapFrameDecode> fr;
    if (FAILED(f->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &fr)))
        return false;
    IWICBitmapSource* src = fr;
    UINT iw, ih;
    fr->GetSize(&iw, &ih);
    Com<IWICBitmapScaler> sc;
    if (maxDim > 0 && (int)std::max(iw, ih) > maxDim) {
        double k = (double)maxDim / std::max(iw, ih);
        UINT nw = std::max(1u, (UINT)(iw * k)), nh = std::max(1u, (UINT)(ih * k));
        if (FAILED(f->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(src, nw, nh, WICBitmapInterpolationModeFant))) return false;
        src = sc;
    }
    static const WICBitmapTransformOptions tr[9] = {
        WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180,
        WICBitmapTransformFlipVertical, (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate90, (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate270};
    int o = exifOrientation(fr);
    Com<IWICFormatConverter> cv;
    if (FAILED(f->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    src = cv;
    Com<IWICBitmapFlipRotator> rot;
    if (o != 1) {
        if (FAILED(f->CreateBitmapFlipRotator(&rot)) || FAILED(rot->Initialize(src, tr[o]))) return false;
        src = rot;
    }
    src->GetSize(&iw, &ih);
    w = (int)iw, h = (int)ih;
    px.resize((size_t)w * h * 4);
    return SUCCEEDED(src->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()));
}

std::shared_ptr<Art> artFromImage(const std::wstring& file, bool removeBackground) {
    int w, h;
    std::vector<BYTE> px;
    if (!decodeImage(file, 1000, w, h, px)) return nullptr;
    if (removeBackground) {
        for (size_t i = 0; i < px.size(); i += 4) {
            int L = (px[i] * 29 + px[i + 1] * 150 + px[i + 2] * 77) >> 8;
            int t = std::clamp((225 - L) * 255 / 95, 0, 255);  // paper -> transparent, ink -> opaque
            px[i + 3] = (BYTE)(px[i + 3] * t / 255);
        }
    }
    // crop to the visible part
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (px[((size_t)y * w + x) * 4 + 3] > 10) x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    if (x1 < 0) return nullptr;
    int m = 2;
    x0 = std::max(0, x0 - m), y0 = std::max(0, y0 - m), x1 = std::min(w - 1, x1 + m), y1 = std::min(h - 1, y1 + m);
    auto a = std::make_shared<Art>();
    a->iw = x1 - x0 + 1, a->ih = y1 - y0 + 1;
    a->bgra.resize((size_t)a->iw * a->ih * 4);
    for (int y = 0; y < a->ih; y++) memcpy(&a->bgra[(size_t)y * a->iw * 4], &px[((size_t)(y + y0) * w + x0) * 4], (size_t)a->iw * 4);
    // natural size: about 40 pt tall, at most 220 pt wide
    double k = 40.0 / a->ih;
    if (a->iw * k > 220) k = 220.0 / a->iw;
    a->w = (float)(a->iw * k), a->h = (float)(a->ih * k);
    return a;
}

static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static std::string b64(const std::vector<BYTE>& d) {
    std::string s;
    s.reserve((d.size() + 2) / 3 * 4);
    for (size_t i = 0; i < d.size(); i += 3) {
        unsigned v = d[i] << 16 | (i + 1 < d.size() ? d[i + 1] << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
        s += kB64[v >> 18 & 63];
        s += kB64[v >> 12 & 63];
        s += i + 1 < d.size() ? kB64[v >> 6 & 63] : '=';
        s += i + 2 < d.size() ? kB64[v & 63] : '=';
    }
    return s;
}
static std::vector<BYTE> unb64(const std::string& s) {
    std::vector<BYTE> d;
    unsigned v = 0;
    int bits = 0;
    for (char c : s) {
        const char* p = c ? strchr(kB64, c) : nullptr;
        if (!p) continue;
        v = v << 6 | (unsigned)(p - kB64);
        if ((bits += 6) >= 8) bits -= 8, d.push_back((BYTE)(v >> bits));
    }
    return d;
}

std::string artSerialize(const Art& a) {
    std::string s;
    char buf[200];
    snprintf(buf, sizeof buf, "DOKVYART 1\nsize %.3f %.3f\ncolor %06X\n", a.w, a.h, (unsigned)a.color);
    s += buf;
    if (a.isImage()) {
        snprintf(buf, sizeof buf, "image %d %d ", a.iw, a.ih);
        s += buf + b64(a.bgra) + "\n";
    }
    for (auto& sh : a.shapes) {
        snprintf(buf, sizeof buf, "shape %s %.3f\n", sh.fill ? "fill" : "stroke", sh.width);
        s += buf;
        for (auto& g : sh.segs) {
            if (g.op == 'C')
                snprintf(buf, sizeof buf, "C %.2f %.2f %.2f %.2f %.2f %.2f\n", g.x[0], g.y[0], g.x[1], g.y[1], g.x[2], g.y[2]);
            else if (g.op == 'Z')
                snprintf(buf, sizeof buf, "Z\n");
            else
                snprintf(buf, sizeof buf, "%c %.2f %.2f\n", g.op, g.x[0], g.y[0]);
            s += buf;
        }
    }
    return s;
}

std::shared_ptr<Art> artParse(const std::string& s) {
    std::istringstream in(s);
    std::string line, tag;
    if (!std::getline(in, line) || line.rfind("DOKVYART", 0) != 0) return nullptr;
    auto a = std::make_shared<Art>();
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        ls >> tag;
        if (tag == "size") ls >> a->w >> a->h;
        else if (tag == "color") { unsigned c = 0; ls >> std::hex >> c; a->color = c; }
        else if (tag == "image") {
            std::string data;
            ls >> a->iw >> a->ih >> data;
            a->bgra = unb64(data);
            if (a->iw <= 0 || a->ih <= 0 || a->bgra.size() != (size_t)a->iw * a->ih * 4) return nullptr;
        } else if (tag == "shape") {
            std::string kind;
            Shape sh;
            ls >> kind >> sh.width;
            sh.fill = kind == "fill";
            a->shapes.push_back(sh);
        } else if (!a->shapes.empty() && (tag == "M" || tag == "L" || tag == "C" || tag == "Z")) {
            Seg g{tag[0], {}, {}};
            int n = g.op == 'C' ? 3 : g.op == 'Z' ? 0 : 1;
            for (int i = 0; i < n; i++) ls >> g.x[i] >> g.y[i];
            a->shapes.back().segs.push_back(g);
        }
    }
    if (a->w <= 0 || a->h <= 0 || (a->shapes.empty() && !a->isImage())) return nullptr;
    return a;
}

void textMeasure(Item& it) {
    static HDC dc = nullptr;
    if (!dc) {
        dc = CreateCompatibleDC(nullptr);
        SelectObject(dc, CreateFontW(-1000, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Arial"));
    }
    double w = 0;
    int lines = 0;
    size_t s = 0;
    for (;;) {
        size_t e = it.text.find(L'\n', s);
        std::wstring ln = it.text.substr(s, e == std::wstring::npos ? std::wstring::npos : e - s);
        SIZE sz{};
        if (!ln.empty()) GetTextExtentPoint32W(dc, ln.c_str(), (int)ln.size(), &sz);
        w = std::max(w, sz.cx / 1000.0 * it.size);
        lines++;
        if (e == std::wstring::npos) break;
        s = e + 1;
    }
    it.w = std::max(w, it.size * 0.5);
    it.h = lines * kLineGap * it.size;
}

// ---------------------------------------------------------------- writing items into the PDF
Mat pageVisualToUser(FPDF_PAGE page) {
    const int S = 1000000;
    double ox, oy, px, py, qx, qy;
    FPDF_DeviceToPage(page, 0, 0, S, S, 0, 0, 0, &ox, &oy);
    FPDF_DeviceToPage(page, 0, 0, S, S, 0, S, 0, &px, &py);
    FPDF_DeviceToPage(page, 0, 0, S, S, 0, 0, S, &qx, &qy);
    double vw = FPDF_GetPageWidthF(page), vh = FPDF_GetPageHeightF(page);
    return {(px - ox) / vw, (py - oy) / vw, (qx - ox) / vh, (qy - oy) / vh, ox, oy};
}

static void rgb(COLORREF c, unsigned& r, unsigned& g, unsigned& b) { r = GetRValue(c), g = GetGValue(c), b = GetBValue(c); }

static bool winAnsi(const std::wstring& s) {
    if (s.empty()) return true;
    BOOL bad = FALSE;
    WideCharToMultiByte(1252, WC_NO_BEST_FIT_CHARS, s.data(), (int)s.size(), nullptr, 0, nullptr, &bad);
    return !bad;
}

static FPDF_FONT loadArial(FPDF_DOCUMENT doc) {
    wchar_t dir[MAX_PATH];
    GetWindowsDirectoryW(dir, MAX_PATH);
    std::wstring p = std::wstring(dir) + L"\\Fonts\\arial.ttf";
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    DWORD n = GetFileSize(h, nullptr), got = 0;
    std::vector<BYTE> data(n);
    BOOL ok = ReadFile(h, data.data(), n, &got, nullptr);
    CloseHandle(h);
    if (!ok || got != n) return nullptr;
    return FPDFText_LoadFont(doc, data.data(), n, FPDF_FONT_TRUETYPE, 1);
}

static void addArtObjects(FPDF_DOCUMENT doc, FPDF_PAGE page, const Item& it) {
    const Art& a = *it.art;
    // the art is drawn into the item's content box
    Mat m = matMul(matScale(it.w / a.w, it.h / a.h), it.m);
    if (a.isImage()) {
        FPDF_BITMAP bm = FPDFBitmap_Create(a.iw, a.ih, 1);
        if (!bm) return;
        BYTE* dst = (BYTE*)FPDFBitmap_GetBuffer(bm);
        int st = FPDFBitmap_GetStride(bm);
        for (int y = 0; y < a.ih; y++) memcpy(dst + (size_t)y * st, &a.bgra[(size_t)y * a.iw * 4], (size_t)a.iw * 4);
        FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(doc);
        FPDFImageObj_SetBitmap(nullptr, 0, img, bm);
        FPDFBitmap_Destroy(bm);
        Mat im = matMul({a.w, 0, 0, -a.h, 0, a.h}, m);
        FPDFImageObj_SetMatrix(img, im.a, im.b, im.c, im.d, im.e, im.f);
        FPDFPage_InsertObject(page, img);
    }
    double scale = std::sqrt(std::fabs(m.a * m.d - m.b * m.c));
    unsigned r, g, b;
    rgb(it.color, r, g, b);
    for (auto& sh : a.shapes) {
        FPDF_PAGEOBJECT path = nullptr;
        for (auto& s : sh.segs) {
            double x[3], y[3];
            for (int i = 0; i < 3; i++) matApply(m, s.x[i], s.y[i], x[i], y[i]);
            if (!path) {
                path = FPDFPageObj_CreateNewPath((float)x[0], (float)y[0]);
                if (s.op == 'M') continue;
            }
            if (s.op == 'M') FPDFPath_MoveTo(path, (float)x[0], (float)y[0]);
            else if (s.op == 'L') FPDFPath_LineTo(path, (float)x[0], (float)y[0]);
            else if (s.op == 'C') FPDFPath_BezierTo(path, (float)x[0], (float)y[0], (float)x[1], (float)y[1], (float)x[2], (float)y[2]);
            else if (s.op == 'Z') FPDFPath_Close(path);
        }
        if (!path) continue;
        if (sh.fill) {
            FPDFPageObj_SetFillColor(path, r, g, b, 255);
            FPDFPath_SetDrawMode(path, FPDF_FILLMODE_WINDING, 0);
        } else {
            FPDFPageObj_SetStrokeColor(path, r, g, b, 255);
            FPDFPageObj_SetStrokeWidth(path, (float)(sh.width * scale));
            FPDFPageObj_SetLineCap(path, FPDF_LINECAP_ROUND);
            FPDFPageObj_SetLineJoin(path, FPDF_LINEJOIN_ROUND);
            FPDFPath_SetDrawMode(path, FPDF_FILLMODE_NONE, 1);
        }
        FPDFPage_InsertObject(page, path);
    }
}

static void addText(FPDF_DOCUMENT doc, FPDF_PAGE page, const Item& it, FPDF_FONT& helv, FPDF_FONT& arial) {
    FPDF_FONT font;
    if (winAnsi(it.text)) {
        if (!helv) helv = FPDFText_LoadStandardFont(doc, "Helvetica");
        font = helv;
    } else {
        if (!arial) arial = loadArial(doc);
        font = arial ? arial : helv ? helv : (helv = FPDFText_LoadStandardFont(doc, "Helvetica"));
    }
    if (!font) return;
    unsigned r, g, b;
    rgb(it.color, r, g, b);
    size_t s = 0;
    for (int line = 0;; line++) {
        size_t e = it.text.find(L'\n', s);
        std::wstring ln = it.text.substr(s, e == std::wstring::npos ? std::wstring::npos : e - s);
        if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
        if (!ln.empty()) {
            FPDF_PAGEOBJECT t = FPDFPageObj_CreateTextObj(doc, font, (float)it.size);
            FPDFText_SetText(t, reinterpret_cast<FPDF_WIDESTRING>(ln.c_str()));
            FPDFPageObj_SetFillColor(t, r, g, b, 255);
            double base = (line * kLineGap + kAscent) * it.size;
            Mat m = matMul({1, 0, 0, -1, 0, base}, it.m);
            FPDFPageObj_Transform(t, m.a, m.b, m.c, m.d, m.e, m.f);
            FPDFPage_InsertObject(page, t);
        }
        if (e == std::wstring::npos) break;
        s = e + 1;
    }
}

static void addInk(FPDF_PAGE page, const Item& it) {
    FPDF_ANNOTATION an = FPDFPage_CreateAnnot(page, FPDF_ANNOT_INK);
    if (!an) return;
    FPDFAnnot_SetFlags(an, FPDF_ANNOT_FLAG_PRINT);  // annotations without it are left out when printing
    unsigned r, g, b;
    rgb(it.color, r, g, b);
    double scale = std::sqrt(std::fabs(it.m.a * it.m.d - it.m.b * it.m.c));
    float wpt = (float)(it.width * scale);
    FS_RECTF box{1e30f, -1e30f, -1e30f, 1e30f};  // left, top, right, bottom
    FPDF_PAGEOBJECT path = nullptr;
    for (auto& s : it.strokes) {
        std::vector<FS_POINTF> pts;
        for (auto& p : s) {
            double x, y;
            matApply(it.m, p.x, p.y, x, y);
            pts.push_back({(float)x, (float)y});
            box.left = std::min(box.left, (float)x), box.right = std::max(box.right, (float)x);
            box.bottom = std::min(box.bottom, (float)y), box.top = std::max(box.top, (float)y);
        }
        if (pts.size() == 1) pts.push_back({pts[0].x + 0.01f, pts[0].y});
        FPDFAnnot_AddInkStroke(an, pts.data(), pts.size());
        // the same stroke as the annotation's appearance, so every viewer draws it identically
        if (!path) path = FPDFPageObj_CreateNewPath(pts[0].x, pts[0].y);
        else FPDFPath_MoveTo(path, pts[0].x, pts[0].y);
        for (size_t i = 1; i < pts.size(); i++) FPDFPath_LineTo(path, pts[i].x, pts[i].y);
    }
    float pad = wpt;
    FS_RECTF rc{box.left - pad, box.top + pad, box.right + pad, box.bottom - pad};
    FPDFAnnot_SetRect(an, &rc);
    FPDFAnnot_SetColor(an, FPDFANNOT_COLORTYPE_Color, r, g, b, 255);
    FPDFAnnot_SetBorder(an, 0, 0, wpt);
    if (path) {
        FPDFPageObj_SetStrokeColor(path, r, g, b, 255);
        FPDFPageObj_SetStrokeWidth(path, wpt);
        FPDFPageObj_SetLineCap(path, FPDF_LINECAP_ROUND);
        FPDFPageObj_SetLineJoin(path, FPDF_LINEJOIN_ROUND);
        FPDFPath_SetDrawMode(path, FPDF_FILLMODE_NONE, 1);
        if (!FPDFAnnot_AppendObject(an, path)) FPDFPageObj_Destroy(path);
    }
    FPDFPage_CloseAnnot(an);
}

static void addHighlight(FPDF_PAGE page, const Item& it) {
    if (it.rects.empty()) return;
    FPDF_ANNOTATION an = FPDFPage_CreateAnnot(page, FPDF_ANNOT_HIGHLIGHT);
    if (!an) return;
    FPDFAnnot_SetFlags(an, FPDF_ANNOT_FLAG_PRINT);
    FS_RECTF box = it.rects[0];
    for (auto& r : it.rects) {
        FS_QUADPOINTSF q{r.left, r.top, r.right, r.top, r.left, r.bottom, r.right, r.bottom};
        FPDFAnnot_AppendAttachmentPoints(an, &q);
        box.left = std::min(box.left, r.left), box.right = std::max(box.right, r.right);
        box.top = std::max(box.top, r.top), box.bottom = std::min(box.bottom, r.bottom);
    }
    FPDFAnnot_SetRect(an, &box);
    unsigned r, g, b;
    rgb(it.color, r, g, b);
    FPDFAnnot_SetColor(an, FPDFANNOT_COLORTYPE_Color, r, g, b, 255);
    FPDFPage_CloseAnnot(an);
}

bool applyItems(FPDF_DOCUMENT doc, const std::vector<Item>& items) {
    std::set<int> pages;
    for (auto& it : items) pages.insert(it.page);
    FPDF_FONT helv = nullptr, arial = nullptr;
    bool ok = true;
    for (int p : pages) {
        FPDF_PAGE page = FPDF_LoadPage(doc, p);
        if (!page) { ok = false; continue; }
        bool content = false;
        for (auto& it : items) {
            if (it.page != p) continue;
            if (it.kind == IK_ART && it.art) addArtObjects(doc, page, it), content = true;
            else if (it.kind == IK_TEXT) addText(doc, page, it, helv, arial), content = true;
            else if (it.kind == IK_INK) addInk(page, it);
            else if (it.kind == IK_HIGHLIGHT) addHighlight(page, it);
        }
        if (content && !FPDFPage_GenerateContent(page)) ok = false;
        FPDF_ClosePage(page);
    }
    if (helv) FPDFFont_Close(helv);
    if (arial) FPDFFont_Close(arial);
    return ok;
}

// ---------------------------------------------------------------- open / save
static int getBlock(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
    OVERLAPPED o{};
    o.Offset = pos;
    DWORD got = 0;
    return ReadFile((HANDLE)param, buf, size, &got, &o) && got == size;
}

unsigned long docOpenFile(Doc& d, const std::wstring& path, const std::string& password) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return FPDF_ERR_FILE;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart >= 0xFFFFFFFFll) {
        CloseHandle(h);
        return FPDF_ERR_FILE;
    }
    FPDF_FILEACCESS fa{};  // PDFium keeps its own copy of this
    fa.m_FileLen = (unsigned long)sz.QuadPart;
    fa.m_GetBlock = getBlock;
    fa.m_Param = h;
    FPDF_DOCUMENT doc = FPDF_LoadCustomDocument(&fa, password.empty() ? nullptr : password.c_str());
    if (!doc) {
        unsigned long e = FPDF_GetLastError();
        CloseHandle(h);
        return e ? e : FPDF_ERR_FORMAT;
    }
    docClose(d);
    d.doc = doc;
    d.file = h;
    d.access = fa;
    d.path = path;
    d.password = password;
    d.canIncremental = FPDF_DocumentHasValidCrossReferenceTable(d.doc);
    return FPDF_ERR_SUCCESS;
}

unsigned long docOpenMem(Doc& d, std::shared_ptr<std::vector<char>> mem, const std::string& password) {
    FPDF_DOCUMENT doc = FPDF_LoadMemDocument64(mem->data(), mem->size(), password.empty() ? nullptr : password.c_str());
    if (!doc) {
        unsigned long e = FPDF_GetLastError();
        return e ? e : FPDF_ERR_FORMAT;
    }
    std::wstring path = d.path;
    docClose(d);
    d.doc = doc;
    d.mem = std::move(mem);
    d.path = path;
    d.password = password;
    d.canIncremental = FPDF_DocumentHasValidCrossReferenceTable(doc);
    return FPDF_ERR_SUCCESS;
}

void docClose(Doc& d) {
    if (d.doc) FPDF_CloseDocument(d.doc);
    if (d.file != INVALID_HANDLE_VALUE) CloseHandle(d.file);
    d = Doc{};
}

namespace {
struct MemWriter : FPDF_FILEWRITE {
    std::vector<char>* out;
};
int memWrite(FPDF_FILEWRITE* w, const void* data, unsigned long n) {
    auto* o = static_cast<MemWriter*>(w)->out;
    o->insert(o->end(), (const char*)data, (const char*)data + n);
    return 1;
}
struct FileWriter : FPDF_FILEWRITE {
    HANDLE h;
    bool failed;
};
int fileWrite(FPDF_FILEWRITE* w, const void* data, unsigned long n) {
    auto* f = static_cast<FileWriter*>(w);
    DWORD put = 0;
    if (!WriteFile(f->h, data, n, &put, nullptr) || put != n) f->failed = true;
    return !f->failed;
}
}  // namespace

std::vector<char> docToMem(FPDF_DOCUMENT doc, int flags) {
    std::vector<char> out;
    MemWriter w{};
    w.version = 1;
    w.WriteBlock = memWrite;
    w.out = &out;
    if (!FPDF_SaveAsCopy(doc, &w, flags)) out.clear();
    return out;
}

static std::wstring sysError(DWORD e) {
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0,
                   (wchar_t*)&msg, 0, nullptr);
    std::wstring s = msg ? msg : L"Unknown error.";
    LocalFree(msg);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
    return s;
}

// Renames `tmp` over `dst`. POSIX semantics let it replace a file that is still open for reading (with
// FILE_SHARE_DELETE), which is how the open document reads its file.
static bool replaceWith(const std::wstring& tmp, const std::wstring& dst, DWORD& err) {
    HANDLE h = CreateFileW(tmp.c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        size_t bytes = sizeof(FILE_RENAME_INFO) + dst.size() * sizeof(wchar_t);
        std::vector<BYTE> buf(bytes, 0);
        auto* ri = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
        ri->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        ri->FileNameLength = (DWORD)(dst.size() * sizeof(wchar_t));
        memcpy(ri->FileName, dst.c_str(), ri->FileNameLength);
        BOOL ok = SetFileInformationByHandle(h, FileRenameInfoEx, ri, (DWORD)bytes);
        CloseHandle(h);
        if (ok) return true;
    }
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    err = GetLastError();
    return false;
}

bool docWriteFile(FPDF_DOCUMENT doc, int flags, const std::wstring& path, std::wstring& err) {
    std::wstring tmp = path + L".dokvy-save";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = sysError(GetLastError());
        return false;
    }
    FileWriter w{};
    w.version = 1;
    w.WriteBlock = fileWrite;
    w.h = h;
    bool ok = FPDF_SaveAsCopy(doc, &w, flags) && !w.failed;
    DWORD e = ok ? 0 : GetLastError();
    if (ok && !FlushFileBuffers(h)) ok = false, e = GetLastError();
    CloseHandle(h);
    if (ok) {
        SetFileAttributesW(tmp.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (replaceWith(tmp, path, e)) return true;
        ok = false;
    }
    DeleteFileW(tmp.c_str());
    err = e ? sysError(e) : L"The document could not be written.";
    return false;
}

std::wstring errText(unsigned long e) {
    switch (e) {
    case FPDF_ERR_FILE: return L"The file could not be opened. It may be missing, in use or too large.";
    case FPDF_ERR_FORMAT: return L"This is not a PDF file, or it is damaged.";
    case FPDF_ERR_PASSWORD: return L"The password is incorrect.";
    case FPDF_ERR_SECURITY: return L"This PDF uses an unsupported security scheme.";
    case FPDF_ERR_PAGE: return L"A page could not be read.";
    default: return L"The PDF could not be read.";
    }
}

// ---------------------------------------------------------------- images -> PDF
bool isImageFile(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot + 1);
    for (auto& c : ext) c = (wchar_t)towlower(c);
    static const wchar_t* const exts[] = {L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"bmp", L"gif", L"tif", L"tiff", L"webp", L"heic", L"heif", L"jxr"};
    for (const wchar_t* e : exts)
        if (ext == e) return true;
    return false;
}

static bool isJpeg(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    std::wstring ext = dot == std::wstring::npos ? L"" : path.substr(dot + 1);
    for (auto& c : ext) c = (wchar_t)towlower(c);
    return ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif";
}

static int memBlock(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
    auto* v = static_cast<std::vector<char>*>(param);
    if ((size_t)pos + size > v->size()) return 0;
    memcpy(buf, v->data() + pos, size);
    return 1;
}

// Adds one A4 page with the image fitted inside 18 pt margins. JPEGs are embedded as they are.
bool appendImagePage(FPDF_DOCUMENT doc, const std::wstring& file, int index) {
    IWICImagingFactory* f = wic();
    if (!f) return false;
    UINT iw = 0, ih = 0;
    int orient = 1;
    {
        Com<IWICBitmapDecoder> dec;
        Com<IWICBitmapFrameDecode> fr;
        if (FAILED(f->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
            FAILED(dec->GetFrame(0, &fr)))
            return false;
        fr->GetSize(&iw, &ih);
        orient = exifOrientation(fr);
    }
    if (!iw || !ih) return false;
    bool jpeg = isJpeg(file) && (orient == 1 || orient == 3 || orient == 6 || orient == 8);
    FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(doc);
    double dw = iw, dh = ih;  // displayed size in pixels
    Mat unit;                 // image unit square -> displayed unit square
    if (jpeg) {
        std::vector<char> data;
        HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { FPDFPageObj_Destroy(img); return false; }
        DWORD n = GetFileSize(h, nullptr), got = 0;
        data.resize(n);
        BOOL ok = ReadFile(h, data.data(), n, &got, nullptr) && got == n;
        CloseHandle(h);
        FPDF_FILEACCESS fa{n, memBlock, &data};
        if (!ok || !FPDFImageObj_LoadJpegFileInline(nullptr, 0, img, &fa)) { FPDFPageObj_Destroy(img); return false; }
        if (orient == 3) unit = {-1, 0, 0, -1, 1, 1};
        else if (orient == 6) unit = {0, -1, 1, 0, 0, 1}, std::swap(dw, dh);
        else if (orient == 8) unit = {0, 1, -1, 0, 1, 0}, std::swap(dw, dh);
    } else {
        int w, h;
        std::vector<BYTE> px;
        if (!decodeImage(file, 0, w, h, px)) { FPDFPageObj_Destroy(img); return false; }
        bool alpha = false;
        for (size_t i = 3; i < px.size() && !alpha; i += 4) alpha = px[i] != 255;
        FPDF_BITMAP bm = FPDFBitmap_CreateEx(w, h, alpha ? FPDFBitmap_BGRA : FPDFBitmap_BGRx, px.data(), w * 4);
        bool ok = bm && FPDFImageObj_SetBitmap(nullptr, 0, img, bm);
        if (bm) FPDFBitmap_Destroy(bm);
        if (!ok) { FPDFPageObj_Destroy(img); return false; }
        dw = w, dh = h;
    }
    double pw = 595.276, ph = 841.89;  // A4, turned to match the picture
    if (dw > dh) std::swap(pw, ph);
    const double margin = 18;
    double k = std::min((pw - 2 * margin) / dw, (ph - 2 * margin) / dh);
    double w = dw * k, h = dh * k;
    Mat place = matMul(unit, {w, 0, 0, h, (pw - w) / 2, (ph - h) / 2});
    FPDFImageObj_SetMatrix(img, place.a, place.b, place.c, place.d, place.e, place.f);
    FPDF_PAGE page = FPDFPage_New(doc, index, pw, ph);
    if (!page) { FPDFPageObj_Destroy(img); return false; }
    FPDFPage_InsertObject(page, img);
    bool ok = FPDFPage_GenerateContent(page);
    FPDF_ClosePage(page);
    return ok;
}

FPDF_DOCUMENT imagesToPdf(const std::vector<std::wstring>& files, std::wstring& err) {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    for (auto& f : files) {
        if (!appendImagePage(doc, f, FPDF_GetPageCount(doc))) {
            err = L"This picture could not be read:\n" + f;
            FPDF_CloseDocument(doc);
            return nullptr;
        }
    }
    return doc;
}

// ---------------------------------------------------------------- structure check
static bool isWs(char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == '\f' || c == 0; }

// "n g obj" at offset?
static bool objAt(const std::vector<char>& p, size_t off, long num, long gen) {
    if (off >= p.size()) return false;
    const char* s = p.data() + off;
    size_t left = p.size() - off;
    std::string head(s, std::min<size_t>(left, 40));
    long n = -1, g = -1;
    char kw[4] = {};
    if (sscanf(head.c_str(), "%ld %ld %3s", &n, &g, kw) != 3) return false;
    return strcmp(kw, "obj") == 0 && (num < 0 || n == num) && (gen < 0 || g == gen);
}

static long dictInt(const std::string& dict, const char* key) {
    size_t k = dict.find(key);
    while (k != std::string::npos) {
        size_t e = k + strlen(key);
        if (e < dict.size() && (isWs(dict[e]) || isdigit((unsigned char)dict[e]))) return atol(dict.c_str() + e);
        k = dict.find(key, e);
    }
    return -1;
}

bool checkXref(const std::vector<char>& p, std::string& why) {
    std::string tail(p.end() - std::min<size_t>(p.size(), 1024), p.end());
    size_t sx = tail.rfind("startxref");
    if (sx == std::string::npos || tail.find("%%EOF", sx) == std::string::npos) return why = "no startxref/%%EOF at the end", false;
    long off = atol(tail.c_str() + sx + 9);
    std::set<long> seen;
    int sections = 0;
    while (off >= 0) {
        if (!seen.insert(off).second) return why = "xref chain loops", false;
        if ((size_t)off >= p.size()) return why = "xref offset outside the file", false;
        sections++;
        if (p.size() - off > 4 && memcmp(p.data() + off, "xref", 4) == 0) {
            size_t i = off + 4;
            for (;;) {
                while (i < p.size() && isWs(p[i])) i++;
                if (i + 7 <= p.size() && memcmp(p.data() + i, "trailer", 7) == 0) break;
                long start, count;
                int used = 0;
                if (sscanf(p.data() + i, "%ld %ld%n", &start, &count, &used) != 2 || count < 0) return why = "bad xref subsection header", false;
                i += used;
                while (i < p.size() && (p[i] == ' ' || p[i] == '\r' || p[i] == '\n')) i++;
                for (long k = 0; k < count; k++, i += 20) {
                    if (i + 18 > p.size()) return why = "xref table cut off", false;
                    long eo = atol(p.data() + i), eg = atol(p.data() + i + 11);
                    char t = p[i + 17];
                    if (t == 'n' && !objAt(p, (size_t)eo, start + k, eg)) {
                        char b[96];
                        snprintf(b, sizeof b, "object %ld points at offset %ld, which is not its header", start + k, eo);
                        return why = b, false;
                    }
                    if (t != 'n' && t != 'f') return why = "bad xref entry type", false;
                }
            }
            size_t tr = i, de = std::string(p.data() + tr, std::min<size_t>(p.size() - tr, 4096)).find("startxref");
            std::string dict(p.data() + tr, std::min<size_t>(p.size() - tr, de == std::string::npos ? 4096 : de));
            long xs = dictInt(dict, "/XRefStm");
            if (xs >= 0 && !objAt(p, (size_t)xs, -1, -1)) return why = "/XRefStm does not point at an object", false;
            off = dictInt(dict, "/Prev");
        } else {
            if (!objAt(p, (size_t)off, -1, -1)) return why = "startxref points at neither a table nor an object", false;
            std::string head(p.data() + off, std::min<size_t>(p.size() - off, 4096));
            size_t st = head.find("stream");
            std::string dict = head.substr(0, st);
            if (dict.find("/XRef") == std::string::npos) return why = "object at startxref is not an xref stream", false;
            off = dictInt(dict, "/Prev");
        }
    }
    (void)sections;
    return true;
}
