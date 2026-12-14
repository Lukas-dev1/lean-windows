// Dokvy main window: toolbar, sidebar (page thumbnails and outline), menus, settings and start-up.
#include "ui.h"
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <cmath>
#include <functional>

using namespace Gdiplus;

HINSTANCE g_inst;
HWND g_main, g_view, g_side;
UINT g_dpi = 96;
bool g_dark = false;
Theme T;
HFONT g_font = nullptr;

static HWND g_bar, g_pageEdit, g_search, g_tip, g_thumbs, g_tree;
static HFONT g_iconFont = nullptr, g_boldFont = nullptr;
static bool g_sideShown = true;
static int g_sideTab = 0;  // 0 pages, 1 outline
static int g_theme = 0;    // 0 system, 1 light, 2 dark
static std::wstring g_status;
static HACCEL g_accel;

// ---------------------------------------------------------------- settings
static const wchar_t* kKey = L"Software\\Dokvy";
static DWORD regGet(const wchar_t* name, DWORD def) {
    DWORD v = def, cb = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, nullptr, &v, &cb);
    return v;
}
static void regSet(const wchar_t* name, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof v);
        RegCloseKey(k);
    }
}
static void savePlacement() {
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(g_main, &wp);
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"Placement", 0, REG_BINARY, (const BYTE*)&wp, sizeof wp);
        RegCloseKey(k);
    }
    regSet(L"Sidebar", g_sideShown);
    regSet(L"SideTab", g_sideTab);
    regSet(L"Theme", g_theme);
    regSet(L"InkColor", g_inkColor);
}

// ---------------------------------------------------------------- theme
static bool systemDark() {
    DWORD v = 1, cb = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD,
                 nullptr, &v, &cb);
    return v == 0;
}

static void applyTheme() {
    g_dark = g_theme == 2 || (g_theme == 0 && systemDark());
    if (g_dark)
        T = {RGB(32, 32, 32), RGB(43, 43, 43), RGB(240, 240, 240), RGB(150, 150, 150), RGB(61, 61, 61), RGB(75, 75, 75), RGB(96, 205, 255),
             RGB(62, 62, 62), RGB(30, 30, 30)};
    else
        T = {RGB(243, 243, 243), RGB(249, 249, 249), RGB(26, 26, 26), RGB(110, 110, 110), RGB(232, 232, 232), RGB(218, 218, 218), RGB(0, 95, 184),
             RGB(224, 224, 224), RGB(230, 230, 230)};
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (ux) {
        using SetMode = int(WINAPI*)(int);
        using AllowWnd = BOOL(WINAPI*)(HWND, BOOL);
        using Flush = void(WINAPI*)();
        auto setMode = reinterpret_cast<SetMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
        auto allow = reinterpret_cast<AllowWnd>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
        auto flush = reinterpret_cast<Flush>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
        if (setMode) setMode(g_theme == 2 ? 2 : g_theme == 1 ? 3 : 1);
        if (allow && g_main) allow(g_main, g_dark);
        if (flush) flush();
    }
    if (!g_main) return;
    BOOL dark = g_dark;
    DwmSetWindowAttribute(g_main, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    const wchar_t* th = g_dark ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(g_thumbs, th, nullptr);
    SetWindowTheme(g_tree, th, nullptr);
    SetWindowTheme(g_tip, th, nullptr);
    TreeView_SetBkColor(g_tree, T.bar);
    TreeView_SetTextColor(g_tree, T.text);
    viewThemeChanged();
    SetWindowPos(g_main, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    InvalidateRect(g_main, nullptr, TRUE);
    RedrawWindow(g_main, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}

static void makeFonts() {
    if (g_font) DeleteObject(g_font), DeleteObject(g_iconFont), DeleteObject(g_boldFont);
    g_font = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_boldFont = CreateFontW(-S(12), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, L"Segoe Fluent Icons");
    HDC dc = GetDC(nullptr);
    bool fluent = false;
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) { return *(bool*)p = true, 0; }, (LPARAM)&fluent, 0);
    ReleaseDC(nullptr, dc);
    g_iconFont = CreateFontW(-S(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets");
}

// ---------------------------------------------------------------- toolbar
enum BtnKind { B_BUTTON, B_TOOL, B_DROP, B_SEP, B_PAGE, B_ZOOM, B_GAP };
struct Btn {
    int cmd;
    wchar_t glyph;
    const wchar_t* tip;
    BtnKind kind;
    int keep;  // narrow windows hide the lowest values first
    RECT rc;
    bool enabled, active, shown;
};
static std::vector<Btn> g_btns;
static int g_hot = -1, g_pressed = -1;
static RECT g_searchRc, g_statusRc;

static void buildButtons() {
    g_btns = {
        {CM_MENU, 0xE700, L"Menu (Alt)", B_BUTTON, 9},
        {CM_SIDEBAR, 0xE8A0, L"Page thumbnails and outline (F4)", B_BUTTON, 5},
        {0, 0, nullptr, B_SEP, 0},
        {CM_OPEN, 0xE8E5, L"Open (Ctrl+O)", B_BUTTON, 4},
        {CM_SAVE, 0xE74E, L"Save (Ctrl+S)", B_BUTTON, 8},
        {CM_PRINT, 0xE749, L"Print (Ctrl+P)", B_BUTTON, 3},
        {0, 0, nullptr, B_SEP, 0},
        {CM_PREVPAGE, 0xE70E, L"Previous page", B_BUTTON, 6},
        {CM_GOTOPAGE, 0, L"Page number (Ctrl+G)", B_PAGE, 8},
        {CM_NEXTPAGE, 0xE70D, L"Next page", B_BUTTON, 6},
        {0, 0, nullptr, B_SEP, 0},
        {CM_ZOOMOUT, 0xE71F, L"Zoom out (Ctrl+Minus)", B_BUTTON, 5},
        {CM_ZOOMMENU, 0, L"Zoom", B_ZOOM, 7},
        {CM_ZOOMIN, 0xE8A3, L"Zoom in (Ctrl+Plus)", B_BUTTON, 5},
        {CM_FITPAGE, 0xE9A6, L"Fit page / fit width", B_BUTTON, 2},
        {CM_ROTATECW, 0xE7AD, L"Rotate page clockwise", B_BUTTON, 1},
        {0, 0, nullptr, B_SEP, 0},
        {CM_TOOL_SELECT, 0xE8B3, L"Select text and fill in forms", B_TOOL, 7},
        {CM_TOOL_HIGHLIGHT, 0xE7E6, L"Highlight text", B_TOOL, 7},
        {CM_TOOL_INK, 0xEE56, L"Draw", B_TOOL, 6},
        {CM_TOOL_TEXT, 0xE8D2, L"Add text", B_TOOL, 7},
        {CM_DATE, 0xE787, L"Add today's date", B_BUTTON, 4},
        {CM_CHECK, 0xE73E, L"Add a check mark", B_BUTTON, 4},
        {CM_SIGNMENU, 0xE70F, L"Sign", B_DROP, 9},
        {0, 0, nullptr, B_SEP, 0},
        {CM_UNDO, 0xE7A7, L"Undo (Ctrl+Z)", B_BUTTON, 8},
        {CM_REDO, 0xE7A6, L"Redo (Ctrl+Y)", B_BUTTON, 6},
    };
}

static int barHeight() { return S(44); }

static int btnWidth(const Btn& b) {
    return b.kind == B_SEP ? S(9) : b.kind == B_PAGE ? S(86) : b.kind == B_ZOOM ? S(56) : b.kind == B_DROP ? S(48) : S(34);
}

static void layoutBar() {
    RECT rc;
    GetClientRect(g_bar, &rc);
    int h = barHeight(), bh = S(34), top = (h - bh) / 2;
    // the search box keeps at least 160 px; buttons give way from the least important up
    int avail = rc.right - S(12) - S(140) - S(62);
    for (auto& b : g_btns) b.shown = true;
    for (int level = 0; level < 10; level++) {
        int total = 0;
        for (auto& b : g_btns)
            if (b.shown && b.kind != B_SEP) total += btnWidth(b);
        int seps = 0;
        for (size_t i = 0; i < g_btns.size(); i++)
            if (g_btns[i].kind == B_SEP) seps++;
        if (total + seps * S(9) <= avail) break;
        for (auto& b : g_btns)
            if (b.kind != B_SEP && b.keep <= level) b.shown = false;
    }
    int x = S(6);
    bool lastSep = true;
    for (size_t i = 0; i < g_btns.size(); i++) {
        auto& b = g_btns[i];
        if (b.kind == B_SEP) {  // no separator next to another or at the start
            bool any = false;
            for (size_t j = i + 1; j < g_btns.size() && g_btns[j].kind != B_SEP; j++) any |= g_btns[j].shown;
            b.shown = !lastSep && any;
        }
        if (!b.shown) {
            b.rc = {-1000, -1000, -1000, -1000};
            continue;
        }
        int w = btnWidth(b);
        b.rc = {x, top, x + w, top + bh};
        x += w;
        lastSep = b.kind == B_SEP;
    }
    for (auto& b : g_btns)
        if (b.kind == B_PAGE)
            SetWindowPos(g_pageEdit, nullptr, b.rc.left + S(4), top + S(6), S(38), bh - S(12), SWP_NOZORDER | (b.shown ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    int right = rc.right - S(8);
    int sw = std::clamp((int)right - S(62) - S(6) - x - S(8), S(120), S(240));
    g_statusRc = {right - S(62), top, right, top + bh};
    g_searchRc = {g_statusRc.left - S(6) - sw, top + S(4), g_statusRc.left - S(6), top + bh - S(4)};
    SetWindowPos(g_search, nullptr, g_searchRc.left + S(28), g_searchRc.top + S(6), std::max(0, sw - S(34)), bh - S(20), SWP_NOZORDER | SWP_SHOWWINDOW);
    for (size_t i = 0; i < g_btns.size(); i++) {
        TTTOOLINFOW ti{sizeof ti, 0, g_bar, (UINT_PTR)i};
        ti.rect = g_btns[i].rc;
        SendMessageW(g_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
}

static int btnAt(int x, int y) {
    for (size_t i = 0; i < g_btns.size(); i++)
        if (g_btns[i].shown && g_btns[i].kind != B_SEP && g_btns[i].kind != B_PAGE && PtInRect(&g_btns[i].rc, {x, y})) return (int)i;
    return -1;
}

static void fillRound(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, S(8), S(8));
    SelectObject(dc, ob), SelectObject(dc, op);
    DeleteObject(b), DeleteObject(p);
}

static void paintBar(HDC dc) {
    RECT rc;
    GetClientRect(g_bar, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(T.bar);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    RECT line{0, rc.bottom - 1, rc.right, rc.bottom};
    HBRUSH lb = CreateSolidBrush(T.border);
    FillRect(mem, &line, lb);
    SetBkMode(mem, TRANSPARENT);
    bool doc = viewHasDoc();
    for (size_t i = 0; i < g_btns.size(); i++) {
        auto& b = g_btns[i];
        if (!b.shown) continue;
        if (b.kind == B_SEP) {
            RECT s{(b.rc.left + b.rc.right) / 2, b.rc.top + S(8), (b.rc.left + b.rc.right) / 2 + 1, b.rc.bottom - S(8)};
            FillRect(mem, &s, lb);
            continue;
        }
        if (b.kind == B_PAGE) {
            SelectObject(mem, g_font);
            SetTextColor(mem, doc ? T.text : T.dim);
            RECT t{b.rc.left + S(46), b.rc.top, b.rc.right, b.rc.bottom};
            std::wstring s = L"/ " + std::to_wstring(viewPageCount());
            DrawTextW(mem, s.c_str(), -1, &t, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
            RECT e{b.rc.left + S(2), b.rc.top + S(4), b.rc.left + S(44), b.rc.bottom - S(4)};
            HBRUSH eb = CreateSolidBrush(g_dark ? RGB(30, 30, 30) : RGB(255, 255, 255));
            FillRect(mem, &e, eb);
            DeleteObject(eb);
            FrameRect(mem, &e, lb);
            continue;
        }
        bool hot = (int)i == g_hot && b.enabled, press = (int)i == g_pressed && hot;
        if (b.active) fillRound(mem, b.rc, g_dark ? RGB(70, 70, 70) : RGB(222, 230, 242));
        else if (press) fillRound(mem, b.rc, T.press);
        else if (hot) fillRound(mem, b.rc, T.hot);
        SetTextColor(mem, !b.enabled ? (g_dark ? RGB(95, 95, 95) : RGB(180, 180, 180)) : b.active ? T.accent : T.text);
        if (b.kind == B_ZOOM) {
            SelectObject(mem, g_font);
            wchar_t z[16];
            swprintf_s(z, L"%d%%", (int)std::lround(viewZoom() * 100));
            DrawTextW(mem, doc ? z : L"–", -1, &b.rc, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
            continue;
        }
        SelectObject(mem, g_iconFont);
        RECT g = b.rc;
        if (b.kind == B_DROP) g.right -= S(14);
        wchar_t s[2] = {b.glyph, 0};
        DrawTextW(mem, s, 1, &g, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        if (b.kind == B_DROP) {
            HFONT tiny = CreateFontW(-S(9), 0, 0, 0, 0, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_iconFont ? L"Segoe MDL2 Assets" : L"");
            SelectObject(mem, tiny);
            RECT d{b.rc.right - S(20), b.rc.top, b.rc.right - S(4), b.rc.bottom};
            DrawTextW(mem, L"\xE70D", 1, &d, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
            SelectObject(mem, g_font);
            DeleteObject(tiny);
        }
    }
    // search box frame and icon
    if (IsWindowVisible(g_search)) {
        HBRUSH eb = CreateSolidBrush(g_dark ? RGB(30, 30, 30) : RGB(255, 255, 255));
        fillRound(mem, g_searchRc, T.border);
        RECT in = g_searchRc;
        InflateRect(&in, -1, -1);
        fillRound(mem, in, g_dark ? RGB(30, 30, 30) : RGB(255, 255, 255));
        DeleteObject(eb);
        SelectObject(mem, g_iconFont);
        SetTextColor(mem, T.dim);
        RECT ic{g_searchRc.left + S(6), g_searchRc.top, g_searchRc.left + S(28), g_searchRc.bottom};
        DrawTextW(mem, L"\xE721", 1, &ic, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    }
    SelectObject(mem, g_font);
    SetTextColor(mem, T.dim);
    DrawTextW(mem, g_status.c_str(), -1, &g_statusRc, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    DeleteObject(lb);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void setStatus(const std::wstring& s) {
    g_status = s;
    InvalidateRect(g_bar, &g_statusRc, FALSE);
}

void uiUpdate() {
    if (!g_main) return;
    bool doc = viewHasDoc();
    int n = viewPageCount(), cur = viewCurrentPage();
    for (auto& b : g_btns) {
        b.enabled = doc || b.cmd == CM_MENU || b.cmd == CM_OPEN || b.cmd == CM_SIDEBAR;
        b.active = false;
        switch (b.cmd) {
        case CM_PREVPAGE: b.enabled = doc && cur > 0; break;
        case CM_NEXTPAGE: b.enabled = doc && cur < n - 1; break;
        case CM_UNDO: b.enabled = doc && viewCanUndo(); break;
        case CM_REDO: b.enabled = doc && viewCanRedo(); break;
        case CM_SAVE: b.enabled = doc; break;
        case CM_SIDEBAR: b.active = g_sideShown; break;
        case CM_FITPAGE: b.glyph = viewFit() == FIT_PAGE ? 0xE9A6 : 0xE9A6; break;
        case CM_TOOL_SELECT: b.active = doc && g_tool == TOOL_SELECT; break;
        case CM_TOOL_HIGHLIGHT: b.active = doc && g_tool == TOOL_HIGHLIGHT; break;
        case CM_TOOL_INK: b.active = doc && g_tool == TOOL_INK; break;
        case CM_TOOL_TEXT: b.active = doc && g_tool == TOOL_TEXT; break;
        }
    }
    if (GetFocus() != g_pageEdit) SetWindowTextW(g_pageEdit, doc ? std::to_wstring(cur + 1).c_str() : L"");
    EnableWindow(g_pageEdit, doc);
    std::wstring title = doc ? (g_dirty ? L"• " : L"") + viewTitle() + L" - Dokvy" : L"Dokvy";
    wchar_t old[512];
    GetWindowTextW(g_main, old, 512);
    if (title != old) SetWindowTextW(g_main, title.c_str());
    InvalidateRect(g_bar, nullptr, FALSE);
}

// ---------------------------------------------------------------- sidebar: thumbnails
struct ThumbRow {
    int y, h, th;  // row top, row height, thumbnail height
};
static std::vector<ThumbRow> g_rows;
static int g_thumbScroll = 0, g_thumbW = 0, g_rowsH = 0;
static std::vector<bool> g_thumbSel;
static int g_thumbAnchor = -1, g_dropAt = -1, g_lastCur = -1;
static bool g_thumbDrag = false, g_thumbPressed = false;
static POINT g_thumbDown;

static void thumbsLayout() {
    RECT rc;
    GetClientRect(g_thumbs, &rc);
    int n = viewPageCount();
    g_thumbW = std::max(S(40), (int)rc.right - S(56));
    g_rows.resize(n);
    g_thumbSel.resize(n, false);
    int y = S(8);
    for (int i = 0; i < n; i++) {
        int th = 0;
        viewThumb(i, g_thumbW, th);  // only computes the height unless it is visible later
        g_rows[i] = {y, th + S(30), th};
        y += th + S(30);
    }
    g_rowsH = y + S(8);
    SCROLLINFO si{sizeof si, SIF_ALL};
    si.nMax = g_rowsH - 1, si.nPage = rc.bottom;
    g_thumbScroll = std::clamp(g_thumbScroll, 0, std::max(0, g_rowsH - (int)rc.bottom));
    si.nPos = g_thumbScroll;
    SetScrollInfo(g_thumbs, SB_VERT, &si, TRUE);
}

void sideRebuild() {
    if (!g_side) return;
    g_thumbSel.assign(viewPageCount(), false);
    g_thumbAnchor = -1;
    g_thumbScroll = 0;
    g_lastCur = -1;
    thumbsLayout();
    InvalidateRect(g_thumbs, nullptr, FALSE);
    // outline
    TreeView_DeleteAllItems(g_tree);
    if (viewHasDoc()) {
        int budget = 5000;
        std::function<void(FPDF_BOOKMARK, HTREEITEM, int)> add = [&](FPDF_BOOKMARK bm, HTREEITEM parent, int depth) {
            for (; bm && budget > 0 && depth < 32; bm = FPDFBookmark_GetNextSibling(g_doc.doc, bm), budget--) {
                unsigned long n = FPDFBookmark_GetTitle(bm, nullptr, 0);
                std::vector<unsigned short> buf(n / 2 + 1);
                FPDFBookmark_GetTitle(bm, buf.data(), n);
                std::wstring title = fromUtf16(buf.data(), n / 2);
                FPDF_DEST d = FPDFBookmark_GetDest(g_doc.doc, bm);
                if (!d) {
                    FPDF_ACTION a = FPDFBookmark_GetAction(bm);
                    if (a && FPDFAction_GetType(a) == PDFACTION_GOTO) d = FPDFAction_GetDest(g_doc.doc, a);
                }
                int page = d ? FPDFDest_GetDestPageIndex(g_doc.doc, d) : -1;
                TVINSERTSTRUCTW is{parent, TVI_LAST};
                is.item.mask = TVIF_TEXT | TVIF_PARAM;
                is.item.pszText = const_cast<wchar_t*>(title.c_str());
                is.item.lParam = page;
                HTREEITEM it = TreeView_InsertItem(g_tree, &is);
                add(FPDFBookmark_GetFirstChild(g_doc.doc, bm), it, depth + 1);
                if (depth == 0) TreeView_Expand(g_tree, it, TVE_EXPAND);
            }
        };
        add(FPDFBookmark_GetFirstChild(g_doc.doc, nullptr), TVI_ROOT, 0);
    }
    InvalidateRect(g_side, nullptr, FALSE);
}

void sideInvalidate() {
    if (!g_thumbs) return;
    int cur = viewCurrentPage();
    if (cur != g_lastCur && cur >= 0 && cur < (int)g_rows.size()) {
        g_lastCur = cur;
        RECT rc;
        GetClientRect(g_thumbs, &rc);
        auto& r = g_rows[cur];
        if (r.y < g_thumbScroll || r.y + r.h > g_thumbScroll + rc.bottom) {
            g_thumbScroll = std::clamp(r.y - (int)rc.bottom / 3, 0, std::max(0, g_rowsH - (int)rc.bottom));
            SetScrollPos(g_thumbs, SB_VERT, g_thumbScroll, TRUE);
        }
    }
    InvalidateRect(g_thumbs, nullptr, FALSE);
}

std::vector<int> sideSelection() {
    std::vector<int> s;
    for (size_t i = 0; i < g_thumbSel.size(); i++)
        if (g_thumbSel[i]) s.push_back((int)i);
    if (s.empty() && viewHasDoc()) s.push_back(viewCurrentPage());
    return s;
}

void sideSelect(int page) {
    g_thumbSel.assign(viewPageCount(), false);
    if (page >= 0 && page < (int)g_thumbSel.size()) g_thumbSel[page] = true;
    g_thumbAnchor = page;
    InvalidateRect(g_thumbs, nullptr, FALSE);
}

static int rowAt(int y) {
    y += g_thumbScroll;
    for (size_t i = 0; i < g_rows.size(); i++)
        if (y >= g_rows[i].y && y < g_rows[i].y + g_rows[i].h) return (int)i;
    return -1;
}
static int dropIndexAt(int y) {  // insertion point 0..n
    y += g_thumbScroll;
    for (size_t i = 0; i < g_rows.size(); i++)
        if (y < g_rows[i].y + g_rows[i].h / 2) return (int)i;
    return (int)g_rows.size();
}

static void paintThumbs(HDC dc) {
    RECT rc;
    GetClientRect(g_thumbs, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(T.bar);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);
    HDC src = CreateCompatibleDC(dc);
    int cur = viewCurrentPage();
    for (size_t i = 0; i < g_rows.size(); i++) {
        auto& r = g_rows[i];
        int y = r.y - g_thumbScroll;
        if (y > rc.bottom) break;
        if (y + r.h < 0) continue;
        int x = (rc.right - g_thumbW) / 2;
        RECT box{x, y, x + g_thumbW, y + r.th};
        bool sel = i < g_thumbSel.size() && g_thumbSel[i];
        if (sel || (int)i == cur) {
            RECT hl = box;
            InflateRect(&hl, S(4), S(4));
            fillRound(mem, hl, sel ? (g_dark ? RGB(60, 75, 90) : RGB(204, 228, 247)) : T.hot);
        }
        int th = 0;
        HBITMAP b = viewThumb((int)i, g_thumbW, th);
        if (b) {
            SelectObject(src, b);
            BitBlt(mem, box.left, box.top, g_thumbW, std::min(th, r.th), src, 0, 0, SRCCOPY);
        } else {
            FillRect(mem, &box, (HBRUSH)GetStockObject(WHITE_BRUSH));
        }
        HBRUSH fr = CreateSolidBrush((int)i == cur ? T.accent : T.border);
        FrameRect(mem, &box, fr);
        DeleteObject(fr);
        RECT lab{0, box.bottom + S(4), rc.right, box.bottom + S(22)};
        SelectObject(mem, (int)i == cur ? g_boldFont : g_font);
        SetTextColor(mem, (int)i == cur ? T.text : T.dim);
        DrawTextW(mem, std::to_wstring(i + 1).c_str(), -1, &lab, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    }
    if (g_thumbDrag && g_dropAt >= 0) {
        int y = (g_dropAt < (int)g_rows.size() ? g_rows[g_dropAt].y - S(6) : g_rowsH - S(10)) - g_thumbScroll;
        RECT ln{S(10), y - S(1), rc.right - S(10), y + S(2)};
        HBRUSH ab = CreateSolidBrush(T.accent);
        FillRect(mem, &ln, ab);
        DeleteObject(ab);
    }
    DeleteDC(src);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void thumbsMenu(int x, int y);

static LRESULT CALLBACK thumbsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        thumbsLayout();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintThumbs(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO si{sizeof si, SIF_ALL};
        GetScrollInfo(h, SB_VERT, &si);
        int pos = si.nPos;
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= S(40); break;
        case SB_LINEDOWN: pos += S(40); break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        }
        g_thumbScroll = std::clamp(pos, 0, std::max(0, si.nMax + 1 - (int)si.nPage));
        SetScrollPos(h, SB_VERT, g_thumbScroll, TRUE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        RECT rc;
        GetClientRect(h, &rc);
        g_thumbScroll = std::clamp(g_thumbScroll - GET_WHEEL_DELTA_WPARAM(wp) * S(120) / WHEEL_DELTA, 0, std::max(0, g_rowsH - (int)rc.bottom));
        SetScrollPos(h, SB_VERT, g_thumbScroll, TRUE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        int r = rowAt(GET_Y_LPARAM(lp));
        if (r < 0) return 0;
        bool ctrl = wp & MK_CONTROL, shift = wp & MK_SHIFT;
        if (shift && g_thumbAnchor >= 0) {
            g_thumbSel.assign(g_rows.size(), false);
            for (int i = std::min(r, g_thumbAnchor); i <= std::max(r, g_thumbAnchor); i++) g_thumbSel[i] = true;
        } else if (ctrl) {
            g_thumbSel[r] = !g_thumbSel[r];
            g_thumbAnchor = r;
        } else if (!g_thumbSel[r]) {
            sideSelect(r);
        }
        g_thumbDown = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        g_thumbPressed = true;
        SetCapture(h);
        viewGoTo(r);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_thumbPressed) {
            if (!g_thumbDrag && std::abs(GET_Y_LPARAM(lp) - g_thumbDown.y) > S(6)) g_thumbDrag = true;
            if (g_thumbDrag) {
                g_dropAt = dropIndexAt(GET_Y_LPARAM(lp));
                RECT rc;
                GetClientRect(h, &rc);
                if (GET_Y_LPARAM(lp) < S(20)) SendMessageW(h, WM_VSCROLL, SB_LINEUP, 0);
                if (GET_Y_LPARAM(lp) > rc.bottom - S(20)) SendMessageW(h, WM_VSCROLL, SB_LINEDOWN, 0);
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_thumbPressed) {
            g_thumbPressed = false;
            ReleaseCapture();
            if (g_thumbDrag && g_dropAt >= 0) {
                auto sel = sideSelection();
                int dest = 0;  // the drop index counted among the pages that are not moved
                for (int i = 0; i < g_dropAt; i++)
                    if (!(i < (int)g_thumbSel.size() && g_thumbSel[i])) dest++;
                viewMovePages(sel, dest);
            } else if (!(wp & (MK_CONTROL | MK_SHIFT))) {
                int r = rowAt(GET_Y_LPARAM(lp));
                if (r >= 0) sideSelect(r);
            }
            g_thumbDrag = false;
            g_dropAt = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if ((HWND)lp != h && g_thumbPressed && GetCapture()) {  // capture taken by someone else: cancel the drag
            g_thumbPressed = g_thumbDrag = false;
            g_dropAt = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_RBUTTONUP: {
        int r = rowAt(GET_Y_LPARAM(lp));
        if (r >= 0 && !g_thumbSel[r]) sideSelect(r), viewGoTo(r);
        thumbsMenu(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_DELETE) SendMessageW(g_main, WM_COMMAND, CM_DELPAGES, 0);
        else if (wp == VK_UP || wp == VK_DOWN) {
            int r = std::clamp(viewCurrentPage() + (wp == VK_UP ? -1 : 1), 0, viewPageCount() - 1);
            sideSelect(r);
            viewGoTo(r);
        } else if (wp == 'A' && GetKeyState(VK_CONTROL) < 0) {
            g_thumbSel.assign(g_rows.size(), true);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void thumbsMenu(int x, int y) {
    POINT pt{x, y};
    ClientToScreen(g_thumbs, &pt);
    HMENU m = CreatePopupMenu();
    bool many = sideSelection().size() > 1;
    AppendMenuW(m, MF_STRING, CM_ROTATECW, many ? L"Rotate pages clockwise" : L"Rotate page clockwise");
    AppendMenuW(m, MF_STRING, CM_ROTATECCW, many ? L"Rotate pages counterclockwise" : L"Rotate page counterclockwise");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_MOVEUP, L"Move up");
    AppendMenuW(m, MF_STRING, CM_MOVEDOWN, L"Move down");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_INSERTPAGES, L"Insert pages from file…");
    AppendMenuW(m, MF_STRING, CM_EXTRACT, many ? L"Save selected pages as…" : L"Save page as…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_DELPAGES, many ? L"Delete pages\tDel" : L"Delete page\tDel");
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_main, nullptr);
    DestroyMenu(m);
}

// ---------------------------------------------------------------- sidebar frame (tabs)
static RECT g_tabRc[2];
static void layoutSide() {
    RECT rc;
    GetClientRect(g_side, &rc);
    int th = S(36);
    g_tabRc[0] = {S(8), S(4), rc.right / 2, th - S(4)};
    g_tabRc[1] = {rc.right / 2, S(4), rc.right - S(8), th - S(4)};
    SetWindowPos(g_thumbs, nullptr, 0, th, rc.right - 1, rc.bottom - th, SWP_NOZORDER | (g_sideTab == 0 ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    SetWindowPos(g_tree, nullptr, S(4), th, rc.right - S(5), rc.bottom - th, SWP_NOZORDER | (g_sideTab == 1 ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
}

static LRESULT CALLBACK sideProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        layoutSide();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        RECT head{0, 0, rc.right, S(36)};
        HBRUSH bg = CreateSolidBrush(T.bar);
        FillRect(dc, &head, bg);
        DeleteObject(bg);
        RECT edge{rc.right - 1, 0, rc.right, rc.bottom};
        HBRUSH lb = CreateSolidBrush(T.border);
        FillRect(dc, &edge, lb);
        DeleteObject(lb);
        SetBkMode(dc, TRANSPARENT);
        const wchar_t* names[] = {L"Pages", L"Outline"};
        for (int i = 0; i < 2; i++) {
            SelectObject(dc, i == g_sideTab ? g_boldFont : g_font);
            SetTextColor(dc, i == g_sideTab ? T.text : T.dim);
            DrawTextW(dc, names[i], -1, &g_tabRc[i], DT_SINGLELINE | DT_CENTER | DT_VCENTER);
            if (i == g_sideTab) {
                int cx = (g_tabRc[i].left + g_tabRc[i].right) / 2;
                RECT u{cx - S(12), g_tabRc[i].bottom - S(3), cx + S(12), g_tabRc[i].bottom};
                fillRound(dc, u, T.accent);
            }
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        for (int i = 0; i < 2; i++)
            if (PtInRect(&g_tabRc[i], {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
                g_sideTab = i;
                layoutSide();
                InvalidateRect(h, nullptr, FALSE);
            }
        return 0;
    case WM_NOTIFY: {
        auto* nm = (NMHDR*)lp;
        if (nm->hwndFrom == g_tree && (nm->code == TVN_SELCHANGEDW || nm->code == NM_CLICK)) {
            HTREEITEM it = nm->code == NM_CLICK ? nullptr : ((NMTREEVIEWW*)lp)->itemNew.hItem;
            if (nm->code == NM_CLICK) {
                TVHITTESTINFO hi{};
                GetCursorPos(&hi.pt);
                ScreenToClient(g_tree, &hi.pt);
                it = TreeView_HitTest(g_tree, &hi);
                if (!(hi.flags & TVHT_ONITEM)) it = nullptr;
            }
            if (it) {
                TVITEMW ti{TVIF_PARAM};
                ti.hItem = it;
                TreeView_GetItem(g_tree, &ti);
                if (ti.lParam >= 0) viewGoTo((int)ti.lParam);
            }
        }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------- layout of the main window
static void layoutMain() {
    RECT rc;
    GetClientRect(g_main, &rc);
    int bh = barHeight(), sw = g_sideShown && viewHasDoc() ? S(188) : 0;
    SetWindowPos(g_bar, nullptr, 0, 0, rc.right, bh, SWP_NOZORDER);
    SetWindowPos(g_side, nullptr, 0, bh, sw, rc.bottom - bh, SWP_NOZORDER | (sw ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    SetWindowPos(g_view, nullptr, sw, bh, rc.right - sw, rc.bottom - bh, SWP_NOZORDER);
    layoutBar();
}

// ---------------------------------------------------------------- dialogs
static std::wstring g_pwFile;
static bool g_pwRetry;
static std::string* g_pwOut;
void centerOnOwner(HWND dlg) {
    HWND owner = GetWindow(dlg, GW_OWNER);
    RECT o, d;
    if (!owner || !GetWindowRect(owner, &o) || !GetWindowRect(dlg, &d)) return;
    int w = d.right - d.left, h = d.bottom - d.top;
    SetWindowPos(dlg, nullptr, (o.left + o.right - w) / 2, (o.top + o.bottom - h) / 3, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static INT_PTR CALLBACK pwProc(HWND h, UINT msg, WPARAM wp, LPARAM) {
    if (msg == WM_INITDIALOG) {
        centerOnOwner(h);
        size_t s = g_pwFile.find_last_of(L"\\/");
        std::wstring name = s == std::wstring::npos ? g_pwFile : g_pwFile.substr(s + 1);
        std::wstring t = (g_pwRetry ? L"The password was not correct. Try again.\n\n" : L"") + name + L" is protected. Enter the password to open it.";
        SetDlgItemTextW(h, IDC_PWLABEL, t.c_str());
        return TRUE;
    }
    if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        if (LOWORD(wp) == IDOK) {
            int n = GetWindowTextLengthW(GetDlgItem(h, IDC_PW));
            std::wstring w(n, L'\0');
            GetDlgItemTextW(h, IDC_PW, w.data(), n + 1);
            *g_pwOut = toUtf8(w);
            SecureZeroMemory(w.data(), w.size() * sizeof(wchar_t));
        }
        EndDialog(h, LOWORD(wp));
        return TRUE;
    }
    return FALSE;
}

bool askPassword(HWND owner, const std::wstring& file, bool retry, std::string& pw) {
    g_pwFile = file;
    g_pwRetry = retry;
    g_pwOut = &pw;
    return DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_PASSWORD), owner, pwProc, 0) == IDOK;
}

static std::vector<std::wstring> pickFiles(const wchar_t* filter, bool multi, const wchar_t* title) {
    std::vector<wchar_t> buf(32768, 0);
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = g_main;
    of.lpstrFilter = filter;
    of.lpstrFile = buf.data();
    of.nMaxFile = (DWORD)buf.size();
    of.lpstrTitle = title;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | (multi ? OFN_ALLOWMULTISELECT : 0);
    std::vector<std::wstring> out;
    if (!GetOpenFileNameW(&of)) return out;
    std::wstring first = buf.data();
    const wchar_t* p = buf.data() + first.size() + 1;
    if (!*p) return {first};
    for (; *p; p += wcslen(p) + 1) out.push_back(first + L"\\" + p);
    return out;
}

static const wchar_t* kPdfFilter = L"PDF documents (*.pdf)\0*.pdf\0All files\0*.*\0";
static const wchar_t* kPicFilter = L"Pictures\0*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic\0All files\0*.*\0";
static const wchar_t* kAnyFilter = L"PDF documents and pictures\0*.pdf;*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic\0All files\0*.*\0";

static void openFile(const std::wstring& path) {
    if (!viewConfirmClose()) return;
    if (viewOpen(path)) layoutMain();
}

// Combine PDFs and pictures (in the given order) into a new document
static void combine(const std::vector<std::wstring>& files) {
    if (files.empty() || !viewConfirmClose()) return;
    FPDF_DOCUMENT out = FPDF_CreateNewDocument();
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    for (auto& f : files) {
        bool ok;
        if (isImageFile(f)) {
            ok = appendImagePage(out, f, FPDF_GetPageCount(out));
        } else {
            Doc d;
            std::string pw;
            unsigned long e;
            bool retry = false;
            while ((e = docOpenFile(d, f, pw)) == FPDF_ERR_PASSWORD) {
                if (!askPassword(g_main, f, retry, pw)) break;
                retry = true;
            }
            ok = e == FPDF_ERR_SUCCESS && FPDF_ImportPages(out, d.doc, nullptr, FPDF_GetPageCount(out));
            docClose(d);
        }
        if (!ok) {
            SetCursor(old);
            std::wstring msg = L"This file could not be added:\n" + f + L"\n\nContinue with the other files?";
            if (MessageBoxW(g_main, msg.c_str(), L"Dokvy", MB_YESNO | MB_ICONWARNING) != IDYES) {
                FPDF_CloseDocument(out);
                return;
            }
        }
    }
    SetCursor(old);
    if (FPDF_GetPageCount(out) == 0) {
        FPDF_CloseDocument(out);
        return;
    }
    viewAdoptNew(out);
    layoutMain();
}

static void showSignMenu(const RECT& anchor) {
    HMENU m = CreatePopupMenu();
    auto& sigs = savedSignatures();
    for (size_t i = 0; i < sigs.size(); i++) AppendMenuW(m, MF_OWNERDRAW, CM_SIG_FIRST + i, (LPCWSTR)(i + 1));
    if (!sigs.empty()) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_NEWSIG, L"Add signature…");
    if (!sigs.empty()) {
        HMENU del = CreatePopupMenu();
        for (size_t i = 0; i < sigs.size(); i++) AppendMenuW(del, MF_OWNERDRAW, CM_DELSIG_FIRST + i, (LPCWSTR)(i + 1));
        AppendMenuW(m, MF_POPUP, (UINT_PTR)del, L"Remove a saved signature");
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_CHECK, L"Check mark");
    AppendMenuW(m, MF_STRING, CM_CROSS, L"Cross mark");
    AppendMenuW(m, MF_STRING, CM_DATE, L"Today's date");
    POINT pt{anchor.left, anchor.bottom};
    ClientToScreen(g_bar, &pt);
    TrackPopupMenu(m, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, g_main, nullptr);
    DestroyMenu(m);
}

static void showZoomMenu(const RECT& anchor) {
    HMENU m = CreatePopupMenu();
    static const int pct[] = {25, 50, 75, 100, 125, 150, 200, 300, 400, 800};
    for (int i = 0; i < (int)std::size(pct); i++) AppendMenuW(m, MF_STRING, CM_ZOOM_FIRST + i, (std::to_wstring(pct[i]) + L"%").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (viewFit() == FIT_WIDTH ? MF_CHECKED : 0), CM_FITWIDTH, L"Fit width\tCtrl+0");
    AppendMenuW(m, MF_STRING | (viewFit() == FIT_PAGE ? MF_CHECKED : 0), CM_FITPAGE, L"Fit page\tCtrl+2");
    POINT pt{anchor.left, anchor.bottom};
    ClientToScreen(g_bar, &pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD, pt.x, pt.y, 0, g_main, nullptr);
    DestroyMenu(m);
    if (cmd >= CM_ZOOM_FIRST && cmd < CM_ZOOM_FIRST + (int)std::size(pct)) viewSetZoom(pct[cmd - CM_ZOOM_FIRST] / 100.0, FIT_NONE);
    else if (cmd) SendMessageW(g_main, WM_COMMAND, cmd, 0);
}

static void showMainMenu(int x, int y) {
    bool doc = viewHasDoc();
    UINT d = doc ? MF_STRING : MF_STRING | MF_GRAYED;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_OPEN, L"Open…\tCtrl+O");
    AppendMenuW(m, d, CM_SAVE, L"Save\tCtrl+S");
    AppendMenuW(m, d, CM_SAVEAS, L"Save as…\tCtrl+Shift+S");
    AppendMenuW(m, d, CM_PRINT, L"Print…\tCtrl+P");
    AppendMenuW(m, d, CM_CLOSEDOC, L"Close document\tCtrl+W");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_COMBINE, L"Combine files into one PDF…");
    AppendMenuW(m, MF_STRING, CM_FROMIMAGES, L"Create PDF from pictures…");
    AppendMenuW(m, d, CM_INSERTPAGES, L"Insert pages from file…");
    AppendMenuW(m, d, CM_EXTRACT, L"Save selected pages as…");
    HMENU pages = CreatePopupMenu();
    AppendMenuW(pages, d, CM_ROTATECW, L"Rotate clockwise\tCtrl+Shift++");
    AppendMenuW(pages, d, CM_ROTATECCW, L"Rotate counterclockwise\tCtrl+Shift+-");
    AppendMenuW(pages, d, CM_MOVEUP, L"Move up");
    AppendMenuW(pages, d, CM_MOVEDOWN, L"Move down");
    AppendMenuW(pages, d, CM_DELPAGES, L"Delete");
    AppendMenuW(m, MF_POPUP | (doc ? 0 : MF_GRAYED), (UINT_PTR)pages, L"Pages");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU tools = CreatePopupMenu();
    AppendMenuW(tools, d | (g_tool == TOOL_SELECT ? MF_CHECKED : 0), CM_TOOL_SELECT, L"Select text and fill in forms");
    AppendMenuW(tools, d | (g_tool == TOOL_HIGHLIGHT ? MF_CHECKED : 0), CM_TOOL_HIGHLIGHT, L"Highlight");
    AppendMenuW(tools, d | (g_tool == TOOL_INK ? MF_CHECKED : 0), CM_TOOL_INK, L"Draw");
    AppendMenuW(tools, d | (g_tool == TOOL_TEXT ? MF_CHECKED : 0), CM_TOOL_TEXT, L"Add text");
    AppendMenuW(tools, d, CM_DATE, L"Add today's date");
    AppendMenuW(tools, d, CM_CHECK, L"Add a check mark");
    AppendMenuW(tools, d, CM_CROSS, L"Add a cross mark");
    AppendMenuW(tools, d, CM_NEWSIG, L"Add signature…");
    HMENU pen = CreatePopupMenu();
    const wchar_t* cn[] = {L"Black", L"Blue", L"Red", L"Green"};
    const COLORREF cv[] = {RGB(0, 0, 0), RGB(0, 64, 192), RGB(200, 0, 0), RGB(0, 128, 0)};
    for (int i = 0; i < 4; i++) AppendMenuW(pen, MF_STRING | (g_inkColor == cv[i] ? MF_CHECKED : 0), CM_COLOR_BLACK + i, cn[i]);
    AppendMenuW(tools, MF_POPUP, (UINT_PTR)pen, L"Pen and text colour");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)tools, L"Fill && sign");
    HMENU view = CreatePopupMenu();
    AppendMenuW(view, MF_STRING | (g_sideShown ? MF_CHECKED : 0), CM_SIDEBAR, L"Sidebar\tF4");
    AppendMenuW(view, d, CM_ZOOMIN, L"Zoom in\tCtrl++");
    AppendMenuW(view, d, CM_ZOOMOUT, L"Zoom out\tCtrl+-");
    AppendMenuW(view, d | (viewFit() == FIT_WIDTH ? MF_CHECKED : 0), CM_FITWIDTH, L"Fit width\tCtrl+0");
    AppendMenuW(view, d | (viewFit() == FIT_PAGE ? MF_CHECKED : 0), CM_FITPAGE, L"Fit page\tCtrl+2");
    AppendMenuW(view, d, CM_ACTUAL, L"Actual size\tCtrl+1");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING | (g_theme == 0 ? MF_CHECKED : 0), CM_THEME_SYSTEM, L"Theme: follow Windows");
    AppendMenuW(view, MF_STRING | (g_theme == 1 ? MF_CHECKED : 0), CM_THEME_LIGHT, L"Theme: light");
    AppendMenuW(view, MF_STRING | (g_theme == 2 ? MF_CHECKED : 0), CM_THEME_DARK, L"Theme: dark");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)view, L"View");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, d, CM_PROPERTIES, L"Document properties");
    AppendMenuW(m, MF_STRING, CM_ABOUT, L"About Dokvy");
    AppendMenuW(m, MF_STRING, CM_EXIT, L"Exit");
    TrackPopupMenu(m, TPM_LEFTALIGN | TPM_TOPALIGN, x, y, 0, g_main, nullptr);
    DestroyMenu(m);
}

static void command(int id) {
    bool doc = viewHasDoc();
    switch (id) {
    case CM_MENU: {
        RECT r = g_btns[0].rc;
        POINT pt{r.left, r.bottom};
        ClientToScreen(g_bar, &pt);
        showMainMenu(pt.x, pt.y);
        break;
    }
    case CM_OPEN: {
        auto f = pickFiles(kPdfFilter, false, nullptr);
        if (!f.empty()) openFile(f[0]);
        break;
    }
    case CM_SAVE: viewSave(false); break;
    case CM_SAVEAS: viewSave(true); break;
    case CM_PRINT: viewPrint(); break;
    case CM_CLOSEDOC:
        if (viewConfirmClose()) viewClose(), layoutMain();
        break;
    case CM_EXIT: PostMessageW(g_main, WM_CLOSE, 0, 0); break;
    case CM_COMBINE: combine(pickFiles(kAnyFilter, true, L"Choose the files to combine")); break;
    case CM_FROMIMAGES: combine(pickFiles(kPicFilter, true, L"Choose pictures")); break;
    case CM_INSERTPAGES: {
        if (!doc) break;
        auto f = pickFiles(kAnyFilter, true, L"Insert pages from");
        auto sel = sideSelection();
        int at = sel.empty() ? viewPageCount() : sel.back() + 1;
        for (auto& p : f) {
            int before = viewPageCount();
            viewInsertFile(p, at);
            at += viewPageCount() - before;
        }
        break;
    }
    case CM_EXTRACT: {
        if (!doc) break;
        auto sel = sideSelection();
        std::wstring name = viewTitle();
        if (name.size() > 4) name.resize(name.size() - 4);
        name += sel.size() == 1 ? L" (page " + std::to_wstring(sel[0] + 1) + L").pdf" : L" (selected pages).pdf";
        wchar_t file[MAX_PATH];
        wcsncpy_s(file, name.c_str(), _TRUNCATE);
        OPENFILENAMEW of{sizeof of};
        of.hwndOwner = g_main;
        of.lpstrFilter = kPdfFilter;
        of.lpstrFile = file;
        of.nMaxFile = MAX_PATH;
        of.lpstrDefExt = L"pdf";
        of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (GetSaveFileNameW(&of)) {
            if (_wcsicmp(file, g_doc.path.c_str()) == 0) MessageBoxW(g_main, L"Choose another name than the open document.", L"Dokvy", MB_OK);
            else viewExtractPages(sel, file);
        }
        break;
    }
    case CM_PROPERTIES: viewProperties(); break;
    case CM_ABOUT:
        MessageBoxW(g_main,
                    L"Dokvy 1.0\nA light PDF reader for Windows: read, search, fill in forms and sign.\n\n"
                    L"Uses PDFium (BSD licence) for reading and writing PDF files.",
                    L"About Dokvy", MB_OK | MB_ICONINFORMATION);
        break;
    case CM_UNDO: viewUndo(); break;
    case CM_REDO: viewRedo(); break;
    case CM_COPY: viewCopy(); break;
    case CM_SELECTALL: viewSelectAll(); break;
    case CM_FIND:
        SetFocus(g_search);
        SendMessageW(g_search, EM_SETSEL, 0, -1);
        break;
    case CM_FINDNEXT:
    case CM_FINDPREV: {
        wchar_t q[256];
        GetWindowTextW(g_search, q, 256);
        if (*q) viewFind(q, id == CM_FINDNEXT ? 1 : -1);
        else SetFocus(g_search);
        break;
    }
    case CM_DELETE:
        if (GetFocus() == g_thumbs) command(CM_DELPAGES);
        else viewDeleteSelected();
        break;
    case CM_ESCAPE:
        if (GetFocus() == g_search) {
            SetWindowTextW(g_search, L"");
            viewFindClose();
            SetFocus(g_view);
        } else {
            viewSetTool(TOOL_SELECT);
        }
        break;
    case CM_ZOOMIN: viewZoomStep(1); break;
    case CM_ZOOMOUT: viewZoomStep(-1); break;
    case CM_FITWIDTH: viewSetZoom(0, FIT_WIDTH); break;
    case CM_FITPAGE: viewSetZoom(0, viewFit() == FIT_PAGE && GetKeyState(VK_CONTROL) >= 0 ? FIT_WIDTH : FIT_PAGE); break;
    case CM_ACTUAL: viewSetZoom(1, FIT_NONE); break;
    case CM_ZOOMMENU:
        for (auto& b : g_btns)
            if (b.cmd == CM_ZOOMMENU) showZoomMenu(b.rc);
        break;
    case CM_SIDEBAR:
        g_sideShown = !g_sideShown;
        layoutMain();
        uiUpdate();
        break;
    case CM_PREVPAGE: viewGoTo(viewCurrentPage() - 1); break;
    case CM_NEXTPAGE: viewGoTo(viewCurrentPage() + 1); break;
    case CM_FIRSTPAGE: viewGoTo(0); break;
    case CM_LASTPAGE: viewGoTo(viewPageCount() - 1); break;
    case CM_GOTOPAGE:
        SetFocus(g_pageEdit);
        SendMessageW(g_pageEdit, EM_SETSEL, 0, -1);
        break;
    case CM_ROTATECW:
    case CM_ROTATECCW: viewRotatePages(sideSelection(), id == CM_ROTATECW ? 1 : -1); break;
    case CM_DELPAGES: {
        auto sel = sideSelection();
        viewDeletePages(sel);
        if (!sel.empty()) sideSelect(std::min(sel[0], viewPageCount() - 1));
        break;
    }
    case CM_MOVEUP:
    case CM_MOVEDOWN: {
        auto sel = sideSelection();
        if (sel.empty()) break;
        // destination counted among the pages that stay in place
        int dest = id == CM_MOVEUP ? std::max(0, sel.front() - 1) : sel.front() + 1;
        viewMovePages(sel, dest);
        for (int i = 0; i < (int)sel.size(); i++) g_thumbSel.assign(viewPageCount(), false);
        for (int i = 0; i < (int)sel.size(); i++)
            if (dest + i < viewPageCount()) g_thumbSel[dest + i] = true;
        InvalidateRect(g_thumbs, nullptr, FALSE);
        break;
    }
    case CM_TOOL_SELECT: viewSetTool(TOOL_SELECT); break;
    case CM_TOOL_HIGHLIGHT:
        if (viewHasSelection() && g_tool == TOOL_SELECT) viewHighlightSelection();
        else viewSetTool(g_tool == TOOL_HIGHLIGHT ? TOOL_SELECT : TOOL_HIGHLIGHT);
        break;
    case CM_TOOL_INK: viewSetTool(g_tool == TOOL_INK ? TOOL_SELECT : TOOL_INK); break;
    case CM_TOOL_TEXT: viewSetTool(g_tool == TOOL_TEXT ? TOOL_SELECT : TOOL_TEXT); break;
    case CM_DATE: viewPlaceText(todayText()); break;
    case CM_CHECK:
    case CM_CROSS: {
        auto a = id == CM_CHECK ? artCheck() : artCross();
        a->color = g_inkColor;
        viewPlace(a);
        break;
    }
    case CM_SIGNMENU:
        for (auto& b : g_btns)
            if (b.cmd == CM_SIGNMENU) showSignMenu(b.rc);
        break;
    case CM_NEWSIG:
        if (doc)
            if (auto a = signatureDialog(g_main)) viewPlace(a);
        break;
    case CM_THEME_SYSTEM:
    case CM_THEME_LIGHT:
    case CM_THEME_DARK:
        g_theme = id - CM_THEME_SYSTEM;
        applyTheme();
        break;
    case CM_COLOR_BLACK:
    case CM_COLOR_BLUE:
    case CM_COLOR_RED:
    case CM_COLOR_GREEN: {
        const COLORREF cv[] = {RGB(0, 0, 0), RGB(0, 64, 192), RGB(200, 0, 0), RGB(0, 128, 0)};
        g_inkColor = cv[id - CM_COLOR_BLACK];
        break;
    }
    default:
        if (id >= CM_SIG_FIRST && id <= CM_SIG_LAST) {
            auto& s = savedSignatures();
            if (id - CM_SIG_FIRST < (int)s.size()) viewPlace(s[id - CM_SIG_FIRST]);
        } else if (id >= CM_DELSIG_FIRST && id <= CM_DELSIG_LAST) {
            if (MessageBoxW(g_main, L"Remove this saved signature?", L"Dokvy", MB_YESNO | MB_ICONQUESTION) == IDYES)
                deleteSignature(id - CM_DELSIG_FIRST);
        }
    }
}

// ---------------------------------------------------------------- toolbar window and edits
static LRESULT CALLBACK editSub(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        if (id == 1) {  // page number
            if (wp == VK_RETURN) {
                wchar_t s[16];
                GetWindowTextW(h, s, 16);
                int p = _wtoi(s);
                if (p >= 1) viewGoTo(p - 1);
            }
            SetFocus(g_view);
            uiUpdate();
        } else {  // search
            if (wp == VK_ESCAPE) {
                command(CM_ESCAPE);
            } else {
                wchar_t q[256];
                GetWindowTextW(h, q, 256);
                viewFind(q, GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
            }
        }
        return 0;
    }
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

static LRESULT CALLBACK barProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        layoutBar();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintBar(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int b = btnAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (b != g_hot) {
            g_hot = b;
            InvalidateRect(h, nullptr, FALSE);
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_hot = -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        g_pressed = btnAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (g_pressed >= 0 && (g_btns[g_pressed].kind == B_DROP || g_btns[g_pressed].kind == B_ZOOM || g_btns[g_pressed].cmd == CM_MENU)) {
            int i = g_pressed;
            g_pressed = -1;
            InvalidateRect(h, nullptr, FALSE);
            if (g_btns[i].enabled) command(g_btns[i].cmd);
            return 0;
        }
        SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        ReleaseCapture();
        int b = btnAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        int p = g_pressed;
        g_pressed = -1;
        InvalidateRect(h, nullptr, FALSE);
        if (b >= 0 && b == p && g_btns[b].enabled) {
            command(g_btns[b].cmd);
            if (GetFocus() == h || GetFocus() == g_main) SetFocus(g_view);
        }
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        static HBRUSH light = CreateSolidBrush(RGB(255, 255, 255)), dark = CreateSolidBrush(RGB(30, 30, 30));
        SetTextColor(dc, T.text);
        SetBkColor(dc, g_dark ? RGB(30, 30, 30) : RGB(255, 255, 255));
        return (LRESULT)(g_dark ? dark : light);
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        static HBRUSH light = CreateSolidBrush(RGB(255, 255, 255)), dark = CreateSolidBrush(RGB(30, 30, 30));
        SetTextColor(dc, T.dim);
        SetBkColor(dc, g_dark ? RGB(30, 30, 30) : RGB(255, 255, 255));
        return (LRESULT)(g_dark ? dark : light);
    }
    case WM_COMMAND:
        if ((HWND)lp == g_search && HIWORD(wp) == EN_CHANGE) {
            wchar_t q[256];
            GetWindowTextW(g_search, q, 256);
            if (!*q) viewFindClose();
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------- main window
static void createChildren(HWND h) {
    g_bar = CreateWindowExW(0, L"DokvyBar", nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 0, 0, h, nullptr, g_inst, nullptr);
    g_side = CreateWindowExW(0, L"DokvySide", nullptr, WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, h, nullptr, g_inst, nullptr);
    g_view = CreateWindowExW(0, L"DokvyView", nullptr, WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | WS_CLIPCHILDREN, 0, 0, 0,
                             0, h, nullptr, g_inst, nullptr);
    g_thumbs = CreateWindowExW(0, L"DokvyThumbs", nullptr, WS_CHILD | WS_VISIBLE | WS_VSCROLL, 0, 0, 0, 0, g_side, nullptr, g_inst, nullptr);
    g_tree = CreateWindowExW(0, WC_TREEVIEWW, nullptr, WS_CHILD | TVS_HASBUTTONS | TVS_SHOWSELALWAYS | TVS_FULLROWSELECT | TVS_TRACKSELECT, 0, 0,
                             0, 0, g_side, nullptr, g_inst, nullptr);
    TreeView_SetExtendedStyle(g_tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    g_pageEdit = CreateWindowExW(0, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | ES_CENTER | ES_NUMBER | ES_AUTOHSCROLL, 0, 0, 0, 0, g_bar, nullptr,
                                 g_inst, nullptr);
    g_search = CreateWindowExW(0, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, g_bar, nullptr, g_inst, nullptr);
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Find in document");
    SetWindowSubclass(g_pageEdit, editSub, 1, 0);
    SetWindowSubclass(g_search, editSub, 2, 0);
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, g_bar, nullptr, g_inst,
                            nullptr);
    for (size_t i = 0; i < g_btns.size(); i++) {
        if (!g_btns[i].tip) continue;
        TTTOOLINFOW ti{sizeof ti, TTF_SUBCLASS, g_bar, (UINT_PTR)i};
        ti.lpszText = const_cast<wchar_t*>(g_btns[i].tip);
        SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
}

static void setFonts() {
    for (HWND w : {g_pageEdit, g_search, g_tree, g_tip}) SendMessageW(w, WM_SETFONT, (WPARAM)g_font, TRUE);
    TreeView_SetItemHeight(g_tree, S(26));
}

static LRESULT CALLBACK mainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_main = h;
        g_dpi = GetDpiForWindow(h);
        makeFonts();
        createChildren(h);
        setFonts();
        applyTheme();
        DragAcceptFiles(h, TRUE);
        return 0;
    case WM_SIZE:
        layoutMain();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)lp)->ptMinTrackSize = {S(560), S(360)};
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        makeFonts();
        setFonts();
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layoutMain();
        viewDpiChanged();
        sideRebuild();
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0 && g_theme == 0) applyTheme();
        return 0;
    case WM_SETFOCUS:
        SetFocus(g_view);
        return 0;
    case WM_COMMAND:
        command(LOWORD(wp));
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0) {  // Alt or F10 alone
            command(CM_MENU);
            return 0;
        }
        break;
    case WM_MEASUREITEM: {
        auto* mi = (MEASUREITEMSTRUCT*)lp;
        if (mi->CtlType == ODT_MENU) {
            mi->itemWidth = S(200);
            mi->itemHeight = S(56);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        auto* di = (DRAWITEMSTRUCT*)lp;
        if (di->CtlType != ODT_MENU) break;
        auto& sigs = savedSignatures();
        size_t i = (size_t)di->itemData - 1;
        HBRUSH bg = CreateSolidBrush((di->itemState & ODS_SELECTED) ? T.hot : (g_dark ? RGB(43, 43, 43) : RGB(249, 249, 249)));
        FillRect(di->hDC, &di->rcItem, bg);
        DeleteObject(bg);
        if (i < sigs.size()) {
            RECT card = di->rcItem;
            InflateRect(&card, -S(6), -S(4));
            fillRound(di->hDC, card, RGB(255, 255, 255));
            Graphics g(di->hDC);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            auto& a = *sigs[i];
            double k = std::min((card.right - card.left - S(12)) / (double)a.w, (card.bottom - card.top - S(8)) / (double)a.h);
            double w = a.w * k, hh = a.h * k;
            drawArt(g, a, a.color, {k, 0, 0, k, (card.left + card.right - w) / 2, (card.top + card.bottom - hh) / 2});
        }
        return TRUE;
    }
    case WM_DROPFILES: {
        HDROP d = (HDROP)wp;
        UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> files;
        for (UINT i = 0; i < n; i++) {
            wchar_t f[MAX_PATH];
            if (DragQueryFileW(d, i, f, MAX_PATH)) files.push_back(f);
        }
        DragFinish(d);
        if (files.empty()) return 0;
        bool allPics = true;
        for (auto& f : files) allPics &= isImageFile(f);
        if (allPics) combine(files);
        else if (files.size() == 1) openFile(files[0]);
        else if (viewHasDoc() &&
                 MessageBoxW(h, L"Add these files to the end of the open document?\n\nChoose No to combine them into a new PDF.", L"Dokvy",
                             MB_YESNO | MB_ICONQUESTION) == IDYES) {
            for (auto& f : files) viewInsertFile(f, viewPageCount());
        } else {
            combine(files);
        }
        return 0;
    }
    case WM_CLOSE:
        if (!viewConfirmClose()) return 0;
        savePlacement();
        viewClose();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void registerClasses() {
    WNDCLASSEXW wc{sizeof wc};
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = mainProc;
    wc.lpszClassName = L"DokvyMain";
    wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);
    wc.hIcon = wc.hIconSm = nullptr;
    wc.lpfnWndProc = barProc;
    wc.lpszClassName = L"DokvyBar";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = sideProc;
    wc.lpszClassName = L"DokvySide";
    RegisterClassExW(&wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = thumbsProc;
    wc.lpszClassName = L"DokvyThumbs";
    RegisterClassExW(&wc);
    viewRegister();
}

static bool isEditKey(const MSG& m) {
    if (m.message != WM_KEYDOWN) return false;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (m.wParam == VK_DELETE || m.wParam == VK_ESCAPE || m.wParam == VK_BACK) return true;
    if (m.wParam == VK_HOME || m.wParam == VK_END || m.wParam == VK_LEFT || m.wParam == VK_RIGHT) return true;
    return ctrl && (m.wParam == 'C' || m.wParam == 'X' || m.wParam == 'V' || m.wParam == 'A' || m.wParam == 'Z' || m.wParam == 'Y');
}

static HACCEL makeAccel() {
    ACCEL a[] = {
        {FCONTROL | FVIRTKEY, 'O', CM_OPEN},
        {FCONTROL | FVIRTKEY, 'S', CM_SAVE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'S', CM_SAVEAS},
        {FCONTROL | FVIRTKEY, 'P', CM_PRINT},
        {FCONTROL | FVIRTKEY, 'W', CM_CLOSEDOC},
        {FCONTROL | FVIRTKEY, 'Z', CM_UNDO},
        {FCONTROL | FVIRTKEY, 'Y', CM_REDO},
        {FCONTROL | FSHIFT | FVIRTKEY, 'Z', CM_REDO},
        {FCONTROL | FVIRTKEY, 'C', CM_COPY},
        {FCONTROL | FVIRTKEY, 'A', CM_SELECTALL},
        {FCONTROL | FVIRTKEY, 'F', CM_FIND},
        {FVIRTKEY, VK_F3, CM_FINDNEXT},
        {FSHIFT | FVIRTKEY, VK_F3, CM_FINDPREV},
        {FVIRTKEY, VK_DELETE, CM_DELETE},
        {FVIRTKEY, VK_ESCAPE, CM_ESCAPE},
        {FCONTROL | FVIRTKEY, VK_OEM_PLUS, CM_ZOOMIN},
        {FCONTROL | FVIRTKEY, VK_ADD, CM_ZOOMIN},
        {FCONTROL | FVIRTKEY, VK_OEM_MINUS, CM_ZOOMOUT},
        {FCONTROL | FVIRTKEY, VK_SUBTRACT, CM_ZOOMOUT},
        {FCONTROL | FVIRTKEY, '0', CM_FITWIDTH},
        {FCONTROL | FVIRTKEY, '1', CM_ACTUAL},
        {FCONTROL | FVIRTKEY, '2', CM_FITPAGE},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PLUS, CM_ROTATECW},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_ADD, CM_ROTATECW},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_MINUS, CM_ROTATECCW},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_SUBTRACT, CM_ROTATECCW},
        {FVIRTKEY, VK_F4, CM_SIDEBAR},
        {FCONTROL | FVIRTKEY, 'G', CM_GOTOPAGE},
        {FCONTROL | FVIRTKEY, VK_HOME, CM_FIRSTPAGE},
        {FCONTROL | FVIRTKEY, VK_END, CM_LASTPAGE},
    };
    return CreateAcceleratorTableW(a, (int)std::size(a));
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    FPDF_LIBRARY_CONFIG cfg{2, nullptr, nullptr, 0};
    FPDF_InitLibraryWithConfig(&cfg);
    ULONG_PTR gdip;
    GdiplusStartupInput gsi;
    GdiplusStartup(&gdip, &gsi, nullptr);

    if (argc >= 4 && _wcsicmp(argv[1], L"/pt") == 0)  // dokvy /pt "printer" file.pdf [output]
        return printToPrinter(argv[2], argv[3], argc >= 5 ? argv[4] : L"") ? 0 : 1;

    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_TREEVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    g_sideShown = regGet(L"Sidebar", 1) != 0;
    g_sideTab = regGet(L"SideTab", 0) == 1;
    g_theme = (int)std::min<DWORD>(regGet(L"Theme", 0), 2);
    g_inkColor = regGet(L"InkColor", 0);
    applyTheme();  // dark menus must be allowed before any window exists
    buildButtons();
    registerClasses();
    HWND h = CreateWindowExW(0, L"DokvyMain", L"Dokvy", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1200, 860, nullptr,
                             nullptr, inst, nullptr);
    WINDOWPLACEMENT wp{};
    DWORD cb = sizeof wp;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, L"Placement", RRF_RT_REG_BINARY, nullptr, &wp, &cb) == ERROR_SUCCESS && cb == sizeof wp &&
        wp.length == sizeof wp) {
        if (wp.showCmd == SW_SHOWMINIMIZED) wp.showCmd = SW_SHOWNORMAL;
        if (show == SW_SHOWNOACTIVATE || show == SW_SHOWMINNOACTIVE || show == SW_SHOWNA) wp.showCmd = show;
        SetWindowPlacement(h, &wp);
    } else {
        ShowWindow(h, show);
    }
    if (argc >= 2) viewOpen(argv[1]);
    layoutMain();
    uiUpdate();
    UpdateWindow(h);
    LocalFree(argv);
    g_accel = makeAccel();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        HWND f = GetFocus();
        wchar_t cls[16] = {};
        if (f) GetClassNameW(f, cls, 16);
        bool inEdit = _wcsicmp(cls, L"Edit") == 0 || viewWantsKeys();
        bool skip = inEdit && isEditKey(m);
        if (!skip && TranslateAcceleratorW(g_main, g_accel, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    GdiplusShutdown(gdip);
    FPDF_DestroyLibrary();
    return 0;
}
