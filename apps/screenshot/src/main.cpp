// main.cpp - Klipp's window: toolbar, mark-up canvas, saving, clipboard, settings, tray and WinMain.
#include "app.h"
#include "resource.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "gdiplus")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "ole32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "uxtheme")
#pragma comment(lib, "msimg32")

using namespace Gdiplus;

enum Tool { T_PEN, T_HIGHLIGHT, T_ARROW, T_RECT, T_TEXT, T_PIXELATE, T_CROP, T_COUNT };
static const float SIZES[T_COUNT][3] = {{3, 6, 12},  {14, 24, 40}, {3, 6, 10}, {3, 6, 10},
                                        {20, 32, 48}, {8, 14, 24},  {0, 0, 0}};
static const struct { uint32_t argb; const wchar_t *name; } PALETTE[] = {
    {0xFFE81123, L"Red"},  {0xFFF7630C, L"Orange"}, {0xFFFFB900, L"Yellow"}, {0xFF16C60C, L"Green"},
    {0xFF0078D4, L"Blue"}, {0xFF8E44AD, L"Purple"}, {0xFF000000, L"Black"},  {0xFFFFFFFF, L"White"}};
static const int NPAL = (int)(sizeof PALETTE / sizeof PALETTE[0]);
static const int DELAYS[] = {0, 3, 5, 10};
static const wchar_t *const SIZE_NAMES[] = {L"Thin", L"Medium", L"Thick"};
static const wchar_t *const HOTKEY_NAMES[] = {L"None", L"Print Screen", L"Ctrl + Print Screen", L"Ctrl + Shift + S"};
static const struct { UINT mod, vk; } HOTKEYS[] = {{0, 0}, {0, VK_SNAPSHOT}, {MOD_CONTROL, VK_SNAPSHOT}, {MOD_CONTROL | MOD_SHIFT, 'S'}};

enum { TIMER_GRAB = 1, TIMER_STATUS = 2 };
#define WM_APP_TRAY (WM_APP + 2)
#define WM_APP_TEXTDONE (WM_APP + 3)  // wParam 1 = keep the text, 0 = discard

// ---------------------------------------------------------------- state

struct Settings {
    int mode = MODE_RECT, delay = 0, tool = T_PEN, hotkey = 0, format = 0;  // format 0 = PNG, 1 = JPG
    bool autoCopy = true, autoSave = false, tray = false;
    std::wstring folder;
    BYTE color[T_COUNT] = {0, 2, 0, 0, 0, 0, 0};  // palette index per tool (highlighter: yellow)
    BYTE size[T_COUNT] = {1, 1, 1, 1, 1, 1, 1};
};
static Settings S;

struct Shape {
    int type = T_PEN;
    uint32_t argb = 0;
    int size = 1;
    std::vector<PointF> pts;
    std::wstring text;
};
struct DocState {
    std::vector<Shape> shapes;
    Rc crop;
};

static HINSTANCE g_inst;
static HWND g_main, g_bar, g_canvas, g_tip, g_edit;
static HACCEL g_accel;
static int g_dpi = 96;
static bool g_dark, g_test, g_capturing, g_wasVisible, g_exitOnCancel, g_quitting, g_trayAdded;
static int g_captureMode;
static UINT g_taskbarCreated;
static HFONT g_font, g_glyph, g_glyphSmall, g_title, g_editFont;
static std::wstring g_status;

static Picture g_base;          // the capture as taken (or the opened picture)
static DocState g_st;         // mark-up and crop on top of it
static std::vector<DocState> g_undo, g_redo;
static HBITMAP g_comp;        // g_base with every shape drawn in
static uint32_t *g_compBits;
static HDC g_compDC;
static HGDIOBJ g_compOld;
static bool g_dirty, g_hasAlpha;

static HBITMAP g_cache;       // high-quality downscaled copy of g_comp for zoom < 100 %
static HDC g_cacheDC;
static HGDIOBJ g_cacheOld;
static int g_cacheW, g_cacheH;
static bool g_cacheValid;

static double g_scale = 1;
static bool g_fit = true;
static int g_sx, g_sy;        // scroll position in display pixels
static bool g_drawing;
static Shape g_cur;
static PointF g_editPos;

static Picture g_testFrame;     // --test-frame: stands in for the screen
static std::vector<Rc> g_testWins;

static int S_(int v) { return dpiScale(v, g_dpi); }
static bool hasDoc() { return !g_base.empty(); }

// ---------------------------------------------------------------- registry

static const wchar_t *REG_KEY = L"Software\\Klipp";

static void regSet(const wchar_t *name, DWORD type, const void *data, DWORD size) {
    if (g_test) return;
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, type, (const BYTE *)data, size);
        RegCloseKey(k);
    }
}
static bool regGet(const wchar_t *name, void *data, DWORD size) {
    if (g_test) return false;
    DWORD got = size;
    return RegGetValueW(HKEY_CURRENT_USER, REG_KEY, name, RRF_RT_ANY, nullptr, data, &got) == ERROR_SUCCESS && got == size;
}
static void regSetInt(const wchar_t *name, int v) { regSet(name, REG_DWORD, &v, 4); }
static void regGetInt(const wchar_t *name, int &v, int lo, int hi) {
    int x;
    if (regGet(name, &x, 4) && x >= lo && x <= hi) v = x;
}

static void loadSettings() {
    regGetInt(L"Mode", S.mode, 0, MODE_COUNT - 1);
    regGetInt(L"Delay", S.delay, 0, 3);
    regGetInt(L"Tool", S.tool, 0, T_COUNT - 1);
    regGetInt(L"Hotkey", S.hotkey, 0, 3);
    regGetInt(L"Format", S.format, 0, 1);
    int b = S.autoCopy;
    regGetInt(L"AutoCopy", b, 0, 1), S.autoCopy = b;
    b = S.autoSave, regGetInt(L"AutoSave", b, 0, 1), S.autoSave = b;
    b = S.tray, regGetInt(L"Tray", b, 0, 1), S.tray = b;
    BYTE c[T_COUNT], z[T_COUNT];
    if (regGet(L"Colors", c, T_COUNT))
        for (int i = 0; i < T_COUNT; i++) S.color[i] = c[i] < NPAL ? c[i] : S.color[i];
    if (regGet(L"Sizes", z, T_COUNT))
        for (int i = 0; i < T_COUNT; i++) S.size[i] = z[i] < 3 ? z[i] : S.size[i];
    wchar_t buf[MAX_PATH] = L"";
    DWORD sz = sizeof buf;
    if (!g_test && RegGetValueW(HKEY_CURRENT_USER, REG_KEY, L"Folder", RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS)
        S.folder = buf;
}

static void saveSettings() {
    regSetInt(L"Mode", S.mode);
    regSetInt(L"Delay", S.delay);
    regSetInt(L"Tool", S.tool);
    regSetInt(L"Hotkey", S.hotkey);
    regSetInt(L"Format", S.format);
    regSetInt(L"AutoCopy", S.autoCopy);
    regSetInt(L"AutoSave", S.autoSave);
    regSetInt(L"Tray", S.tray);
    regSet(L"Colors", REG_BINARY, S.color, T_COUNT);
    regSet(L"Sizes", REG_BINARY, S.size, T_COUNT);
    regSet(L"Folder", REG_SZ, S.folder.c_str(), (DWORD)((S.folder.size() + 1) * sizeof(wchar_t)));
}

// ---------------------------------------------------------------- theme and fonts

struct Theme { COLORREF bar, canvas, hover, checked, text, dim, line, accent, accentHot, status; };
static Theme theme() {
    if (g_dark)
        return {RGB(43, 43, 43), RGB(28, 28, 28), RGB(61, 61, 61), RGB(66, 56, 92), RGB(240, 240, 240),
                RGB(120, 120, 120), RGB(70, 70, 70), RGB(124, 58, 237), RGB(139, 92, 246), RGB(190, 190, 190)};
    return {RGB(249, 249, 249), RGB(235, 235, 235), RGB(230, 230, 230), RGB(228, 220, 251), RGB(26, 26, 26),
            RGB(160, 160, 160), RGB(216, 216, 216), RGB(109, 40, 217), RGB(124, 58, 237), RGB(90, 90, 90)};
}

static bool readDark() {
    DWORD v = 1, sz = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v == 0;
}

static void applyTheme() {
    g_dark = readDark();
    BOOL d = g_dark;
    DwmSetWindowAttribute(g_main, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &d, sizeof d);
    if (g_canvas) SetWindowTheme(g_canvas, g_dark ? L"DarkMode_Explorer" : nullptr, nullptr);
    InvalidateRect(g_main, nullptr, TRUE);
    if (g_bar) InvalidateRect(g_bar, nullptr, FALSE);
    if (g_canvas) InvalidateRect(g_canvas, nullptr, FALSE);
}

static HFONT makeFont(int px, int weight, const wchar_t *face) {
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
}

static bool fontExists(const wchar_t *face) {
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, face);
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM p) -> int {
        *(bool *)p = true;
        return 0;
    }, (LPARAM)&found, 0);
    ReleaseDC(nullptr, dc);
    return found;
}

static void makeFonts() {
    for (HFONT f : {g_font, g_glyph, g_glyphSmall, g_title})
        if (f) DeleteObject(f);
    static const wchar_t *icons = fontExists(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    g_font = makeFont(S_(14), FW_NORMAL, L"Segoe UI");
    g_glyph = makeFont(S_(16), FW_NORMAL, icons);
    g_glyphSmall = makeFont(S_(10), FW_NORMAL, icons);
    g_title = makeFont(S_(22), FW_SEMIBOLD, L"Segoe UI");
}

static void invalidateStatus() {
    if (!g_main) return;
    RECT rc;
    GetClientRect(g_main, &rc);
    rc.top = rc.bottom - S_(28);
    InvalidateRect(g_main, &rc, FALSE);
}

static void setStatus(const std::wstring &s) {
    g_status = s;
    invalidateStatus();
    if (!s.empty()) SetTimer(g_main, TIMER_STATUS, 5000, nullptr);
}

// ---------------------------------------------------------------- shapes and composing

static uint32_t toolColor(int t) { return PALETTE[S.color[t]].argb; }

static Rc shapeRect(const Shape &s) {
    float x0 = std::min(s.pts[0].X, s.pts[1].X), x1 = std::max(s.pts[0].X, s.pts[1].X);
    float y0 = std::min(s.pts[0].Y, s.pts[1].Y), y1 = std::max(s.pts[0].Y, s.pts[1].Y);
    return {(int)std::floor(x0), (int)std::floor(y0), (int)std::ceil(x1), (int)std::ceil(y1)};
}

static void quality(Graphics &g) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
}

static void drawShape(Graphics &g, const Shape &s) {
    if (s.pts.empty()) return;
    float w = SIZES[s.type][s.size];
    Color col((ARGB)s.argb);
    switch (s.type) {
    case T_PEN: {
        if (s.pts.size() == 1) {
            SolidBrush b(col);
            g.FillEllipse(&b, s.pts[0].X - w / 2, s.pts[0].Y - w / 2, w, w);
            break;
        }
        Pen p(col, w);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        p.SetLineJoin(LineJoinRound);
        g.DrawLines(&p, s.pts.data(), (INT)s.pts.size());
        break;
    }
    case T_HIGHLIGHT: {
        Color c(110, col.GetR(), col.GetG(), col.GetB());
        Pen p(c, w);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        p.SetLineJoin(LineJoinRound);
        GraphicsPath path;  // one path, so the stroke doesn't darken where it crosses itself
        if (s.pts.size() == 1)
            path.AddLine(s.pts[0], PointF(s.pts[0].X + 0.01f, s.pts[0].Y));
        else
            path.AddLines(s.pts.data(), (INT)s.pts.size());
        g.DrawPath(&p, &path);
        break;
    }
    case T_ARROW: {
        if (s.pts.size() < 2) break;
        double head[6], sx, sy;
        arrowGeometry(s.pts[0].X, s.pts[0].Y, s.pts[1].X, s.pts[1].Y, w, head, sx, sy);
        Pen p(col, w);
        p.SetStartCap(LineCapRound);
        g.DrawLine(&p, s.pts[0].X, s.pts[0].Y, (REAL)sx, (REAL)sy);
        PointF tri[3] = {{(REAL)head[0], (REAL)head[1]}, {(REAL)head[2], (REAL)head[3]}, {(REAL)head[4], (REAL)head[5]}};
        SolidBrush b(col);
        g.FillPolygon(&b, tri, 3);
        break;
    }
    case T_RECT: {
        if (s.pts.size() < 2) break;
        Pen p(col, w);
        p.SetLineJoin(LineJoinMiter);
        float x0 = std::min(s.pts[0].X, s.pts[1].X), y0 = std::min(s.pts[0].Y, s.pts[1].Y);
        g.DrawRectangle(&p, x0, y0, std::fabs(s.pts[1].X - s.pts[0].X), std::fabs(s.pts[1].Y - s.pts[0].Y));
        break;
    }
    case T_TEXT: {
        FontFamily ff(L"Segoe UI");
        Font f(&ff, w, FontStyleRegular, UnitPixel);
        SolidBrush b(col);
        StringFormat fmt(StringFormat::GenericTypographic());
        fmt.SetFormatFlags(fmt.GetFormatFlags() | StringFormatFlagsMeasureTrailingSpaces);
        g.DrawString(s.text.c_str(), -1, &f, s.pts[0], &fmt, &b);
        break;
    }
    case T_PIXELATE:
    case T_CROP: {  // only drawn as a preview while dragging
        if (s.pts.size() < 2) break;
        Pen p(Color(255, 128, 128, 128), 1.5f / (REAL)g_scale);
        p.SetDashStyle(DashStyleDash);
        float x0 = std::min(s.pts[0].X, s.pts[1].X), y0 = std::min(s.pts[0].Y, s.pts[1].Y);
        g.DrawRectangle(&p, x0, y0, std::fabs(s.pts[1].X - s.pts[0].X), std::fabs(s.pts[1].Y - s.pts[0].Y));
        break;
    }
    }
}

static void compose() {
    if (!g_comp) return;
    std::copy(g_base.px.begin(), g_base.px.end(), g_compBits);
    {
        Bitmap bmp(g_base.w, g_base.h, g_base.w * 4, PixelFormat32bppPARGB, (BYTE *)g_compBits);
        std::unique_ptr<Graphics> g;
        for (const Shape &s : g_st.shapes) {
            if (s.type == T_PIXELATE) {
                g.reset();  // flush pending drawing before touching the pixels directly
                pixelate({g_compBits, g_base.w, g_base.h}, shapeRect(s), (int)SIZES[T_PIXELATE][s.size]);
            } else {
                if (!g) g = std::make_unique<Graphics>(&bmp), quality(*g);
                drawShape(*g, s);
            }
        }
    }
    g_cacheValid = false;
}

static void freeCache() {
    if (!g_cache) return;
    SelectObject(g_cacheDC, g_cacheOld);
    DeleteObject(g_cache);
    g_cache = nullptr;
    g_cacheValid = false;
}

// ---------------------------------------------------------------- view

struct Place { int left, top, cw, ch; };

static Place place() {
    RECT c;
    GetClientRect(g_canvas, &c);
    Place p{};
    p.cw = std::max(1, (int)std::lround(g_st.crop.w() * g_scale));
    p.ch = std::max(1, (int)std::lround(g_st.crop.h() * g_scale));
    p.left = p.cw < c.right ? (c.right - p.cw) / 2 : -g_sx;
    p.top = p.ch < c.bottom ? (c.bottom - p.ch) / 2 : -g_sy;
    return p;
}

static PointF toImage(int x, int y) {
    Place p = place();
    return PointF((REAL)((x - p.left) / g_scale + g_st.crop.l), (REAL)((y - p.top) / g_scale + g_st.crop.t));
}

static void updateView() {
    static bool busy = false;
    if (busy || !g_canvas) return;
    busy = true;
    for (int pass = 0; pass < 3; pass++) {
        RECT c;
        GetClientRect(g_canvas, &c);
        if (hasDoc() && g_fit) {
            int m = S_(20);
            g_scale = fitScale(g_st.crop.w(), g_st.crop.h(), std::max(1, (int)c.right - 2 * m), std::max(1, (int)c.bottom - 2 * m));
        }
        int cw = hasDoc() ? (int)std::lround(g_st.crop.w() * g_scale) : 0;
        int ch = hasDoc() ? (int)std::lround(g_st.crop.h() * g_scale) : 0;
        g_sx = std::clamp(g_sx, 0, std::max(0, cw - (int)c.right));
        g_sy = std::clamp(g_sy, 0, std::max(0, ch - (int)c.bottom));
        SCROLLINFO si{sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS};
        si.nMax = cw > c.right ? cw - 1 : 0, si.nPage = cw > c.right ? c.right : 0, si.nPos = g_sx;
        SetScrollInfo(g_canvas, SB_HORZ, &si, TRUE);
        si.nMax = ch > c.bottom ? ch - 1 : 0, si.nPage = ch > c.bottom ? c.bottom : 0, si.nPos = g_sy;
        SetScrollInfo(g_canvas, SB_VERT, &si, TRUE);
        RECT c2;
        GetClientRect(g_canvas, &c2);
        if (c2.right == c.right && c2.bottom == c.bottom) break;  // scroll bars settled
    }
    busy = false;
    InvalidateRect(g_canvas, nullptr, FALSE);
    invalidateStatus();
}

static void commitText(bool keep);

static void zoomTo(double z, POINT anchor) {
    if (!hasDoc()) return;
    if (g_edit) commitText(true);
    Place p = place();
    double ix = (anchor.x - p.left) / g_scale, iy = (anchor.y - p.top) / g_scale;
    g_fit = false;
    g_scale = std::clamp(z, 0.1, 8.0);
    updateView();
    RECT c;
    GetClientRect(g_canvas, &c);
    g_sx = (int)std::lround(ix * g_scale - anchor.x);
    g_sy = (int)std::lround(iy * g_scale - anchor.y);
    updateView();
}

static void zoomStep(int dir) {
    RECT c;
    GetClientRect(g_canvas, &c);
    zoomTo(nextZoom(g_scale, dir), {c.right / 2, c.bottom / 2});
}

// ---------------------------------------------------------------- document

static void refreshBar() {
    if (g_bar) InvalidateRect(g_bar, nullptr, FALSE);
}

static void pushUndo() {
    g_undo.push_back(g_st);
    if (g_undo.size() > 200) g_undo.erase(g_undo.begin());
    g_redo.clear();
}

static void newDoc(Picture img) {
    if (g_edit) commitText(false);
    g_drawing = false;
    freeCache();
    if (g_comp) {
        SelectObject(g_compDC, g_compOld);
        DeleteObject(g_comp);
        g_comp = nullptr;
    }
    g_base = std::move(img);
    g_st = DocState{{}, {0, 0, g_base.w, g_base.h}};
    g_undo.clear(), g_redo.clear();
    g_hasAlpha = std::any_of(g_base.px.begin(), g_base.px.end(), [](uint32_t c) { return (c >> 24) != 255; });
    if (hasDoc()) {
        g_comp = makeDib(g_base.w, g_base.h, &g_compBits);
        if (!g_comp) {  // out of memory for a huge picture
            g_base = Picture();
            MessageBoxW(g_main, L"There isn't enough memory to show this picture.", L"Klipp", MB_ICONWARNING);
        } else {
            g_compOld = SelectObject(g_compDC, g_comp);
            compose();
        }
    }
    g_fit = true;
    g_sx = g_sy = 0;
    g_dirty = false;
    updateView();
    refreshBar();
}

static Picture exportImage() { return cropView(g_compBits, g_base.w, g_base.h, g_st.crop); }

static void undoRedo(bool undo) {
    auto &from = undo ? g_undo : g_redo, &to = undo ? g_redo : g_undo;
    if (from.empty()) return;
    if (g_edit) commitText(false);
    to.push_back(g_st);
    bool cropChanged = !(from.back().crop == g_st.crop);
    g_st = from.back();
    from.pop_back();
    compose();
    if (cropChanged) g_fit = true;
    g_dirty = true;
    updateView();
    refreshBar();
}

// ---------------------------------------------------------------- files and clipboard

static bool encoderClsid(const wchar_t *mime, CLSID &out) {
    UINT n = 0, size = 0;
    GetImageEncodersSize(&n, &size);
    if (!size) return false;
    std::vector<BYTE> buf(size);
    auto *codecs = (ImageCodecInfo *)buf.data();
    GetImageEncoders(n, size, codecs);
    for (UINT i = 0; i < n; i++)
        if (!wcscmp(codecs[i].MimeType, mime)) return out = codecs[i].Clsid, true;
    return false;
}

// Encodes img as PNG or JPEG into a file or a stream (exactly one of path/stream is set).
static bool encode(const Picture &img, bool jpeg, const wchar_t *path, IStream *stream) {
    std::vector<uint32_t> px(img.px.size());
    for (size_t i = 0; i < px.size(); i++) px[i] = jpeg ? flattenOnWhite(img.px[i]) : unpremultiply(img.px[i]);
    bool opaque = jpeg || std::all_of(img.px.begin(), img.px.end(), [](uint32_t c) { return (c >> 24) == 255; });
    Bitmap bmp(img.w, img.h, img.w * 4, opaque ? PixelFormat32bppRGB : PixelFormat32bppARGB, (BYTE *)px.data());
    CLSID clsid;
    if (!encoderClsid(jpeg ? L"image/jpeg" : L"image/png", clsid)) return false;
    ULONG q = 95;
    EncoderParameters ep{};
    ep.Count = 1;
    ep.Parameter[0] = {EncoderQuality, 1, EncoderParameterValueTypeLong, &q};
    return (path ? bmp.Save(path, &clsid, jpeg ? &ep : nullptr) : bmp.Save(stream, &clsid, jpeg ? &ep : nullptr)) == Ok;
}

static bool isJpegName(const std::wstring &p) {
    const wchar_t *e = PathFindExtensionW(p.c_str());
    return !_wcsicmp(e, L".jpg") || !_wcsicmp(e, L".jpeg");
}

static bool saveImageTo(const std::wstring &path, bool jpeg) {
    if (!hasDoc()) return false;
    std::wstring tmp = path + L".klipp-tmp";
    if (!encode(exportImage(), jpeg, tmp.c_str(), nullptr) ||
        !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

static bool loadImageFile(const std::wstring &path, Picture &out) {
    Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Ok || bmp.GetWidth() == 0 || bmp.GetHeight() == 0) return false;
    int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
    if ((long long)w * h > 400000000LL) return false;
    Gdiplus::Rect r(0, 0, w, h);
    BitmapData bd{};
    Picture img(w, h);
    bd.Width = w, bd.Height = h, bd.Stride = w * 4, bd.PixelFormat = PixelFormat32bppPARGB, bd.Scan0 = img.px.data();
    if (bmp.LockBits(&r, ImageLockModeRead | ImageLockModeUserInputBuf, PixelFormat32bppPARGB, &bd) != Ok) return false;
    bmp.UnlockBits(&bd);
    out = std::move(img);
    return true;
}

static std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}

static std::wstring saveFolder() {
    if (!S.folder.empty()) return S.folder;
    std::wstring f = knownFolder(FOLDERID_Screenshots);
    return f.empty() ? knownFolder(FOLDERID_Pictures) : f;
}

static std::wstring freshName(const std::wstring &folder, const wchar_t *ext) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return captureName(t, ext, [&](const std::wstring &n) {
        return GetFileAttributesW((folder + L"\\" + n).c_str()) != INVALID_FILE_ATTRIBUTES;
    });
}

static bool copyToClipboard() {
    if (!hasDoc() || g_test) return false;  // tests never touch the user's clipboard
    Picture img = exportImage();
    std::vector<uint8_t> dib = packedDib24(img);
    HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dib.size()), hPng = nullptr;
    if (!hDib) return false;
    memcpy(GlobalLock(hDib), dib.data(), dib.size());
    GlobalUnlock(hDib);
    if (IStream *st = SHCreateMemStream(nullptr, 0)) {
        if (encode(img, false, nullptr, st)) {
            STATSTG ss{};
            st->Stat(&ss, STATFLAG_NONAME);
            ULONG n = (ULONG)ss.cbSize.QuadPart;
            hPng = GlobalAlloc(GMEM_MOVEABLE, n);
            if (hPng) {
                LARGE_INTEGER zero{};
                st->Seek(zero, STREAM_SEEK_SET, nullptr);
                ULONG got = 0;
                st->Read(GlobalLock(hPng), n, &got);
                GlobalUnlock(hPng);
            }
        }
        st->Release();
    }
    bool ok = false;
    for (int i = 0; i < 10 && !ok; i++) {  // another app may hold the clipboard for a moment
        if (OpenClipboard(g_main)) ok = true;
        else Sleep(20);
    }
    if (!ok) {
        GlobalFree(hDib);
        if (hPng) GlobalFree(hPng);
        return false;
    }
    EmptyClipboard();
    SetClipboardData(CF_DIB, hDib);
    if (hPng) SetClipboardData(RegisterClipboardFormatW(L"PNG"), hPng);
    CloseClipboard();
    return true;
}

static bool saveAs() {
    if (!hasDoc()) return false;
    if (g_edit) commitText(true);
    IFileSaveDialog *dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    COMDLG_FILTERSPEC types[] = {{L"PNG picture", L"*.png"}, {L"JPEG picture", L"*.jpg;*.jpeg"}};
    dlg->SetFileTypes(2, types);
    dlg->SetFileTypeIndex(S.format + 1);
    dlg->SetDefaultExtension(S.format ? L"jpg" : L"png");
    std::wstring folder = saveFolder();
    dlg->SetFileName(freshName(folder, S.format ? L".jpg" : L".png").c_str());
    IShellItem *fi = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&fi)))) {
        dlg->SetFolder(fi);
        fi->Release();
    }
    bool saved = false;
    if (SUCCEEDED(dlg->Show(g_main))) {
        IShellItem *it = nullptr;
        PWSTR p = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            UINT idx = 1;
            dlg->GetFileTypeIndex(&idx);
            std::wstring path = p;
            bool jpeg = isJpegName(path) || (idx == 2 && !*PathFindExtensionW(path.c_str()));
            saved = saveImageTo(path, jpeg);
            if (saved) {
                g_dirty = false;
                setStatus(L"Saved to " + path);
            } else
                MessageBoxW(g_main, (L"Klipp couldn't save " + path + L".").c_str(), L"Klipp", MB_ICONWARNING);
        }
        CoTaskMemFree(p);
        if (it) it->Release();
    }
    dlg->Release();
    return saved;
}

static std::wstring pickFile(bool folder, const std::wstring &start) {
    IFileOpenDialog *dlg = nullptr;
    std::wstring out;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return out;
    if (folder) {
        DWORD o = 0;
        dlg->GetOptions(&o);
        dlg->SetOptions(o | FOS_PICKFOLDERS);
    } else {
        COMDLG_FILTERSPEC types[] = {{L"Pictures", L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff"}, {L"All files", L"*.*"}};
        dlg->SetFileTypes(2, types);
    }
    IShellItem *fi = nullptr;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&fi)))) {
        dlg->SetFolder(fi);
        fi->Release();
    }
    if (SUCCEEDED(dlg->Show(GetActiveWindow()))) {
        IShellItem *it = nullptr;
        PWSTR p = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) out = p;
        CoTaskMemFree(p);
        if (it) it->Release();
    }
    dlg->Release();
    return out;
}

// Asks before throwing away unsaved mark-up. Returns false when the user cancels.
static bool confirmDiscard() {
    if (g_edit) commitText(true);
    if (!g_dirty || !hasDoc() || g_test) return true;
    if (!IsWindowVisible(g_main)) ShowWindow(g_main, SW_SHOW);
    int r = MessageBoxW(g_main, L"Do you want to save the changes to this screenshot?", L"Klipp",
                        MB_YESNOCANCEL | MB_ICONQUESTION);
    if (r == IDYES) return saveAs();
    return r == IDNO;
}

static void showMain(bool activate) {
    if (g_test) {
        ShowWindow(g_main, SW_SHOWNOACTIVATE);
        return;
    }
    ShowWindow(g_main, IsIconic(g_main) ? SW_RESTORE : SW_SHOW);
    if (activate) SetForegroundWindow(g_main);
}

static bool openFile(const std::wstring &path) {
    Picture img;
    if (!loadImageFile(path, img)) {
        if (!g_test) MessageBoxW(g_main, (L"Klipp can't open " + path + L".").c_str(), L"Klipp", MB_ICONWARNING);
        return false;
    }
    newDoc(std::move(img));
    setStatus(L"Opened " + std::wstring(PathFindFileNameW(path.c_str())));
    return true;
}

// ---------------------------------------------------------------- capture flow

static void startCapture(int mode, int delaySeconds) {
    if (g_capturing || !confirmDiscard()) return;
    g_capturing = true;
    g_captureMode = mode;
    g_wasVisible = IsWindowVisible(g_main) && !IsIconic(g_main);
    if (IsWindowVisible(g_main) && !g_test) ShowWindow(g_main, SW_HIDE);
    SetTimer(g_main, TIMER_GRAB, delaySeconds * 1000 + (g_wasVisible && !g_test ? 200 : 15), nullptr);
}

static void grabNow() {
    KillTimer(g_main, TIMER_GRAB);
    Frame f;
    bool ok = g_testFrame.empty() ? grabScreen(f) : frameFromImage(f, g_testFrame);
    if (!ok) {
        PostMessageW(g_main, WM_APP_CAPTURED, 0, 0);
        return;
    }
    if (g_captureMode == MODE_FULL) {
        auto *c = new Captured{cropView(f.bits, f.w, f.h, {0, 0, f.w, f.h}), f.origin};
        freeFrame(f);
        PostMessageW(g_main, WM_APP_CAPTURED, 0, (LPARAM)c);
        return;
    }
    std::vector<Rc> wins = g_testFrame.empty() ? listWindows(f.origin) : g_testWins;
    startOverlay(g_main, f, std::move(wins), g_captureMode, g_test);
}

static void placeForCapture(const Rc &screen) {
    if (g_test || IsZoomed(g_main)) return;
    RECT sr{screen.l, screen.t, screen.r, screen.b};
    HMONITOR mon = MonitorFromRect(&sr, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(mon, &mi);
    UINT dpi = (UINT)monitorDpi(screen);
    RECT wa = mi.rcWork;
    int maxW = (wa.right - wa.left) * 9 / 10, maxH = (wa.bottom - wa.top) * 9 / 10;
    int cw = g_base.w + dpiScale(40, dpi), ch = g_base.h + dpiScale(40 + 48 + 28, dpi);
    RECT r{0, 0, std::max(cw, dpiScale(900, dpi)), std::max(ch, dpiScale(460, dpi))};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    int w = std::min((int)(r.right - r.left), maxW), h = std::min((int)(r.bottom - r.top), maxH);
    int x = wa.left + (wa.right - wa.left - w) / 2, y = wa.top + (wa.bottom - wa.top - h) / 2;
    SetWindowPos(g_main, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void onCaptured(Captured *c) {
    g_capturing = false;
    if (!c) {
        if (g_wasVisible) showMain(true);
        else if (g_exitOnCancel && !S.tray) DestroyWindow(g_main);
        return;
    }
    g_exitOnCancel = false;
    Rc screen = c->screen;
    newDoc(std::move(c->img));
    delete c;
    if (!g_wasVisible) placeForCapture(screen);
    showMain(true);
    std::wstring msg;
    bool kept = false;
    if (S.autoCopy && copyToClipboard()) msg = L"Copied to the clipboard", kept = true;
    if (S.autoSave) {
        std::wstring folder = saveFolder();
        SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
        std::wstring path = folder + L"\\" + freshName(folder, S.format ? L".jpg" : L".png");
        if (saveImageTo(path, S.format == 1)) {
            msg = msg.empty() ? L"Saved to " + path : msg + L" and saved to " + path;
            kept = true;
        } else
            msg = L"Couldn't save to " + folder;
    }
    g_dirty = !kept;
    setStatus(msg);
}

// ---------------------------------------------------------------- tray and hotkey

static void applyTray() {
    NOTIFYICONDATAW nid{sizeof nid};
    nid.hWnd = g_main;
    nid.uID = 1;
    if (S.tray && !g_test) {
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                      GetSystemMetrics(SM_CYSMICON), 0);
        wcscpy_s(nid.szTip, L"Klipp - click to take a screenshot");
        g_trayAdded = Shell_NotifyIconW(g_trayAdded ? NIM_MODIFY : NIM_ADD, &nid) || g_trayAdded;
    } else if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &nid);
        g_trayAdded = false;
    }
}

static bool applyHotkey(int which) {
    UnregisterHotKey(g_main, 1);
    if (which <= 0 || g_test) return true;
    return RegisterHotKey(g_main, 1, HOTKEYS[which].mod | MOD_NOREPEAT, HOTKEYS[which].vk) != FALSE;
}

static void trayMenu() {
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < MODE_COUNT; i++)
        AppendMenuW(m, MF_STRING, CM_CAPTURE_0 + i, (std::wstring(L"Capture: ") + MODE_NAMES[i]).c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_SHOW, L"Open Klipp");
    AppendMenuW(m, MF_STRING, CM_SETTINGS, L"Settings...");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_EXIT, L"Exit");
    SetMenuDefaultItem(m, CM_CAPTURE_0 + S.mode, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_main);  // so the menu closes when the user clicks elsewhere
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_main, nullptr);
    PostMessageW(g_main, WM_NULL, 0, 0);
    DestroyMenu(m);
}

// ---------------------------------------------------------------- settings dialog

static void centerOn(HWND dlg, HWND owner) {
    RECT o, d;
    GetWindowRect(IsWindowVisible(owner) ? owner : GetDesktopWindow(), &o);
    GetWindowRect(dlg, &d);
    int w = d.right - d.left, h = d.bottom - d.top;
    SetWindowPos(dlg, nullptr, (o.left + o.right - w) / 2, (o.top + o.bottom - h) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

static INT_PTR CALLBACK settingsProc(HWND d, UINT m, WPARAM wp, LPARAM) {
    switch (m) {
    case WM_INITDIALOG: {
        CheckDlgButton(d, IDC_AUTOCOPY, S.autoCopy);
        CheckDlgButton(d, IDC_AUTOSAVE, S.autoSave);
        CheckDlgButton(d, IDC_TRAY, S.tray);
        SetDlgItemTextW(d, IDC_FOLDER, saveFolder().c_str());
        for (const wchar_t *f : {L"PNG", L"JPG"}) SendDlgItemMessageW(d, IDC_FORMAT, CB_ADDSTRING, 0, (LPARAM)f);
        SendDlgItemMessageW(d, IDC_FORMAT, CB_SETCURSEL, S.format, 0);
        for (const wchar_t *h : HOTKEY_NAMES) SendDlgItemMessageW(d, IDC_HOTKEY, CB_ADDSTRING, 0, (LPARAM)h);
        SendDlgItemMessageW(d, IDC_HOTKEY, CB_SETCURSEL, S.hotkey, 0);
        EnableWindow(GetDlgItem(d, IDC_FOLDER), S.autoSave);
        EnableWindow(GetDlgItem(d, IDC_BROWSE), S.autoSave);
        centerOn(d, g_main);
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_AUTOSAVE: {
            BOOL on = IsDlgButtonChecked(d, IDC_AUTOSAVE);
            EnableWindow(GetDlgItem(d, IDC_FOLDER), on);
            EnableWindow(GetDlgItem(d, IDC_BROWSE), on);
            return TRUE;
        }
        case IDC_BROWSE: {
            wchar_t cur[MAX_PATH];
            GetDlgItemTextW(d, IDC_FOLDER, cur, MAX_PATH);
            std::wstring f = pickFile(true, cur);
            if (!f.empty()) SetDlgItemTextW(d, IDC_FOLDER, f.c_str());
            return TRUE;
        }
        case IDOK: {
            int hk = (int)SendDlgItemMessageW(d, IDC_HOTKEY, CB_GETCURSEL, 0, 0);
            if (hk != S.hotkey && !applyHotkey(hk)) {
                std::wstring msg = std::wstring(HOTKEY_NAMES[hk]) + L" is already used by Windows or another app.";
                if (HOTKEYS[hk].vk == VK_SNAPSHOT)
                    msg += L"\n\nTo use Print Screen, turn off \"Use the Print screen key to open screen capture\" in "
                           L"Settings > Accessibility > Keyboard.";
                MessageBoxW(d, msg.c_str(), L"Klipp", MB_ICONWARNING);
                applyHotkey(S.hotkey);
                return TRUE;
            }
            S.hotkey = hk;
            S.autoCopy = IsDlgButtonChecked(d, IDC_AUTOCOPY) != 0;
            S.autoSave = IsDlgButtonChecked(d, IDC_AUTOSAVE) != 0;
            S.tray = IsDlgButtonChecked(d, IDC_TRAY) != 0;
            S.format = (int)SendDlgItemMessageW(d, IDC_FORMAT, CB_GETCURSEL, 0, 0) == 1;
            wchar_t f[MAX_PATH];
            GetDlgItemTextW(d, IDC_FOLDER, f, MAX_PATH);
            std::wstring def = knownFolder(FOLDERID_Screenshots);
            S.folder = _wcsicmp(f, def.c_str()) ? f : L"";
            applyTray();
            saveSettings();
            EndDialog(d, IDOK);
            return TRUE;
        }
        case IDCANCEL: EndDialog(d, IDCANCEL); return TRUE;
        }
    }
    return FALSE;
}

// ---------------------------------------------------------------- toolbar

enum Kind { K_ACCENT, K_DROP, K_TOOL, K_COLOR, K_SIZE, K_ICON, K_SEP, K_FLEX };
struct Item {
    int id, kind;
    const wchar_t *glyph, *tip;
    int w;
    RECT rc;
};
static Item items[] = {
    {CM_NEW, K_ACCENT, L"\xE710", L"New screenshot (Ctrl+N)", 84, {}},
    {CM_MODE, K_DROP, nullptr, L"Capture mode", 110, {}},
    {CM_DELAY, K_DROP, nullptr, L"Delay before capturing", 92, {}},
    {0, K_SEP, nullptr, nullptr, 13, {}},
    {CM_T_PEN, K_TOOL, L"\xE70F", L"Pen (P)", 40, {}},
    {CM_T_HIGHLIGHT, K_TOOL, L"\xE7E6", L"Highlighter (H)", 40, {}},
    {CM_T_ARROW, K_TOOL, nullptr, L"Arrow (A) - hold Shift for straight angles", 40, {}},
    {CM_T_RECT, K_TOOL, nullptr, L"Rectangle (R) - hold Shift for a square", 40, {}},
    {CM_T_TEXT, K_TOOL, L"\xE8D2", L"Text (T)", 40, {}},
    {CM_T_PIXELATE, K_TOOL, nullptr, L"Pixelate (B) - hide passwords and personal details", 40, {}},
    {CM_T_CROP, K_TOOL, L"\xE7A8", L"Crop (C)", 40, {}},
    {CM_COLOR, K_COLOR, nullptr, L"Colour", 44, {}},
    {CM_SIZE, K_SIZE, nullptr, L"Thickness", 44, {}},
    {0, K_SEP, nullptr, nullptr, 13, {}},
    {CM_UNDO, K_ICON, L"\xE7A7", L"Undo (Ctrl+Z)", 40, {}},
    {CM_REDO, K_ICON, L"\xE7A6", L"Redo (Ctrl+Y)", 40, {}},
    {0, K_FLEX, nullptr, nullptr, 0, {}},
    {CM_COPY, K_ICON, L"\xE8C8", L"Copy (Ctrl+C)", 40, {}},
    {CM_SAVE, K_ICON, L"\xE74E", L"Save as (Ctrl+S)", 40, {}},
    {CM_MORE, K_ICON, L"\xE712", L"More", 40, {}},
};
static const int NITEMS = (int)(sizeof items / sizeof items[0]);
static int g_hot = -1, g_pressed = -1;

static bool itemEnabled(const Item &it) {
    if (it.id >= CM_T_PEN && it.id <= CM_T_CROP) return hasDoc();
    switch (it.id) {
    case CM_COLOR: return hasDoc() && S.tool != T_PIXELATE && S.tool != T_CROP;
    case CM_SIZE: return hasDoc() && S.tool != T_CROP;
    case CM_UNDO: return !g_undo.empty();
    case CM_REDO: return !g_redo.empty();
    case CM_COPY:
    case CM_SAVE: return hasDoc();
    }
    return it.kind != K_SEP && it.kind != K_FLEX;
}

static std::wstring itemLabel(const Item &it) {
    if (it.id == CM_NEW) return L"New";
    if (it.id == CM_MODE) return MODE_NAMES[S.mode];
    if (it.id == CM_DELAY) return S.delay ? std::to_wstring(DELAYS[S.delay]) + L" s delay" : L"No delay";
    return L"";
}

static void layoutBar() {
    RECT c;
    GetClientRect(g_bar, &c);
    int pad = S_(8), h = S_(36), y = (c.bottom - h) / 2, fixed = 0;
    for (const Item &it : items) fixed += S_(it.w) + S_(2);
    int flex = std::max(0, (int)c.right - 2 * pad - fixed), x = pad;
    for (int i = 0; i < NITEMS; i++) {
        Item &it = items[i];
        int w = it.kind == K_FLEX ? flex : S_(it.w);
        it.rc = {x, y, x + w, y + h};
        x += w + S_(2);
        if (g_tip && it.tip) {
            TTTOOLINFOW ti{sizeof ti};
            ti.hwnd = g_bar;
            ti.uId = i;
            ti.rect = it.rc;
            SendMessageW(g_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
        }
    }
}

static void fillRound(HDC dc, const RECT &r, COLORREF c, int rad) {
    HBRUSH b = CreateSolidBrush(c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, rad, rad);
    SelectObject(dc, ob), SelectObject(dc, op);
    DeleteObject(b);
}

static void drawText(HDC dc, HFONT f, const wchar_t *s, RECT r, COLORREF c, UINT fmt = DT_CENTER) {
    HGDIOBJ of = SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, fmt | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}

static void drawToolIcon(HDC dc, const Item &it, COLORREF fg) {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    float cx = (it.rc.left + it.rc.right) / 2.0f, cy = (it.rc.top + it.rc.bottom) / 2.0f, u = (float)S_(1);
    Color col(255, GetRValue(fg), GetGValue(fg), GetBValue(fg));
    Pen pen(col, 1.6f * u);
    if (it.id == CM_T_ARROW) {
        double head[6], sx, sy;
        arrowGeometry(cx - 7 * u, cy + 7 * u, cx + 7 * u, cy - 7 * u, 1.6 * u, head, sx, sy);
        g.DrawLine(&pen, cx - 7 * u, cy + 7 * u, (REAL)sx, (REAL)sy);
        PointF tri[3] = {{(REAL)head[0], (REAL)head[1]}, {(REAL)head[2], (REAL)head[3]}, {(REAL)head[4], (REAL)head[5]}};
        SolidBrush b(col);
        g.FillPolygon(&b, tri, 3);
    } else if (it.id == CM_T_RECT) {
        g.DrawRectangle(&pen, cx - 8 * u, cy - 6 * u, 16 * u, 12 * u);
    } else if (it.id == CM_T_PIXELATE) {
        SolidBrush b(col);
        float s = 5 * u;
        for (int y = 0; y < 3; y++)
            for (int x = 0; x < 3; x++)
                if ((x + y) % 2 == 0) g.FillRectangle(&b, cx - 7.5f * u + x * s, cy - 7.5f * u + y * s, s, s);
                else g.DrawRectangle(&pen, cx - 7.5f * u + x * s + 0.8f * u, cy - 7.5f * u + y * s + 0.8f * u, s - 1.6f * u, s - 1.6f * u);
    }
}

static void paintBar(HDC dc) {
    RECT c;
    GetClientRect(g_bar, &c);
    Theme th = theme();
    HBRUSH bg = CreateSolidBrush(th.bar);
    FillRect(dc, &c, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    int rad = S_(8);
    for (int i = 0; i < NITEMS; i++) {
        const Item &it = items[i];
        RECT r = it.rc;
        bool en = itemEnabled(it), hot = en && i == g_hot, pressed = hot && i == g_pressed;
        bool checked = it.kind == K_TOOL && hasDoc() && it.id - CM_T_PEN == S.tool;
        COLORREF fg = en ? th.text : th.dim;
        if (it.kind == K_SEP) {
            RECT l{(r.left + r.right) / 2, r.top + S_(6), (r.left + r.right) / 2 + 1, r.bottom - S_(6)};
            HBRUSH b = CreateSolidBrush(th.line);
            FillRect(dc, &l, b);
            DeleteObject(b);
            continue;
        }
        if (it.kind == K_FLEX) continue;
        if (it.kind == K_ACCENT) {
            fillRound(dc, r, pressed ? th.accent : hot ? th.accentHot : th.accent, rad);
            RECT g = r, t = r;
            g.right = r.left + S_(34);
            t.left = g.right - S_(4);
            drawText(dc, g_glyph, it.glyph, g, RGB(255, 255, 255));
            drawText(dc, g_font, L"New", t, RGB(255, 255, 255), DT_LEFT);
            continue;
        }
        if (checked || hot) fillRound(dc, r, checked ? th.checked : th.hover, rad);
        RECT body = r;
        if (it.kind == K_DROP || it.kind == K_COLOR || it.kind == K_SIZE) {
            RECT ch = r;
            ch.left = r.right - S_(18);
            body.right = ch.left + S_(2);
            drawText(dc, g_glyphSmall, L"\xE70D", ch, fg);
        }
        switch (it.kind) {
        case K_DROP: {
            body.left += S_(10);
            drawText(dc, g_font, itemLabel(it).c_str(), body, fg, DT_LEFT | DT_END_ELLIPSIS);
            break;
        }
        case K_COLOR: {
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            uint32_t argb = toolColor(S.tool);
            float cx = (body.left + body.right) / 2.0f + S_(2), cy = (r.top + r.bottom) / 2.0f, rr = (float)S_(8);
            SolidBrush b(en ? Color((ARGB)argb) : Color(255, GetRValue(th.dim), GetGValue(th.dim), GetBValue(th.dim)));
            g.FillEllipse(&b, cx - rr, cy - rr, rr * 2, rr * 2);
            Pen p(Color(255, 140, 140, 140), 1);
            g.DrawEllipse(&p, cx - rr, cy - rr, rr * 2, rr * 2);
            break;
        }
        case K_SIZE: {
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            float cx = (body.left + body.right) / 2.0f + S_(2), cy = (r.top + r.bottom) / 2.0f;
            float th2 = (float)S_(1) * (1.5f + 2.0f * S.size[S.tool]);
            Pen p(Color(255, GetRValue(fg), GetGValue(fg), GetBValue(fg)), th2);
            p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawLine(&p, cx - S_(7), cy, cx + S_(7), cy);
            break;
        }
        default:
            if (it.glyph) drawText(dc, g_glyph, it.glyph, r, fg);
            else drawToolIcon(dc, it, fg);
            if (it.kind == K_TOOL && en) {
                int t = it.id - CM_T_PEN;
                if (t != T_PIXELATE && t != T_CROP) {  // small colour bar under tools that draw in colour
                    uint32_t a = toolColor(t);
                    RECT bar{(r.left + r.right) / 2 - S_(7), r.bottom - S_(5), (r.left + r.right) / 2 + S_(7), r.bottom - S_(3)};
                    HBRUSH b = CreateSolidBrush(RGB((a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF));
                    FillRect(dc, &bar, b);
                    DeleteObject(b);
                }
            }
        }
    }
    RECT line{0, c.bottom - 1, c.right, c.bottom};
    HBRUSH lb = CreateSolidBrush(th.line);
    FillRect(dc, &line, lb);
    DeleteObject(lb);
}

static int itemAt(int x, int y) {
    for (int i = 0; i < NITEMS; i++) {
        const RECT &r = items[i].rc;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom && items[i].kind != K_SEP && items[i].kind != K_FLEX)
            return i;
    }
    return -1;
}

static void dropMenu(int i) {
    const Item &it = items[i];
    HMENU m = CreatePopupMenu();
    switch (it.id) {
    case CM_MODE:
        for (int k = 0; k < MODE_COUNT; k++)
            AppendMenuW(m, MF_STRING | (k == S.mode ? MF_CHECKED : 0), CM_MODE_0 + k, MODE_NAMES[k]);
        break;
    case CM_DELAY:
        for (int k = 0; k < 4; k++)
            AppendMenuW(m, MF_STRING | (k == S.delay ? MF_CHECKED : 0), CM_DELAY_0 + k,
                        k ? (std::to_wstring(DELAYS[k]) + L" seconds").c_str() : L"No delay");
        break;
    case CM_COLOR:
        for (int k = 0; k < NPAL; k++) AppendMenuW(m, MF_OWNERDRAW, CM_COLOR_0 + k, (LPCWSTR)(INT_PTR)k);
        break;
    case CM_SIZE:
        for (int k = 0; k < 3; k++)
            AppendMenuW(m, MF_STRING | (k == S.size[S.tool] ? MF_CHECKED : 0), CM_SIZE_0 + k, SIZE_NAMES[k]);
        break;
    case CM_MORE:
        AppendMenuW(m, MF_STRING, CM_OPEN, L"Open a picture...\tCtrl+O");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (hasDoc() ? 0 : MF_GRAYED), CM_ZOOMFIT, L"Zoom to fit\tCtrl+0");
        AppendMenuW(m, MF_STRING | (hasDoc() ? 0 : MF_GRAYED), CM_ZOOM100, L"Actual size\tCtrl+1");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, CM_SETTINGS, L"Settings...");
        AppendMenuW(m, MF_STRING, CM_ABOUT, L"About Klipp");
        if (S.tray) AppendMenuW(m, MF_STRING, CM_EXIT, L"Exit Klipp");
        break;
    }
    RECT r = it.rc;
    MapWindowPoints(g_bar, nullptr, (POINT *)&r, 2);
    TPMPARAMS tp{sizeof tp, r};
    UINT flags = it.id == CM_MORE ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    TrackPopupMenuEx(m, flags | TPM_TOPALIGN | TPM_VERTICAL, it.id == CM_MORE ? r.right : r.left, r.bottom, g_main, &tp);
    DestroyMenu(m);
}

static LRESULT CALLBACK barProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, c.right, c.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);
        paintBar(mem);
        BitBlt(dc, 0, 0, c.right, c.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: layoutBar(); return 0;
    case WM_MOUSEMOVE: {
        int i = itemAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i != g_hot) {
            g_hot = i;
            InvalidateRect(h, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, h, 0};
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_hot = -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        g_pressed = itemAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (g_pressed >= 0) SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        int i = itemAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)), p = g_pressed;
        g_pressed = -1;
        ReleaseCapture();
        InvalidateRect(h, nullptr, FALSE);
        if (i < 0 || i != p || !itemEnabled(items[i])) return 0;
        int id = items[i].id;
        if (id == CM_MODE || id == CM_DELAY || id == CM_COLOR || id == CM_SIZE || id == CM_MORE) dropMenu(i);
        else SendMessageW(g_main, WM_COMMAND, id, 0);
        return 0;
    }
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ---------------------------------------------------------------- canvas

static WNDPROC g_editProc;

static LRESULT CALLBACK editSub(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_KEYDOWN && wp == VK_RETURN && !(GetKeyState(VK_SHIFT) & 0x8000)) {
        PostMessageW(g_canvas, WM_APP_TEXTDONE, 1, 0);
        return 0;
    }
    if (m == WM_KEYDOWN && wp == VK_ESCAPE) {
        PostMessageW(g_canvas, WM_APP_TEXTDONE, 0, 0);
        return 0;
    }
    if (m == WM_CHAR && (wp == '\r' || wp == 27) && !(GetKeyState(VK_SHIFT) & 0x8000)) return 0;  // no beep
    if (m == WM_KILLFOCUS) PostMessageW(g_canvas, WM_APP_TEXTDONE, 1, 0);
    return CallWindowProcW(g_editProc, h, m, wp, lp);
}

static void sizeEdit() {
    if (!g_edit) return;
    int len = GetWindowTextLengthW(g_edit);
    std::wstring s(len + 1, L'\0');
    GetWindowTextW(g_edit, s.data(), len + 1);
    s.resize(len);
    if (s.empty() || s.back() == L'\n') s += L"M";
    HDC dc = GetDC(g_edit);
    HGDIOBJ of = SelectObject(dc, g_editFont);
    RECT r{0, 0, 0, 0};
    DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_NOPREFIX | DT_EXPANDTABS);
    SelectObject(dc, of);
    ReleaseDC(g_edit, dc);
    SetWindowPos(g_edit, nullptr, 0, 0, r.right + S_(16), r.bottom + S_(6), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void openTextEdit(int x, int y) {
    g_editPos = toImage(x, y);
    int px = std::max(6, (int)std::lround(SIZES[T_TEXT][S.size[T_TEXT]] * g_scale));
    if (g_editFont) DeleteObject(g_editFont);
    g_editFont = makeFont(px, FW_NORMAL, L"Segoe UI");
    g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_AUTOHSCROLL | ES_AUTOVSCROLL,
                             x - 1, y - 1, S_(60), px + S_(8), g_canvas, nullptr, g_inst, nullptr);
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, FALSE);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)editSub);
    sizeEdit();
    if (!g_test) SetFocus(g_edit);
}

static void commitText(bool keep) {
    if (!g_edit) return;
    HWND e = g_edit;
    g_edit = nullptr;  // first, so the focus change below doesn't commit twice
    int len = GetWindowTextLengthW(e);
    std::wstring s(len + 1, L'\0');
    GetWindowTextW(e, s.data(), len + 1);
    s.resize(len);
    s.erase(std::remove(s.begin(), s.end(), L'\r'), s.end());
    DestroyWindow(e);
    if (keep && s.find_first_not_of(L" \n\t") != std::wstring::npos) {
        pushUndo();
        Shape t;
        t.type = T_TEXT, t.argb = toolColor(T_TEXT), t.size = S.size[T_TEXT], t.pts = {g_editPos}, t.text = s;
        g_st.shapes.push_back(t);
        compose();
        g_dirty = true;
        refreshBar();
    }
    InvalidateRect(g_canvas, nullptr, FALSE);
}

static void ensureCache(const Place &p) {
    if (g_cacheValid && g_cache && g_cacheW == p.cw && g_cacheH == p.ch) return;
    freeCache();
    uint32_t *bits = nullptr;
    g_cache = makeDib(p.cw, p.ch, &bits);
    if (!g_cache) return;
    g_cacheOld = SelectObject(g_cacheDC, g_cache);
    g_cacheW = p.cw, g_cacheH = p.ch;
    Bitmap dst(p.cw, p.ch, p.cw * 4, PixelFormat32bppPARGB, (BYTE *)bits);
    Bitmap src(g_base.w, g_base.h, g_base.w * 4, PixelFormat32bppPARGB, (BYTE *)g_compBits);
    Graphics g(&dst);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetCompositingMode(CompositingModeSourceCopy);
    ImageAttributes ia;
    ia.SetWrapMode(WrapModeTileFlipXY);  // no faded edges
    const Rc &c = g_st.crop;
    g.DrawImage(&src, Gdiplus::Rect(0, 0, p.cw, p.ch), c.l, c.t, c.w(), c.h(), UnitPixel, &ia);
    g_cacheValid = true;
}

static void paintCanvas(HDC dc) {
    RECT c;
    GetClientRect(g_canvas, &c);
    Theme th = theme();
    HBRUSH bg = CreateSolidBrush(th.canvas);
    FillRect(dc, &c, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    if (!hasDoc()) {
        RECT t = c, s = c;
        t.bottom = c.bottom / 2 - S_(4);
        s.top = c.bottom / 2 + S_(4);
        HGDIOBJ of = SelectObject(dc, g_title);
        SetTextColor(dc, th.text);
        DrawTextW(dc, L"Take a screenshot", -1, &t, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
        SelectObject(dc, g_font);
        SetTextColor(dc, th.status);
        std::wstring line = L"Select New or press Ctrl+N. Mode: " + std::wstring(MODE_NAMES[S.mode]) + L", " +
                            (S.delay ? std::to_wstring(DELAYS[S.delay]) + L" s delay" : L"no delay") +
                            L".\nYou can also open a picture (Ctrl+O) or drop one here to mark it up.";
        DrawTextW(dc, line.c_str(), -1, &s, DT_CENTER | DT_TOP | DT_NOPREFIX);
        SelectObject(dc, of);
        return;
    }
    Place p = place();
    RECT img{p.left, p.top, p.left + p.cw, p.top + p.ch};
    RECT border{img.left - 1, img.top - 1, img.right + 1, img.bottom + 1};
    HBRUSH lb = CreateSolidBrush(th.line);
    FrameRect(dc, &border, lb);
    DeleteObject(lb);
    if (g_hasAlpha) {  // checkerboard behind freeform captures and transparent pictures
        int cs = S_(8);
        HBRUSH light = CreateSolidBrush(RGB(255, 255, 255)), dark = CreateSolidBrush(RGB(229, 229, 229));
        RECT v;
        IntersectRect(&v, &img, &c);
        FillRect(dc, &v, light);
        for (int y = v.top - (v.top - img.top) % cs; y < v.bottom; y += cs)
            for (int x = v.left - (v.left - img.left) % cs; x < v.right; x += cs)
                if (((x - img.left) / cs + (y - img.top) / cs) % 2) {
                    RECT q{std::max(x, (int)v.left), std::max(y, (int)v.top), std::min(x + cs, (int)v.right), std::min(y + cs, (int)v.bottom)};
                    FillRect(dc, &q, dark);
                }
        DeleteObject(light), DeleteObject(dark);
    }
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const Rc &cr = g_st.crop;
    if (g_scale < 1) {
        ensureCache(p);
        if (g_cache) AlphaBlend(dc, p.left, p.top, p.cw, p.ch, g_cacheDC, 0, 0, p.cw, p.ch, bf);
    } else {
        int x0 = std::max(0, (int)std::floor(-p.left / g_scale)), y0 = std::max(0, (int)std::floor(-p.top / g_scale));
        int x1 = std::min(cr.w(), (int)std::ceil((c.right - p.left) / g_scale));
        int y1 = std::min(cr.h(), (int)std::ceil((c.bottom - p.top) / g_scale));
        if (x1 > x0 && y1 > y0)
            AlphaBlend(dc, p.left + (int)std::lround(x0 * g_scale), p.top + (int)std::lround(y0 * g_scale),
                       (int)std::lround((x1 - x0) * g_scale), (int)std::lround((y1 - y0) * g_scale), g_compDC,
                       cr.l + x0, cr.t + y0, x1 - x0, y1 - y0, bf);
    }
    if (g_drawing) {
        Graphics g(dc);
        quality(g);
        g.SetClip(Gdiplus::Rect(img.left, img.top, p.cw, p.ch));
        g.TranslateTransform((REAL)(p.left - cr.l * g_scale), (REAL)(p.top - cr.t * g_scale));
        g.ScaleTransform((REAL)g_scale, (REAL)g_scale);
        if (g_cur.type == T_CROP && g_cur.pts.size() == 2) {
            Region outside(RectF((REAL)cr.l, (REAL)cr.t, (REAL)cr.w(), (REAL)cr.h()));
            Rc k = shapeRect(g_cur);
            outside.Exclude(RectF((REAL)k.l, (REAL)k.t, (REAL)k.w(), (REAL)k.h()));
            SolidBrush shade(Color(140, 0, 0, 0));
            g.FillRegion(&shade, &outside);
            Pen white(Color(255, 255, 255, 255), 2.0f / (REAL)g_scale);
            g.DrawRectangle(&white, (REAL)k.l, (REAL)k.t, (REAL)k.w(), (REAL)k.h());
        } else
            drawShape(g, g_cur);
    }
}

static void beginShape(int x, int y) {
    PointF ip = toImage(x, y);
    g_cur = Shape();
    g_cur.type = S.tool;
    g_cur.argb = toolColor(S.tool);
    g_cur.size = S.size[S.tool];
    g_cur.pts = {ip};
    if (S.tool != T_PEN && S.tool != T_HIGHLIGHT) g_cur.pts.push_back(ip);
    g_drawing = true;
    SetCapture(g_canvas);
    InvalidateRect(g_canvas, nullptr, FALSE);
}

static void moveShape(int x, int y, bool shift) {
    PointF ip = toImage(x, y);
    if (g_cur.type == T_PEN || g_cur.type == T_HIGHLIGHT) {
        const PointF &l = g_cur.pts.back();
        if (std::hypot(ip.X - l.X, ip.Y - l.Y) * g_scale < 1.5) return;
        g_cur.pts.push_back(ip);
    } else {
        if (shift && g_cur.type == T_ARROW) {
            double ex = ip.X, ey = ip.Y;
            snap45(g_cur.pts[0].X, g_cur.pts[0].Y, ex, ey);
            ip = PointF((REAL)ex, (REAL)ey);
        } else if (shift) {
            float dx = ip.X - g_cur.pts[0].X, dy = ip.Y - g_cur.pts[0].Y, s = std::max(std::fabs(dx), std::fabs(dy));
            ip = PointF(g_cur.pts[0].X + (dx < 0 ? -s : s), g_cur.pts[0].Y + (dy < 0 ? -s : s));
        }
        g_cur.pts[1] = ip;
    }
    InvalidateRect(g_canvas, nullptr, FALSE);
}

static void endShape() {
    if (!g_drawing) return;
    g_drawing = false;
    ReleaseCapture();
    Shape s = std::move(g_cur);
    bool ok = true;
    if (s.type == T_ARROW) ok = std::hypot(s.pts[1].X - s.pts[0].X, s.pts[1].Y - s.pts[0].Y) >= 3;
    if (s.type == T_RECT || s.type == T_PIXELATE) {
        Rc r = shapeRect(s);
        ok = r.w() >= 2 && r.h() >= 2;
    }
    if (s.type == T_CROP) {
        Rc r = intersect(shapeRect(s), g_st.crop);
        if (r.w() >= 4 && r.h() >= 4) {
            pushUndo();
            g_st.crop = r;
            g_fit = true;
            g_dirty = true;
            g_cacheValid = false;
            updateView();
            refreshBar();
        }
        InvalidateRect(g_canvas, nullptr, FALSE);
        return;
    }
    if (ok) {
        pushUndo();
        g_st.shapes.push_back(std::move(s));
        compose();
        g_dirty = true;
        refreshBar();
    }
    InvalidateRect(g_canvas, nullptr, FALSE);
}

static void scrollBy(int bar, int delta) {
    (bar == SB_HORZ ? g_sx : g_sy) += delta;
    updateView();
}

static LRESULT CALLBACK canvasProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1, (int)c.right), std::max(1, (int)c.bottom));
        HGDIOBJ ob = SelectObject(mem, bmp);
        paintCanvas(mem);
        BitBlt(dc, 0, 0, c.right, c.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: updateView(); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && hasDoc()) {
            SetCursor(LoadCursorW(nullptr, S.tool == T_TEXT ? IDC_IBEAM : IDC_CROSS));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        if (!hasDoc()) return 0;
        if (!g_test) SetFocus(h);
        if (g_edit) {
            commitText(true);
            return 0;
        }
        if (S.tool == T_TEXT) openTextEdit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        else beginShape(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSEMOVE:
        if (g_drawing) moveShape(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), (wp & MK_SHIFT) != 0);
        return 0;
    case WM_LBUTTONUP:
        if (g_drawing) {
            moveShape(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), (wp & MK_SHIFT) != 0);
            endShape();
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (g_drawing && (HWND)lp != h) {  // lost the mouse mid-stroke: drop the stroke
            g_drawing = false;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_drawing) {
            g_drawing = false;
            ReleaseCapture();
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEWHEEL: {
        int d = GET_WHEEL_DELTA_WPARAM(wp);
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            zoomTo(nextZoom(g_scale, d > 0 ? 1 : -1), pt);
        } else {
            if (g_edit) commitText(true);
            scrollBy(GET_KEYSTATE_WPARAM(wp) & MK_SHIFT ? SB_HORZ : SB_VERT, -d * S_(48) / WHEEL_DELTA);
        }
        return 0;
    }
    case WM_MOUSEHWHEEL:
        scrollBy(SB_HORZ, GET_WHEEL_DELTA_WPARAM(wp) * S_(48) / WHEEL_DELTA);
        return 0;
    case WM_HSCROLL:
    case WM_VSCROLL: {
        int bar = m == WM_HSCROLL ? SB_HORZ : SB_VERT;
        SCROLLINFO si{sizeof si, SIF_ALL};
        GetScrollInfo(h, bar, &si);
        int &pos = bar == SB_HORZ ? g_sx : g_sy;
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= S_(32); break;
        case SB_LINEDOWN: pos += S_(32); break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
        }
        if (g_edit) commitText(true);
        updateView();
        return 0;
    }
    case WM_COMMAND:
        if ((HWND)lp == g_edit && HIWORD(wp) == EN_CHANGE) sizeEdit();
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        uint32_t a = toolColor(T_TEXT);
        COLORREF fg = RGB((a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF);
        bool light = (GetRValue(fg) + GetGValue(fg) + GetBValue(fg)) > 600;  // white text: dark box
        SetTextColor(dc, fg);
        SetBkColor(dc, light ? RGB(60, 60, 60) : RGB(255, 255, 255));
        return (LRESULT)GetStockObject(light ? DKGRAY_BRUSH : WHITE_BRUSH);
    }
    case WM_APP_TEXTDONE:
        commitText(wp != 0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ---------------------------------------------------------------- main window

static void layout() {
    RECT c;
    GetClientRect(g_main, &c);
    int bh = S_(52), sh = S_(28);
    MoveWindow(g_bar, 0, 0, c.right, bh, TRUE);
    MoveWindow(g_canvas, 0, bh, c.right, std::max(0, (int)c.bottom - bh - sh), TRUE);
    InvalidateRect(g_main, nullptr, FALSE);
}

static void paintStatus(HDC dc) {
    RECT c;
    GetClientRect(g_main, &c);
    Theme th = theme();
    RECT s{0, c.bottom - S_(28), c.right, c.bottom};
    HBRUSH bg = CreateSolidBrush(th.bar);
    FillRect(dc, &s, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    RECT l = s, r = s, mid = s;
    l.left += S_(12);
    r.right -= S_(12);
    std::wstring left = hasDoc() ? std::to_wstring(g_st.crop.w()) + L" × " + std::to_wstring(g_st.crop.h()) + L" px" : L"";
    std::wstring right = hasDoc() ? std::to_wstring((int)std::lround(g_scale * 100)) + L" %" : L"";
    mid.left += S_(150), mid.right -= S_(90);
    drawText(dc, g_font, left.c_str(), l, th.status, DT_LEFT);
    drawText(dc, g_font, g_status.c_str(), mid, th.status, DT_LEFT | DT_PATH_ELLIPSIS);
    drawText(dc, g_font, right.c_str(), r, th.status, DT_RIGHT);
}

static void setTool(int t) {
    if (g_edit) commitText(true);
    g_drawing = false;
    S.tool = t;
    refreshBar();
}

static void handleArgs(int argc, wchar_t **argv, bool fromOtherInstance);

static void command(int id) {
    if (id >= CM_T_PEN && id <= CM_T_CROP) {
        if (hasDoc()) setTool(id - CM_T_PEN);
        return;
    }
    if (id >= CM_MODE_0 && id < CM_MODE_0 + MODE_COUNT) {
        S.mode = id - CM_MODE_0;
        refreshBar();
        InvalidateRect(g_canvas, nullptr, FALSE);
        return;
    }
    if (id >= CM_DELAY_0 && id < CM_DELAY_0 + 4) {
        S.delay = id - CM_DELAY_0;
        refreshBar();
        InvalidateRect(g_canvas, nullptr, FALSE);
        return;
    }
    if (id >= CM_COLOR_0 && id < CM_COLOR_0 + NPAL) {
        if (S.tool != T_PIXELATE && S.tool != T_CROP) S.color[S.tool] = (BYTE)(id - CM_COLOR_0);
        refreshBar();
        return;
    }
    if (id >= CM_SIZE_0 && id < CM_SIZE_0 + 3) {
        S.size[S.tool] = (BYTE)(id - CM_SIZE_0);
        refreshBar();
        return;
    }
    if (id >= CM_CAPTURE_0 && id < CM_CAPTURE_0 + MODE_COUNT) return startCapture(id - CM_CAPTURE_0, 0);
    switch (id) {
    case CM_NEW: startCapture(S.mode, DELAYS[S.delay]); break;
    case CM_UNDO: undoRedo(true); break;
    case CM_REDO: undoRedo(false); break;
    case CM_COPY:
        if (g_edit) commitText(true);
        if (copyToClipboard()) {
            g_dirty = false;
            setStatus(L"Copied to the clipboard");
        }
        break;
    case CM_SAVE: saveAs(); break;
    case CM_OPEN:
        if (confirmDiscard()) {
            std::wstring f = pickFile(false, knownFolder(FOLDERID_Pictures));
            if (!f.empty()) openFile(f);
        }
        break;
    case CM_ZOOMFIT:
        g_fit = true;
        updateView();
        break;
    case CM_ZOOM100: {
        RECT c;
        GetClientRect(g_canvas, &c);
        zoomTo(1.0, {c.right / 2, c.bottom / 2});
        break;
    }
    case CM_ZOOMIN: zoomStep(1); break;
    case CM_ZOOMOUT: zoomStep(-1); break;
    case CM_SETTINGS:
        if (!IsWindowVisible(g_main)) showMain(true);
        DialogBoxW(g_inst, MAKEINTRESOURCEW(IDD_SETTINGS), g_main, settingsProc);
        break;
    case CM_ABOUT:
        MessageBoxW(g_main, L"Klipp 1.0.0\n\nA small, fast screenshot tool for Windows.", L"About Klipp", MB_ICONINFORMATION);
        break;
    case CM_SHOW: showMain(true); break;
    case CM_EXIT:
        if (confirmDiscard()) {
            g_quitting = true;
            DestroyWindow(g_main);
        }
        break;
    }
}

static void savePlacement() {
    WINDOWPLACEMENT wp{sizeof wp};
    if (GetWindowPlacement(g_main, &wp)) regSet(L"Placement", REG_BINARY, &wp, sizeof wp);
}

static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == g_taskbarCreated && m) {
        g_trayAdded = false;
        applyTray();
        return 0;
    }
    switch (m) {
    case WM_CREATE: {
        g_main = h;
        g_dpi = (int)GetDpiForWindow(h);
        makeFonts();
        g_bar = CreateWindowExW(0, L"KlippBar", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, h, nullptr, g_inst, nullptr);
        g_canvas = CreateWindowExW(0, L"KlippCanvas", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_HSCROLL | WS_VSCROLL,
                                   0, 0, 0, 0, h, nullptr, g_inst, nullptr);
        g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0,
                                g_bar, nullptr, g_inst, nullptr);
        for (int i = 0; i < NITEMS; i++)
            if (items[i].tip) {
                TTTOOLINFOW ti{sizeof ti};
                ti.uFlags = TTF_SUBCLASS;
                ti.hwnd = g_bar;
                ti.uId = i;
                ti.lpszText = (LPWSTR)items[i].tip;
                SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
            }
        HDC sdc = GetDC(nullptr);
        g_compDC = CreateCompatibleDC(sdc);
        g_cacheDC = CreateCompatibleDC(sdc);
        ReleaseDC(nullptr, sdc);
        BOOL off = TRUE;  // hide instantly before grabbing the screen, without the fade animation
        DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
        applyTheme();
        DragAcceptFiles(h, TRUE);
        return 0;
    }
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        auto *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize = {S_(920), S_(420)};
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        makeFonts();
        if (g_edit) commitText(true);
        RECT *r = (RECT *)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintStatus(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SETTINGCHANGE:
        if (lp && !wcscmp((const wchar_t *)lp, L"ImmersiveColorSet")) applyTheme();
        return 0;
    case WM_COMMAND: command(LOWORD(wp)); return 0;
    case WM_MEASUREITEM: {
        auto *mi = (MEASUREITEMSTRUCT *)lp;
        if (mi->CtlType == ODT_MENU) mi->itemWidth = S_(110), mi->itemHeight = S_(30);
        return TRUE;
    }
    case WM_DRAWITEM: {
        auto *di = (DRAWITEMSTRUCT *)lp;
        if (di->CtlType != ODT_MENU) return FALSE;
        int k = (int)di->itemData;
        bool sel = (di->itemState & ODS_SELECTED) != 0, cur = k == S.color[S.tool];
        FillRect(di->hDC, &di->rcItem, GetSysColorBrush(sel ? COLOR_HIGHLIGHT : COLOR_MENU));
        Graphics g(di->hDC);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        float r = (float)S_(8), cx = di->rcItem.left + (float)S_(20), cy = (di->rcItem.top + di->rcItem.bottom) / 2.0f;
        SolidBrush b((Color((ARGB)PALETTE[k].argb)));
        g.FillEllipse(&b, cx - r, cy - r, r * 2, r * 2);
        Pen p(Color(255, 128, 128, 128), cur ? 2.0f : 1.0f);
        g.DrawEllipse(&p, cx - r, cy - r, r * 2, r * 2);
        RECT t = di->rcItem;
        t.left += S_(38);
        SetBkMode(di->hDC, TRANSPARENT);
        drawText(di->hDC, g_font, PALETTE[k].name, t, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT), DT_LEFT);
        return TRUE;
    }
    case WM_TIMER:
        if (wp == TIMER_GRAB) grabNow();
        if (wp == TIMER_STATUS) {
            KillTimer(h, TIMER_STATUS);
            g_status.clear();
            setStatus(L"");
        }
        return 0;
    case WM_APP_CAPTURED: onCaptured((Captured *)lp); return 0;
    case WM_HOTKEY: startCapture(S.mode, 0); return 0;
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) startCapture(S.mode, 0);
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) trayMenu();
        return 0;
    case WM_MOUSEWHEEL: return SendMessageW(g_canvas, m, wp, lp);
    case WM_DROPFILES: {
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW((HDROP)wp, 0, path, MAX_PATH * 4) && confirmDiscard()) openFile(path);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_COPYDATA: {
        auto *cd = (COPYDATASTRUCT *)lp;
        std::wstring s((const wchar_t *)cd->lpData, cd->cbData / sizeof(wchar_t));
        if (!s.empty() && s.back() == 0) s.pop_back();
        if (cd->dwData == 1) {  // command line from a second instance
            int argc = 0;
            wchar_t **argv = CommandLineToArgvW((L"klipp " + s).c_str(), &argc);
            if (argv) handleArgs(argc, argv, true), LocalFree(argv);
            return 1;
        }
        if (cd->dwData == 2 && g_test) return saveImageTo(s, isJpegName(s)) ? 1 : 0;  // automated checks
        return 0;
    }
    case WM_CLOSE:
        if (g_edit) commitText(true);
        if (S.tray && !g_quitting) {
            ShowWindow(h, SW_HIDE);
            return 0;
        }
        if (confirmDiscard()) DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (!g_test) {
            savePlacement();
            saveSettings();
        }
        S.tray = false;
        applyTray();
        UnregisterHotKey(h, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ---------------------------------------------------------------- startup

static int g_argMode = -1, g_argDelay = 0;
static bool g_argBackground = false;  // /background: started at sign-in, wait in the tray
static std::wstring g_argFile;

static void parseArgs(int argc, wchar_t **argv) {
    g_argMode = -1, g_argDelay = 0, g_argFile.clear(), g_argBackground = false;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        std::wstring l = a;
        for (auto &ch : l) ch = (wchar_t)towlower(ch);
        if (l == L"/rect" || l == L"--rect") g_argMode = MODE_RECT;
        else if (l == L"/window" || l == L"--window") g_argMode = MODE_WINDOW;
        else if (l == L"/full" || l == L"--full" || l == L"/fullscreen") g_argMode = MODE_FULL;
        else if (l == L"/free" || l == L"--free" || l == L"/freeform") g_argMode = MODE_FREE;
        else if ((l == L"/delay" || l == L"--delay") && i + 1 < argc) g_argDelay = std::clamp(_wtoi(argv[++i]), 0, 60);
        else if (l == L"/background" || l == L"--background") g_argBackground = true;
        else if (l == L"--test") g_test = true;
        else if (l == L"--test-frame" && i + 1 < argc) loadImageFile(argv[++i], g_testFrame);
        else if (l == L"--test-windows" && i + 1 < argc) {
            std::wstring s = argv[++i];
            for (size_t p = 0; p < s.size();) {
                size_t e = s.find(L';', p);
                std::wstring part = s.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
                Rc r;
                if (swscanf(part.c_str(), L"%d,%d,%d,%d", &r.l, &r.t, &r.r, &r.b) == 4) g_testWins.push_back(r);
                if (e == std::wstring::npos) break;
                p = e + 1;
            }
        } else if (l == L"--test-autosave" && i + 1 < argc) {
            S.autoSave = true;
            S.folder = argv[++i];
        } else if (a.size() && a[0] != L'/' && a[0] != L'-')
            g_argFile = a;
    }
}

static void handleArgs(int argc, wchar_t **argv, bool fromOtherInstance) {
    parseArgs(argc, argv);
    if (g_argMode >= 0) {
        if (!IsWindowVisible(g_main) && !hasDoc()) g_exitOnCancel = !fromOtherInstance && !S.tray;
        startCapture(g_argMode, g_argDelay);
    } else if (!g_argFile.empty()) {
        if (confirmDiscard()) openFile(g_argFile);
        showMain(true);
    } else if (!(g_argBackground && S.tray))
        showMain(true);
}

// --test-grab out.txt: copy the real screen into memory and report its size only (no pixels are kept).
static int testGrab(const wchar_t *out) {
    Frame f;
    bool ok = grabScreen(f);
    size_t lit = 0;
    for (size_t i = 0; ok && i < (size_t)f.w * f.h; i++) lit += (f.bits[i] & 0xFFFFFF) != 0;
    FILE *fp = _wfopen(out, L"w");
    if (fp) {
        fprintf(fp, "%d %d %d %d %d %.3f %zu\n", ok, f.origin.l, f.origin.t, f.w, f.h,
                ok ? (double)lit / ((double)f.w * f.h) : 0.0, monitorRects().size());
        fclose(fp);
    }
    freeFrame(f);
    return ok ? 0 : 1;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    g_inst = inst;
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++)
        if (!wcscmp(argv[i], L"--test-grab") && i + 1 < argc) return testGrab(argv[i + 1]);
    for (int i = 1; i < argc; i++)
        if (!wcscmp(argv[i], L"--test")) g_test = true;

    if (!g_test) {  // one Klipp at a time: hand the command line to the running one
        if (HWND other = FindWindowW(L"KlippMain", nullptr)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            std::wstring cl;
            for (int i = 1; i < argc; i++) cl += std::wstring(L"\"") + argv[i] + L"\" ";
            COPYDATASTRUCT cd{1, (DWORD)((cl.size() + 1) * sizeof(wchar_t)), (void *)cl.c_str()};
            SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, nullptr);
            return 0;
        }
    }

    ULONG_PTR gdipToken;
    GdiplusStartupInput gsi;
    GdiplusStartup(&gdipToken, &gsi, nullptr);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    loadSettings();
    parseArgs(argc, argv);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_accel = LoadAcceleratorsW(inst, MAKEINTRESOURCEW(IDR_ACCEL));

    WNDCLASSEXW wc{sizeof wc};
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = barProc;
    wc.lpszClassName = L"KlippBar";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = canvasProc;
    wc.lpszClassName = L"KlippCanvas";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = mainProc;
    wc.lpszClassName = L"KlippMain";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);

    UINT sdpi = GetDpiForSystem();
    int w = dpiScale(1000, sdpi), h = dpiScale(640, sdpi);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = g_test ? -30000 : wa.left + (wa.right - wa.left - w) / 2, y = g_test ? -30000 : wa.top + (wa.bottom - wa.top - h) / 2;
    CreateWindowExW(g_test ? WS_EX_TOOLWINDOW : 0, L"KlippMain", L"Klipp", WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr, inst, nullptr);
    if (!g_main) return 1;
    WINDOWPLACEMENT pl{};
    if (regGet(L"Placement", &pl, sizeof pl) && pl.length == sizeof pl) {
        pl.showCmd = SW_HIDE;  // shown below
        SetWindowPlacement(g_main, &pl);
    }
    applyTray();
    if (S.hotkey && !applyHotkey(S.hotkey)) S.hotkey = 0;
    handleArgs(argc, argv, false);
    LocalFree(argv);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        HWND root = GetAncestor(msg.hwnd, GA_ROOT);
        if (msg.hwnd != g_edit && root == g_main && TranslateAcceleratorW(g_main, g_accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    freeCache();
    if (g_comp) SelectObject(g_compDC, g_compOld), DeleteObject(g_comp);
    DeleteDC(g_compDC);
    DeleteDC(g_cacheDC);
    CoUninitialize();
    GdiplusShutdown(gdipToken);
    return 0;
}
