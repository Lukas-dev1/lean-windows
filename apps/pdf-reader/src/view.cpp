// The page view: layout, tiled rendering, scrolling and zoom, text selection, search, form filling,
// placing signatures/text/marks/ink/highlights, undo, page tools, saving and printing.
#include "ui.h"
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <windowsx.h>
#include "fpdf_flatten.h"
#include "fpdf_fwlevent.h"
#include "fpdf_signature.h"
#include <shellapi.h>
#include <shlobj.h>
#include <cmath>
#include <cwctype>
#include <map>
#include <set>
#include <unordered_map>

using namespace Gdiplus;

Doc g_doc;
bool g_dirty = false;
Tool g_tool = TOOL_SELECT;
COLORREF g_inkColor = RGB(0, 0, 0);

static FPDF_FORMHANDLE g_form = nullptr;
static FPDF_FORMFILLINFO g_ffi;
static std::vector<Item> g_items;
static int g_selItem = -1;
static std::shared_ptr<const Art> g_placeArt;
static std::wstring g_placeText;
static int g_inkItem = -1;  // ink item that new strokes join while the pen tool stays on

constexpr UINT WM_APP_WORK = WM_APP + 1;
constexpr int TS = 512;            // tile size in pixels
constexpr size_t MAX_TILES = 40;   // about 40 MB at most
constexpr size_t MAX_LOADED = 12;  // parsed pages kept open

// ---------------------------------------------------------------- geometry
struct PageGeo {
    float vw = 0, vh = 0;  // displayed size in pt (rotation applied)
    int x = 0, y = 0, w = 0, h = 0;  // device rectangle in document coordinates
};
static std::vector<PageGeo> g_geo;
static double g_zoom = 1;
static int g_fit = FIT_WIDTH;
static int g_sx = 0, g_sy = 0, g_docW = 0, g_docH = 0, g_cw = 0, g_ch = 0, g_cur = 0;

static double kpx() { return g_zoom * g_dpi / 72.0; }

static void loadSizes() {
    int n = g_doc.doc ? FPDF_GetPageCount(g_doc.doc) : 0;
    g_geo.assign(n, {});
    for (int i = 0; i < n; i++) {
        FS_SIZEF sz{612, 792};
        FPDF_GetPageSizeByIndexF(g_doc.doc, i, &sz);
        g_geo[i].vw = std::max(1.f, sz.width), g_geo[i].vh = std::max(1.f, sz.height);
    }
}

static void updateScrollbars() {
    SCROLLINFO si{sizeof si, SIF_ALL | SIF_DISABLENOSCROLL};
    si.nMax = g_docH - 1, si.nPage = g_ch, si.nPos = g_sy;
    SetScrollInfo(g_view, SB_VERT, &si, TRUE);
    si.fMask = SIF_ALL;  // the horizontal bar only shows when needed
    si.nMax = g_docW - 1, si.nPage = g_cw, si.nPos = g_sx;
    SetScrollInfo(g_view, SB_HORZ, &si, TRUE);
}

static void clampScroll() {
    g_sx = std::clamp(g_sx, 0, std::max(0, g_docW - g_cw));
    g_sy = std::clamp(g_sy, 0, std::max(0, g_docH - g_ch));
}

static int pageAtY(int y) {  // document y -> page index (nearest)
    if (g_geo.empty()) return -1;
    int lo = 0, hi = (int)g_geo.size() - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (g_geo[mid].y <= y) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static void tilesClear();
static void updateCurrent();

static void layout() {
    RECT rc;
    GetClientRect(g_view, &rc);
    g_cw = rc.right, g_ch = rc.bottom;
    if (g_geo.empty()) {
        g_docW = g_docH = 0;
        updateScrollbars();
        return;
    }
    int margin = S(12), gap = S(10);
    float maxW = 0;
    for (auto& g : g_geo) maxW = std::max(maxW, g.vw);
    if (g_fit == FIT_WIDTH) {
        // fit the typical page: one landscape page among portrait ones should not shrink all the others
        std::vector<float> ws;
        for (size_t i = 0; i < g_geo.size(); i += std::max<size_t>(1, g_geo.size() / 512)) ws.push_back(g_geo[i].vw);
        std::nth_element(ws.begin(), ws.begin() + ws.size() / 2, ws.end());
        g_zoom = (g_cw - 2.0 * margin) / (ws[ws.size() / 2] * g_dpi / 72.0);
    } else if (g_fit == FIT_PAGE) {
        auto& g = g_geo[std::clamp(g_cur, 0, (int)g_geo.size() - 1)];
        g_zoom = std::min((g_cw - 2.0 * margin) / (g.vw * g_dpi / 72.0), (g_ch - 2.0 * gap) / (g.vh * g_dpi / 72.0));
    }
    g_zoom = std::clamp(g_zoom, 0.1, 16.0);
    double k = kpx();
    int maxPx = (int)std::lround(maxW * k);
    g_docW = std::max(g_cw, maxPx + 2 * margin);
    int y = gap;
    for (auto& g : g_geo) {
        g.w = std::max(1, (int)std::lround(g.vw * k));
        g.h = std::max(1, (int)std::lround(g.vh * k));
        g.x = g.w + 2 * margin <= g_cw ? (g_cw - g.w) / 2 : margin;  // centred in the window; wider pages scroll sideways
        g.y = y;
        y += g.h + gap;
    }
    g_docH = std::max(y, g_ch);
    clampScroll();
    updateScrollbars();
}

// Re-layout keeping the point under (cx, cy) in client coordinates fixed
static void relayoutKeeping(int cx, int cy) {
    if (g_geo.empty()) return layout();
    int p = std::clamp(pageAtY(g_sy + cy), 0, (int)g_geo.size() - 1);
    auto& g = g_geo[p];
    double fx = (g_sx + cx - g.x) / (double)g.w, fy = (g_sy + cy - g.y) / (double)g.h;
    double oldZoom = g_zoom;
    layout();
    if (g_zoom != oldZoom) tilesClear();
    g_sx = (int)std::lround(g_geo[p].x + fx * g_geo[p].w - cx);
    g_sy = (int)std::lround(g_geo[p].y + fy * g_geo[p].h - cy);
    clampScroll();
    updateScrollbars();
    updateCurrent();
    InvalidateRect(g_view, nullptr, FALSE);
}

static void scrollTo(int x, int y) {
    g_sx = x, g_sy = y;
    clampScroll();
    updateScrollbars();
    updateCurrent();
    InvalidateRect(g_view, nullptr, FALSE);
}

static void updateCurrent() {
    int c = std::max(0, pageAtY(g_sy + g_ch / 3));
    if (c != g_cur) {
        g_cur = c;
        uiUpdate();
        sideInvalidate();
    }
}

// ---------------------------------------------------------------- loaded pages
struct Loaded {
    int i;
    FPDF_PAGE p;
    FPDF_TEXTPAGE t;
    Mat v2u;
    unsigned use;
};
static std::vector<Loaded> g_lp;
static unsigned g_tick = 0;

static int g_formPage = -1;  // page of the last form click; PDFium does not always know the focused page's index

static int focusedFormPage() {
    if (!g_form) return -1;
    int idx = -1;
    FPDF_ANNOTATION a = nullptr;
    if (!FORM_GetFocusedAnnot(g_form, &idx, &a) || !a) return -1;
    FPDFPage_CloseAnnot(a);
    return idx >= 0 ? idx : g_formPage;
}

static void closeLP(Loaded& l) {
    if (l.t) FPDFText_ClosePage(l.t);
    if (g_form) FORM_OnBeforeClosePage(l.p, g_form);
    FPDF_ClosePage(l.p);
}

static void flushPages() {
    if (g_form) FORM_ForceToKillFocus(g_form);
    for (auto& l : g_lp) closeLP(l);
    g_lp.clear();
}

static Loaded* loadPage(int i) {
    if (!g_doc.doc || i < 0 || i >= (int)g_geo.size()) return nullptr;
    for (auto& l : g_lp)
        if (l.i == i) {
            l.use = ++g_tick;
            return &l;
        }
    if (g_lp.size() >= MAX_LOADED) {
        int keep = focusedFormPage();
        size_t victim = SIZE_MAX;
        for (size_t k = 0; k < g_lp.size(); k++)
            if (g_lp[k].i != keep && (victim == SIZE_MAX || g_lp[k].use < g_lp[victim].use)) victim = k;
        if (victim != SIZE_MAX) {
            closeLP(g_lp[victim]);
            g_lp.erase(g_lp.begin() + victim);
        }
    }
    FPDF_PAGE p = FPDF_LoadPage(g_doc.doc, i);
    if (!p) return nullptr;
    if (g_form) FORM_OnAfterLoadPage(p, g_form);
    g_lp.push_back({i, p, FPDFText_LoadPage(p), pageVisualToUser(p), ++g_tick});
    return &g_lp.back();
}

static int indexOfPage(FPDF_PAGE p) {
    for (auto& l : g_lp)
        if (l.p == p) return l.i;
    return -1;
}

// user space of page i -> client coordinates
static Mat userToClient(int i) {
    Loaded* l = loadPage(i);
    auto& g = g_geo[i];
    Mat v2c{g.w / g.vw, 0, 0, g.h / g.vh, (double)g.x - g_sx, (double)g.y - g_sy};
    return l ? matMul(matInv(l->v2u), v2c) : v2c;
}

// client point -> page index and user coordinates; -1 when outside every page
static int hitPage(int cx, int cy, double& ux, double& uy, bool nearest = false) {
    int p = pageAtY(g_sy + cy);
    if (p < 0) return -1;
    auto& g = g_geo[p];
    int dx = g_sx + cx, dy = g_sy + cy;
    if (!nearest && (dx < g.x || dx >= g.x + g.w || dy < g.y || dy >= g.y + g.h)) return -1;
    matApply(matInv(userToClient(p)), cx, cy, ux, uy);
    return p;
}

// ---------------------------------------------------------------- tiles and thumbnails
struct Tile {
    HBITMAP bmp = nullptr;
    void* bits = nullptr;
    int w = 0, h = 0;
    unsigned use = 0;
    bool dirty = false;
};
static std::unordered_map<unsigned long long, Tile> g_tiles;
static unsigned long long tileKey(int p, int tx, int ty) { return (unsigned long long)p << 32 | (unsigned)ty << 16 | (unsigned)tx; }

struct Thumb {
    HBITMAP bmp = nullptr;
    int w = 0, h = 0;
};
static std::map<int, Thumb> g_thumbs;
static std::set<int> g_thumbWant;
static int g_thumbWidth = 0;

static HBITMAP makeDib(int w, int h, void** bits) {
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    return CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, bits, nullptr, 0);
}

static void tilesClear() {
    for (auto& [k, t] : g_tiles) DeleteObject(t.bmp);
    g_tiles.clear();
}
static void thumbsClear() {
    for (auto& [k, t] : g_thumbs) DeleteObject(t.bmp);
    g_thumbs.clear();
    g_thumbWant.clear();
}

static void renderInto(FPDF_PAGE p, void* bits, int w, int h, int ox, int oy, int pw, int ph) {
    FPDF_BITMAP b = FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRx, bits, w * 4);
    FPDFBitmap_FillRect(b, 0, 0, w, h, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(b, p, -ox, -oy, pw, ph, 0, FPDF_ANNOT);
    if (g_form) FPDF_FFLDraw(g_form, b, p, -ox, -oy, pw, ph, 0, FPDF_ANNOT);
    FPDFBitmap_Destroy(b);
}

static void renderTile(int page, int tx, int ty) {
    Loaded* l = loadPage(page);
    if (!l) return;
    auto& g = g_geo[page];
    int w = std::min(TS, g.w - tx * TS), h = std::min(TS, g.h - ty * TS);
    if (w <= 0 || h <= 0) return;
    Tile& t = g_tiles[tileKey(page, tx, ty)];
    if (!t.bmp || t.w != w || t.h != h) {
        if (t.bmp) DeleteObject(t.bmp);
        t.bmp = makeDib(w, h, &t.bits);
        t.w = w, t.h = h;
    }
    if (!t.bmp) return;
    renderInto(l->p, t.bits, w, h, tx * TS, ty * TS, g.w, g.h);
    t.dirty = false;
    t.use = ++g_tick;
    // evict least recently used tiles beyond the budget
    while (g_tiles.size() > MAX_TILES) {
        auto victim = g_tiles.end();
        for (auto it = g_tiles.begin(); it != g_tiles.end(); ++it)
            if (victim == g_tiles.end() || it->second.use < victim->second.use) victim = it;
        DeleteObject(victim->second.bmp);
        g_tiles.erase(victim);
    }
}

HBITMAP viewThumb(int page, int width, int& height) {
    if (page < 0 || page >= (int)g_geo.size()) return nullptr;
    if (width != g_thumbWidth) thumbsClear(), g_thumbWidth = width;
    height = std::max(1, (int)std::lround(width * g_geo[page].vh / g_geo[page].vw));
    auto it = g_thumbs.find(page);
    if (it != g_thumbs.end()) return it->second.bmp;
    g_thumbWant.insert(page);
    PostMessageW(g_view, WM_APP_WORK, 0, 0);
    return nullptr;
}

static void renderThumb(int page) {
    Loaded* l = loadPage(page);
    if (!l || g_thumbWidth <= 0) return;
    int w = g_thumbWidth, h = std::max(1, (int)std::lround(w * g_geo[page].vh / g_geo[page].vw));
    void* bits;
    HBITMAP b = makeDib(w, h, &bits);
    if (!b) return;
    renderInto(l->p, bits, w, h, 0, 0, w, h);
    g_thumbs[page] = {b, w, h};
    if (g_thumbs.size() > 120) {  // keep the ones near the current page
        int farthest = g_thumbs.begin()->first;
        for (auto& [k, t] : g_thumbs)
            if (std::abs(k - g_cur) > std::abs(farthest - g_cur)) farthest = k;
        DeleteObject(g_thumbs[farthest].bmp);
        g_thumbs.erase(farthest);
    }
}

// ---------------------------------------------------------------- search
struct Hit {
    int page, start, count;
};
static std::vector<Hit> g_hits;
static int g_hitCur = -1, g_scanPage = 0, g_wantDir = 0;
static std::wstring g_query;
static bool g_scanning = false;

static void searchReset() {
    g_hits.clear();
    g_hitCur = -1;
    g_scanning = false;
    g_query.clear();
    g_wantDir = 0;
}

// ---------------------------------------------------------------- text selection
struct TPos {
    int page = -1, idx = -1;
};
static TPos g_selA, g_selB;
static bool selEmpty() { return g_selA.page < 0 || g_selB.page < 0 || (g_selA.page == g_selB.page && g_selA.idx == g_selB.idx); }
static void selOrdered(TPos& a, TPos& b) {
    a = g_selA, b = g_selB;
    if (b.page < a.page || (b.page == a.page && b.idx < a.idx)) std::swap(a, b);
}
static void selClear() {
    if (g_selA.page >= 0) InvalidateRect(g_view, nullptr, FALSE);
    g_selA = g_selB = {};
}

// range of characters selected on page p: [start, start+count)
static bool selRange(int p, int& start, int& count) {
    if (selEmpty()) return false;
    TPos a, b;
    selOrdered(a, b);
    if (p < a.page || p > b.page) return false;
    Loaded* l = loadPage(p);
    if (!l || !l->t) return false;
    int n = FPDFText_CountChars(l->t);
    start = p == a.page ? a.idx : 0;
    int end = p == b.page ? b.idx : n;
    count = end - start;
    return count > 0;
}

static std::wstring selText() {
    std::wstring out;
    if (selEmpty()) return out;
    TPos a, b;
    selOrdered(a, b);
    for (int p = a.page; p <= b.page; p++) {
        int s, c;
        if (!selRange(p, s, c)) continue;
        Loaded* l = loadPage(p);
        std::vector<unsigned short> buf(c + 1);
        int got = FPDFText_GetText(l->t, s, c, buf.data());
        if (!out.empty()) out += L"\r\n";
        out += fromUtf16(buf.data(), std::max(0, got - 1));
    }
    return out;
}

static int charAt(int page, double ux, double uy, double tolPx) {
    Loaded* l = loadPage(page);
    if (!l || !l->t) return -1;
    double tol = tolPx / kpx();
    return FPDFText_GetCharIndexAtPos(l->t, ux, uy, tol, tol);
}

// ---------------------------------------------------------------- undo
struct Snap {
    std::shared_ptr<std::vector<char>> pdf;  // whole document, when a page operation changed it
    std::vector<Item> items;
};
static std::vector<Snap> g_undo, g_redo;

static size_t snapBytes(const std::vector<Snap>& v) {
    size_t n = 0;
    for (auto& s : v) n += s.pdf ? s.pdf->size() : 0;
    return n;
}
static void trimUndo() {
    while (g_undo.size() > 100 || (g_undo.size() > 1 && snapBytes(g_undo) > (300u << 20))) g_undo.erase(g_undo.begin());
}
static void pushUndoItems() {
    g_undo.push_back({nullptr, g_items});
    g_redo.clear();
    trimUndo();
}
static std::shared_ptr<std::vector<char>> docSnapshot() {
    if (g_form) FORM_ForceToKillFocus(g_form);
    auto v = std::make_shared<std::vector<char>>(docToMem(g_doc.doc, g_doc.canIncremental ? FPDF_INCREMENTAL : FPDF_NO_INCREMENTAL));
    return v->empty() ? nullptr : v;
}
static bool pushUndoDoc() {
    auto s = docSnapshot();
    if (!s) return false;
    g_undo.push_back({s, g_items});
    g_redo.clear();
    trimUndo();
    return true;
}

static void changed() {
    g_dirty = true;
    uiUpdate();
}

// ---------------------------------------------------------------- forms
static std::map<UINT_PTR, TimerCallback> g_timers;
static void CALLBACK formTimer(HWND, UINT, UINT_PTR id, DWORD) {
    auto it = g_timers.find(id);
    if (it != g_timers.end()) it->second((int)id);
}

static void invalidateUserRect(int page, double l, double t, double r, double b) {
    if (page < 0 || page >= (int)g_geo.size()) return;
    Mat m = userToClient(page);
    double x0, y0, x1, y1;
    matApply(m, l, t, x0, y0);
    matApply(m, r, b, x1, y1);
    RECT rc{(int)std::floor(std::min(x0, x1)) - 2, (int)std::floor(std::min(y0, y1)) - 2, (int)std::ceil(std::max(x0, x1)) + 2,
            (int)std::ceil(std::max(y0, y1)) + 2};
    // tiles touched by the rectangle (page-relative device coordinates)
    auto& g = g_geo[page];
    int px0 = rc.left + g_sx - g.x, py0 = rc.top + g_sy - g.y, px1 = rc.right + g_sx - g.x, py1 = rc.bottom + g_sy - g.y;
    for (auto& [k, tile] : g_tiles) {
        if ((int)(k >> 32) != page) continue;
        int tx = (int)(k & 0xFFFF), ty = (int)(k >> 16 & 0xFFFF);
        if (tx * TS < px1 && (tx + 1) * TS > px0 && ty * TS < py1 && (ty + 1) * TS > py0) tile.dirty = true;
    }
    InvalidateRect(g_view, &rc, FALSE);
}

static void openUri(const std::wstring& uri) {
    if (uri.empty()) return;
    std::wstring msg = L"Open this link?\n\n" + uri;
    if (MessageBoxW(g_main, msg.c_str(), L"Dokvy", MB_OKCANCEL | MB_ICONQUESTION) == IDOK)
        ShellExecuteW(g_main, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void initForms() {
    g_ffi = {};
    g_ffi.version = 1;
    g_ffi.FFI_Invalidate = [](FPDF_FORMFILLINFO*, FPDF_PAGE page, double l, double t, double r, double b) {
        invalidateUserRect(indexOfPage(page), l, t, r, b);
    };
    g_ffi.FFI_SetCursor = [](FPDF_FORMFILLINFO*, int type) {
        LPCWSTR c[] = {IDC_ARROW, IDC_SIZENESW, IDC_SIZENWSE, IDC_SIZENS, IDC_SIZEWE, IDC_HAND};
        if (type == 3) SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        else SetCursor(LoadCursorW(nullptr, c[type >= 0 && type < 6 ? type : 0]));
    };
    g_ffi.FFI_SetTimer = [](FPDF_FORMFILLINFO*, int elapse, TimerCallback fn) -> int {
        UINT_PTR id = SetTimer(nullptr, 0, (UINT)elapse, formTimer);
        g_timers[id] = fn;
        return (int)id;
    };
    g_ffi.FFI_KillTimer = [](FPDF_FORMFILLINFO*, int id) {
        KillTimer(nullptr, (UINT_PTR)id);
        g_timers.erase((UINT_PTR)id);
    };
    g_ffi.FFI_GetLocalTime = [](FPDF_FORMFILLINFO*) -> FPDF_SYSTEMTIME {
        SYSTEMTIME st;
        GetLocalTime(&st);
        FPDF_SYSTEMTIME r;
        r.wYear = st.wYear, r.wMonth = st.wMonth, r.wDayOfWeek = st.wDayOfWeek, r.wDay = st.wDay, r.wHour = st.wHour,
        r.wMinute = st.wMinute, r.wSecond = st.wSecond, r.wMilliseconds = st.wMilliseconds;
        return r;
    };
    g_ffi.FFI_OnChange = [](FPDF_FORMFILLINFO*) { changed(); };
    g_ffi.FFI_GetPage = [](FPDF_FORMFILLINFO*, FPDF_DOCUMENT, int i) -> FPDF_PAGE {
        Loaded* l = loadPage(i);
        return l ? l->p : nullptr;
    };
    g_ffi.FFI_GetCurrentPage = [](FPDF_FORMFILLINFO*, FPDF_DOCUMENT) -> FPDF_PAGE {
        Loaded* l = loadPage(g_cur);
        return l ? l->p : nullptr;
    };
    g_ffi.FFI_GetRotation = [](FPDF_FORMFILLINFO*, FPDF_PAGE) { return 0; };
    g_ffi.FFI_ExecuteNamedAction = [](FPDF_FORMFILLINFO*, FPDF_BYTESTRING a) {
        std::string s = a ? a : "";
        if (s == "NextPage") viewGoTo(g_cur + 1);
        else if (s == "PrevPage") viewGoTo(g_cur - 1);
        else if (s == "FirstPage") viewGoTo(0);
        else if (s == "LastPage") viewGoTo((int)g_geo.size() - 1);
        else if (s == "Print") PostMessageW(g_main, WM_COMMAND, CM_PRINT, 0);
    };
    g_ffi.FFI_SetTextFieldFocus = [](FPDF_FORMFILLINFO*, FPDF_WIDESTRING, FPDF_DWORD, FPDF_BOOL) {};
    g_ffi.FFI_DoURIAction = [](FPDF_FORMFILLINFO*, FPDF_BYTESTRING uri) { openUri(fromUtf8(uri ? uri : "")); };
    g_ffi.FFI_DoGoToAction = [](FPDF_FORMFILLINFO*, int page, int, float*, int) { viewGoTo(page); };
    g_form = FPDFDOC_InitFormFillEnvironment(g_doc.doc, &g_ffi);
    if (g_form) {
        FPDF_SetFormFieldHighlightColor(g_form, FPDF_FORMFIELD_UNKNOWN, 0xFFE6DD);  // COLORREF order: light blue
        FPDF_SetFormFieldHighlightAlpha(g_form, 110);
    }
}

static void exitForms() {
    g_formPage = -1;
    if (!g_form) return;
    FPDFDOC_ExitFormFillEnvironment(g_form);
    g_form = nullptr;
    for (auto& [id, fn] : g_timers) KillTimer(nullptr, id);
    g_timers.clear();
}

static int formMods() {
    int m = 0;
    if (GetKeyState(VK_SHIFT) < 0) m |= FWL_EVENTFLAG_ShiftKey;
    if (GetKeyState(VK_CONTROL) < 0) m |= FWL_EVENTFLAG_ControlKey;
    if (GetKeyState(VK_MENU) < 0) m |= FWL_EVENTFLAG_AltKey;
    return m;
}

// ---------------------------------------------------------------- inline text box
static HWND g_edit = nullptr;
static HFONT g_editFont = nullptr;
static int g_editItem = -1;
static std::vector<Item> g_editBefore;
static bool g_editNew = false;

static RECT itemClientRect(const Item& it);

static void placeEditor() {
    if (!g_edit || g_editItem < 0) return;
    Item& it = g_items[g_editItem];
    RECT r = itemClientRect(it);
    int lines = 1;
    for (wchar_t c : it.text) lines += c == L'\n';
    int lh = (int)std::lround(it.size * kLineGap * kpx());
    int w = std::max<int>(r.right - r.left, (int)(it.size * kpx() * 4)) + S(16);
    SetWindowPos(g_edit, nullptr, r.left, r.top, w, lh * lines + S(4), SWP_NOZORDER | SWP_NOACTIVATE);
}

static void endTextEdit(bool keep) {
    if (!g_edit) return;
    HWND e = g_edit;
    g_edit = nullptr;  // re-entrancy: destroying the box sends EN_KILLFOCUS
    int idx = g_editItem;
    g_editItem = -1;
    if (idx >= 0 && idx < (int)g_items.size()) {
        int n = GetWindowTextLengthW(e);
        std::wstring s(n, L'\0');
        GetWindowTextW(e, s.data(), n + 1);
        std::wstring t;
        for (wchar_t c : s)
            if (c != L'\r') t += c;
        while (!t.empty() && (t.back() == L'\n' || t.back() == L' ')) t.pop_back();
        Item& it = g_items[idx];
        bool same = !g_editNew && t == it.text;
        if (!keep || t.empty()) {
            if (g_editNew || t.empty()) g_items.erase(g_items.begin() + idx);
        } else {
            it.text = t;
            textMeasure(it);
        }
        if (!same && !(g_editNew && (t.empty() || !keep))) {
            g_undo.push_back({nullptr, g_editBefore});
            g_redo.clear();
            trimUndo();
            changed();
        }
        if (g_selItem >= (int)g_items.size()) g_selItem = -1;
    }
    DestroyWindow(e);
    if (g_editFont) DeleteObject(g_editFont), g_editFont = nullptr;
    SetFocus(g_view);
    InvalidateRect(g_view, nullptr, FALSE);
    uiUpdate();
}

static LRESULT CALLBACK editProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        endTextEdit(true);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_RETURN && GetKeyState(VK_CONTROL) < 0) {
        endTextEdit(true);
        return 0;
    }
    if (msg == WM_CHAR && (wp == 27 || (wp == 10 && GetKeyState(VK_CONTROL) < 0))) return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

static void beginTextEdit(int idx, bool isNew) {
    endTextEdit(true);
    if (idx < 0 || idx >= (int)g_items.size() || g_items[idx].kind != IK_TEXT) return;
    g_editItem = idx;
    g_editNew = isNew;
    g_editBefore = g_items;
    if (isNew) g_editBefore.erase(g_editBefore.begin() + idx);
    Item& it = g_items[idx];
    g_editFont = CreateFontW(-(int)std::lround(it.size * kpx()), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Arial");
    std::wstring t;
    for (wchar_t c : it.text) {
        if (c == L'\n') t += L'\r';
        t += c;
    }
    g_edit = CreateWindowExW(0, L"EDIT", t.c_str(), WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOHSCROLL | ES_WANTRETURN, 0, 0, 10, 10,
                             g_view, (HMENU)50, g_inst, nullptr);
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, 0);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    SetWindowSubclass(g_edit, editProc, 1, 0);
    placeEditor();
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
    InvalidateRect(g_view, nullptr, FALSE);
}

// ---------------------------------------------------------------- items: geometry and drawing
static void itemBox(const Item& it, double& x0, double& y0, double& x1, double& y1) {
    if (it.kind == IK_INK) {
        x0 = y0 = 1e30, x1 = y1 = -1e30;
        for (auto& s : it.strokes)
            for (auto& p : s) x0 = std::min(x0, (double)p.x), y0 = std::min(y0, (double)p.y), x1 = std::max(x1, (double)p.x), y1 = std::max(y1, (double)p.y);
        double pad = it.width / 2 + 1;
        x0 -= pad, y0 -= pad, x1 += pad, y1 += pad;
    } else if (it.kind == IK_HIGHLIGHT) {
        x0 = y0 = 1e30, x1 = y1 = -1e30;
        for (auto& r : it.rects)
            x0 = std::min(x0, (double)r.left), x1 = std::max(x1, (double)r.right), y0 = std::min(y0, (double)r.bottom), y1 = std::max(y1, (double)r.top);
    } else {
        x0 = 0, y0 = 0, x1 = it.w, y1 = it.h;
    }
}

static RECT itemClientRect(const Item& it) {
    double x0, y0, x1, y1;
    itemBox(it, x0, y0, x1, y1);
    Mat m = matMul(it.m, userToClient(it.page));
    double xs[4], ys[4];
    matApply(m, x0, y0, xs[0], ys[0]);
    matApply(m, x1, y0, xs[1], ys[1]);
    matApply(m, x0, y1, xs[2], ys[2]);
    matApply(m, x1, y1, xs[3], ys[3]);
    return {(LONG)std::floor(*std::min_element(xs, xs + 4)), (LONG)std::floor(*std::min_element(ys, ys + 4)),
            (LONG)std::ceil(*std::max_element(xs, xs + 4)), (LONG)std::ceil(*std::max_element(ys, ys + 4))};
}

static Color gc(COLORREF c, BYTE a = 255) { return Color(a, GetRValue(c), GetGValue(c), GetBValue(c)); }

void drawArt(Graphics& g, const Art& a, COLORREF color, const Mat& m) {
    Matrix mx((REAL)m.a, (REAL)m.b, (REAL)m.c, (REAL)m.d, (REAL)m.e, (REAL)m.f);
    g.SetTransform(&mx);
    if (a.isImage()) {
        Bitmap bmp(a.iw, a.ih, a.iw * 4, PixelFormat32bppARGB, const_cast<BYTE*>(a.bgra.data()));
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.DrawImage(&bmp, RectF(0, 0, a.w, a.h));
    }
    for (auto& sh : a.shapes) {
        GraphicsPath path(FillModeWinding);
        PointF cur;
        for (auto& s : sh.segs) {
            if (s.op == 'M') path.StartFigure(), cur = PointF(s.x[0], s.y[0]);
            else if (s.op == 'L') path.AddLine(cur, PointF(s.x[0], s.y[0])), cur = PointF(s.x[0], s.y[0]);
            else if (s.op == 'C') path.AddBezier(cur, PointF(s.x[0], s.y[0]), PointF(s.x[1], s.y[1]), PointF(s.x[2], s.y[2])), cur = PointF(s.x[2], s.y[2]);
            else if (s.op == 'Z') path.CloseFigure();
        }
        if (sh.fill) {
            SolidBrush br(gc(color));
            g.FillPath(&br, &path);
        } else {
            Pen pen(gc(color), sh.width);
            pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            pen.SetLineJoin(LineJoinRound);
            g.DrawPath(&pen, &path);
        }
    }
    g.ResetTransform();
}

static void drawItem(Graphics& g, const Item& it, int idx) {
    Mat u2c = userToClient(it.page);
    Mat c2c = matMul(it.m, u2c);
    if (it.kind == IK_ART && it.art) {
        drawArt(g, *it.art, it.color, matMul(matScale(it.w / it.art->w, it.h / it.art->h), c2c));
    } else if (it.kind == IK_TEXT && idx != g_editItem) {
        Matrix mx((REAL)c2c.a, (REAL)c2c.b, (REAL)c2c.c, (REAL)c2c.d, (REAL)c2c.e, (REAL)c2c.f);
        g.SetTransform(&mx);
        FontFamily ff(L"Arial");
        Font f(&ff, (REAL)it.size, FontStyleRegular, UnitPixel);
        SolidBrush br(gc(it.color));
        size_t s = 0;
        for (int line = 0;; line++) {
            size_t e = it.text.find(L'\n', s);
            std::wstring ln = it.text.substr(s, e == std::wstring::npos ? std::wstring::npos : e - s);
            g.DrawString(ln.c_str(), (INT)ln.size(), &f, PointF(0, (REAL)(line * kLineGap * it.size)), StringFormat::GenericTypographic(), &br);
            if (e == std::wstring::npos) break;
            s = e + 1;
        }
        g.ResetTransform();
    } else if (it.kind == IK_INK) {
        Matrix mx((REAL)c2c.a, (REAL)c2c.b, (REAL)c2c.c, (REAL)c2c.d, (REAL)c2c.e, (REAL)c2c.f);
        g.SetTransform(&mx);
        Pen pen(gc(it.color), it.width);
        pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        pen.SetLineJoin(LineJoinRound);
        for (auto& st : it.strokes) {
            if (st.size() == 1) {
                SolidBrush br(gc(it.color));
                g.FillEllipse(&br, st[0].x - it.width / 2, st[0].y - it.width / 2, it.width, it.width);
                continue;
            }
            std::vector<PointF> pts;
            for (auto& p : st) pts.emplace_back(p.x, p.y);
            g.DrawLines(&pen, pts.data(), (INT)pts.size());
        }
        g.ResetTransform();
    } else if (it.kind == IK_HIGHLIGHT) {
        SolidBrush br(gc(it.color, 100));
        for (auto& r : it.rects) {
            double x0, y0, x1, y1;
            matApply(u2c, r.left, r.top, x0, y0);
            matApply(u2c, r.right, r.bottom, x1, y1);
            g.FillRectangle(&br, (REAL)std::min(x0, x1), (REAL)std::min(y0, y1), (REAL)std::fabs(x1 - x0), (REAL)std::fabs(y1 - y0));
        }
    }
}

// which handle of the selected item is at (x, y): 0..3 corners, -1 none
static int handleAt(int x, int y) {
    if (g_selItem < 0 || g_items[g_selItem].kind == IK_HIGHLIGHT) return -1;
    RECT r = itemClientRect(g_items[g_selItem]);
    POINT c[4] = {{r.left, r.top}, {r.right, r.top}, {r.left, r.bottom}, {r.right, r.bottom}};
    int t = S(6);
    for (int i = 0; i < 4; i++)
        if (std::abs(x - c[i].x) <= t && std::abs(y - c[i].y) <= t) return i;
    return -1;
}

static int itemAt(int x, int y) {
    for (int i = (int)g_items.size() - 1; i >= 0; i--) {
        if (g_items[i].page < 0 || g_items[i].page >= (int)g_geo.size()) continue;
        RECT r = itemClientRect(g_items[i]);
        InflateRect(&r, S(2), S(2));
        if (PtInRect(&r, {x, y})) return i;
    }
    return -1;
}

// apply a client-space transform to an item (move/scale on screen)
static void itemTransform(Item& it, const Mat& client) {
    Mat u2c = userToClient(it.page);
    it.m = matMul(it.m, matMul(matMul(u2c, client), matInv(u2c)));
}

// ---------------------------------------------------------------- painting
static HDC g_back = nullptr;
static HBITMAP g_backBmp = nullptr;
static int g_backW = 0, g_backH = 0;

static void ensureBack(HDC dc) {
    if (g_back && g_backW >= g_cw && g_backH >= g_ch) return;
    if (g_back) DeleteDC(g_back), DeleteObject(g_backBmp);
    g_backW = std::max(g_cw, 1), g_backH = std::max(g_ch, 1);
    g_back = CreateCompatibleDC(dc);
    g_backBmp = CreateCompatibleBitmap(dc, g_backW, g_backH);
    SelectObject(g_back, g_backBmp);
}

static bool g_workPosted = false;
static void kick() {
    if (!g_workPosted) g_workPosted = PostMessageW(g_view, WM_APP_WORK, 0, 0);
}

static int g_mouseX = -1, g_mouseY = -1;
static std::vector<Pt> g_stroke;  // ink being drawn, client coordinates
static int g_strokePage = -1;

static void paint(HDC dc) {
    ensureBack(dc);
    HDC b = g_back;
    RECT all{0, 0, g_cw, g_ch};
    HBRUSH canvas = CreateSolidBrush(T.canvas);
    FillRect(b, &all, canvas);
    DeleteObject(canvas);
    if (g_geo.empty()) {
        SetBkMode(b, TRANSPARENT);
        SetTextColor(b, T.dim);
        SelectObject(b, g_font);
        DrawTextW(b, L"Open a PDF (Ctrl+O) or drop one here", -1, &all, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        BitBlt(dc, 0, 0, g_cw, g_ch, b, 0, 0, SRCCOPY);
        return;
    }
    int first = std::max(0, pageAtY(g_sy) - 1), last = (int)g_geo.size() - 1;
    HDC mem = CreateCompatibleDC(dc);
    bool missing = false;
    HBRUSH shadow = CreateSolidBrush(g_dark ? RGB(20, 20, 20) : RGB(200, 200, 200));
    for (int p = first; p <= last; p++) {
        auto& g = g_geo[p];
        if (g.y - g_sy > g_ch) break;
        if (g.y + g.h - g_sy < 0) continue;
        int px = g.x - g_sx, py = g.y - g_sy;
        RECT sh{px + 1, py + 1, px + g.w + 2, py + g.h + 2};
        FillRect(b, &sh, shadow);
        // thumbnail as a placeholder while tiles render
        auto th = g_thumbs.find(p);
        int tx0 = std::max(0, -px) / TS, ty0 = std::max(0, -py) / TS;
        int tx1 = std::min(g.w - 1, g_cw - px) / TS, ty1 = std::min(g.h - 1, g_ch - py) / TS;
        for (int ty = ty0; ty <= ty1; ty++)
            for (int tx = tx0; tx <= tx1; tx++) {
                auto it = g_tiles.find(tileKey(p, tx, ty));
                int x = px + tx * TS, y = py + ty * TS;
                int w = std::min(TS, g.w - tx * TS), h = std::min(TS, g.h - ty * TS);
                if (it != g_tiles.end() && it->second.w == w && it->second.h == h) {
                    SelectObject(mem, it->second.bmp);
                    BitBlt(b, x, y, w, h, mem, 0, 0, SRCCOPY);
                    it->second.use = ++g_tick;
                    if (it->second.dirty) missing = true;
                } else {
                    missing = true;
                    if (th != g_thumbs.end()) {
                        SelectObject(mem, th->second.bmp);
                        SetStretchBltMode(b, HALFTONE);
                        double sx = th->second.w / (double)g.w, sy = th->second.h / (double)g.h;
                        StretchBlt(b, x, y, w, h, mem, (int)(tx * TS * sx), (int)(ty * TS * sy), std::max(1, (int)(w * sx)),
                                   std::max(1, (int)(h * sy)), SRCCOPY);
                    } else {
                        RECT r{x, y, x + w, y + h};
                        FillRect(b, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
                    }
                }
            }
    }
    DeleteObject(shadow);
    DeleteDC(mem);

    Graphics g(b);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    auto visible = [&](int p) {
        auto& q = g_geo[p];
        return q.y - g_sy < g_ch && q.y + q.h - g_sy > 0;
    };
    // search hits
    if (!g_hits.empty()) {
        SolidBrush hit(Color(110, 255, 210, 0)), cur(Color(150, 255, 120, 0));
        for (size_t i = 0; i < g_hits.size(); i++) {
            auto& h = g_hits[i];
            if (!visible(h.page)) continue;
            Loaded* l = loadPage(h.page);
            if (!l || !l->t) continue;
            Mat m = userToClient(h.page);
            int n = FPDFText_CountRects(l->t, h.start, h.count);
            for (int r = 0; r < n; r++) {
                double L, Tt, R, B, x0, y0, x1, y1;
                FPDFText_GetRect(l->t, r, &L, &Tt, &R, &B);
                matApply(m, L, Tt, x0, y0);
                matApply(m, R, B, x1, y1);
                g.FillRectangle((int)i == g_hitCur ? &cur : &hit, (REAL)std::min(x0, x1), (REAL)std::min(y0, y1), (REAL)std::fabs(x1 - x0),
                                (REAL)std::fabs(y1 - y0));
            }
        }
    }
    // text selection
    if (!selEmpty()) {
        SolidBrush sel(Color(90, 0, 120, 215));
        TPos a, bb;
        selOrdered(a, bb);
        for (int p = std::max(a.page, first); p <= bb.page; p++) {
            if (!visible(p)) {
                if (g_geo[p].y - g_sy > g_ch) break;
                continue;
            }
            int s, c;
            if (!selRange(p, s, c)) continue;
            Loaded* l = loadPage(p);
            Mat m = userToClient(p);
            int n = FPDFText_CountRects(l->t, s, c);
            for (int r = 0; r < n; r++) {
                double L, Tt, R, B, x0, y0, x1, y1;
                FPDFText_GetRect(l->t, r, &L, &Tt, &R, &B);
                matApply(m, L, Tt, x0, y0);
                matApply(m, R, B, x1, y1);
                g.FillRectangle(&sel, (REAL)std::min(x0, x1), (REAL)std::min(y0, y1), (REAL)std::fabs(x1 - x0), (REAL)std::fabs(y1 - y0));
            }
        }
    }
    // placed items
    for (size_t i = 0; i < g_items.size(); i++)
        if (g_items[i].page >= 0 && g_items[i].page < (int)g_geo.size() && visible(g_items[i].page)) drawItem(g, g_items[i], (int)i);
    if (g_selItem >= 0 && g_selItem < (int)g_items.size() && g_selItem != g_editItem) {
        RECT r = itemClientRect(g_items[g_selItem]);
        Pen pen(gc(T.accent), (REAL)std::max(1, S(1)));
        pen.SetDashStyle(DashStyleDash);
        g.DrawRectangle(&pen, (REAL)r.left - 2, (REAL)r.top - 2, (REAL)(r.right - r.left + 4), (REAL)(r.bottom - r.top + 4));
        if (g_items[g_selItem].kind != IK_HIGHLIGHT) {
            SolidBrush fill(Color(255, 255, 255, 255));
            Pen solid(gc(T.accent), (REAL)std::max(1, S(1)));
            int t = S(4);
            POINT c[4] = {{r.left, r.top}, {r.right, r.top}, {r.left, r.bottom}, {r.right, r.bottom}};
            for (auto& q : c) {
                g.FillRectangle(&fill, q.x - t, q.y - t, 2 * t, 2 * t);
                g.DrawRectangle(&solid, q.x - t, q.y - t, 2 * t, 2 * t);
            }
        }
    }
    // ink being drawn
    if (g_stroke.size() >= 1) {
        Pen pen(gc(g_inkColor), (REAL)(2 * kpx()));
        pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        pen.SetLineJoin(LineJoinRound);
        std::vector<PointF> pts;
        for (auto& p : g_stroke) pts.emplace_back(p.x, p.y);
        if (pts.size() == 1) pts.push_back(PointF(pts[0].X + 0.5f, pts[0].Y));
        g.DrawLines(&pen, pts.data(), (INT)pts.size());
    }
    // artwork waiting to be placed follows the pointer
    if (g_tool == TOOL_PLACE && g_mouseX >= 0) {
        double ux, uy;
        if (hitPage(g_mouseX, g_mouseY, ux, uy) >= 0) {
            double k = kpx();
            if (g_placeArt) {
                double w = g_placeArt->w * k, h = g_placeArt->h * k;
                drawArt(g, *g_placeArt, g_placeArt->color, {w / g_placeArt->w, 0, 0, h / g_placeArt->h, g_mouseX - w / 2, g_mouseY - h / 2});
            } else if (!g_placeText.empty()) {
                FontFamily ff(L"Arial");
                Font f(&ff, (REAL)(12 * k), FontStyleRegular, UnitPixel);
                SolidBrush br(gc(g_inkColor, 200));
                g.DrawString(g_placeText.c_str(), -1, &f, PointF((REAL)g_mouseX, (REAL)(g_mouseY - 6 * k)), StringFormat::GenericTypographic(), &br);
            }
        }
    }
    BitBlt(dc, 0, 0, g_cw, g_ch, b, 0, 0, SRCCOPY);
    if (missing) kick();
}

// One unit of background work: a visible tile, then search, thumbnails, nearby tiles.
static bool work() {
    if (g_geo.empty()) return false;
    // 1. visible tiles, nearest to the centre first
    int best = -1, btx = 0, bty = 0;
    long bestD = LONG_MAX;
    int first = std::max(0, pageAtY(g_sy) - 1);
    for (int p = first; p < (int)g_geo.size(); p++) {
        auto& g = g_geo[p];
        if (g.y - g_sy > g_ch) break;
        int px = g.x - g_sx, py = g.y - g_sy;
        if (py + g.h < 0) continue;
        int tx0 = std::max(0, -px) / TS, ty0 = std::max(0, -py) / TS;
        int tx1 = std::min(g.w - 1, g_cw - px) / TS, ty1 = std::min(g.h - 1, g_ch - py) / TS;
        for (int ty = ty0; ty <= ty1; ty++)
            for (int tx = tx0; tx <= tx1; tx++) {
                auto it = g_tiles.find(tileKey(p, tx, ty));
                int w = std::min(TS, g.w - tx * TS), h = std::min(TS, g.h - ty * TS);
                if (it != g_tiles.end() && !it->second.dirty && it->second.w == w && it->second.h == h) continue;
                long dx = px + tx * TS + TS / 2 - g_cw / 2, dy = py + ty * TS + TS / 2 - g_ch / 2;
                long d = dx * dx + dy * dy;
                if (d < bestD) bestD = d, best = p, btx = tx, bty = ty;
            }
    }
    if (best >= 0) {
        renderTile(best, btx, bty);
        auto& g = g_geo[best];
        RECT r{g.x - g_sx + btx * TS, g.y - g_sy + bty * TS, g.x - g_sx + (btx + 1) * TS, g.y - g_sy + (bty + 1) * TS};
        InvalidateRect(g_view, &r, FALSE);
        return true;
    }
    // 2. search, a few pages per step
    if (g_scanning) {
        DWORD t0 = GetTickCount();
        while (g_scanning && GetTickCount() - t0 < 30) {
            int p = g_scanPage++;
            if (p >= (int)g_geo.size()) {
                g_scanning = false;
                break;
            }
            FPDF_PAGE page = nullptr;
            FPDF_TEXTPAGE tp = nullptr;
            bool temp = true;
            for (auto& l : g_lp)
                if (l.i == p) page = l.p, tp = l.t, temp = false;
            if (!page) page = FPDF_LoadPage(g_doc.doc, p), tp = page ? FPDFText_LoadPage(page) : nullptr;
            if (tp) {
                FPDF_SCHHANDLE sh = FPDFText_FindStart(tp, reinterpret_cast<FPDF_WIDESTRING>(g_query.c_str()), 0, 0);
                while (sh && FPDFText_FindNext(sh)) g_hits.push_back({p, FPDFText_GetSchResultIndex(sh), FPDFText_GetSchCount(sh)});
                if (sh) FPDFText_FindClose(sh);
            }
            if (temp) {
                if (tp) FPDFText_ClosePage(tp);
                if (page) FPDF_ClosePage(page);
            }
            // the first hit at or after the current page becomes current as soon as it is found
            if (g_wantDir && g_hitCur < 0) {
                for (size_t i = 0; i < g_hits.size(); i++)
                    if (g_hits[i].page >= g_cur) {
                        g_hitCur = (int)i;
                        break;
                    }
                if (g_hitCur >= 0) {
                    g_wantDir = 0;
                    viewFind(g_query, 2);
                }
            }
        }
        if (!g_scanning && g_wantDir && g_hitCur < 0 && !g_hits.empty()) {
            g_hitCur = 0;  // wrapped around
            g_wantDir = 0;
            viewFind(g_query, 2);
        }
        std::wstring s;
        if (g_hits.empty()) s = g_scanning ? L"Searching…" : L"No results";
        else s = std::to_wstring(g_hitCur + 1) + L" of " + std::to_wstring(g_hits.size()) + (g_scanning ? L"+" : L"");
        setStatus(s);
        InvalidateRect(g_view, nullptr, FALSE);
        return true;
    }
    // 3. thumbnails the sidebar asked for
    while (!g_thumbWant.empty()) {
        int p = *g_thumbWant.begin();
        g_thumbWant.erase(g_thumbWant.begin());
        if (p < (int)g_geo.size() && !g_thumbs.count(p)) {
            renderThumb(p);
            sideInvalidate();
            return true;
        }
    }
    // 4. the tiles just above and below the view, so scrolling shows finished pages
    for (int dir : {1, -1}) {
        int y = dir > 0 ? g_sy + g_ch + TS / 2 : g_sy - TS / 2;
        int p = pageAtY(y);
        if (p < 0 || y < 0 || y > g_docH) continue;
        auto& g = g_geo[p];
        int ty = std::clamp((y - g.y) / TS, 0, (g.h - 1) / TS);
        int px = g.x - g_sx;
        int tx0 = std::max(0, -px) / TS, tx1 = std::min(g.w - 1, g_cw - px) / TS;
        for (int tx = tx0; tx <= tx1; tx++) {
            auto it = g_tiles.find(tileKey(p, tx, ty));
            if (it == g_tiles.end() || it->second.dirty) {
                if (g_tiles.size() + 4 > MAX_TILES) return false;
                renderTile(p, tx, ty);
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------- document lifetime
static void resetView() {
    g_items.clear();
    g_undo.clear();
    g_redo.clear();
    g_selItem = -1;
    g_inkItem = -1;
    selClear();
    searchReset();
    setStatus(L"");
}

static void adopt(Doc& d) {
    g_doc = d;
    d = Doc{};
    initForms();
    if (g_form) {
        FORM_DoDocumentJSAction(g_form);
        FORM_DoDocumentOpenAction(g_form);
    }
    loadSizes();
    tilesClear();
    thumbsClear();
}

void viewClose() {
    endTextEdit(true);
    flushPages();
    exitForms();
    tilesClear();
    thumbsClear();
    docClose(g_doc);
    g_geo.clear();
    resetView();
    g_dirty = false;
    g_cur = 0;
    g_sx = g_sy = 0;
    layout();
    InvalidateRect(g_view, nullptr, FALSE);
    sideRebuild();
    uiUpdate();
}

static unsigned long openWithPassword(Doc& d, const std::wstring& path, std::shared_ptr<std::vector<char>> mem) {
    std::string pw;
    bool retry = false;
    for (;;) {
        unsigned long e = mem ? docOpenMem(d, mem, pw) : docOpenFile(d, path, pw);
        if (e == FPDF_ERR_PASSWORD && !pw.empty()) {  // older encryption expects Latin-1 bytes
            std::wstring w = fromUtf8(pw);
            int n = WideCharToMultiByte(1252, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
            std::string latin(n, '\0');
            WideCharToMultiByte(1252, 0, w.c_str(), (int)w.size(), latin.data(), n, nullptr, nullptr);
            if (latin != pw) e = mem ? docOpenMem(d, mem, latin) : docOpenFile(d, path, latin);
        }
        if (e != FPDF_ERR_PASSWORD) return e;
        if (!askPassword(g_main, path, retry, pw)) return (unsigned long)-1;
        retry = true;
    }
}

bool viewOpen(const std::wstring& path) {
    Doc d;
    unsigned long e = openWithPassword(d, path, nullptr);
    if (e == (unsigned long)-1) return false;
    if (e != FPDF_ERR_SUCCESS) {
        std::wstring msg = errText(e) + L"\n\n" + path;
        MessageBoxW(g_main, msg.c_str(), L"Dokvy", MB_OK | MB_ICONWARNING);
        return false;
    }
    viewClose();
    adopt(d);
    g_fit = g_fit == FIT_NONE ? FIT_WIDTH : g_fit;
    g_cur = 0;
    g_sx = g_sy = 0;
    layout();
    SHAddToRecentDocs(SHARD_PATHW, path.c_str());
    sideRebuild();
    uiUpdate();
    InvalidateRect(g_view, nullptr, FALSE);
    return true;
}

void viewAdoptNew(FPDF_DOCUMENT doc) {
    viewClose();
    g_doc.doc = doc;
    g_doc.canIncremental = false;
    Doc d = g_doc;
    g_doc = Doc{};
    adopt(d);
    g_dirty = true;
    layout();
    sideRebuild();
    uiUpdate();
    InvalidateRect(g_view, nullptr, FALSE);
}

// Replace the open document with a snapshot (undo/redo); keeps position, path and password.
static bool reloadFromMem(std::shared_ptr<std::vector<char>> mem) {
    endTextEdit(true);
    flushPages();
    exitForms();
    Doc d;
    d.path = g_doc.path;
    unsigned long e = docOpenMem(d, mem, g_doc.password);
    if (e != FPDF_ERR_SUCCESS) {
        initForms();
        return false;
    }
    d.password = g_doc.password;
    bool inc = g_doc.canIncremental;
    docClose(g_doc);
    adopt(d);
    g_doc.canIncremental = inc && g_doc.canIncremental;
    g_cur = std::min(g_cur, (int)g_geo.size() - 1);
    layout();
    sideRebuild();
    InvalidateRect(g_view, nullptr, FALSE);
    return true;
}

bool viewHasDoc() { return g_doc.doc != nullptr; }
int viewPageCount() { return (int)g_geo.size(); }
int viewCurrentPage() { return g_cur; }
double viewZoom() { return g_zoom; }
int viewFit() { return g_fit; }

std::wstring viewTitle() {
    if (!g_doc.doc) return L"";
    if (g_doc.path.empty()) return L"Untitled.pdf";
    size_t s = g_doc.path.find_last_of(L"\\/");
    return s == std::wstring::npos ? g_doc.path : g_doc.path.substr(s + 1);
}

void viewGoTo(int page) {
    if (g_geo.empty()) return;
    page = std::clamp(page, 0, (int)g_geo.size() - 1);
    int gap = S(10);
    g_cur = page;
    if (g_fit == FIT_PAGE) layout();
    scrollTo(g_sx, g_geo[page].y - gap);
    g_cur = page;
    uiUpdate();
    sideInvalidate();
}

void viewSetZoom(double z, int fit) {
    if (g_geo.empty()) {
        g_fit = fit;
        return;
    }
    endTextEdit(true);
    g_fit = fit;
    if (fit == FIT_NONE) g_zoom = std::clamp(z, 0.1, 16.0);
    if (fit == FIT_PAGE) {
        relayoutKeeping(0, 0);
        viewGoTo(g_cur);
    } else {
        relayoutKeeping(g_cw / 2, 0);
    }
    uiUpdate();
}

void viewZoomStep(int dir) {
    static const double steps[] = {0.1, 0.25, 0.33, 0.5, 0.67, 0.75, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2, 2.5, 3, 4, 5, 6, 8, 10, 12, 16};
    double z = g_zoom;
    double next = z;
    if (dir > 0) {
        for (double s : steps)
            if (s > z + 1e-3) { next = s; break; }
    } else {
        for (int i = (int)std::size(steps) - 1; i >= 0; i--)
            if (steps[i] < z - 1e-3) { next = steps[i]; break; }
    }
    viewSetZoom(next, FIT_NONE);
}

// ---------------------------------------------------------------- tools and items
void viewSetTool(Tool t) {
    endTextEdit(true);
    if (t != TOOL_PLACE) g_placeArt = nullptr, g_placeText.clear();
    g_tool = t;
    g_inkItem = -1;
    if (t != TOOL_SELECT && t != TOOL_HIGHLIGHT) selClear();
    InvalidateRect(g_view, nullptr, FALSE);
    uiUpdate();
}

void viewPlace(std::shared_ptr<const Art> art) {
    if (!g_doc.doc || !art) return;
    viewSetTool(TOOL_PLACE);
    g_placeArt = std::move(art);
    g_placeText.clear();
    SetFocus(g_view);
}

void viewPlaceText(const std::wstring& text) {
    if (!g_doc.doc) return;
    viewSetTool(TOOL_PLACE);
    g_placeArt = nullptr;
    g_placeText = text;
    SetFocus(g_view);
}

// new item whose content box has its top-left at client point (x, y), upright on screen
static Item newItemAt(int page, double x, double y) {
    Item it;
    it.page = page;
    double k = kpx();
    Mat contentToClient{k, 0, 0, k, x, y};
    it.m = matMul(contentToClient, matInv(userToClient(page)));
    return it;
}

static void selectItem(int i) {
    g_selItem = i;
    InvalidateRect(g_view, nullptr, FALSE);
    uiUpdate();
}

static void placeAt(int x, int y) {
    double ux, uy;
    int p = hitPage(x, y, ux, uy);
    if (p < 0) return;
    pushUndoItems();
    double k = kpx();
    if (g_placeArt) {
        Item it = newItemAt(p, x - g_placeArt->w * k / 2, y - g_placeArt->h * k / 2);
        it.kind = IK_ART;
        it.art = g_placeArt;
        it.w = g_placeArt->w, it.h = g_placeArt->h;
        it.color = g_placeArt->color;
        g_items.push_back(it);
    } else {
        Item it = newItemAt(p, x, y - 6 * k);
        it.kind = IK_TEXT;
        it.text = g_placeText;
        it.size = 12;
        it.color = g_inkColor;
        textMeasure(it);
        g_items.push_back(it);
    }
    viewSetTool(TOOL_SELECT);
    selectItem((int)g_items.size() - 1);
    changed();
}

void viewHighlightSelection() {
    if (selEmpty()) {
        viewSetTool(TOOL_HIGHLIGHT);
        return;
    }
    TPos a, b;
    selOrdered(a, b);
    pushUndoItems();
    for (int p = a.page; p <= b.page; p++) {
        int s, c;
        if (!selRange(p, s, c)) continue;
        Loaded* l = loadPage(p);
        Item it;
        it.kind = IK_HIGHLIGHT;
        it.page = p;
        it.color = RGB(255, 226, 0);
        int n = FPDFText_CountRects(l->t, s, c);
        for (int r = 0; r < n; r++) {
            double L, Tt, R, B;
            FPDFText_GetRect(l->t, r, &L, &Tt, &R, &B);
            it.rects.push_back({(float)L, (float)Tt, (float)R, (float)B});
        }
        if (!it.rects.empty()) g_items.push_back(it);
    }
    selClear();
    changed();
    InvalidateRect(g_view, nullptr, FALSE);
}

void viewDeleteSelected() {
    if (g_selItem < 0 || g_selItem >= (int)g_items.size()) return;
    pushUndoItems();
    g_items.erase(g_items.begin() + g_selItem);
    g_selItem = -1;
    g_inkItem = -1;
    changed();
    InvalidateRect(g_view, nullptr, FALSE);
}

bool viewCanUndo() { return !g_undo.empty(); }
bool viewCanRedo() { return !g_redo.empty(); }

static void restore(std::vector<Snap>& from, std::vector<Snap>& to) {
    if (from.empty()) return;
    endTextEdit(true);
    Snap s = from.back();
    from.pop_back();
    Snap cur{s.pdf ? docSnapshot() : nullptr, g_items};
    if (s.pdf && !cur.pdf) return;
    to.push_back(cur);
    if (s.pdf) reloadFromMem(s.pdf);
    g_items = s.items;
    g_selItem = -1;
    g_inkItem = -1;
    changed();
    InvalidateRect(g_view, nullptr, FALSE);
}
void viewUndo() {
    if (focusedFormPage() >= 0) {
        FORM_Undo(g_form, loadPage(focusedFormPage())->p);
        return;
    }
    restore(g_undo, g_redo);
}
void viewRedo() {
    if (focusedFormPage() >= 0) {
        FORM_Redo(g_form, loadPage(focusedFormPage())->p);
        return;
    }
    restore(g_redo, g_undo);
}

bool viewHasSelection() { return !selEmpty() || g_selItem >= 0; }

static void setClipboard(const std::wstring& s) {
    if (s.empty() || !OpenClipboard(g_main)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (h) {
        memcpy(GlobalLock(h), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    CloseClipboard();
}
static std::wstring getClipboard() {
    std::wstring s;
    if (!OpenClipboard(g_main)) return s;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(h)) s = p;
        GlobalUnlock(h);
    }
    CloseClipboard();
    return s;
}

void viewCopy() {
    int fp = focusedFormPage();
    if (fp >= 0) {
        FPDF_PAGE p = loadPage(fp)->p;
        unsigned long n = FORM_GetSelectedText(g_form, p, nullptr, 0);
        std::vector<unsigned short> buf(n / 2 + 1);
        FORM_GetSelectedText(g_form, p, buf.data(), n);
        setClipboard(fromUtf16(buf.data(), n / 2));
        return;
    }
    setClipboard(selText());
}

void viewSelectAll() {
    Loaded* l = loadPage(g_cur);
    if (!l || !l->t) return;
    g_selA = {g_cur, 0};
    g_selB = {g_cur, FPDFText_CountChars(l->t)};
    InvalidateRect(g_view, nullptr, FALSE);
    uiUpdate();
}

bool viewWantsKeys() { return (g_edit && GetFocus() == g_edit) || (GetFocus() == g_view && focusedFormPage() >= 0); }

// ---------------------------------------------------------------- search
static void showHit() {
    if (g_hitCur < 0 || g_hitCur >= (int)g_hits.size()) return;
    auto& h = g_hits[g_hitCur];
    Loaded* l = loadPage(h.page);
    if (!l || !l->t) return;
    double L, Tt, R, B, x, y;
    if (FPDFText_CountRects(l->t, h.start, h.count) > 0 && FPDFText_GetRect(l->t, 0, &L, &Tt, &R, &B)) {
        matApply(userToClient(h.page), (L + R) / 2, (Tt + B) / 2, x, y);
        int nx = g_sx, ny = g_sy;
        if (x < S(40) || x > g_cw - S(40)) nx = g_sx + (int)x - g_cw / 2;
        if (y < S(40) || y > g_ch - S(40)) ny = g_sy + (int)y - g_ch / 3;
        scrollTo(nx, ny);
    } else {
        viewGoTo(h.page);
    }
    std::wstring s = std::to_wstring(g_hitCur + 1) + L" of " + std::to_wstring(g_hits.size()) + (g_scanning ? L"+" : L"");
    setStatus(s);
    InvalidateRect(g_view, nullptr, FALSE);
}

void viewFind(const std::wstring& q, int dir) {
    if (!g_doc.doc) return;
    if (dir == 2) return showHit();  // internal: a hit was found while scanning
    if (q.empty()) {
        viewFindClose();
        return;
    }
    if (q != g_query || dir == 0) {
        searchReset();
        g_query = q;
        g_scanning = true;
        g_scanPage = 0;
        g_wantDir = 1;
        setStatus(L"Searching…");
        kick();
        return;
    }
    if (g_hits.empty()) {
        if (g_scanning) g_wantDir = dir;
        return;
    }
    g_hitCur = g_hitCur < 0 ? 0 : (g_hitCur + dir + (int)g_hits.size()) % (int)g_hits.size();
    showHit();
}

void viewFindClose() {
    searchReset();
    setStatus(L"");
    InvalidateRect(g_view, nullptr, FALSE);
}

// ---------------------------------------------------------------- page operations
static void afterPageOp() {
    loadSizes();
    tilesClear();
    thumbsClear();
    searchReset();
    selClear();
    g_selItem = -1;
    g_inkItem = -1;
    g_cur = std::clamp(g_cur, 0, std::max(0, (int)g_geo.size() - 1));
    layout();
    sideRebuild();
    changed();
    InvalidateRect(g_view, nullptr, FALSE);
}

void viewRotatePages(const std::vector<int>& pages, int quarter) {
    if (!g_doc.doc || pages.empty()) return;
    endTextEdit(true);
    if (!pushUndoDoc()) return;
    flushPages();
    for (int i : pages) {
        FPDF_PAGE p = FPDF_LoadPage(g_doc.doc, i);
        if (!p) continue;
        FPDFPage_SetRotation(p, ((FPDFPage_GetRotation(p) + quarter) % 4 + 4) % 4);
        FPDF_ClosePage(p);
    }
    afterPageOp();
}

void viewDeletePages(const std::vector<int>& pages) {
    if (!g_doc.doc || pages.empty()) return;
    if ((int)pages.size() >= (int)g_geo.size()) {
        MessageBoxW(g_main, L"A PDF must keep at least one page.", L"Dokvy", MB_OK | MB_ICONINFORMATION);
        return;
    }
    endTextEdit(true);
    if (!pushUndoDoc()) return;
    flushPages();
    std::vector<int> sorted = pages;
    std::sort(sorted.rbegin(), sorted.rend());
    for (int i : sorted) FPDFPage_Delete(g_doc.doc, i);
    // drop items on deleted pages, renumber the rest
    std::vector<Item> kept;
    for (auto& it : g_items) {
        if (std::binary_search(pages.begin(), pages.end(), it.page) || std::count(pages.begin(), pages.end(), it.page)) continue;
        int shift = 0;
        for (int i : pages) shift += i < it.page;
        Item n = it;
        n.page -= shift;
        kept.push_back(n);
    }
    g_items = kept;
    afterPageOp();
}

void viewMovePages(const std::vector<int>& pages, int dest) {
    if (!g_doc.doc || pages.empty()) return;
    int n = (int)g_geo.size();
    std::vector<int> moved = pages;
    std::sort(moved.begin(), moved.end());
    // new order: the rest with the moved pages inserted at `dest` (counted among the rest)
    std::vector<int> rest;
    for (int i = 0; i < n; i++)
        if (!std::binary_search(moved.begin(), moved.end(), i)) rest.push_back(i);
    dest = std::clamp(dest, 0, (int)rest.size());
    std::vector<int> order(rest.begin(), rest.begin() + dest);
    order.insert(order.end(), moved.begin(), moved.end());
    order.insert(order.end(), rest.begin() + dest, rest.end());
    bool same = true;
    for (int i = 0; i < n; i++) same &= order[i] == i;
    if (same) return;
    endTextEdit(true);
    if (!pushUndoDoc()) return;
    flushPages();
    if (!FPDF_MovePages(g_doc.doc, moved.data(), (unsigned long)moved.size(), dest)) return;
    std::vector<int> where(n);
    for (int i = 0; i < n; i++) where[order[i]] = i;
    for (auto& it : g_items) it.page = where[it.page];
    int cur = where[std::clamp(g_cur, 0, n - 1)];
    afterPageOp();
    sideSelect(where[moved[0]]);
    viewGoTo(cur);
}

void viewInsertFile(const std::wstring& path, int index) {
    if (!g_doc.doc) return;
    endTextEdit(true);
    Doc src;
    if (isImageFile(path)) {
        if (!pushUndoDoc()) return;
        flushPages();
        if (!appendImagePage(g_doc.doc, path, index)) {
            g_undo.pop_back();
            MessageBoxW(g_main, (L"This picture could not be read:\n" + path).c_str(), L"Dokvy", MB_OK | MB_ICONWARNING);
            return;
        }
    } else {
        unsigned long e = openWithPassword(src, path, nullptr);
        if (e == (unsigned long)-1) return;
        if (e != FPDF_ERR_SUCCESS) {
            MessageBoxW(g_main, (errText(e) + L"\n\n" + path).c_str(), L"Dokvy", MB_OK | MB_ICONWARNING);
            return;
        }
        if (!pushUndoDoc()) {
            docClose(src);
            return;
        }
        flushPages();
        int added = FPDF_GetPageCount(src.doc);
        bool ok = FPDF_ImportPages(g_doc.doc, src.doc, nullptr, index);
        docClose(src);
        if (!ok) {
            g_undo.pop_back();
            MessageBoxW(g_main, L"The pages could not be inserted.", L"Dokvy", MB_OK | MB_ICONWARNING);
            return;
        }
        for (auto& it : g_items)
            if (it.page >= index) it.page += added;
    }
    afterPageOp();
    viewGoTo(index);
}

// A temporary copy of the document with the placed items written in (for extracting and printing)
static FPDF_DOCUMENT materialize(std::shared_ptr<std::vector<char>>& keep, bool always = false) {
    if (g_form) FORM_ForceToKillFocus(g_form);
    if (g_items.empty() && !always) return nullptr;
    keep = docSnapshot();
    if (!keep) return nullptr;
    FPDF_DOCUMENT d = FPDF_LoadMemDocument64(keep->data(), keep->size(), g_doc.password.empty() ? nullptr : g_doc.password.c_str());
    if (d) applyItems(d, g_items);
    return d;
}

bool viewExtractPages(const std::vector<int>& pages, const std::wstring& path) {
    if (!g_doc.doc || pages.empty()) return false;
    endTextEdit(true);
    std::shared_ptr<std::vector<char>> keep;
    FPDF_DOCUMENT tmp = materialize(keep);
    FPDF_DOCUMENT src = tmp ? tmp : g_doc.doc;
    FPDF_DOCUMENT out = FPDF_CreateNewDocument();
    std::vector<int> idx = pages;
    bool ok = FPDF_ImportPagesByIndex(out, src, idx.data(), (unsigned long)idx.size(), 0);
    std::wstring err;
    if (ok) ok = docWriteFile(out, FPDF_NO_INCREMENTAL, path, err);
    FPDF_CloseDocument(out);
    if (tmp) FPDF_CloseDocument(tmp);
    if (!ok) MessageBoxW(g_main, (L"The pages could not be saved.\n\n" + err).c_str(), L"Dokvy", MB_OK | MB_ICONWARNING);
    return ok;
}

// ---------------------------------------------------------------- save
bool viewSave(bool saveAs) {
    if (!g_doc.doc) return false;
    endTextEdit(true);
    std::wstring path = g_doc.path;
    if (saveAs || path.empty()) {
        wchar_t file[MAX_PATH] = {};
        std::wstring name = viewTitle();
        wcsncpy_s(file, name.c_str(), _TRUNCATE);
        OPENFILENAMEW of{sizeof of};
        of.hwndOwner = g_main;
        of.lpstrFilter = L"PDF document (*.pdf)\0*.pdf\0";
        of.lpstrFile = file;
        of.nMaxFile = MAX_PATH;
        of.lpstrDefExt = L"pdf";
        of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOREADONLYRETURN;
        if (!GetSaveFileNameW(&of)) return false;
        path = file;
    } else if (!g_dirty) {
        return true;
    }
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    flushPages();
    bool wrote = g_items.empty() || applyItems(g_doc.doc, g_items);
    g_items.clear();  // they are part of the document now
    g_selItem = -1;
    g_inkItem = -1;
    std::wstring err;
    wrote = wrote && docWriteFile(g_doc.doc, g_doc.canIncremental ? FPDF_INCREMENTAL : FPDF_NO_INCREMENTAL, path, err);
    SetCursor(old);
    if (!wrote) {
        tilesClear();
        thumbsClear();
        InvalidateRect(g_view, nullptr, FALSE);
        MessageBoxW(g_main, (L"The document could not be saved.\n\n" + err).c_str(), L"Dokvy", MB_OK | MB_ICONWARNING);
        changed();
        return false;
    }
    // continue from the saved file
    int cur = g_cur, sx = g_sx, sy = g_sy;
    std::string pw = g_doc.password;
    exitForms();
    Doc d;
    unsigned long e = docOpenFile(d, path, pw);
    docClose(g_doc);
    if (e != FPDF_ERR_SUCCESS) {
        g_geo.clear();
        resetView();
        layout();
        sideRebuild();
        MessageBoxW(g_main, (L"The file was saved, but could not be reopened.\n\n" + errText(e)).c_str(), L"Dokvy", MB_OK | MB_ICONWARNING);
        return true;
    }
    adopt(d);
    g_undo.clear();
    g_redo.clear();
    g_dirty = false;
    g_cur = cur;
    layout();
    g_sx = sx, g_sy = sy;
    clampScroll();
    updateScrollbars();
    SHAddToRecentDocs(SHARD_PATHW, path.c_str());
    sideRebuild();
    uiUpdate();
    InvalidateRect(g_view, nullptr, FALSE);
    return true;
}

bool viewConfirmClose() {
    endTextEdit(true);
    if (!g_doc.doc || !g_dirty) return true;
    std::wstring msg = L"Do you want to save the changes to " + viewTitle() + L"?";
    int r = MessageBoxW(g_main, msg.c_str(), L"Dokvy", MB_YESNOCANCEL | MB_ICONWARNING);
    if (r == IDCANCEL) return false;
    if (r == IDYES) return viewSave(false);
    return true;
}

// ---------------------------------------------------------------- printing
static bool printDoc(HDC dc, FPDF_DOCUMENT doc, const std::vector<std::pair<int, int>>& ranges, const std::wstring& title,
                     const std::wstring& output) {
    DOCINFOW di{sizeof di};
    di.lpszDocName = title.c_str();
    if (!output.empty()) di.lpszOutput = output.c_str();
    if (StartDocW(dc, &di) <= 0) return false;
    int pw = GetDeviceCaps(dc, HORZRES), ph = GetDeviceCaps(dc, VERTRES);
    int dpiX = GetDeviceCaps(dc, LOGPIXELSX), dpiY = GetDeviceCaps(dc, LOGPIXELSY);
    bool ok = true;
    for (auto [a, b] : ranges)
        for (int i = a; i <= b && ok; i++) {
            FPDF_PAGE p = FPDF_LoadPage(doc, i);
            if (!p) continue;
            // form fields and annotations become page content, so they print as they look on screen
            if (FPDFPage_Flatten(p, FLAT_PRINT) == FLATTEN_SUCCESS) {
                FPDF_ClosePage(p);
                p = FPDF_LoadPage(doc, i);
                if (!p) continue;
            }
            double w = FPDF_GetPageWidthF(p), h = FPDF_GetPageHeightF(p);
            int rot = (w > h) != (pw > ph) ? 1 : 0;  // turn landscape pages onto portrait paper and back
            if (rot) std::swap(w, h);
            double k = std::min(pw / (w * dpiX / 72.0), ph / (h * dpiY / 72.0));
            k = std::min(k, 1.0);  // shrink oversized pages, never enlarge
            int dw = (int)(w * dpiX / 72.0 * k), dh = (int)(h * dpiY / 72.0 * k);
            ok = StartPage(dc) > 0;
            if (ok) {
                FPDF_RenderPage(dc, p, (pw - dw) / 2, (ph - dh) / 2, dw, dh, rot, FPDF_ANNOT | FPDF_PRINTING);
                ok = EndPage(dc) > 0;
            }
            FPDF_ClosePage(p);
        }
    if (ok) EndDoc(dc);
    else AbortDoc(dc);
    return ok;
}

void viewPrint() {
    if (!g_doc.doc) return;
    endTextEdit(true);
    PRINTPAGERANGE range{1, (DWORD)g_geo.size()};
    PRINTDLGEXW pd{sizeof pd};
    pd.hwndOwner = g_main;
    pd.Flags = PD_RETURNDC | PD_NOSELECTION | PD_USEDEVMODECOPIESANDCOLLATE;
    pd.nMinPage = 1;
    pd.nMaxPage = (DWORD)g_geo.size();
    pd.nMaxPageRanges = 1;
    pd.lpPageRanges = &range;
    pd.nPageRanges = 0;
    pd.nCopies = 1;
    pd.nStartPage = START_PAGE_GENERAL;
    if (FAILED(PrintDlgExW(&pd)) || pd.dwResultAction != PD_RESULT_PRINT) {
        if (pd.hDC) DeleteDC(pd.hDC);
        if (pd.hDevMode) GlobalFree(pd.hDevMode);
        if (pd.hDevNames) GlobalFree(pd.hDevNames);
        return;
    }
    std::vector<std::pair<int, int>> ranges;
    if (pd.Flags & PD_PAGENUMS) {
        for (DWORD i = 0; i < pd.nPageRanges; i++) ranges.push_back({(int)pd.lpPageRanges[i].nFromPage - 1, (int)pd.lpPageRanges[i].nToPage - 1});
    } else if (pd.Flags & PD_CURRENTPAGE) {
        ranges.push_back({g_cur, g_cur});
    } else {
        ranges.push_back({0, (int)g_geo.size() - 1});
    }
    std::shared_ptr<std::vector<char>> keep;
    FPDF_DOCUMENT tmp = materialize(keep, true);  // printing flattens pages, so never touch the open document
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    bool ok = tmp && printDoc(pd.hDC, tmp, ranges, viewTitle(), L"");
    SetCursor(old);
    if (tmp) FPDF_CloseDocument(tmp);
    DeleteDC(pd.hDC);
    if (pd.hDevMode) GlobalFree(pd.hDevMode);
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
    if (!ok) MessageBoxW(g_main, L"Printing failed.", L"Dokvy", MB_OK | MB_ICONWARNING);
}

// Command-line printing without any window: /pt "printer" "file.pdf" ["output file"]
bool printToPrinter(const std::wstring& printer, const std::wstring& file, const std::wstring& output) {
    Doc d;
    if (docOpenFile(d, file, "") != FPDF_ERR_SUCCESS) return false;
    HDC dc = CreateDCW(L"WINSPOOL", printer.c_str(), nullptr, nullptr);
    bool ok = dc && printDoc(dc, d.doc, {{0, FPDF_GetPageCount(d.doc) - 1}}, file, output);
    if (dc) DeleteDC(dc);
    docClose(d);
    return ok;
}

// ---------------------------------------------------------------- properties
void viewProperties() {
    if (!g_doc.doc) return;
    auto meta = [](const char* key) {
        unsigned long n = FPDF_GetMetaText(g_doc.doc, key, nullptr, 0);
        std::vector<unsigned short> buf(n / 2 + 1);
        FPDF_GetMetaText(g_doc.doc, key, buf.data(), n);
        return fromUtf16(buf.data(), n / 2);
    };
    int ver = 0;
    FPDF_GetFileVersion(g_doc.doc, &ver);
    std::wstring s = L"File:\t" + (g_doc.path.empty() ? L"(not saved)" : g_doc.path) + L"\n";
    if (!g_doc.path.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(g_doc.path.c_str(), GetFileExInfoStandard, &fa)) {
            double mb = (((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) / 1048576.0;
            wchar_t b[64];
            swprintf_s(b, L"%.2f MB", mb);
            s += L"Size:\t" + std::wstring(b) + L"\n";
        }
    }
    s += L"Pages:\t" + std::to_wstring(g_geo.size()) + L"\n";
    if (ver) s += L"PDF version:\t" + std::to_wstring(ver / 10) + L"." + std::to_wstring(ver % 10) + L"\n";
    const char* keys[] = {"Title", "Author", "Subject", "Keywords", "Creator", "Producer"};
    for (const char* k : keys) {
        std::wstring v = meta(k);
        if (!v.empty()) s += fromUtf8(k) + L":\t" + v + L"\n";
    }
    s += L"Password protected:\t" + std::wstring(g_doc.password.empty() ? L"No" : L"Yes") + L"\n";
    int sigs = FPDF_GetSignatureCount(g_doc.doc);
    if (sigs > 0)
        s += L"Digital signatures:\t" + std::to_wstring(sigs) +
             L"\n\nDokvy saves changes as an incremental update, so the signed revision of the file stays unchanged.\n";
    if (g_form && FPDF_GetFormType(g_doc.doc) != FORMTYPE_NONE) s += L"Form:\tFillable fields\n";
    MessageBoxW(g_main, s.c_str(), L"Document properties", MB_OK | MB_ICONINFORMATION);
}

// ---------------------------------------------------------------- input
enum Drag { D_NONE, D_TEXT, D_PAN, D_MOVE, D_RESIZE, D_INK, D_FORM };
static Drag g_drag = D_NONE;
static int g_dragX, g_dragY, g_dragPage, g_resizeCorner;
static bool g_dragMoved = false;
static std::vector<Item> g_dragBefore;
static Mat g_dragStartM;
static std::wstring g_link;
static int g_linkPage = -1;

static void followLinkAt(int page, double ux, double uy, bool go) {
    g_link.clear();
    g_linkPage = -1;
    Loaded* l = loadPage(page);
    if (!l) return;
    FPDF_LINK link = FPDFLink_GetLinkAtPoint(l->p, ux, uy);
    if (!link) return;
    FPDF_DEST dest = FPDFLink_GetDest(g_doc.doc, link);
    FPDF_ACTION act = FPDFLink_GetAction(link);
    if (!dest && act && FPDFAction_GetType(act) == PDFACTION_GOTO) dest = FPDFAction_GetDest(g_doc.doc, act);
    if (dest) {
        g_linkPage = FPDFDest_GetDestPageIndex(g_doc.doc, dest);
    } else if (act && FPDFAction_GetType(act) == PDFACTION_URI) {
        unsigned long n = FPDFAction_GetURIPath(g_doc.doc, act, nullptr, 0);
        std::string s(n, '\0');
        FPDFAction_GetURIPath(g_doc.doc, act, s.data(), n);
        while (!s.empty() && s.back() == 0) s.pop_back();
        g_link = fromUtf8(s);
    }
    if (go) {
        if (g_linkPage >= 0) viewGoTo(g_linkPage);
        else openUri(g_link);
    }
}

static bool overLink(int page, double ux, double uy) {
    Loaded* l = loadPage(page);
    return l && FPDFLink_GetLinkAtPoint(l->p, ux, uy);
}

static void setCursorFor(int x, int y) {
    if (g_tool == TOOL_PLACE || g_tool == TOOL_INK) return SetCursor(LoadCursorW(nullptr, IDC_CROSS)), void();
    if (g_tool == TOOL_TEXT) return SetCursor(LoadCursorW(nullptr, IDC_IBEAM)), void();
    int h = handleAt(x, y);
    if (h >= 0) return SetCursor(LoadCursorW(nullptr, h == 0 || h == 3 ? IDC_SIZENWSE : IDC_SIZENESW)), void();
    if (itemAt(x, y) >= 0) return SetCursor(LoadCursorW(nullptr, IDC_SIZEALL)), void();
    double ux, uy;
    int p = hitPage(x, y, ux, uy);
    if (p >= 0) {
        Loaded* l = loadPage(p);
        if (g_form && l && FPDFPage_HasFormFieldAtPoint(g_form, l->p, ux, uy) >= 0 && g_tool == TOOL_SELECT) {
            FORM_OnMouseMove(g_form, l->p, formMods(), ux, uy);  // sets the cursor through FFI_SetCursor
            return;
        }
        if (g_tool == TOOL_SELECT && overLink(p, ux, uy)) return SetCursor(LoadCursorW(nullptr, IDC_HAND)), void();
        if (charAt(p, ux, uy, 4) >= 0) return SetCursor(LoadCursorW(nullptr, IDC_IBEAM)), void();
    }
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
}

static void contextMenu(int x, int y) {
    POINT pt{x, y};
    ClientToScreen(g_view, &pt);
    HMENU m = CreatePopupMenu();
    int it = itemAt(x, y);
    if (it >= 0) {
        selectItem(it);
        bool canColor = g_items[it].kind != IK_HIGHLIGHT && !(g_items[it].kind == IK_ART && g_items[it].art && g_items[it].art->isImage());
        if (g_items[it].kind == IK_TEXT) AppendMenuW(m, MF_STRING, 1, L"Edit text");
        if (canColor) {
            AppendMenuW(m, MF_STRING, 10, L"Black");
            AppendMenuW(m, MF_STRING, 11, L"Blue");
            AppendMenuW(m, MF_STRING, 12, L"Red");
            AppendMenuW(m, MF_STRING, 13, L"Green");
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        }
        AppendMenuW(m, MF_STRING, 2, L"Delete\tDel");
    } else {
        AppendMenuW(m, MF_STRING | (selEmpty() ? MF_GRAYED : 0), 3, L"Copy\tCtrl+C");
        AppendMenuW(m, MF_STRING | (selEmpty() ? MF_GRAYED : 0), 4, L"Highlight");
        AppendMenuW(m, MF_STRING, 5, L"Select all on this page\tCtrl+A");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 6, L"Rotate page clockwise");
        AppendMenuW(m, MF_STRING, 7, L"Rotate page counterclockwise");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 8, L"Print…\tCtrl+P");
        AppendMenuW(m, MF_STRING, 9, L"Document properties");
    }
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_main, nullptr);
    DestroyMenu(m);
    static const COLORREF colors[] = {RGB(0, 0, 0), RGB(0, 64, 192), RGB(200, 0, 0), RGB(0, 128, 0)};
    double ux, uy;
    int page = hitPage(x, y, ux, uy, true);
    switch (cmd) {
    case 1: beginTextEdit(it, false); break;
    case 2: viewDeleteSelected(); break;
    case 3: viewCopy(); break;
    case 4: viewHighlightSelection(); break;
    case 5: viewSelectAll(); break;
    case 6: viewRotatePages({page}, 1); break;
    case 7: viewRotatePages({page}, -1); break;
    case 8: viewPrint(); break;
    case 9: viewProperties(); break;
    case 10: case 11: case 12: case 13:
        pushUndoItems();
        g_items[it].color = colors[cmd - 10];
        changed();
        InvalidateRect(g_view, nullptr, FALSE);
        break;
    }
}

static void wordAt(int page, int idx) {
    Loaded* l = loadPage(page);
    if (!l || !l->t) return;
    int n = FPDFText_CountChars(l->t);
    auto isWord = [&](int i) {
        unsigned c = FPDFText_GetUnicode(l->t, i);
        return iswalnum((wint_t)c) || c == '_' || c == '-' || c > 0x2000;
    };
    int a = idx, b = idx;
    if (!isWord(idx)) {
        g_selA = {page, idx}, g_selB = {page, idx + 1};
        return;
    }
    while (a > 0 && isWord(a - 1)) a--;
    while (b < n && isWord(b)) b++;
    g_selA = {page, a}, g_selB = {page, b};
}

static void onLButtonDown(int x, int y, bool dbl) {
    SetFocus(g_view);
    if (g_edit) endTextEdit(true);
    g_dragX = x, g_dragY = y;
    g_dragMoved = false;
    double ux, uy;
    int p = hitPage(x, y, ux, uy);

    if (g_tool == TOOL_PLACE) {
        placeAt(x, y);
        return;
    }
    if (g_tool == TOOL_INK) {
        if (p < 0) return;
        g_drag = D_INK;
        g_strokePage = p;
        g_stroke = {{(float)x, (float)y}};
        SetCapture(g_view);
        return;
    }
    if (g_tool == TOOL_TEXT) {
        if (p < 0) return;
        int hit = itemAt(x, y);
        if (hit >= 0 && g_items[hit].kind == IK_TEXT) {
            selectItem(hit);
            beginTextEdit(hit, false);
            return;
        }
        double k = kpx();
        Item it = newItemAt(p, x, y - 6 * k);
        it.kind = IK_TEXT;
        it.size = 12;
        it.color = g_inkColor;
        textMeasure(it);
        g_items.push_back(it);
        selectItem((int)g_items.size() - 1);
        beginTextEdit((int)g_items.size() - 1, true);
        return;
    }
    // select / highlight tools: items first
    int h = handleAt(x, y);
    int hit = h >= 0 ? g_selItem : itemAt(x, y);
    if (hit >= 0) {
        selClear();
        selectItem(hit);
        if (dbl && g_items[hit].kind == IK_TEXT) {
            beginTextEdit(hit, false);
            return;
        }
        if (g_items[hit].kind == IK_HIGHLIGHT) return;
        g_drag = h >= 0 ? D_RESIZE : D_MOVE;
        g_resizeCorner = h;
        g_dragBefore = g_items;
        g_dragStartM = g_items[hit].m;
        SetCapture(g_view);
        return;
    }
    if (g_selItem >= 0) selectItem(-1);
    if (p < 0) {
        selClear();
        if (g_form) FORM_ForceToKillFocus(g_form);
        g_drag = D_PAN;
        SetCapture(g_view);
        return;
    }
    Loaded* l = loadPage(p);
    if (g_tool == TOOL_SELECT && g_form && l) {
        bool onField = FPDFPage_HasFormFieldAtPoint(g_form, l->p, ux, uy) >= 0;
        bool handled = dbl ? FORM_OnLButtonDoubleClick(g_form, l->p, formMods(), ux, uy) : FORM_OnLButtonDown(g_form, l->p, formMods(), ux, uy);
        if (onField || handled) {
            selClear();
            g_drag = D_FORM;
            g_dragPage = p;
            g_formPage = p;
            SetCapture(g_view);
            uiUpdate();
            return;
        }
    }
    if (g_tool == TOOL_SELECT && overLink(p, ux, uy)) {
        g_drag = D_PAN;  // a click without moving follows the link on release
        g_dragPage = p;
        SetCapture(g_view);
        return;
    }
    int c = charAt(p, ux, uy, 4);
    if (c >= 0 || g_tool == TOOL_HIGHLIGHT) {
        if (c < 0) c = charAt(p, ux, uy, 30);
        if (c < 0) {
            g_drag = D_PAN;
            SetCapture(g_view);
            return;
        }
        if (dbl) {
            wordAt(p, c);
        } else if (GetKeyState(VK_SHIFT) < 0 && g_selA.page >= 0) {
            g_selB = {p, c};
        } else {
            g_selA = g_selB = {p, c};
        }
        g_drag = D_TEXT;
        SetCapture(g_view);
        InvalidateRect(g_view, nullptr, FALSE);
        uiUpdate();
        return;
    }
    selClear();
    g_drag = D_PAN;
    g_dragPage = -1;
    SetCapture(g_view);
}

static void onMouseMove(int x, int y) {
    int px = g_mouseX, py = g_mouseY;
    g_mouseX = x, g_mouseY = y;
    if (std::abs(x - g_dragX) > 2 || std::abs(y - g_dragY) > 2) g_dragMoved = true;
    double ux, uy;
    switch (g_drag) {
    case D_NONE:
        if (g_tool == TOOL_PLACE) InvalidateRect(g_view, nullptr, FALSE);
        else if (g_form && g_tool == TOOL_SELECT) {
            int p = hitPage(x, y, ux, uy);
            if (Loaded* l = p >= 0 ? loadPage(p) : nullptr) FORM_OnMouseMove(g_form, l->p, formMods(), ux, uy);
        }
        break;
    case D_PAN:
        if (px >= 0) scrollTo(g_sx - (x - px), g_sy - (y - py));
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        break;
    case D_TEXT: {
        int p = hitPage(x, y, ux, uy, true);
        if (p >= 0) {
            int c = charAt(p, ux, uy, 40);
            if (c < 0) {
                // above the first / below the last line of a page: extend to its start / end
                Loaded* l = loadPage(p);
                double cx, cy;
                matApply(userToClient(p), 0, 0, cx, cy);
                auto& g = g_geo[p];
                int rel = g_sy + y - g.y;
                c = rel < g.h / 2 ? 0 : (l && l->t ? FPDFText_CountChars(l->t) : 0);
            } else {
                // include the character under the pointer when dragging forward
                TPos a = g_selA;
                if (p > a.page || (p == a.page && c >= a.idx)) c++;
            }
            g_selB = {p, c};
            InvalidateRect(g_view, nullptr, FALSE);
        }
        if (y < 0) scrollTo(g_sx, g_sy - S(20));
        else if (y > g_ch) scrollTo(g_sx, g_sy + S(20));
        break;
    }
    case D_MOVE:
        if (g_selItem >= 0) {
            g_items[g_selItem].m = g_dragStartM;
            itemTransform(g_items[g_selItem], matTranslate(x - g_dragX, y - g_dragY));
            InvalidateRect(g_view, nullptr, FALSE);
        }
        break;
    case D_RESIZE:
        if (g_selItem >= 0) {
            Item& it = g_items[g_selItem];
            it.m = g_dragStartM;
            RECT r = itemClientRect(it);
            POINT c[4] = {{r.left, r.top}, {r.right, r.top}, {r.left, r.bottom}, {r.right, r.bottom}};
            POINT anchor = c[3 - g_resizeCorner], start = c[g_resizeCorner];
            double d0 = std::hypot(start.x - anchor.x, start.y - anchor.y);
            double d1 = std::hypot(x - anchor.x, y - anchor.y);
            double k = std::clamp(d0 > 0 ? d1 / d0 : 1.0, 0.05, 50.0);
            itemTransform(it, {k, 0, 0, k, anchor.x * (1 - k), anchor.y * (1 - k)});
            InvalidateRect(g_view, nullptr, FALSE);
        }
        break;
    case D_INK:
        g_stroke.push_back({(float)x, (float)y});
        InvalidateRect(g_view, nullptr, FALSE);
        break;
    case D_FORM:
        if (Loaded* l = loadPage(g_dragPage)) {
            matApply(matInv(userToClient(g_dragPage)), x, y, ux, uy);
            FORM_OnMouseMove(g_form, l->p, formMods() | FWL_EVENTFLAG_LeftButtonDown, ux, uy);
        }
        break;
    }
    if (g_drag == D_NONE) setCursorFor(x, y);
}

static void onLButtonUp(int x, int y) {
    Drag d = g_drag;
    g_drag = D_NONE;
    ReleaseCapture();
    double ux, uy;
    switch (d) {
    case D_PAN:
        if (!g_dragMoved) {
            int p = hitPage(x, y, ux, uy);
            if (p >= 0 && g_tool == TOOL_SELECT) followLinkAt(p, ux, uy, true);
        }
        break;
    case D_TEXT:
        if (g_tool == TOOL_HIGHLIGHT && !selEmpty()) viewHighlightSelection();
        uiUpdate();
        break;
    case D_MOVE:
    case D_RESIZE:
        if (g_dragMoved) {
            g_undo.push_back({nullptr, g_dragBefore});
            g_redo.clear();
            trimUndo();
            changed();
        }
        break;
    case D_INK: {
        int p = g_strokePage;
        if (p < 0 || p >= (int)g_geo.size() || g_stroke.empty()) break;
        // stroke in this page's visual space (pt, y down)
        Mat c2u = matInv(userToClient(p));
        Loaded* l = loadPage(p);
        Mat u2v = matInv(l ? l->v2u : Mat{});
        std::vector<Pt> pts;
        for (auto& q : g_stroke) {
            double ux2, uy2, vx, vy;
            matApply(c2u, q.x, q.y, ux2, uy2);
            matApply(u2v, ux2, uy2, vx, vy);
            pts.push_back({(float)vx, (float)vy});
        }
        g_stroke.clear();
        pushUndoItems();
        if (g_inkItem >= 0 && g_inkItem < (int)g_items.size() && g_items[g_inkItem].page == p && g_items[g_inkItem].kind == IK_INK) {
            g_items[g_inkItem].strokes.push_back(pts);
        } else {
            Item it;
            it.kind = IK_INK;
            it.page = p;
            it.m = l ? l->v2u : Mat{};
            it.strokes = {pts};
            it.width = 2;
            it.color = g_inkColor;
            g_items.push_back(it);
            g_inkItem = (int)g_items.size() - 1;
        }
        changed();
        InvalidateRect(g_view, nullptr, FALSE);
        break;
    }
    case D_FORM:
        if (Loaded* l = loadPage(g_dragPage)) {
            matApply(matInv(userToClient(g_dragPage)), x, y, ux, uy);
            FORM_OnLButtonUp(g_form, l->p, formMods(), ux, uy);
        }
        uiUpdate();
        break;
    default:
        break;
    }
}

static bool formKey(UINT msg, WPARAM wp) {
    int fp = focusedFormPage();
    if (fp < 0) return false;
    Loaded* l = loadPage(fp);
    if (!l) return false;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (msg == WM_KEYDOWN) {
        if (wp == VK_ESCAPE) {
            FORM_ForceToKillFocus(g_form);
            uiUpdate();
            return true;
        }
        if (ctrl && (wp == 'C' || wp == 'X')) {
            viewCopy();
            if (wp == 'X') FORM_ReplaceSelection(g_form, l->p, reinterpret_cast<FPDF_WIDESTRING>(L""));
            return true;
        }
        if (ctrl && wp == 'V') {
            std::wstring s = getClipboard();
            FORM_ReplaceSelection(g_form, l->p, reinterpret_cast<FPDF_WIDESTRING>(s.c_str()));
            return true;
        }
        FORM_OnKeyDown(g_form, l->p, (int)wp, formMods());
        return true;
    }
    if (msg == WM_KEYUP) {
        FORM_OnKeyUp(g_form, l->p, (int)wp, formMods());
        return true;
    }
    if (msg == WM_CHAR) {
        if (wp == 3 || wp == 22 || wp == 24 || wp == 27) return true;  // Ctrl+C/V/X and Esc are handled above
        FORM_OnChar(g_form, l->p, (int)wp, formMods());
        return true;
    }
    return false;
}

static void onKey(WPARAM vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    int line = S(40);
    if (g_selItem >= 0 && g_items[g_selItem].kind != IK_HIGHLIGHT && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN)) {
        double step = (shift ? 10 : 1) * kpx();
        double dx = vk == VK_LEFT ? -step : vk == VK_RIGHT ? step : 0, dy = vk == VK_UP ? -step : vk == VK_DOWN ? step : 0;
        pushUndoItems();
        itemTransform(g_items[g_selItem], matTranslate(dx, dy));
        changed();
        InvalidateRect(g_view, nullptr, FALSE);
        return;
    }
    switch (vk) {
    case VK_UP: scrollTo(g_sx, g_sy - line); break;
    case VK_DOWN: scrollTo(g_sx, g_sy + line); break;
    case VK_LEFT:
        if (g_docW > g_cw) scrollTo(g_sx - line, g_sy);
        else viewGoTo(g_cur - 1);
        break;
    case VK_RIGHT:
        if (g_docW > g_cw) scrollTo(g_sx + line, g_sy);
        else viewGoTo(g_cur + 1);
        break;
    case VK_PRIOR: scrollTo(g_sx, g_sy - (g_ch - line)); break;
    case VK_NEXT:
    case VK_SPACE: scrollTo(g_sx, g_sy + (shift && vk == VK_SPACE ? -1 : 1) * (g_ch - line)); break;
    case VK_HOME: ctrl || g_fit != FIT_PAGE ? scrollTo(g_sx, 0) : viewGoTo(0); break;
    case VK_END: scrollTo(g_sx, g_docH); break;
    }
}

static LRESULT CALLBACK viewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: {
        int oldW = g_cw;
        if (g_geo.empty()) layout();
        else if (g_fit != FIT_NONE && LOWORD(lp) != oldW) relayoutKeeping(0, 0);
        else {
            layout();
            updateCurrent();
        }
        placeEditor();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_APP_WORK:
        g_workPosted = false;
        if (work()) kick();
        return 0;
    case WM_VSCROLL:
    case WM_HSCROLL: {
        bool v = msg == WM_VSCROLL;
        SCROLLINFO si{sizeof si, SIF_ALL};
        GetScrollInfo(h, v ? SB_VERT : SB_HORZ, &si);
        int pos = si.nPos, page = (int)si.nPage, line = S(40);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= line; break;
        case SB_LINEDOWN: pos += line; break;
        case SB_PAGEUP: pos -= page; break;
        case SB_PAGEDOWN: pos += page; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
        }
        if (g_edit) endTextEdit(true);
        v ? scrollTo(g_sx, pos) : scrollTo(pos, g_sy);
        return 0;
    }
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &pt);
        if (g_edit) endTextEdit(true);
        if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL)) {
            if (g_geo.empty()) return 0;
            g_fit = FIT_NONE;
            g_zoom = std::clamp(g_zoom * std::pow(1.1, delta / 120.0), 0.1, 16.0);
            relayoutKeeping(pt.x, pt.y);
            uiUpdate();
            return 0;
        }
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        int amount = -delta * (int)std::max(1u, std::min(lines, 10u)) * S(20) / WHEEL_DELTA;
        if (msg == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT)) scrollTo(g_sx + (msg == WM_MOUSEHWHEEL ? -amount : amount), g_sy);
        else scrollTo(g_sx, g_sy + amount);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (g_doc.doc) onLButtonDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), msg == WM_LBUTTONDBLCLK);
        return 0;
    case WM_MOUSEMOVE: {
        if (!g_doc.doc) return 0;
        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, h, 0};
        TrackMouseEvent(&tme);
        onMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    }
    case WM_MOUSELEAVE:
        g_mouseX = g_mouseY = -1;
        if (g_tool == TOOL_PLACE) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP:
        if (g_drag != D_NONE) onLButtonUp(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_CAPTURECHANGED:
        if (g_drag != D_NONE && (HWND)lp != h) g_drag = D_NONE, g_stroke.clear();
        return 0;
    case WM_MBUTTONDOWN:
        g_drag = D_PAN;
        g_mouseX = GET_X_LPARAM(lp), g_mouseY = GET_Y_LPARAM(lp);
        g_dragMoved = true;
        SetCapture(h);
        return 0;
    case WM_MBUTTONUP:
        if (g_drag == D_PAN) g_drag = D_NONE, ReleaseCapture();
        return 0;
    case WM_RBUTTONUP:
        if (g_doc.doc) {
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            double ux, uy;
            int p = hitPage(x, y, ux, uy);
            Loaded* l = p >= 0 ? loadPage(p) : nullptr;
            if (g_form && l && FPDFPage_HasFormFieldAtPoint(g_form, l->p, ux, uy) >= 0) return 0;
            contextMenu(x, y);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_doc.doc) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (g_drag == D_NONE) setCursorFor(pt.x, pt.y);
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
        if (g_doc.doc && formKey(msg, wp)) return 0;
        if (msg == WM_KEYDOWN) onKey(wp);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    case WM_COMMAND:
        if (LOWORD(wp) == 50 && HIWORD(wp) == EN_KILLFOCUS) endTextEdit(true);
        if (LOWORD(wp) == 50 && HIWORD(wp) == EN_CHANGE && g_editItem >= 0) {
            int n = GetWindowTextLengthW(g_edit);
            std::wstring s(n, L'\0');
            GetWindowTextW(g_edit, s.data(), n + 1);
            std::wstring t;
            for (wchar_t c : s)
                if (c != L'\r') t += c;
            g_items[g_editItem].text = t;
            textMeasure(g_items[g_editItem]);
            placeEditor();
        }
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, g_editItem >= 0 ? g_items[g_editItem].color : 0);
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void viewRegister() {
    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = viewProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DokvyView";
    RegisterClassExW(&wc);
}

void viewThemeChanged() {
    SetWindowTheme(g_view, g_dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    InvalidateRect(g_view, nullptr, FALSE);
}

void viewDpiChanged() {
    endTextEdit(true);
    tilesClear();
    thumbsClear();
    relayoutKeeping(0, 0);
}
