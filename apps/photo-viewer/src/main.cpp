// Bildvy: a fast native picture viewer. One window, drawn with Direct2D; decoding runs on a
// background thread so the window never waits for a file.
#include "app.h"
#include "resource.h"

#include <commctrl.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d2d1effects.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using D2D1::ColorF;

enum { WM_APP_DECODED = WM_APP + 1, WM_APP_THUMB, WM_APP_LIST };
enum { TIMER_ANIM = 1, TIMER_SLIDE, TIMER_HIDE, TIMER_TOAST, TIMER_INFO };

// ---- colours (dark theme) -------------------------------------------------------------------
static const UINT32 C_CANVAS = 0x161616, C_BAR = 0x202020, C_PANEL = 0x1C1C1C, C_LINE = 0x2E2E2E, C_HOVER = 0x2F2F2F,
                    C_PRESS = 0x3A3A3A, C_TEXT = 0xFFFFFF, C_DIM = 0xA8A8A8, C_OFF = 0x5C5C5C, C_ACCENT = 0x4CC2FF;

// ---- state ------------------------------------------------------------------------------------
static HINSTANCE g_inst;
static HWND g_wnd, g_tip;
static float g_s = 1;  // DPI scale
static ComPtr<ID2D1Factory1> g_d2d;
static ComPtr<ID2D1HwndRenderTarget> g_rt;
static ComPtr<ID2D1DeviceContext> g_dc;
static ComPtr<ID2D1SolidColorBrush> g_br;
static ComPtr<ID2D1BitmapBrush> g_checker;
static ComPtr<ID2D1Effect> g_fx, g_fx2;
static ComPtr<IDWriteFactory> g_dw;
static ComPtr<IDWriteTextFormat> g_fText, g_fTitle, g_fSmall, g_fIcon, g_fBig, g_fCenter;
static std::wstring g_iconFont = L"Segoe Fluent Icons";
static ComPtr<IWICImagingFactory> g_wic;
static int g_prevW = 1920, g_prevH = 1080, g_maxBitmap = 16384;

struct Slot {
    ImageInfo info;
    ComPtr<ID2D1Bitmap1> bmp;
    int bw = 0, bh = 0;
    bool full = false, loading = false, done = false;  // full: the preview is already full size
    std::wstring err;
};
static std::map<std::wstring, Slot> g_slots;  // key: lower-case path

// When zoomed in past the preview, only the visible part is decoded sharper: memory stays
// bounded by the screen size, however many megapixels the picture has.
struct Detail {
    std::wstring path;
    ComPtr<ID2D1Bitmap1> bmp;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0, scale = 0;  // stored-pixel rect, bitmap pixels per stored pixel
};
static Detail g_detail, g_detailWant;
static bool g_detailBusy;

static std::wstring g_dir;
static std::vector<FileEntry> g_files;
static int g_cur = -1;
static UINT g_listGen = 0;
static int g_sort = SORT_NAME;

static Edit g_edit;
static std::vector<Edit> g_undo, g_redo;
struct Trashed {
    ComPtr<IShellItem> item;
    std::wstring path;
};
static std::vector<Trashed> g_trash;

static double g_zoom = 1, g_ox = 0, g_oy = 0;
static bool g_fit = true;
static bool g_fullscreen, g_slideshow, g_slideWasFull, g_filmstrip = true, g_info, g_barShown = true, g_cursorHidden;
static WINDOWPLACEMENT g_wpPrev = { sizeof(WINDOWPLACEMENT) };

static bool g_crop;
static RectD g_cropRect;
static double g_cropAspect;  // 0 = free
static int g_aspectId = IDM_ASPECT0;

struct Btn {
    int id;
    RECT rc;
    wchar_t glyph;
    std::wstring text, tip;
    bool enabled = true, accent = false, mirror = false, overlay = false;
};
static std::vector<Btn> g_btns;
static int g_hot = -1, g_press = -1, g_navHover = 0;  // -1 left, 1 right
static RECT g_rcBar, g_rcCanvas, g_rcView, g_rcStrip, g_rcInfo;

enum { DRAG_NONE, DRAG_PAN, DRAG_CROP, DRAG_BTN };
static int g_drag = DRAG_NONE, g_dragHandle;
static POINT g_dragStart;
static double g_dragOx, g_dragOy;
static RectD g_dragRect;
static int g_wheelAcc;
static double g_gestureDist;

static std::wstring g_toast;
static std::vector<InfoRow> g_infoRows;
static std::wstring g_infoFor;
static float g_infoScroll, g_infoContentH;

static GifAnim* g_anim;
static ComPtr<ID2D1Bitmap1> g_animBmp;

static bool g_benchDone, g_trim;

// ---- background decoding ------------------------------------------------------------------------
struct Job {
    std::wstring path;
    int maxW = 0, maxH = 0;  // preview: fit this box (display orientation)
    bool detail = false;     // detail: decode the stored-pixel rect (rx, ry, rw, rh) at scale
    int rx = 0, ry = 0, rw = 0, rh = 0;
    double scale = 1;
};
struct Decoded {
    Job job;
    ImageInfo info;
    Pixels px;
    std::wstring err;
};
static std::mutex g_m;
static std::condition_variable g_cv;
static std::deque<Job> g_jobs;
static std::vector<std::wstring> g_thumbJobs;
static bool g_quit;

struct ThumbDone {
    std::wstring path;
    Pixels px;
    bool ok;
};
struct ListDone {
    UINT gen;
    std::wstring dir, select;
    std::vector<FileEntry> files;
};

static void loaderMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto f = newWicFactory();
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> l(g_m);
            g_cv.wait(l, [] { return g_quit || !g_jobs.empty(); });
            if (g_quit) break;
            j = g_jobs.front();
            g_jobs.pop_front();
        }
        auto* d = new Decoded{ j };
        std::vector<uint8_t> bytes;
        if (!readFile(j.path, bytes)) d->err = L"This file couldn't be read. It may have been moved, renamed or deleted.";
        else if (j.detail) d->err = decodeRegion(f.Get(), bytes, j.path, j.rx, j.ry, j.rw, j.rh, j.scale, d->px);
        else d->err = decodeImage(f.Get(), bytes, j.path, j.maxW, j.maxH, d->info, d->px);
        if (!PostMessageW(g_wnd, WM_APP_DECODED, 0, (LPARAM)d)) delete d;
    }
    CoUninitialize();
}

static std::mutex g_tm;
static std::condition_variable g_tcv;
static void thumbMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto f = newWicFactory();
    for (;;) {
        std::wstring p;
        {
            std::unique_lock<std::mutex> l(g_tm);
            g_tcv.wait(l, [] { return g_quit || !g_thumbJobs.empty(); });
            if (g_quit) break;
            p = g_thumbJobs.back();  // newest request first: that is what is on screen
            g_thumbJobs.pop_back();
        }
        auto* d = new ThumbDone{ p };
        d->ok = makeThumbnail(f.Get(), p, (int)(64 * g_s), d->px);
        if (!PostMessageW(g_wnd, WM_APP_THUMB, 0, (LPARAM)d)) delete d;
    }
    CoUninitialize();
}

// ---- small helpers ------------------------------------------------------------------------------
static std::wstring lowerKey(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}
static std::wstring joinPath(const std::wstring& dir, const std::wstring& name) {
    return dir.empty() || dir.back() == L'\\' ? dir + name : dir + L"\\" + name;
}
static std::wstring pathAt(int i) {
    int n = (int)g_files.size();
    if (!n) return L"";
    i = ((i % n) + n) % n;
    return joinPath(g_dir, g_files[i].name);
}
static std::wstring curPath() { return g_cur >= 0 && g_cur < (int)g_files.size() ? pathAt(g_cur) : L""; }
static Slot* slotOf(const std::wstring& path) {
    auto it = g_slots.find(lowerKey(path));
    return it == g_slots.end() ? nullptr : &it->second;
}
static Slot* curSlot() { return g_cur < 0 ? nullptr : slotOf(curPath()); }
static D2D1_COLOR_F col(UINT32 rgb, float a = 1) { return ColorF(rgb, a); }
static float px(float v) { return std::round(v * g_s); }
static D2D1_RECT_F rf(const RECT& r) { return D2D1::RectF((float)r.left, (float)r.top, (float)r.right, (float)r.bottom); }
static bool dirty() { return !(g_edit == Edit{}); }

static void invalidate() { InvalidateRect(g_wnd, nullptr, FALSE); }
static void showToast(const std::wstring& t) {
    g_toast = t;
    SetTimer(g_wnd, TIMER_TOAST, 3500, nullptr);
    invalidate();
}

// ---- geometry of the current picture ---------------------------------------------------------------
struct Geo {
    bool ok = false;
    double W = 0, H = 0, cx0 = 0, cy0 = 0, CW = 0, CH = 0, OW = 0, OH = 0;
    Orient E;
};
static Geo geo() {
    Geo g;
    Slot* s = curSlot();
    if (!s || !s->bmp) return g;
    g.ok = true;
    g.W = s->info.W, g.H = s->info.H;
    if (g_edit.crop) g.cx0 = g_edit.cx0, g.cy0 = g_edit.cy0, g.CW = g_edit.cx1 - g_edit.cx0, g.CH = g_edit.cy1 - g_edit.cy0;
    else g.CW = g.W, g.CH = g.H;
    g.E = orientThen(orientFromExif(s->info.exif), g_edit.user);
    g.OW = orientSwaps(g.E) ? g.CH : g.CW;
    g.OH = orientSwaps(g.E) ? g.CW : g.CH;
    return g;
}
static double viewW() { return std::max<LONG>(1, g_rcView.right - g_rcView.left); }
static double viewH() { return std::max<LONG>(1, g_rcView.bottom - g_rcView.top); }

static void fitView() {
    Geo g = geo();
    if (!g.ok) return;
    g_zoom = fitZoom(g.OW, g.OH, viewW(), viewH(), g_crop);
    g_ox = g_oy = 0;
    clampPan(g_zoom, g.OW, g.OH, viewW(), viewH(), g_ox, g_oy);
    g_fit = true;
}
static void constrainView() {
    Geo g = geo();
    if (!g.ok) return;
    if (g_fit) fitView();
    else clampPan(g_zoom, g.OW, g.OH, viewW(), viewH(), g_ox, g_oy);
}

// ---- loading queue --------------------------------------------------------------------------------
static double viewW();
static double viewH();
// Queues a preview of the picture that fits the window.
static void enqueue(const std::wstring& path, bool front) {
    if (path.empty()) return;
    Slot& s = g_slots[lowerKey(path)];
    if (s.done || s.loading) return;
    s.loading = true;
    bool tiny = viewW() < 200 || viewH() < 150;  // before the first layout
    Job j{ path, tiny ? g_prevW : (int)viewW(), tiny ? g_prevH : (int)viewH() };    {
        std::lock_guard<std::mutex> l(g_m);
        if (front) g_jobs.push_front(j);
        else g_jobs.push_back(j);
    }
    g_cv.notify_one();
}
static void dropQueued() {  // pending prefetches are stale once the user moves on
    std::lock_guard<std::mutex> l(g_m);
    for (auto& j : g_jobs)
        if (j.detail) g_detailBusy = false;
        else if (Slot* s = slotOf(j.path)) s->loading = false;
    g_jobs.clear();
}
static void checkDetail();
static void prefetch() {
    if (g_files.size() < 2) return;
    enqueue(pathAt(g_cur + 1), false);
    enqueue(pathAt(g_cur - 1), false);
}
static void evict() {
    std::vector<std::wstring> keep;
    for (int d = -2; d <= 2; d++) keep.push_back(lowerKey(pathAt(g_cur + d)));
    for (auto it = g_slots.begin(); it != g_slots.end();) {
        if (std::find(keep.begin(), keep.end(), it->first) == keep.end()) it = g_slots.erase(it);
        else ++it;
    }
}

// ---- thumbnails --------------------------------------------------------------------------------------
struct Thumb {
    ComPtr<ID2D1Bitmap1> bmp;
    bool pending = false, failed = false;
    ULONGLONG used = 0;
};
static std::map<std::wstring, Thumb> g_thumbs;
static void requestThumb(const std::wstring& path) {
    Thumb& t = g_thumbs[lowerKey(path)];
    t.used = GetTickCount64();
    if (t.bmp || t.pending || t.failed) return;
    t.pending = true;
    {
        std::lock_guard<std::mutex> l(g_tm);
        g_thumbJobs.push_back(path);
    }
    g_tcv.notify_one();
}

// ---- Direct2D resources ---------------------------------------------------------------------------
static void createTarget();
static ComPtr<ID2D1Bitmap1> upload(const Pixels& p) {
    ComPtr<ID2D1Bitmap1> b;
    if (!g_dc) createTarget();
    if (!g_dc || p.w <= 0) return b;
    auto bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    g_dc->CreateBitmap(D2D1::SizeU(p.w, p.h), p.px.data(), p.w * 4, bp, &b);
    return b;
}

static void makeFonts() {
    auto mk = [](const wchar_t* fam, float size, DWRITE_FONT_WEIGHT w, ComPtr<IDWriteTextFormat>& out) {
        out.Reset();
        g_dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size * g_s, L"", &out);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    };
    mk(L"Segoe UI Variable Text", 14, DWRITE_FONT_WEIGHT_NORMAL, g_fText);
    mk(L"Segoe UI Variable Text", 14, DWRITE_FONT_WEIGHT_SEMI_BOLD, g_fTitle);
    mk(L"Segoe UI Variable Text", 12, DWRITE_FONT_WEIGHT_NORMAL, g_fSmall);
    mk(g_iconFont.c_str(), 16, DWRITE_FONT_WEIGHT_NORMAL, g_fIcon);
    mk(L"Segoe UI Variable Display", 20, DWRITE_FONT_WEIGHT_SEMI_BOLD, g_fBig);
    mk(L"Segoe UI Variable Text", 14, DWRITE_FONT_WEIGHT_NORMAL, g_fCenter);
    g_fIcon->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g_fBig->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g_fCenter->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g_fCenter->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    g_fText->SetTrimming(nullptr, nullptr);
    DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
    ComPtr<IDWriteInlineObject> ell;
    g_dw->CreateEllipsisTrimmingSign(g_fTitle.Get(), &ell);
    g_fTitle->SetTrimming(&trim, ell.Get());
}

static void createTarget() {
    if (g_rt) return;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    // Software rendering: no GPU driver gets loaded, which saves ~30 MB and starts faster.
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_wnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rt))) return;
    g_rt.As(&g_dc);
    g_rt->CreateSolidColorBrush(col(C_TEXT), &g_br);
    g_maxBitmap = (int)std::min<UINT32>(g_rt->GetMaximumBitmapSize(), 16384);
    // Checkerboard behind transparent pictures.
    uint32_t cells[16 * 16];
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) cells[y * 16 + x] = ((x / 8 + y / 8) & 1) ? 0xFF2B2B2B : 0xFF353535;
    ComPtr<ID2D1Bitmap> cb;
    g_rt->CreateBitmap(D2D1::SizeU(16, 16), cells, 64, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &cb);
    g_rt->CreateBitmapBrush(cb.Get(), D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP), &g_checker);
    if (g_dc) g_dc->CreateEffect(CLSID_D2D1ColorMatrix, &g_fx), g_dc->CreateEffect(CLSID_D2D1ColorMatrix, &g_fx2);
}

static void startAnim();
static void discardDevice() {  // the GPU was reset: drop everything that lives on it
    g_rt.Reset(), g_dc.Reset(), g_br.Reset(), g_checker.Reset(), g_fx.Reset(), g_fx2.Reset(), g_animBmp.Reset();
    g_detail = {};
    g_detailBusy = false;
    dropQueued();
    for (auto& [k, s] : g_slots) s = Slot{};
    g_thumbs.clear();
    std::wstring p = curPath();
    if (!p.empty()) enqueue(p, true);
}

// ---- layout ----------------------------------------------------------------------------------
static float textWidth(IDWriteTextFormat* f, const std::wstring& t) {
    ComPtr<IDWriteTextLayout> l;
    DWRITE_TEXT_METRICS m{};
    if (SUCCEEDED(g_dw->CreateTextLayout(t.c_str(), (UINT32)t.size(), f, 10000, 100, &l))) l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

static std::wstring zoomText() {
    wchar_t b[32];
    swprintf(b, 32, L"%d%%", (int)std::lround(g_zoom * 100));
    return b;
}

static void layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    int barH = (int)px(48), stripH = (int)px(84), infoW = (int)px(320);
    bool barVisible = !g_fullscreen || g_barShown;
    g_rcBar = { 0, 0, rc.right, barVisible ? barH : 0 };
    bool strip = g_filmstrip && !g_fullscreen && !g_crop && g_files.size() > 1;
    g_rcStrip = { 0, strip ? rc.bottom - stripH : rc.bottom, rc.right, rc.bottom };
    bool info = g_info && !g_slideshow && !g_crop;
    g_rcInfo = { info ? rc.right - infoW : rc.right, g_fullscreen ? 0 : barH, rc.right, g_rcStrip.top };
    g_rcCanvas = { 0, g_fullscreen ? 0 : barH, g_rcInfo.left, g_rcStrip.top };
    g_rcView = g_rcCanvas;
    if (g_crop) InflateRect(&g_rcView, -(int)px(40), -(int)px(40));
    if (g_rcView.right <= g_rcView.left || g_rcView.bottom <= g_rcView.top) g_rcView = g_rcCanvas;

    g_btns.clear();
    bool has = curSlot() && curSlot()->bmp;
    bool editable = has && !curSlot()->info.animated;
    float bw = px(40), bh = px(36), gap = px(2), top = (barH - bh) / 2;
    std::vector<Btn> right;
    auto add = [&](int id, wchar_t g, const std::wstring& tip, bool en = true, const std::wstring& text = L"") {
        Btn b{ id, {}, g, text, tip, en };
        right.push_back(b);
        return &right.back();
    };
    auto sep = [&] { right.push_back(Btn{ 0, {}, 0, L"", L"", false }); };
    if (g_crop) {
        add(IDM_ASPECT, 0xE799, L"Aspect ratio", true, L"Aspect ratio");
        add(IDM_CROPRESET, 0xE777, L"Reset crop", true, L"Reset");
        sep();
        add(IDM_CROPCANCEL, 0xE711, L"Cancel (Esc)", true, L"Cancel");
        add(IDM_CROPDONE, 0xE8FB, L"Apply crop (Enter)", true, L"Done")->accent = true;
    } else {
        if (dirty()) {
            add(IDM_SAVE, 0xE74E, L"Save (Ctrl+S)", true, L"Save")->accent = true;
            add(IDM_REVERT, 0xE7A7, L"Undo all changes", true);
            sep();
        }
        add(IDM_ZOOMOUT, 0xE71F, L"Zoom out (Ctrl+minus)", has);
        add(IDM_ZOOMTOGGLE, 0, L"Fit to window / actual size", has, has ? zoomText() : L"");
        add(IDM_ZOOMIN, 0xE8A3, L"Zoom in (Ctrl+plus)", has);
        sep();
        add(IDM_ROTL, 0xE7AD, L"Rotate left (Ctrl+L)", editable)->mirror = true;
        add(IDM_ROTR, 0xE7AD, L"Rotate right (Ctrl+R)", editable);
        add(IDM_CROP, 0xE7A8, L"Crop (C)", editable);
        add(IDM_ADJUST, 0xE790, L"Adjust colour (Ctrl+E)", editable);
        sep();
        add(IDM_DELETE, 0xE74D, L"Delete (Del)", g_cur >= 0);
        add(IDM_INFO, 0xE946, L"Information (I)", g_cur >= 0);
        add(IDM_FULLSCREEN, g_fullscreen ? 0xE73F : 0xE740, g_fullscreen ? L"Exit full screen (F11)" : L"Full screen (F11)", true);
        add(IDM_MORE, 0xE712, L"More", true);
    }
    auto place = [&] {
        float x = (float)rc.right - px(8);
        for (int i = (int)right.size() - 1; i >= 0; i--) {
            Btn& b = right[i];
            if (!b.id) {
                x -= px(10);
                continue;
            }
            float w = bw;
            if (!b.text.empty()) w = textWidth(g_fText.Get(), b.text) + (b.glyph ? px(44) : px(24));
            if (b.id == IDM_ZOOMTOGGLE) w = std::max(w, px(56));
            x -= w;
            b.rc = { (LONG)x, (LONG)top, (LONG)(x + w), (LONG)(top + bh) };
            x -= gap;
        }
        return x;
    };
    // Narrow window: drop buttons whose commands stay in the menu and on the keyboard, keeping room for the title.
    const int dropOrder[] = { IDM_ZOOMOUT, IDM_ZOOMIN, IDM_ADJUST, IDM_ZOOMTOGGLE, IDM_CROP, IDM_ROTL, IDM_ROTR, IDM_INFO, IDM_REVERT, IDM_ASPECT, IDM_CROPRESET };
    for (int id : dropOrder) {
        if (place() >= px(160)) break;
        std::erase_if(right, [id](const Btn& b) { return b.id == id; });
    }
    while (!right.empty() && !right.front().id) right.erase(right.begin());  // no separator at the start
    place();
    for (auto& b : right)
        if (b.id && barVisible) g_btns.push_back(b);
    if (!barVisible)
        for (auto& b : g_btns) b.rc = {};

    // Overlay buttons on the canvas.
    if (g_files.empty()) {
        std::wstring t = L"Open a picture";
        float w = textWidth(g_fText.Get(), t) + px(48);
        float cx = (g_rcCanvas.left + g_rcCanvas.right) / 2.f, cy = (g_rcCanvas.top + g_rcCanvas.bottom) / 2.f + px(28);
        Btn b{ IDM_OPEN, { (LONG)(cx - w / 2), (LONG)cy, (LONG)(cx + w / 2), (LONG)(cy + px(36)) }, 0xE8E5, t, L"Open (Ctrl+O)" };
        b.accent = true;
        g_btns.push_back(b);
    } else if (g_files.size() > 1 && !g_crop) {
        float s = px(44), cy = (g_rcCanvas.top + g_rcCanvas.bottom) / 2.f;
        Btn l{ IDM_PREV, { (LONG)(g_rcCanvas.left + px(12)), (LONG)(cy - s / 2), (LONG)(g_rcCanvas.left + px(12) + s), (LONG)(cy + s / 2) }, 0xE76B, L"", L"Previous (Left)" };
        Btn r{ IDM_NEXT, { (LONG)(g_rcCanvas.right - px(12) - s), (LONG)(cy - s / 2), (LONG)(g_rcCanvas.right - px(12)), (LONG)(cy + s / 2) }, 0xE76C, L"", L"Next (Right)" };
        l.overlay = r.overlay = true;
        g_btns.push_back(l);
        g_btns.push_back(r);
    }

    // Tooltips follow the buttons.
    if (g_tip) {
        int n = (int)SendMessageW(g_tip, TTM_GETTOOLCOUNT, 0, 0);
        for (int i = 0; i < n; i++) {
            TTTOOLINFOW ti{ sizeof ti };
            ti.hwnd = g_wnd;
            ti.uId = (UINT_PTR)(i + 1);
            SendMessageW(g_tip, TTM_DELTOOL, 0, (LPARAM)&ti);
        }
        for (size_t i = 0; i < g_btns.size(); i++) {
            TTTOOLINFOW ti{ sizeof ti };
            ti.uFlags = TTF_SUBCLASS;
            ti.hwnd = g_wnd;
            ti.uId = i + 1;
            ti.rect = g_btns[i].rc;
            ti.lpszText = (LPWSTR)g_btns[i].tip.c_str();
            SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }
    constrainView();
}

static void relayout() {
    layout();
    invalidate();
}

// ---- painting ------------------------------------------------------------------------------------
static void fill(const D2D1_RECT_F& r, UINT32 c, float a = 1) {
    g_br->SetColor(col(c, a));
    g_rt->FillRectangle(r, g_br.Get());
}
static void text(const std::wstring& t, IDWriteTextFormat* f, const D2D1_RECT_F& r, UINT32 c, float a = 1) {
    g_br->SetColor(col(c, a));
    g_rt->DrawTextW(t.c_str(), (UINT32)t.size(), f, r, g_br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void drawButton(const Btn& b, int i) {
    D2D1_RECT_F r = rf(b.rc);
    bool hot = i == g_hot && b.enabled, pressed = i == g_press && hot;
    auto rr = D2D1::RoundedRect(r, px(4), px(4));
    if (b.overlay) {
        g_br->SetColor(col(0x000000, hot ? 0.75f : 0.5f));
        g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F((r.left + r.right) / 2, (r.top + r.bottom) / 2), (r.right - r.left) / 2, (r.bottom - r.top) / 2), g_br.Get());
    } else if (b.accent) {
        g_br->SetColor(col(C_ACCENT, pressed ? 0.8f : hot ? 0.9f : 1));
        g_rt->FillRoundedRectangle(rr, g_br.Get());
    } else if (hot) {
        g_br->SetColor(col(pressed ? C_PRESS : C_HOVER));
        g_rt->FillRoundedRectangle(rr, g_br.Get());
    }
    UINT32 c = !b.enabled ? C_OFF : b.accent ? 0x000000 : C_TEXT;
    float gx = r.left;
    if (b.glyph) {
        wchar_t g[2] = { b.glyph, 0 };
        D2D1_RECT_F gr = b.text.empty() ? r : D2D1::RectF(r.left + px(10), r.top, r.left + px(34), r.bottom);
        if (b.mirror) {
            float cx = (gr.left + gr.right) / 2;
            g_rt->SetTransform(D2D1::Matrix3x2F::Scale(-1, 1, D2D1::Point2F(cx, 0)));
        }
        text(g, g_fIcon.Get(), gr, c);
        g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
        gx = gr.right;
    }
    if (!b.text.empty()) {
        float tw = textWidth(g_fText.Get(), b.text);
        float tx = b.glyph ? gx + px(2) : (r.left + r.right - tw) / 2;
        text(b.text, g_fText.Get(), D2D1::RectF(tx, r.top, r.right, r.bottom), c);
    }
}

static D2D1::Matrix3x2F imageMatrix(const Geo& g) {
    Affine a = orientAffine(g.E, g.CW, g.CH);
    return D2D1::Matrix3x2F::Translation((float)-g.cx0, (float)-g.cy0) * D2D1::Matrix3x2F((float)a.a, (float)a.b, (float)a.c, (float)a.d, (float)a.e, (float)a.f) *
           D2D1::Matrix3x2F::Scale((float)g_zoom, (float)g_zoom) * D2D1::Matrix3x2F::Translation((float)(g_rcView.left + g_ox), (float)(g_rcView.top + g_oy));
}
static std::wstring g_detailFailed;
static void checkDetail() {
    Slot* s = curSlot();
    Geo g = geo();
    if (!s || !s->bmp || !g.ok || s->full || s->info.animated || g_anim) return;
    if (g_zoom <= (double)s->bw / s->info.W * 1.05) return;  // the preview is sharp enough
    std::wstring path = curPath();
    if (_wcsicmp(path.c_str(), g_detailFailed.c_str()) == 0) return;
    double want = std::min(1.0, g_zoom);
    D2D1::Matrix3x2F m = imageMatrix(g);
    if (!m.Invert()) return;
    double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
    for (int i = 0; i < 4; i++) {
        D2D1_POINT_2F p = m.TransformPoint(D2D1::Point2F((float)(i & 1 ? g_rcCanvas.right : g_rcCanvas.left), (float)(i & 2 ? g_rcCanvas.bottom : g_rcCanvas.top)));
        minx = std::min(minx, (double)p.x), maxx = std::max(maxx, (double)p.x), miny = std::min(miny, (double)p.y), maxy = std::max(maxy, (double)p.y);
    }
    minx = std::max(minx, g.cx0), miny = std::max(miny, g.cy0), maxx = std::min(maxx, g.cx0 + g.CW), maxy = std::min(maxy, g.cy0 + g.CH);
    if (maxx <= minx || maxy <= miny) return;
    auto covers = [&](const Detail& d) {
        return _wcsicmp(d.path.c_str(), path.c_str()) == 0 && d.scale >= want * 0.98 && d.x0 <= minx + 1 && d.y0 <= miny + 1 && d.x1 >= maxx - 1 && d.y1 >= maxy - 1;
    };
    if ((g_detail.bmp && covers(g_detail)) || (g_detailBusy && covers(g_detailWant))) return;
    double mx = (maxx - minx) / 4, my = (maxy - miny) / 4;  // a margin, so small pans need no new decode
    int x0 = (int)std::floor(std::max(0.0, minx - mx)), y0 = (int)std::floor(std::max(0.0, miny - my));
    int x1 = (int)std::ceil(std::min(g.W, maxx + mx)), y1 = (int)std::ceil(std::min(g.H, maxy + my));
    g_detailWant = { path, nullptr, (double)x0, (double)y0, (double)x1, (double)y1, want };
    g_detailBusy = true;
    {
        std::lock_guard<std::mutex> l(g_m);
        std::erase_if(g_jobs, [](const Job& j) { return j.detail; });
        g_jobs.push_front(Job{ path, 0, 0, true, x0, y0, x1 - x0, y1 - y0, want });
    }
    g_cv.notify_one();
}

static D2D1_RECT_F imageRectOnScreen(const Geo& g) {
    float l = (float)(g_rcView.left + g_ox), t = (float)(g_rcView.top + g_oy);
    return D2D1::RectF(l, t, l + (float)(g.OW * g_zoom), t + (float)(g.OH * g_zoom));
}
static D2D1_RECT_F cropOnScreen() {
    float l = (float)(g_rcView.left + g_ox), t = (float)(g_rcView.top + g_oy), z = (float)g_zoom;
    return D2D1::RectF(l + (float)g_cropRect.l * z, t + (float)g_cropRect.t * z, l + (float)g_cropRect.r * z, t + (float)g_cropRect.b * z);
}

static void drawCanvas() {
    fill(rf(g_rcCanvas), C_CANVAS);
    if (g_files.empty()) {
        float cy = (g_rcCanvas.top + g_rcCanvas.bottom) / 2.f;
        text(L"Bildvy", g_fBig.Get(), D2D1::RectF((float)g_rcCanvas.left, cy - px(64), (float)g_rcCanvas.right, cy - px(28)), C_TEXT);
        text(L"Drag a picture here, or open one to browse its folder.", g_fCenter.Get(),
             D2D1::RectF((float)g_rcCanvas.left, cy - px(24), (float)g_rcCanvas.right, cy + px(10)), C_DIM);
        return;
    }
    Slot* s = curSlot();
    if (!s || !s->done) return;  // still decoding: keep the canvas calm
    if (!s->err.empty() && !s->bmp) {
        float cy = (g_rcCanvas.top + g_rcCanvas.bottom) / 2.f;
        text(std::wstring(1, (wchar_t)0xE783), g_fIcon.Get(), D2D1::RectF((float)g_rcCanvas.left, cy - px(70), (float)g_rcCanvas.right, cy - px(40)), C_DIM);
        text(s->err, g_fCenter.Get(), D2D1::RectF((float)g_rcCanvas.left + px(40), cy - px(36), (float)g_rcCanvas.right - px(40), cy + px(60)), C_TEXT);
        return;
    }
    Geo g = geo();
    if (!g.ok) return;
    g_rt->PushAxisAlignedClip(rf(g_rcCanvas), D2D1_ANTIALIAS_MODE_ALIASED);
    D2D1_RECT_F onScreen = imageRectOnScreen(g);
    if (s->info.alpha) g_rt->FillRectangle(onScreen, g_checker.Get());

    // Draws bitmap pixels src through m (bitmap pixels -> screen), with the colour adjustment.
    auto layer = [&](ID2D1Bitmap1* b, ID2D1Effect* fx, const D2D1_RECT_F& src, const D2D1::Matrix3x2F& m, double scale) {
        g_dc->SetTransform(m);
        bool oneToOne = std::fabs(scale - 1) < 0.01;  // e.g. a preview decoded at exactly this size
        auto mode = scale >= 4 || oneToOne ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
        D2D1_POINT_2F at = D2D1::Point2F(src.left, src.top);
        if (g_edit.adjusted() && fx) {
            float cm[5][4];
            adjustMatrix(g_edit.bright, g_edit.contrast, g_edit.sat, cm);
            D2D1_MATRIX_5X4_F mm;
            memcpy(&mm, cm, sizeof cm);
            fx->SetInput(0, b);
            fx->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, mm);
            fx->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
            g_dc->DrawImage(fx, &at, &src, mode);
        } else {
            g_dc->DrawImage(b, &at, &src, mode);
        }
        g_dc->SetTransform(D2D1::Matrix3x2F::Identity());
    };
    ID2D1Bitmap1* bmp = g_animBmp ? g_animBmp.Get() : s->bmp.Get();
    D2D1_SIZE_U bs = bmp->GetPixelSize();
    double sx = g.W / bs.width, sy = g.H / bs.height;  // bitmap pixels -> stored pixels
    D2D1_RECT_F src = D2D1::RectF((float)(g.cx0 / sx), (float)(g.cy0 / sy), (float)((g.cx0 + g.CW) / sx), (float)((g.cy0 + g.CH) / sy));
    D2D1::Matrix3x2F toScreen = imageMatrix(g);

    bool detail = g_detail.bmp && !g_animBmp && _wcsicmp(g_detail.path.c_str(), curPath().c_str()) == 0;
    double dx0 = std::max(g_detail.x0, g.cx0), dy0 = std::max(g_detail.y0, g.cy0);
    double dx1 = std::min(g_detail.x1, g.cx0 + g.CW), dy1 = std::min(g_detail.y1, g.cy0 + g.CH);
    detail = detail && dx1 > dx0 && dy1 > dy0;
    D2D1_RECT_F dScreen{};
    if (detail) {
        D2D1_POINT_2F a = toScreen.TransformPoint(D2D1::Point2F((float)dx0, (float)dy0)), b = toScreen.TransformPoint(D2D1::Point2F((float)dx1, (float)dy1));
        dScreen = D2D1::RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
    }
    auto base = [&] { layer(bmp, g_fx.Get(), src, D2D1::Matrix3x2F::Scale((float)sx, (float)sy) * toScreen, g_zoom * sx); };
    if (detail && s->info.alpha) {  // translucent pixels must not be blended twice: draw the preview only around the detail
        D2D1_RECT_F c = rf(g_rcCanvas);
        D2D1_RECT_F strips[4] = { { c.left, c.top, c.right, dScreen.top }, { c.left, dScreen.bottom, c.right, c.bottom },
                                  { c.left, dScreen.top, dScreen.left, dScreen.bottom }, { dScreen.right, dScreen.top, c.right, dScreen.bottom } };
        for (auto& r : strips)
            if (r.right > r.left && r.bottom > r.top) {
                g_rt->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
                base();
                g_rt->PopAxisAlignedClip();
            }
    } else {
        base();
    }
    if (detail) {
        double ds = g_detail.scale;
        D2D1_RECT_F dsrc = D2D1::RectF((float)((dx0 - g_detail.x0) * ds), (float)((dy0 - g_detail.y0) * ds), (float)((dx1 - g_detail.x0) * ds),
                                       (float)((dy1 - g_detail.y0) * ds));
        layer(g_detail.bmp.Get(), g_fx2.Get(), dsrc,
              D2D1::Matrix3x2F::Scale((float)(1 / ds), (float)(1 / ds)) * D2D1::Matrix3x2F::Translation((float)g_detail.x0, (float)g_detail.y0) * toScreen,
              g_zoom / ds);
    }

    if (g_crop) {
        D2D1_RECT_F c = cropOnScreen();
        g_br->SetColor(col(0x000000, 0.6f));
        g_rt->FillRectangle(D2D1::RectF(onScreen.left, onScreen.top, onScreen.right, c.top), g_br.Get());
        g_rt->FillRectangle(D2D1::RectF(onScreen.left, c.bottom, onScreen.right, onScreen.bottom), g_br.Get());
        g_rt->FillRectangle(D2D1::RectF(onScreen.left, c.top, c.left, c.bottom), g_br.Get());
        g_rt->FillRectangle(D2D1::RectF(c.right, c.top, onScreen.right, c.bottom), g_br.Get());
        g_br->SetColor(col(0xFFFFFF, 0.35f));
        for (int k = 1; k <= 2; k++) {
            float x = c.left + (c.right - c.left) * k / 3, y = c.top + (c.bottom - c.top) * k / 3;
            g_rt->DrawLine(D2D1::Point2F(x, c.top), D2D1::Point2F(x, c.bottom), g_br.Get(), 1);
            g_rt->DrawLine(D2D1::Point2F(c.left, y), D2D1::Point2F(c.right, y), g_br.Get(), 1);
        }
        g_br->SetColor(col(0xFFFFFF));
        g_rt->DrawRectangle(c, g_br.Get(), px(1.5f));
        float h = px(5);
        float xs[3] = { c.left, (c.left + c.right) / 2, c.right }, ys[3] = { c.top, (c.top + c.bottom) / 2, c.bottom };
        for (int yi = 0; yi < 3; yi++)
            for (int xi = 0; xi < 3; xi++)
                if (xi != 1 || yi != 1) g_rt->FillRectangle(D2D1::RectF(xs[xi] - h, ys[yi] - h, xs[xi] + h, ys[yi] + h), g_br.Get());
        wchar_t b[64];
        double fx = g_cropRect.r - g_cropRect.l, fy = g_cropRect.b - g_cropRect.t;
        swprintf(b, 64, L"%d \x00D7 %d", (int)std::lround(fx), (int)std::lround(fy));
        text(b, g_fSmall.Get(), D2D1::RectF(c.left, c.bottom + px(4), c.left + px(200), c.bottom + px(22)), C_TEXT);
    }
    g_rt->PopAxisAlignedClip();
}

static void drawStrip() {
    if (g_rcStrip.bottom <= g_rcStrip.top) return;
    fill(rf(g_rcStrip), C_PANEL);
    fill(D2D1::RectF((float)g_rcStrip.left, (float)g_rcStrip.top, (float)g_rcStrip.right, g_rcStrip.top + px(1)), C_LINE);
    float t = px(64), gap = px(6), cx = (g_rcStrip.left + g_rcStrip.right) / 2.f, y = g_rcStrip.top + (g_rcStrip.bottom - g_rcStrip.top - t) / 2.f;
    int n = (int)g_files.size();
    int span = (int)((g_rcStrip.right - g_rcStrip.left) / (t + gap)) / 2 + 2;
    for (int i = std::max(0, g_cur - span); i <= std::min(n - 1, g_cur + span); i++) {
        float x = cx + (i - g_cur) * (t + gap) - t / 2;
        D2D1_RECT_F r = D2D1::RectF(x, y, x + t, y + t);
        std::wstring p = pathAt(i);
        requestThumb(p);
        Thumb& th = g_thumbs[lowerKey(p)];
        if (th.bmp) {
            D2D1_SIZE_F sz = th.bmp->GetSize();
            float side = std::min(sz.width, sz.height);
            D2D1_RECT_F src = D2D1::RectF((sz.width - side) / 2, (sz.height - side) / 2, (sz.width + side) / 2, (sz.height + side) / 2);
            g_dc->DrawBitmap(th.bmp.Get(), r, 1, D2D1_INTERPOLATION_MODE_LINEAR, &src);  // already decoded near this size

        } else {
            fill(r, 0x2A2A2A);
        }
        if (i == g_cur) {
            g_br->SetColor(col(C_ACCENT));
            g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - px(2), r.top - px(2), r.right + px(2), r.bottom + px(2)), px(5), px(5)),
                                       g_br.Get(), px(2));
        }
    }
}

static void drawInfo() {
    if (g_rcInfo.right <= g_rcInfo.left) return;
    fill(rf(g_rcInfo), C_PANEL);
    fill(D2D1::RectF((float)g_rcInfo.left, (float)g_rcInfo.top, g_rcInfo.left + px(1), (float)g_rcInfo.bottom), C_LINE);
    g_rt->PushAxisAlignedClip(rf(g_rcInfo), D2D1_ANTIALIAS_MODE_ALIASED);
    float x = g_rcInfo.left + px(20), w = g_rcInfo.right - x - px(16), y0 = g_rcInfo.top + px(16) - g_infoScroll, y = y0;
    g_fBig->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    text(L"Information", g_fBig.Get(), D2D1::RectF(x, y, x + w, y + px(30)), C_TEXT);
    g_fBig->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    y += px(44);
    for (auto& r : g_infoRows) {
        text(r.label, g_fSmall.Get(), D2D1::RectF(x, y, x + w, y + px(18)), C_DIM);
        y += px(18);
        ComPtr<IDWriteTextLayout> l;
        g_dw->CreateTextLayout(r.value.c_str(), (UINT32)r.value.size(), g_fText.Get(), w, 1000, &l);
        if (!l) continue;
        l->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        DWRITE_TEXT_METRICS m{};
        l->GetMetrics(&m);
        g_br->SetColor(col(C_TEXT));
        g_rt->DrawTextLayout(D2D1::Point2F(x, y), l.Get(), g_br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        y += m.height + px(14);
    }
    g_infoContentH = y - y0 + px(16);
    g_rt->PopAxisAlignedClip();
}

static void drawBar() {
    if (g_rcBar.bottom <= g_rcBar.top) return;
    fill(rf(g_rcBar), C_BAR, g_fullscreen ? 0.92f : 1);
    float left = px(16), right = g_btns.empty() ? g_rcBar.right - px(16) : (float)g_rcBar.right;
    for (auto& b : g_btns)
        if (!b.overlay && b.id != IDM_OPEN) right = std::min(right, (float)b.rc.left - px(12));
    std::wstring title, sub;
    if (g_crop) title = L"Crop";
    else if (g_cur >= 0) {
        title = g_files[g_cur].name + (dirty() ? L" \x2022" : L"");
        wchar_t b[48];
        swprintf(b, 48, L"%d / %d", g_cur + 1, (int)g_files.size());
        sub = b;
        Slot* s = curSlot();
        if (s && s->bmp) {
            Geo g = geo();
            int w = g_edit.rw ? g_edit.rw : (int)g.OW, h = g_edit.rw ? g_edit.rh : (int)g.OH;
            swprintf(b, 48, L"   %d \x00D7 %d", w, h);
            sub += b;
        }
    } else title = L"Bildvy";
    float sw = sub.empty() ? 0 : textWidth(g_fSmall.Get(), sub) + px(16);
    float tw = std::min(textWidth(g_fTitle.Get(), title), std::max(0.f, right - left - sw));
    text(title, g_fTitle.Get(), D2D1::RectF(left, 0, left + tw, (float)g_rcBar.bottom), C_TEXT);
    if (!sub.empty() && left + tw + sw <= right) text(sub, g_fSmall.Get(), D2D1::RectF(left + tw + px(16), 0, right, (float)g_rcBar.bottom), C_DIM);
    for (size_t i = 0; i < g_btns.size(); i++)
        if (!g_btns[i].overlay && g_btns[i].id != IDM_OPEN) drawButton(g_btns[i], (int)i);
}

static void paint() {
    createTarget();
    if (!g_rt) return;
    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(col(C_CANVAS));
    drawCanvas();
    for (size_t i = 0; i < g_btns.size(); i++) {
        const Btn& b = g_btns[i];
        if (b.id == IDM_OPEN) drawButton(b, (int)i);
        if (b.overlay && ((b.id == IDM_PREV && g_navHover < 0) || (b.id == IDM_NEXT && g_navHover > 0))) drawButton(b, (int)i);
    }
    drawStrip();
    drawInfo();
    drawBar();
    if (!g_toast.empty()) {
        float w = std::min(textWidth(g_fText.Get(), g_toast) + px(32), (float)(g_rcCanvas.right - g_rcCanvas.left) - px(20));
        float cx = (g_rcCanvas.left + g_rcCanvas.right) / 2.f, y = g_rcCanvas.bottom - px(64);
        g_br->SetColor(col(0x2C2C2C, 0.96f));
        D2D1_RECT_F r = D2D1::RectF(cx - w / 2, y, cx + w / 2, y + px(40));
        g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, px(6), px(6)), g_br.Get());
        g_fText->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        text(g_toast, g_fText.Get(), r, C_TEXT);
        g_fText->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    HRESULT hr = g_rt->EndDraw();
    if (g_trim && SUCCEEDED(hr)) {
        g_trim = false;
        ComPtr<ID2D1Device> dev;
        g_dc->GetDevice(&dev);
        if (dev) dev->ClearResources(0);
    }
    if (hr == D2DERR_RECREATE_TARGET) {
        discardDevice();
        invalidate();
    } else if (!g_benchDone && curSlot() && curSlot()->bmp) {
        g_benchDone = true;
        FILETIME c, e, k, u, now;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        GetSystemTimeAsFileTime(&now);
        ULONGLONG ms = ((((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime) - (((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime)) / 10000;
        SetPropW(g_wnd, L"BildvyFirstImageMs", (HANDLE)(ULONG_PTR)(ms + 1));  // read by the test script
    }
}

// ---- title, info, animation -------------------------------------------------------------------------
static void updateTitle() {
    std::wstring t = g_cur >= 0 ? g_files[g_cur].name + (dirty() ? L" \x2022" : L"") + L" - Bildvy" : L"Bildvy";
    SetWindowTextW(g_wnd, t.c_str());
}
static void loadInfo() {
    KillTimer(g_wnd, TIMER_INFO);
    Slot* s = curSlot();
    if (!g_info || !s || !s->done) return;
    if (g_infoFor == curPath() && !g_infoRows.empty()) return;
    g_infoFor = curPath();
    g_infoScroll = 0;
    if (s->bmp) g_infoRows = readInfo(g_infoFor, s->info);
    else g_infoRows = { { L"File name", g_files[g_cur].name }, { L"Problem", s->err } };
    invalidate();
}
static void scheduleInfo() {
    if (g_info) SetTimer(g_wnd, TIMER_INFO, 120, nullptr);  // settle first when flicking through
}

static void stopAnim() {
    KillTimer(g_wnd, TIMER_ANIM);
    delete g_anim;
    g_anim = nullptr;
    g_animBmp.Reset();
}
static void tickAnim() {
    if (!g_anim) return;
    int d = g_anim->step(g_wic.Get());
    if (d < 0) {
        stopAnim();
        return;
    }
    const GifCanvas& c = g_anim->canvas;
    if (!g_animBmp) {
        Pixels p;
        p.w = c.w, p.h = c.h;
        p.px.assign((const uint8_t*)c.px.data(), (const uint8_t*)c.px.data() + c.px.size() * 4);
        g_animBmp = upload(p);
    } else {
        g_animBmp->CopyFromMemory(nullptr, c.px.data(), c.w * 4);
    }
    invalidate();
    SetTimer(g_wnd, TIMER_ANIM, std::max(d, 20), nullptr);
}
static void startAnim() {
    Slot* s = curSlot();
    if (g_anim || !s || !s->bmp || !s->info.animated) return;
    std::vector<uint8_t> bytes;
    if (!readFile(curPath(), bytes)) return;
    g_anim = new GifAnim;
    if (!g_anim->open(g_wic.Get(), std::move(bytes))) {
        stopAnim();
        return;
    }
    tickAnim();
}

// Task dialogs open over Bildvy's window (by default Windows centres them on the monitor).
static int taskDialog(const std::wstring& head, const std::wstring& body, PCWSTR icon, const TASKDIALOG_BUTTON* btns, UINT n,
                      TASKDIALOG_COMMON_BUTTON_FLAGS common, int def) {
    TASKDIALOGCONFIG tc{ sizeof tc };
    tc.hwndParent = g_wnd;
    tc.hInstance = g_inst;
    tc.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    tc.pszWindowTitle = L"Bildvy";
    tc.pszMainIcon = icon;
    tc.pszMainInstruction = head.c_str();
    tc.pszContent = body.c_str();
    tc.pButtons = btns;
    tc.cButtons = n;
    tc.dwCommonButtons = common;
    tc.nDefaultButton = def;
    int r = 0;
    TaskDialogIndirect(&tc, &r, nullptr, nullptr);
    return r;
}

// ---- navigation ------------------------------------------------------------------------------------
static bool saveCurrent();
static bool confirmLeave() {
    if (!dirty()) return true;
    TASKDIALOG_BUTTON btns[] = { { 100, L"Save" }, { 101, L"Don't save" } };
    int r = taskDialog(L"Save changes to " + g_files[g_cur].name + L"?", L"Your edits are kept in Bildvy until you save them.", nullptr, btns, 2,
                       TDCBF_CANCEL_BUTTON, 100);
    if (r == 100) return saveCurrent();
    if (r == 101) {
        g_edit = {};
        return true;
    }
    return false;
}

static void show(int idx) {
    int n = (int)g_files.size();
    if (!n) return;
    idx = ((idx % n) + n) % n;
    stopAnim();
    if (g_cur >= 0 && g_cur < n && idx != g_cur) {  // don't keep a huge full-resolution copy of the old picture
        Slot* old = slotOf(curPath());
        if (old && (double)old->bw * old->bh > 2 * viewW() * viewH()) {
            g_slots.erase(lowerKey(curPath()));
            g_trim = true;  // Direct2D holds on to what it drew last; clear its caches after the next frame
        }
    }
    if (g_detail.bmp) g_trim = true;  // let Direct2D drop the big bitmap's memory after the next frame
    g_detail = {};
    g_detailBusy = false;
    g_cur = idx;
    g_edit = {};
    g_undo.clear();
    g_redo.clear();
    g_crop = false;
    g_fit = true;
    dropQueued();
    enqueue(curPath(), true);
    prefetch();
    evict();
    if (Slot* s = curSlot(); s && s->bmp) fitView(), checkDetail();  // a prefetched preview may be smaller than this window
    startAnim();
    updateTitle();
    g_infoRows.clear();
    scheduleInfo();
    relayout();
}
static void go(int delta) {
    if (g_files.size() < 2 || !confirmLeave()) return;
    show(g_cur + delta);
}

static void listFolderAsync(const std::wstring& dir, const std::wstring& select, const std::wstring& recent = L"") {
    UINT gen = ++g_listGen;
    int sort = g_sort;
    std::thread([=] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const Codecs& c = codecs();
        auto* d = new ListDone{ gen, dir, select };
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(joinPath(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                bool hidden = (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
                if ((hidden && _wcsicmp(fd.cFileName, select.c_str()) != 0) || !hasExtension(fd.cFileName, c.exts)) continue;
                FileEntry e;
                e.name = fd.cFileName;
                e.mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
                e.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                d->files.push_back(std::move(e));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        sortFiles(d->files, sort);
        if (!PostMessageW(g_wnd, WM_APP_LIST, 0, (LPARAM)d)) delete d;
        if (!recent.empty()) SHAddToRecentDocs(SHARD_PATHW, recent.c_str());  // slow shell call, kept off the UI thread
        CoUninitialize();
    }).detach();
}

static void openPath(std::wstring path) {
    wchar_t full[MAX_PATH * 4];
    if (GetFullPathNameW(path.c_str(), MAX_PATH * 4, full, nullptr)) path = full;
    DWORD a = GetFileAttributesW(path.c_str());
    stopAnim();
    g_slots.clear();
    g_infoRows.clear();
    g_edit = {};
    g_undo.clear(), g_redo.clear(), g_trash.clear();
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
        g_dir = path;
        g_files.clear();
        g_cur = -1;
        listFolderAsync(path, L"");
        relayout();
        return;
    }
    size_t slash = path.find_last_of(L"\\/");
    g_dir = path.substr(0, slash);
    if (g_dir.size() == 2) g_dir += L"\\";
    g_files = { FileEntry{ path.substr(slash + 1) } };
    g_cur = -1;
    show(0);
    listFolderAsync(g_dir, g_files[0].name, path);
}

// ---- edits --------------------------------------------------------------------------------------------
static void setEdit(const Edit& e) {
    if (e == g_edit) return;
    g_undo.push_back(g_edit);
    g_redo.clear();
    g_edit = e;
    g_fit = true;
    updateTitle();
    relayout();
    checkDetail();
}
static void rotateBy(Orient t) {
    Edit e = g_edit;
    e.user = orientThen(e.user, t);
    if (orientSwaps(t)) std::swap(e.rw, e.rh);
    setEdit(e);
}

static bool saveTo(const std::wstring& dst) {
    std::wstring src = curPath();
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    std::wstring err = saveImage(src, dst, g_edit);
    SetCursor(old);
    if (!err.empty()) {
        taskDialog(L"The picture wasn't saved.", err, TD_ERROR_ICON, nullptr, 0, TDCBF_OK_BUTTON, IDOK);
        return false;
    }
    return true;
}
static bool saveAs();
static bool saveCurrent() {
    if (!dirty()) return true;
    if (!canEncode(curPath())) return saveAs();
    if (!saveTo(curPath())) return false;
    std::wstring p = curPath();
    stopAnim();
    g_slots.erase(lowerKey(p));
    g_thumbs.erase(lowerKey(p));
    g_edit = {};
    g_undo.clear(), g_redo.clear();
    show(g_cur);
    showToast(L"Saved");
    return true;
}
static bool saveAs() {
    if (g_cur < 0) return false;
    ComPtr<IFileSaveDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    COMDLG_FILTERSPEC types[] = { { L"JPEG", L"*.jpg;*.jpeg" }, { L"PNG", L"*.png" }, { L"BMP", L"*.bmp" }, { L"TIFF", L"*.tif;*.tiff" }, { L"GIF", L"*.gif" } };
    const wchar_t* exts[] = { L"jpg", L"png", L"bmp", L"tif", L"gif" };
    d->SetFileTypes(5, types);
    std::wstring name = g_files[g_cur].name, ext = PathFindExtensionW(name.c_str());
    ext = lowerKey(ext);
    UINT idx = ext == L".png" ? 2 : ext == L".bmp" ? 3 : (ext == L".tif" || ext == L".tiff") ? 4 : ext == L".gif" ? 5 : 1;
    Slot* s = curSlot();
    if (idx == 1 && s && s->info.alpha && ext != L".jpg" && ext != L".jpeg") idx = 2;  // keep transparency by default
    d->SetFileTypeIndex(idx);
    d->SetDefaultExtension(exts[idx - 1]);
    std::wstring stem = name.substr(0, name.size() - ext.size());
    d->SetFileName(stem.c_str());
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(g_dir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) d->SetFolder(folder.Get());
    if (d->Show(g_wnd) != S_OK) return false;
    ComPtr<IShellItem> it;
    PWSTR out = nullptr;
    if (FAILED(d->GetResult(&it)) || FAILED(it->GetDisplayName(SIGDN_FILESYSPATH, &out))) return false;
    std::wstring dst = out;
    CoTaskMemFree(out);
    if (!saveTo(dst)) return false;
    g_edit = {};
    g_undo.clear(), g_redo.clear();
    openPath(dst);  // show what was written
    showToast(L"Saved as " + dst.substr(dst.find_last_of(L'\\') + 1));
    return true;
}

// ---- delete with undo ------------------------------------------------------------------------------------
class DeleteSink : public IFileOperationProgressSink {
    LONG m_ref = 1;

public:
    ComPtr<IShellItem> recycled;
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) {
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&m_ref); }
    IFACEMETHODIMP_(ULONG) Release() {
        LONG r = InterlockedDecrement(&m_ref);
        if (!r) delete this;
        return r;
    }
    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT hr, IShellItem* newly) {
        if (SUCCEEDED(hr) && newly) recycled = newly;
        return S_OK;
    }
    IFACEMETHODIMP StartOperations() { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) { return S_OK; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) { return S_OK; }
    IFACEMETHODIMP PreDeleteItem(DWORD, IShellItem*) { return S_OK; }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) { return S_OK; }
    IFACEMETHODIMP UpdateProgress(UINT, UINT) { return S_OK; }
    IFACEMETHODIMP ResetTimer() { return S_OK; }
    IFACEMETHODIMP PauseTimer() { return S_OK; }
    IFACEMETHODIMP ResumeTimer() { return S_OK; }
};

static void deleteCurrent() {
    if (g_cur < 0) return;
    std::wstring p = curPath();
    ComPtr<IFileOperation> op;
    ComPtr<IShellItem> item;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) ||
        FAILED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&item))))
        return;
    stopAnim();
    g_slots.erase(lowerKey(p));  // nothing of ours may hold the file
    op->SetOwnerWindow(g_wnd);
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE);
    auto* sink = new DeleteSink;
    DWORD cookie = 0;
    op->Advise(sink, &cookie);
    HRESULT hr = op->DeleteItem(item.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    op->Unadvise(cookie);
    ComPtr<IShellItem> recycled = sink->recycled;
    sink->Release();
    if (FAILED(hr) || aborted || GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
        showToast(L"The picture wasn't deleted.");
        enqueue(p, true);
        return;
    }
    g_trash.push_back({ recycled, p });
    g_files.erase(g_files.begin() + g_cur);
    g_edit = {};
    if (g_files.empty()) {
        g_cur = -1;
        updateTitle();
        relayout();
    } else {
        int next = std::min(g_cur, (int)g_files.size() - 1);
        g_cur = -1;
        show(next);
    }
    showToast(recycled ? L"Moved to the Recycle Bin. Press Ctrl+Z to undo." : L"Deleted.");
}

static void undoDelete() {
    if (g_trash.empty()) return;
    Trashed t = g_trash.back();
    g_trash.pop_back();
    bool ok = false;
    // The delete reports the raw $R file; "Restore" lives on the matching Recycle Bin entry.
    PWSTR raw = nullptr;
    std::wstring rawPath;
    if (t.item && SUCCEEDED(t.item->GetDisplayName(SIGDN_FILESYSPATH, &raw))) rawPath = raw, CoTaskMemFree(raw);
    ComPtr<IShellItem> bin, entry;
    ComPtr<IEnumShellItems> en;
    if (!rawPath.empty() && SUCCEEDED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin))) &&
        SUCCEEDED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&en)))) {
        ComPtr<IShellItem> it;
        while (!entry && en->Next(1, &it, nullptr) == S_OK) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                if (_wcsicmp(p, rawPath.c_str()) == 0) entry = it;
                CoTaskMemFree(p);
            }
            it.Reset();
        }
    }
    if (entry) {
        ComPtr<IContextMenu> cm;
        if (SUCCEEDED(entry->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&cm)))) {
            HMENU m = CreatePopupMenu();
            cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL);
            CMINVOKECOMMANDINFO ci{ sizeof ci };
            ci.fMask = CMIC_MASK_FLAG_NO_UI;
            ci.hwnd = g_wnd;
            ci.lpVerb = "undelete";
            ok = SUCCEEDED(cm->InvokeCommand(&ci));
            DestroyMenu(m);
        }
    }
    if (!ok || GetFileAttributesW(t.path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        showToast(L"The picture couldn't be restored. Look for it in the Recycle Bin.");
        return;
    }
    openPath(t.path);
    showToast(L"Restored " + t.path.substr(t.path.find_last_of(L'\\') + 1));
}

// ---- dialogs -------------------------------------------------------------------------------------------
static INT_PTR CALLBACK resizeProc(HWND d, UINT m, WPARAM w, LPARAM) {
    static int ow, oh;
    static bool busy;
    switch (m) {
    case WM_INITDIALOG: {
        Geo g = geo();
        ow = (int)g.OW, oh = (int)g.OH;
        SetDlgItemInt(d, IDC_WIDTH, g_edit.rw ? g_edit.rw : ow, FALSE);
        SetDlgItemInt(d, IDC_HEIGHT, g_edit.rw ? g_edit.rh : oh, FALSE);
        CheckDlgButton(d, IDC_KEEP, BST_CHECKED);
        wchar_t b[96];
        swprintf(b, 96, L"Current size: %d \x00D7 %d pixels", ow, oh);
        SetDlgItemTextW(d, IDC_SIZEINFO, b);
        return TRUE;
    }
    case WM_COMMAND:
        if ((LOWORD(w) == IDC_WIDTH || LOWORD(w) == IDC_HEIGHT) && HIWORD(w) == EN_CHANGE && !busy && IsDlgButtonChecked(d, IDC_KEEP)) {
            busy = true;
            BOOL ok;
            int v = (int)GetDlgItemInt(d, LOWORD(w), &ok, FALSE);
            if (ok && v > 0) {
                if (LOWORD(w) == IDC_WIDTH) SetDlgItemInt(d, IDC_HEIGHT, std::max(1, (int)std::lround((double)v * oh / ow)), FALSE);
                else SetDlgItemInt(d, IDC_WIDTH, std::max(1, (int)std::lround((double)v * ow / oh)), FALSE);
            }
            busy = false;
        } else if (LOWORD(w) == IDOK) {
            BOOL a, b;
            int nw = (int)GetDlgItemInt(d, IDC_WIDTH, &a, FALSE), nh = (int)GetDlgItemInt(d, IDC_HEIGHT, &b, FALSE);
            if (!a || !b || nw < 1 || nh < 1 || nw > 65535 || nh > 65535) {
                MessageBeep(MB_ICONWARNING);
                return TRUE;
            }
            Edit e = g_edit;
            e.rw = nw == ow && nh == oh ? 0 : nw;
            e.rh = e.rw ? nh : 0;
            EndDialog(d, IDOK);
            setEdit(e);
        } else if (LOWORD(w) == IDCANCEL) EndDialog(d, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

static Edit g_adjustStart;
static INT_PTR CALLBACK adjustProc(HWND d, UINT m, WPARAM w, LPARAM) {
    const int ids[3] = { IDC_BRIGHT, IDC_CONTRAST, IDC_SAT }, vals[3] = { IDC_BRIGHTV, IDC_CONTRASTV, IDC_SATV };
    auto sync = [&](bool fromEdit) {
        int* v[3] = { &g_edit.bright, &g_edit.contrast, &g_edit.sat };
        for (int i = 0; i < 3; i++) {
            if (fromEdit) SendDlgItemMessageW(d, ids[i], TBM_SETPOS, TRUE, *v[i]);
            else *v[i] = (int)SendDlgItemMessageW(d, ids[i], TBM_GETPOS, 0, 0);
            SetDlgItemInt(d, vals[i], (UINT)*v[i], TRUE);
        }
        invalidate();
        UpdateWindow(g_wnd);
    };
    switch (m) {
    case WM_INITDIALOG:
        g_adjustStart = g_edit;
        for (int id : ids) {
            SendDlgItemMessageW(d, id, TBM_SETRANGE, TRUE, MAKELPARAM(-100, 100));
            SendDlgItemMessageW(d, id, TBM_SETPAGESIZE, 0, 10);
        }
        sync(true);
        return TRUE;
    case WM_HSCROLL:
        sync(false);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(w) == IDC_RESET) {
            g_edit.bright = g_edit.contrast = g_edit.sat = 0;
            sync(true);
        } else if (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL) {
            Edit chosen = g_edit;
            g_edit = g_adjustStart;
            EndDialog(d, LOWORD(w));
            if (LOWORD(w) == IDOK) setEdit(chosen);
            else invalidate();
        }
        return TRUE;
    }
    return FALSE;
}

// ---- crop -------------------------------------------------------------------------------------------------
static const double kAspects[] = { 0, -1, 1, 4.0 / 3, 3.0 / 4, 3.0 / 2, 2.0 / 3, 16.0 / 9, 9.0 / 16 };
static void setAspect(int id) {
    Geo g = geo();
    g_aspectId = id;
    double a = kAspects[id - IDM_ASPECT0];
    g_cropAspect = a < 0 ? g.OW / g.OH : a;
    g_cropRect = cropFitAspect(g.OW, g.OH, g_cropAspect);
    invalidate();
}
static void beginCrop() {
    Geo g = geo();
    if (!g.ok || g_crop) return;
    g_crop = true;
    g_cropAspect = 0;
    g_aspectId = IDM_ASPECT0;
    g_cropRect = { 0, 0, g.OW, g.OH };
    g_fit = true;
    relayout();
}
static void endCrop(bool apply) {
    if (!g_crop) return;
    g_crop = false;
    Geo g = geo();
    if (apply && g.ok && (g_cropRect.l > 0.5 || g_cropRect.t > 0.5 || g_cropRect.r < g.OW - 0.5 || g_cropRect.b < g.OH - 0.5)) {
        Affine inv = affineInverse(orientAffine(g.E, g.CW, g.CH));
        double x0, y0, x1, y1;
        affineApply(inv, g_cropRect.l, g_cropRect.t, x0, y0);
        affineApply(inv, g_cropRect.r, g_cropRect.b, x1, y1);
        Edit e = g_edit;
        e.crop = true;
        e.cx0 = (int)std::lround(g.cx0 + std::min(x0, x1));
        e.cy0 = (int)std::lround(g.cy0 + std::min(y0, y1));
        e.cx1 = (int)std::lround(g.cx0 + std::max(x0, x1));
        e.cy1 = (int)std::lround(g.cy0 + std::max(y0, y1));
        e.cx1 = std::max(e.cx1, e.cx0 + 1), e.cy1 = std::max(e.cy1, e.cy0 + 1);
        e.rw = e.rh = 0;
        g_fit = true;
        setEdit(e);
        return;
    }
    g_fit = true;
    relayout();
}
static int cropHandleAt(POINT p) {
    D2D1_RECT_F c = cropOnScreen();
    float tol = px(10);
    bool nl = std::fabs(p.x - c.left) <= tol, nr = std::fabs(p.x - c.right) <= tol, nt = std::fabs(p.y - c.top) <= tol, nb = std::fabs(p.y - c.bottom) <= tol;
    bool inx = p.x > c.left - tol && p.x < c.right + tol, iny = p.y > c.top - tol && p.y < c.bottom + tol;
    if (nl && nt) return 1;
    if (nr && nt) return 3;
    if (nr && nb) return 5;
    if (nl && nb) return 7;
    if (nt && inx) return 2;
    if (nb && inx) return 6;
    if (nl && iny) return 8;
    if (nr && iny) return 4;
    if (p.x > c.left && p.x < c.right && p.y > c.top && p.y < c.bottom) return 0;
    return -1;
}

// ---- zoom --------------------------------------------------------------------------------------------------
static void zoomTo(double nz, double px_, double py_) {
    Geo g = geo();
    if (!g.ok) return;
    double fz = fitZoom(g.OW, g.OH, viewW(), viewH(), false);
    nz = std::clamp(nz, std::min(fz, 0.05), 32.0);
    if (nz <= fz * 1.0001 && g_zoom > nz) {  // zooming out past "fit" snaps back to fit
        fitView();
    } else {
        zoomAround(g_zoom, g_ox, g_oy, nz, px_ - g_rcView.left, py_ - g_rcView.top);
        g_fit = false;
        clampPan(g_zoom, g.OW, g.OH, viewW(), viewH(), g_ox, g_oy);
    }
    checkDetail();
    relayout();
}
static void zoomStep(double factor) {
    zoomTo(g_zoom * factor, (g_rcView.left + g_rcView.right) / 2.0, (g_rcView.top + g_rcView.bottom) / 2.0);
}

// ---- full screen / slideshow ---------------------------------------------------------------------------------
static void setFullscreen(bool on) {
    if (on == g_fullscreen) return;
    DWORD style = GetWindowLongW(g_wnd, GWL_STYLE);
    if (on) {
        GetWindowPlacement(g_wnd, &g_wpPrev);
        MONITORINFO mi{ sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(g_wnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        g_fullscreen = true;
        g_barShown = false;
        SetWindowPos(g_wnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    } else {
        g_fullscreen = false;
        g_barShown = true;
        SetWindowLongW(g_wnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        if (g_wpPrev.showCmd != SW_SHOWMAXIMIZED) g_wpPrev.showCmd = SW_SHOWNOACTIVATE;
        SetWindowPlacement(g_wnd, &g_wpPrev);
        SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    g_fit = true;
    relayout();
}
static void stopSlideshow() {
    if (!g_slideshow) return;
    g_slideshow = false;
    KillTimer(g_wnd, TIMER_SLIDE);
    if (!g_slideWasFull) setFullscreen(false);
    relayout();
}
static void startSlideshow() {
    if (g_files.empty() || !confirmLeave()) return;
    g_slideWasFull = g_fullscreen;
    g_slideshow = true;
    setFullscreen(true);
    SetTimer(g_wnd, TIMER_SLIDE, 4000, nullptr);
    relayout();
}

// ---- settings ------------------------------------------------------------------------------------------------
static const wchar_t* kKey = L"Software\\Bildvy";
static DWORD regGet(const wchar_t* name, DWORD def) {
    DWORD v = def, sz = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v;
}
static void saveSettings() {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr)) return;
    WINDOWPLACEMENT wp{ sizeof wp };
    if (g_fullscreen) wp = g_wpPrev;
    else GetWindowPlacement(g_wnd, &wp);
    RegSetValueExW(k, L"Placement", 0, REG_BINARY, (const BYTE*)&wp, sizeof wp);
    DWORD v[3] = { (DWORD)g_sort, (DWORD)g_filmstrip, (DWORD)g_info };
    const wchar_t* names[3] = { L"Sort", L"Filmstrip", L"Info" };
    for (int i = 0; i < 3; i++) RegSetValueExW(k, names[i], 0, REG_DWORD, (const BYTE*)&v[i], sizeof(DWORD));
    RegCloseKey(k);
}

// ---- menus and commands ---------------------------------------------------------------------------------------
static void openDialog() {
    if (!confirmLeave()) return;
    ComPtr<IFileOpenDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    std::wstring spec = codecs().filterSpec;
    COMDLG_FILTERSPEC types[] = { { L"Pictures", spec.c_str() }, { L"All files", L"*.*" } };
    d->SetFileTypes(2, types);
    if (!g_dir.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(g_dir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) d->SetFolder(folder.Get());
    }
    if (d->Show(g_wnd) != S_OK) return;
    ComPtr<IShellItem> it;
    PWSTR p = nullptr;
    if (SUCCEEDED(d->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
        openPath(p);
        CoTaskMemFree(p);
    }
}

static void showMenu(POINT screen) {
    bool has = curSlot() && curSlot()->bmp;
    bool any = g_cur >= 0;
    HMENU m = CreatePopupMenu(), sort = CreatePopupMenu();
    auto item = [](HMENU h, int id, const wchar_t* t, bool en = true, bool check = false) {
        AppendMenuW(h, MF_STRING | (en ? 0 : MF_GRAYED) | (check ? MF_CHECKED : 0), id, t);
    };
    item(m, IDM_OPEN, L"&Open...\tCtrl+O");
    item(m, IDM_SHOWFOLDER, L"Show in &folder", any);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(m, IDM_SAVE, L"&Save\tCtrl+S", any && dirty());
    item(m, IDM_SAVEAS, L"Save &as...\tCtrl+Shift+S", has);
    item(m, IDM_COPY, L"&Copy\tCtrl+C", has);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(m, IDM_ROTL, L"Rotate &left\tCtrl+L", has);
    item(m, IDM_ROTR, L"Rotate &right\tCtrl+R", has);
    item(m, IDM_FLIPH, L"Flip &horizontally", has);
    item(m, IDM_FLIPV, L"Flip &vertically", has);
    item(m, IDM_CROP, L"Cro&p\tC", has);
    item(m, IDM_RESIZE, L"Resi&ze...", has);
    item(m, IDM_ADJUST, L"Adjust colo&ur...\tCtrl+E", has);
    item(m, IDM_UNDO, L"&Undo\tCtrl+Z", !g_undo.empty() || !g_trash.empty());
    item(m, IDM_REDO, L"Red&o\tCtrl+Y", !g_redo.empty());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(m, IDM_WALLPAPER, L"Set as &desktop background", has);
    item(m, IDM_DELETE, L"&Delete\tDel", any);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(m, IDM_SLIDESHOW, L"Slide sho&w\tF5", any);
    item(m, IDM_FULLSCREEN, L"F&ull screen\tF11", true, g_fullscreen);
    item(m, IDM_FILMSTRIP, L"Film&strip", true, g_filmstrip);
    item(m, IDM_INFO, L"&Information\tI", any, g_info);
    item(sort, IDM_SORTNAME, L"&Name", true, g_sort == SORT_NAME);
    item(sort, IDM_SORTDATE, L"&Date modified (newest first)", true, g_sort == SORT_DATE);
    item(sort, IDM_SORTSIZE, L"&Size (largest first)", true, g_sort == SORT_SIZE);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sort, L"Sort &by");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(m, IDM_ABOUT, L"About Bildvy");
    int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(g_wnd, WM_COMMAND, cmd, 0);
}

static void about() {
    const Codecs& c = codecs();
    std::wstring s = L"A fast picture viewer for Windows.\n\nFormats on this PC (from Windows Imaging Component):\n";
    s += L"  HEIC / HEIF: " + std::wstring(c.heic ? L"yes" : L"no - install “HEIF Image Extensions”") + L"\n";
    s += L"  AVIF: " + std::wstring(c.avif ? L"yes" : L"no - install “AV1 Video Extension”") + L"\n";
    s += L"  WebP: " + std::wstring(c.webp ? L"yes" : L"no - install “WebP Image Extensions”") + L"\n";
    s += L"  Camera RAW: " + std::wstring(c.raw ? L"yes" : L"no - install “Raw Image Extension”") + L"\n";
    s += L"  Always: JPEG, PNG, GIF, BMP, TIFF, ICO, JPEG XR, DDS";
    taskDialog(L"Bildvy 1.0", s, MAKEINTRESOURCEW(IDI_APP), nullptr, 0, TDCBF_OK_BUTTON, IDOK);
}

static void command(int id) {
    bool has = curSlot() && curSlot()->bmp;
    bool editCmd = id == IDM_ROTL || id == IDM_ROTR || id == IDM_FLIPH || id == IDM_FLIPV || id == IDM_CROP || id == IDM_RESIZE || id == IDM_ADJUST;
    if (editCmd && has && curSlot()->info.animated) {  // saving would silently drop every frame but the first
        showToast(L"Animated pictures can't be edited in Bildvy.");
        return;
    }
    switch (id) {
    case IDM_OPEN: openDialog(); break;
    case IDM_SAVE: saveCurrent(); break;
    case IDM_SAVEAS: saveAs(); break;
    case IDM_COPY:
        if (has) {
            auto err = copyToClipboard(g_wnd, curPath(), g_edit);
            showToast(err.empty() ? L"Copied" : err);
        }
        break;
    case IDM_SHOWFOLDER:
        if (g_cur >= 0) {
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (SUCCEEDED(SHParseDisplayName(curPath().c_str(), nullptr, &pidl, 0, nullptr))) {
                SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
                CoTaskMemFree(pidl);
            }
        }
        break;
    case IDM_ROTL: if (has && !g_crop) rotateBy({ 0, 3 }); break;
    case IDM_ROTR: if (has && !g_crop) rotateBy({ 0, 1 }); break;
    case IDM_FLIPH: if (has && !g_crop) rotateBy({ 1, 0 }); break;
    case IDM_FLIPV: if (has && !g_crop) rotateBy({ 1, 2 }); break;
    case IDM_CROP: if (has) beginCrop(); break;
    case IDM_CROPDONE: endCrop(true); break;
    case IDM_CROPCANCEL: endCrop(false); break;
    case IDM_CROPRESET: if (g_crop) setAspect(g_aspectId); break;
    case IDM_ASPECT: {
        HMENU m = CreatePopupMenu();
        const wchar_t* names[] = { L"Free", L"Original", L"Square", L"4:3", L"3:4", L"3:2", L"2:3", L"16:9", L"9:16" };
        for (int i = 0; i < 9; i++) AppendMenuW(m, MF_STRING | (g_aspectId == IDM_ASPECT0 + i ? MF_CHECKED : 0), IDM_ASPECT0 + i, names[i]);
        RECT r{};
        for (auto& b : g_btns)
            if (b.id == IDM_ASPECT) r = b.rc;
        POINT p{ r.left, r.bottom };
        ClientToScreen(g_wnd, &p);
        int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD, p.x, p.y, g_wnd, nullptr);
        DestroyMenu(m);
        if (cmd) setAspect(cmd);
        break;
    }
    case IDM_RESIZE: if (has) DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_RESIZE), g_wnd, resizeProc, 0); break;
    case IDM_ADJUST: if (has) DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_ADJUST), g_wnd, adjustProc, 0); break;
    case IDM_UNDO:
        if (g_crop) endCrop(false);
        else if (!g_undo.empty()) {
            g_redo.push_back(g_edit);
            g_edit = g_undo.back();
            g_undo.pop_back();
            g_fit = true;
            updateTitle();
            relayout();
        } else undoDelete();
        break;
    case IDM_REDO:
        if (!g_redo.empty()) {
            g_undo.push_back(g_edit);
            g_edit = g_redo.back();
            g_redo.pop_back();
            g_fit = true;
            updateTitle();
            relayout();
        }
        break;
    case IDM_REVERT:
        if (dirty()) {
            g_undo.push_back(g_edit);
            g_edit = {};
            g_fit = true;
            updateTitle();
            relayout();
        }
        break;
    case IDM_WALLPAPER:
        if (has) {
            ComPtr<IDesktopWallpaper> dw;
            bool ok = SUCCEEDED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))) &&
                      SUCCEEDED(dw->SetWallpaper(nullptr, curPath().c_str()));
            showToast(ok ? (dirty() ? L"Desktop background set (from the saved file, without your unsaved edits)" : L"Desktop background set")
                         : L"The desktop background couldn't be changed.");
        }
        break;
    case IDM_DELETE: deleteCurrent(); break;
    case IDM_SLIDESHOW: g_slideshow ? stopSlideshow() : startSlideshow(); break;
    case IDM_FULLSCREEN:
        if (g_slideshow) stopSlideshow();
        else setFullscreen(!g_fullscreen);
        break;
    case IDM_FILMSTRIP: g_filmstrip = !g_filmstrip; relayout(); break;
    case IDM_INFO:
        g_info = !g_info;
        g_infoRows.clear();
        g_infoFor.clear();
        relayout();
        loadInfo();
        break;
    case IDM_SORTNAME:
    case IDM_SORTDATE:
    case IDM_SORTSIZE:
        g_sort = id - IDM_SORTNAME;
        if (g_cur >= 0) listFolderAsync(g_dir, g_files[g_cur].name);
        break;
    case IDM_ABOUT: about(); break;
    case IDM_ZOOMIN: zoomStep(1.25); break;
    case IDM_ZOOMOUT: zoomStep(1 / 1.25); break;
    case IDM_FIT: if (has) { fitView(); relayout(); } break;
    case IDM_ACTUAL: if (has) zoomTo(1, (g_rcView.left + g_rcView.right) / 2.0, (g_rcView.top + g_rcView.bottom) / 2.0); break;
    case IDM_ZOOMTOGGLE:
        if (!has) break;
        if (g_fit) zoomTo(1, (g_rcView.left + g_rcView.right) / 2.0, (g_rcView.top + g_rcView.bottom) / 2.0);
        else { fitView(); relayout(); }
        break;
    case IDM_PREV: go(-1); break;
    case IDM_NEXT: go(1); break;
    case IDM_FIRST: if (g_cur > 0 && confirmLeave()) show(0); break;
    case IDM_LAST: if (g_cur >= 0 && g_cur < (int)g_files.size() - 1 && confirmLeave()) show((int)g_files.size() - 1); break;
    case IDM_MORE: {
        RECT r{};
        for (auto& b : g_btns)
            if (b.id == IDM_MORE) r = b.rc;
        POINT p{ r.right, r.bottom };
        ClientToScreen(g_wnd, &p);
        showMenu(p);
        break;
    }
    default:
        if (id >= IDM_ASPECT0 && id < IDM_ASPECT0 + 9 && g_crop) setAspect(id);
    }
}

// ---- input -----------------------------------------------------------------------------------------------------------
static int buttonAt(POINT p) {
    for (int i = (int)g_btns.size() - 1; i >= 0; i--) {
        const Btn& b = g_btns[i];
        if (b.overlay && !((b.id == IDM_PREV && g_navHover < 0) || (b.id == IDM_NEXT && g_navHover > 0))) continue;
        if (PtInRect(&b.rc, p)) return i;
    }
    return -1;
}
static bool pannable() {
    Geo g = geo();
    return g.ok && (g.OW * g_zoom > viewW() + 0.5 || g.OH * g_zoom > viewH() + 0.5);
}
static void wakeChrome(POINT p) {  // full screen: show the bar near the top, hide the cursor when idle
    if (g_cursorHidden) {
        g_cursorHidden = false;
        ShowCursor(TRUE);
    }
    if (!g_fullscreen) return;
    bool want = p.y < px(56) && !g_slideshow;
    if (want != g_barShown) {
        g_barShown = want;
        relayout();
    }
    SetTimer(g_wnd, TIMER_HIDE, 2500, nullptr);
}

static bool onKey(WPARAM vk, bool alt) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (g_slideshow && vk != VK_SPACE && vk != VK_RIGHT && vk != VK_LEFT && vk != VK_F5) {
        stopSlideshow();
        return true;
    }
    if (alt && vk == VK_RETURN) {
        command(IDM_INFO);
        return true;
    }
    if (g_crop) {
        if (vk == VK_RETURN) endCrop(true);
        else if (vk == VK_ESCAPE) endCrop(false);
        else if (ctrl && vk == 'Z') endCrop(false);
        return true;
    }
    Geo g = geo();
    bool zoomed = !g_fit && pannable();
    double step = px(60);
    switch (vk) {
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
        if (zoomed) {
            if (vk == VK_LEFT) g_ox += step;
            if (vk == VK_RIGHT) g_ox -= step;
            if (vk == VK_UP) g_oy += step;
            if (vk == VK_DOWN) g_oy -= step;
            clampPan(g_zoom, g.OW, g.OH, viewW(), viewH(), g_ox, g_oy);
            checkDetail();
            invalidate();
        } else if (vk == VK_LEFT || vk == VK_RIGHT) {
            go(vk == VK_LEFT ? -1 : 1);
            if (g_slideshow) SetTimer(g_wnd, TIMER_SLIDE, 4000, nullptr);
        }
        return true;
    case VK_PRIOR:
    case VK_BACK: go(-1); return true;
    case VK_NEXT: go(1); return true;
    case VK_SPACE:
        if (g_slideshow) {
            go(1);
            SetTimer(g_wnd, TIMER_SLIDE, 4000, nullptr);
        } else go(1);
        return true;
    case VK_HOME: command(IDM_FIRST); return true;
    case VK_END: command(IDM_LAST); return true;
    case VK_DELETE: command(IDM_DELETE); return true;
    case VK_F5: command(IDM_SLIDESHOW); return true;
    case VK_F11: command(IDM_FULLSCREEN); return true;
    case VK_ESCAPE:
        if (g_fullscreen) setFullscreen(false);
        else PostMessageW(g_wnd, WM_CLOSE, 0, 0);
        return true;
    case VK_ADD:
    case VK_OEM_PLUS: command(IDM_ZOOMIN); return true;
    case VK_SUBTRACT:
    case VK_OEM_MINUS: command(IDM_ZOOMOUT); return true;
    case VK_APPS: {
        POINT p{ (g_rcCanvas.left + g_rcCanvas.right) / 2, (g_rcCanvas.top + g_rcCanvas.bottom) / 2 };
        ClientToScreen(g_wnd, &p);
        showMenu(p);
        return true;
    }
    }
    if (ctrl) {
        switch (vk) {
        case 'O': command(IDM_OPEN); return true;
        case 'S': command(shift ? IDM_SAVEAS : IDM_SAVE); return true;
        case 'C': command(IDM_COPY); return true;
        case 'Z': command(shift ? IDM_REDO : IDM_UNDO); return true;
        case 'Y': command(IDM_REDO); return true;
        case 'R': command(shift ? IDM_ROTL : IDM_ROTR); return true;
        case 'L': command(IDM_ROTL); return true;
        case 'E': command(IDM_ADJUST); return true;
        case 'W': PostMessageW(g_wnd, WM_CLOSE, 0, 0); return true;
        case '0':
        case VK_NUMPAD0: command(IDM_FIT); return true;
        case '1':
        case VK_NUMPAD1: command(IDM_ACTUAL); return true;
        }
        return false;
    }
    switch (vk) {
    case 'C': command(IDM_CROP); return true;
    case 'I': command(IDM_INFO); return true;
    case 'F': command(IDM_FULLSCREEN); return true;
    }
    return false;
}

static void setPreviewBox() {
    MONITORINFO mi{ sizeof mi };
    GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi);
    g_prevW = std::max<LONG>(640, mi.rcMonitor.right - mi.rcMonitor.left);
    g_prevH = std::max<LONG>(480, mi.rcMonitor.bottom - mi.rcMonitor.top);
}

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_wnd = h;
        g_s = GetDpiForWindow(h) / 96.f;
        BOOL dark = TRUE;
        DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
        makeFonts();
        g_tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, h,
                                nullptr, g_inst, nullptr);
        SetWindowTheme(g_tip, L"DarkMode_Explorer", nullptr);
        DragAcceptFiles(h, TRUE);
        setPreviewBox();
        return 0;
    }
    case WM_SIZE:
        if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
        layout();
        checkDetail();
        invalidate();
        return 0;
    case WM_DPICHANGED: {
        g_s = HIWORD(w) / 96.f;
        makeFonts();
        RECT* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        g_thumbs.clear();
        relayout();
        return 0;
    }
    case WM_DISPLAYCHANGE:
    case WM_MOVE:
        if (m == WM_DISPLAYCHANGE || !g_fullscreen) setPreviewBox();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)l)->ptMinTrackSize = { (LONG)px(420), (LONG)px(300) };
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        paint();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_APP_DECODED: {
        std::unique_ptr<Decoded> d((Decoded*)l);
        if (d->job.detail) {
            const Job& j = d->job;
            if (_wcsicmp(g_detailWant.path.c_str(), j.path.c_str()) == 0 && g_detailWant.x0 == j.rx && g_detailWant.y0 == j.ry) g_detailBusy = false;
            if (_wcsicmp(j.path.c_str(), curPath().c_str()) != 0) return 0;
            ComPtr<ID2D1Bitmap1> b = d->err.empty() ? upload(d->px) : nullptr;
            if (!b) {
                g_detailFailed = j.path;  // keep showing the preview rather than retrying forever
                return 0;
            }
            g_detail = { j.path, b, (double)j.rx, (double)j.ry, (double)(j.rx + j.rw), (double)(j.ry + j.rh), (double)d->px.w / j.rw };
            invalidate();
            checkDetail();
            return 0;
        }
        auto it = g_slots.find(lowerKey(d->job.path));
        if (it == g_slots.end()) return 0;  // evicted while decoding
        Slot& s = it->second;
        s.loading = false;
        if (!d->err.empty()) {
            if (!s.bmp) s.err = d->err, s.done = true, s.info = d->info;
        } else {
            auto b = upload(d->px);
            if (b) {
                s.info = d->info;
                s.bmp = b, s.bw = d->px.w, s.bh = d->px.h, s.done = true, s.err.clear();
                s.full = s.bw == s.info.W && s.bh == s.info.H;
            } else if (!s.bmp) {
                s.err = L"This picture is too large to display.", s.done = true;
            }
        }
        if (_wcsicmp(d->job.path.c_str(), curPath().c_str()) == 0) {
            if (g_fit) fitView();
            startAnim();
            scheduleInfo();
            relayout();
            checkDetail();
            prefetch();
        }
        return 0;
    }
    case WM_APP_THUMB: {
        std::unique_ptr<ThumbDone> d((ThumbDone*)l);
        auto it = g_thumbs.find(lowerKey(d->path));
        if (it == g_thumbs.end()) return 0;
        it->second.pending = false;
        if (d->ok) it->second.bmp = upload(d->px);
        if (!it->second.bmp) it->second.failed = true;
        if (g_thumbs.size() > 600) {  // forget the least recently shown thumbnails
            std::vector<std::pair<ULONGLONG, std::wstring>> age;
            for (auto& [k, t] : g_thumbs)
                if (!t.pending) age.push_back({ t.used, k });
            std::sort(age.begin(), age.end());
            for (size_t i = 0; i < age.size() / 3; i++) g_thumbs.erase(age[i].second);
        }
        InvalidateRect(h, &g_rcStrip, FALSE);
        return 0;
    }
    case WM_APP_LIST: {
        std::unique_ptr<ListDone> d((ListDone*)l);
        if (d->gen != g_listGen || _wcsicmp(d->dir.c_str(), g_dir.c_str()) != 0) return 0;
        std::wstring cur = g_cur >= 0 ? g_files[g_cur].name : d->select;
        g_files = std::move(d->files);
        int idx = -1;
        for (int i = 0; i < (int)g_files.size(); i++)
            if (_wcsicmp(g_files[i].name.c_str(), cur.c_str()) == 0) idx = i;
        if (idx < 0 && !cur.empty() && g_cur >= 0) {  // opened a file the folder filter skipped: keep it in the list
            g_files.insert(g_files.begin(), FileEntry{ cur });
            sortFiles(g_files, g_sort);
            for (int i = 0; i < (int)g_files.size(); i++)
                if (_wcsicmp(g_files[i].name.c_str(), cur.c_str()) == 0) idx = i;
        }
        if (g_cur < 0) {
            if (!g_files.empty()) show(idx < 0 ? 0 : idx);
            else relayout();
        } else {
            g_cur = idx < 0 ? 0 : idx;
            prefetch();
            relayout();
        }
        return 0;
    }
    case WM_TIMER:
        if (w == TIMER_ANIM) tickAnim();
        else if (w == TIMER_SLIDE) {
            if (g_files.size() > 1) show(g_cur + 1);
        } else if (w == TIMER_HIDE) {
            KillTimer(h, TIMER_HIDE);
            if (g_fullscreen) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(h, &p);
                if (g_barShown && p.y >= px(56)) {
                    g_barShown = false;
                    relayout();
                }
                if (!g_cursorHidden && !g_barShown && GetForegroundWindow() == h) {
                    g_cursorHidden = true;
                    ShowCursor(FALSE);
                }
            }
        } else if (w == TIMER_TOAST) {
            KillTimer(h, TIMER_TOAST);
            g_toast.clear();
            invalidate();
        } else if (w == TIMER_INFO) loadInfo();
        return 0;
    case WM_MOUSEMOVE: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        wakeChrome(p);
        if (g_drag == DRAG_PAN) {
            Geo g = geo();
            g_ox = g_dragOx + (p.x - g_dragStart.x);
            g_oy = g_dragOy + (p.y - g_dragStart.y);
            clampPan(g_zoom, g.OW, g.OH, viewW(), viewH(), g_ox, g_oy);
            checkDetail();
            invalidate();
            return 0;
        }
        if (g_drag == DRAG_CROP) {
            Geo g = geo();
            g_cropRect = cropDrag(g_dragRect, g_dragHandle, (p.x - g_dragStart.x) / g_zoom, (p.y - g_dragStart.y) / g_zoom, g_cropAspect, g.OW, g.OH,
                                  std::max(1.0, px(24) / g_zoom));
            invalidate();
            return 0;
        }
        int nav = 0;
        if (PtInRect(&g_rcCanvas, p) && g_files.size() > 1 && !g_crop) {
            if (p.x < g_rcCanvas.left + px(120)) nav = -1;
            else if (p.x > g_rcCanvas.right - px(120)) nav = 1;
        }
        bool navChanged = nav != g_navHover;
        g_navHover = nav;
        int hot = buttonAt(p);
        if (hot != g_hot || navChanged) invalidate();
        g_hot = hot;
        TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hot >= 0 || g_navHover) {
            g_hot = -1;
            g_navHover = 0;
            invalidate();
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            if (g_cursorHidden) {
                SetCursor(nullptr);
                return TRUE;
            }
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            LPCWSTR c = IDC_ARROW;
            if (buttonAt(p) < 0 && PtInRect(&g_rcCanvas, p)) {
                if (g_crop) {
                    int hd = g_drag == DRAG_CROP ? g_dragHandle : cropHandleAt(p);
                    static const LPCWSTR cur[9] = { IDC_SIZEALL, IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE, IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE };
                    if (hd >= 0) c = cur[hd];
                } else if (pannable()) c = IDC_SIZEALL;
            }
            SetCursor(LoadCursor(nullptr, c));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (g_slideshow) {
            stopSlideshow();
            return 0;
        }
        int b = buttonAt(p);
        if (b >= 0) {
            g_press = b;
            g_drag = DRAG_BTN;
            SetCapture(h);
            invalidate();
            return 0;
        }
        if (PtInRect(&g_rcStrip, p)) {
            float t = px(64), gap = px(6), cx = (g_rcStrip.left + g_rcStrip.right) / 2.f;
            int i = g_cur + (int)std::floor((p.x - (cx - t / 2)) / (t + gap));
            if (i >= 0 && i < (int)g_files.size() && i != g_cur && confirmLeave()) show(i);
            return 0;
        }
        if (!PtInRect(&g_rcCanvas, p)) return 0;
        if (g_crop) {
            int hd = cropHandleAt(p);
            if (hd >= 0) {
                g_drag = DRAG_CROP;
                g_dragHandle = hd;
                g_dragStart = p;
                g_dragRect = g_cropRect;
                SetCapture(h);
            }
            return 0;
        }
        if (pannable()) {
            g_drag = DRAG_PAN;
            g_dragStart = p;
            g_dragOx = g_ox, g_dragOy = g_oy;
            g_fit = false;
            SetCapture(h);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int drag = g_drag;
        g_drag = DRAG_NONE;
        ReleaseCapture();
        if (drag == DRAG_BTN) {
            int b = buttonAt(p), pressed = g_press;
            g_press = -1;
            invalidate();
            if (b == pressed && b >= 0 && g_btns[b].enabled) command(g_btns[b].id);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (!PtInRect(&g_rcCanvas, p) || buttonAt(p) >= 0 || g_crop || !geo().ok) return 0;
        if (g_fit) zoomTo(std::max(1.0, g_zoom * 2), p.x, p.y);
        else {
            fitView();
            relayout();
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (g_slideshow) stopSlideshow();
        ClientToScreen(h, &p);
        showMenu(p);
        return 0;
    }
    case WM_XBUTTONUP:
        go(GET_XBUTTON_WPARAM(w) == XBUTTON1 ? -1 : 1);
        return TRUE;
    case WM_MOUSEWHEEL: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &p);
        int delta = GET_WHEEL_DELTA_WPARAM(w);
        if (PtInRect(&g_rcInfo, p)) {  // the information panel scrolls
            float maxScroll = std::max(0.f, g_infoContentH - (g_rcInfo.bottom - g_rcInfo.top));
            g_infoScroll = std::clamp(g_infoScroll - delta / 120.f * px(48), 0.f, maxScroll);
            InvalidateRect(h, &g_rcInfo, FALSE);
            return 0;
        }
        if ((GET_KEYSTATE_WPARAM(w) & MK_CONTROL) || g_crop) {  // touchpad pinch arrives as Ctrl+wheel
            if (!PtInRect(&g_rcCanvas, p)) p = { (g_rcView.left + g_rcView.right) / 2, (g_rcView.top + g_rcView.bottom) / 2 };
            zoomTo(g_zoom * std::pow(2.0, delta / 480.0), p.x, p.y);
            return 0;
        }
        g_wheelAcc += delta;
        while (g_wheelAcc >= WHEEL_DELTA) g_wheelAcc -= WHEEL_DELTA, go(-1);
        while (g_wheelAcc <= -WHEEL_DELTA) g_wheelAcc += WHEEL_DELTA, go(1);
        return 0;
    }
    case WM_GESTURE: {
        GESTUREINFO gi{ sizeof gi };
        if (GetGestureInfo((HGESTUREINFO)l, &gi) && gi.dwID == GID_ZOOM) {
            double dist = (double)(gi.ullArguments & 0xFFFFFFFF);
            POINT p{ gi.ptsLocation.x, gi.ptsLocation.y };
            ScreenToClient(h, &p);
            if (!(gi.dwFlags & GF_BEGIN) && g_gestureDist > 0) zoomTo(g_zoom * dist / g_gestureDist, p.x, p.y);
            g_gestureDist = dist;
            CloseGestureInfoHandle((HGESTUREINFO)l);
            return 0;
        }
        break;
    }
    case WM_KEYDOWN:
        if (onKey(w, false)) return 0;
        break;
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN && onKey(w, true)) return 0;
        break;
    case WM_COMMAND:
        command(LOWORD(w));
        return 0;
    case WM_DROPFILES: {
        HDROP d = (HDROP)w;
        wchar_t p[MAX_PATH * 4];
        if (DragQueryFileW(d, 0, p, MAX_PATH * 4) && confirmLeave()) openPath(p);
        DragFinish(d);
        SetForegroundWindow(h);
        return 0;
    }
    case WM_CLOSE:
        if (g_slideshow) stopSlideshow();
        if (!confirmLeave()) return 0;
        saveSettings();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        stopAnim();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// Undocumented but stable since Windows 10 1903: lets popup menus follow the dark theme.
static void allowDarkMenus() {
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    using SetMode = int(WINAPI*)(int);
    using Flush = void(WINAPI*)();
    auto set = (SetMode)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    auto flush = (Flush)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (set) set(2 /* ForceDark */);
    if (flush) flush();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring path;
    bool hasPos = false;
    RECT pos{};
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--window") && i + 4 < argc) {
            pos = { _wtoi(argv[i + 1]), _wtoi(argv[i + 2]), _wtoi(argv[i + 3]), _wtoi(argv[i + 4]) };
            pos.right += pos.left, pos.bottom += pos.top;
            hasPos = true;
            i += 4;
        } else if (path.empty()) path = argv[i];
    }
    LocalFree(argv);

    std::thread(loaderMain).detach();
    std::thread(thumbMain).detach();

    g_sort = (int)regGet(L"Sort", SORT_NAME) % 3;
    g_filmstrip = regGet(L"Filmstrip", 1) != 0;
    g_info = regGet(L"Info", 0) != 0;

    D2D1_FACTORY_OPTIONS fo{};
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)g_d2d.GetAddressOf());
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)g_dw.GetAddressOf());
    ComPtr<IDWriteFontCollection> fonts;
    UINT32 idx;
    BOOL exists = FALSE;
    if (SUCCEEDED(g_dw->GetSystemFontCollection(&fonts)) && SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &idx, &exists)) && !exists)
        g_iconFont = L"Segoe MDL2 Assets";
    g_wic = newWicFactory();
    if (!g_d2d || !g_dw || !g_wic) return 1;
    allowDarkMenus();

    WNDCLASSEXW wc{ sizeof wc };
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Bildvy";
    RegisterClassExW(&wc);

    WINDOWPLACEMENT wp{ sizeof wp };
    DWORD sz = sizeof wp;
    bool havePlacement = !hasPos && RegGetValueW(HKEY_CURRENT_USER, kKey, L"Placement", RRF_RT_REG_BINARY, nullptr, &wp, &sz) == ERROR_SUCCESS &&
                         sz == sizeof wp;
    RECT r = hasPos ? pos : RECT{ CW_USEDEFAULT, CW_USEDEFAULT, 0, 0 };
    HWND h = CreateWindowExW(0, L"Bildvy", L"Bildvy", WS_OVERLAPPEDWINDOW, r.left, r.top, hasPos ? r.right - r.left : 1100,
                             hasPos ? r.bottom - r.top : 760, nullptr, nullptr, inst, nullptr);
    if (!h) return 1;
    if (!hasPos && !havePlacement) {  // first run: centre a comfortable window on the work area
        MONITORINFO mi{ sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
        int ww = (int)std::min<LONG>((LONG)px(1100), (mi.rcWork.right - mi.rcWork.left) * 9 / 10);
        int hh = (int)std::min<LONG>((LONG)px(760), (mi.rcWork.bottom - mi.rcWork.top) * 9 / 10);
        SetWindowPos(h, nullptr, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2, mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - hh) / 2,
                     ww, hh, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (havePlacement) {
        if (show != SW_SHOWNOACTIVATE && show != SW_SHOWMINNOACTIVE && show != SW_SHOWNA && wp.showCmd == SW_SHOWMAXIMIZED) show = SW_SHOWMAXIMIZED;
        wp.showCmd = SW_HIDE;
        SetWindowPlacement(h, &wp);
    }
    setPreviewBox();
    if (!path.empty()) openPath(path);
    else layout();
    ShowWindow(h, show);
    UpdateWindow(h);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    {
        std::lock_guard<std::mutex> a(g_m), b(g_tm);
        g_quit = true;
    }
    g_cv.notify_all();
    g_tcv.notify_all();
    ExitProcess(0);  // background threads may be inside a codec; don't wait for them
}
