// Main window: navigation pane, command bar with search, the pages, settings, menus and dialogs.
#include "app.h"
#include "resource.h"
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <wtsapi32.h>
#include <memory>

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "comdlg32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "uxtheme")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

Theme T;
UINT g_dpi = 96;
HFONT g_font, g_fontBold, g_fontIcon, g_fontTitle, g_fontBig, g_fontValue, g_fontSmall;
HIMAGELIST g_icons;
const COLORREF kCpuColor = RGB(17, 125, 187), kMemColor = RGB(139, 18, 174), kDiskColor = RGB(77, 166, 12),
               kNetColor = RGB(167, 79, 1), kGpuColor = RGB(0, 140, 150);

static HWND g_main, g_nav, g_bar, g_search, g_perf;
static Table g_tables[P_COUNT];
static int g_page = P_PROC, g_speed = 1, g_themeMode = 0, g_modal = 0;
static bool g_onTop = false, g_navWide = true;
static int g_navHover = -1, g_barHover = -1, g_barDown = -1;
static HACCEL g_accel;
static const wchar_t* kKey = L"Software\\Aktivitet";

static const struct { wchar_t glyph; const wchar_t* name; int page; } kNav[] = {
    { 0xE71D, L"Processes", P_PROC }, { 0xE9D9, L"Performance", P_PERF }, { 0xE7E8, L"Startup apps", P_STARTUP },
    { 0xE716, L"Users", P_USERS }, { 0xE8FD, L"Details", P_DETAILS }, { 0xE912, L"Services", P_SERVICES },
};
static const int kNavCount = 6;

// ---- small drawing helpers ------------------------------------------------------

COLORREF blend(COLORREF a, COLORREF b, float t) {
    auto mix = [&](int x, int y) { return (int)(x + (y - x) * t + 0.5f); };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

void fillRect(HDC dc, const RECT& r, COLORREF c) {
    SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
}

void drawText(HDC dc, const std::wstring& s, RECT r, COLORREF c, HFONT f, UINT flags) {
    HGDIOBJ o = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, o);
}

static void roundFill(HDC dc, RECT r, int rad, COLORREF fill, COLORREF border) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

// ---- settings in HKCU\Software\Aktivitet ------------------------------------------

DWORD regInt(const wchar_t* name, DWORD def) {
    DWORD v, n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, nullptr, &v, &n) ? def : v;
}
void regSetInt(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_DWORD, &v, sizeof v);
}
bool regBin(const wchar_t* name, void* data, DWORD size) {
    DWORD n = size;
    return !RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_BINARY, nullptr, data, &n) && n == size;
}
void regSetBin(const wchar_t* name, const void* data, DWORD size) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_BINARY, data, size);
}

// ---- theme ---------------------------------------------------------------------

// uxtheme's unnamed exports give menus and scrollbars the dark look (used by Explorer and Notepad).
enum AppMode { AM_DEFAULT, AM_ALLOWDARK, AM_FORCEDARK, AM_FORCELIGHT };
static void setDarkApis(bool dark, std::initializer_list<HWND> wnds) {
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    auto setMode = (int(WINAPI*)(int))GetProcAddress(ux, MAKEINTRESOURCEA(135));
    auto allow = (BOOL(WINAPI*)(HWND, BOOL))GetProcAddress(ux, MAKEINTRESOURCEA(133));
    auto flush = (void(WINAPI*)())GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (setMode) setMode(dark ? AM_FORCEDARK : AM_FORCELIGHT);
    if (flush) flush();
    for (HWND h : wnds) {
        if (allow) allow(h, dark);
        SetWindowTheme(h, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }
}

static bool systemDark() {
    DWORD v = 1, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v == 0;
}

static void makeTheme() {
    bool dark = g_themeMode == 2 || (g_themeMode == 0 && systemDark());
    DWORD acc = 0, n = sizeof acc;
    COLORREF accent = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD,
                                   nullptr, &acc, &n) ? RGB(0, 103, 192) : (acc & 0xFFFFFF);
    if (dark) {
        T = { true, RGB(32, 32, 32), RGB(26, 26, 26), RGB(255, 255, 255), RGB(170, 170, 170), RGB(58, 58, 58),
              RGB(0, 0, 0), RGB(45, 45, 45), accent, RGB(45, 45, 45), RGB(56, 50, 28), RGB(150, 104, 18) };
        T.sel = blend(accent, T.bg, 0.62f);
    } else {
        T = { false, RGB(255, 255, 255), RGB(243, 243, 243), RGB(27, 27, 27), RGB(96, 96, 96), RGB(229, 229, 229),
              RGB(0, 0, 0), RGB(242, 242, 242), accent, RGB(255, 255, 255), RGB(255, 244, 196), RGB(255, 176, 64) };
        T.sel = blend(accent, T.bg, 0.8f);
    }
}

static void applyTheme() {
    makeTheme();
    BOOL dark = T.dark;
    DwmSetWindowAttribute(g_main, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    std::initializer_list<HWND> wnds = { g_tables[P_PROC].lv, g_tables[P_STARTUP].lv, g_tables[P_USERS].lv,
                                         g_tables[P_DETAILS].lv, g_tables[P_SERVICES].lv };
    setDarkApis(T.dark, wnds);
    for (auto& t : g_tables) if (t.lv) t.applyTheme();
    perfThemeChanged();
    InvalidateRect(g_main, nullptr, TRUE);
    InvalidateRect(g_nav, nullptr, FALSE);
    InvalidateRect(g_bar, nullptr, FALSE);
    InvalidateRect(g_search, nullptr, TRUE);
}

static HFONT mkFont(int px, int weight, const wchar_t* face) {
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
}

static bool fontExists(const wchar_t* face) {
    HDC dc = GetDC(nullptr);
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, face);
    bool found = false;
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) { *(bool*)p = true; return 0; }, (LPARAM)&found, 0);
    ReleaseDC(nullptr, dc);
    return found;
}

static void makeFonts() {
    static const wchar_t* text = fontExists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    static const wchar_t* disp = fontExists(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    static const wchar_t* icons = fontExists(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    for (HFONT f : { g_font, g_fontBold, g_fontIcon, g_fontTitle, g_fontBig, g_fontValue, g_fontSmall }) if (f) DeleteObject(f);
    g_font = mkFont(S(14), FW_NORMAL, text);
    g_fontBold = mkFont(S(14), FW_SEMIBOLD, text);
    g_fontTitle = mkFont(S(16), FW_SEMIBOLD, text);
    g_fontValue = mkFont(S(22), FW_NORMAL, disp);
    g_fontBig = mkFont(S(28), FW_SEMIBOLD, disp);
    g_fontIcon = mkFont(S(16), FW_NORMAL, icons);
    g_fontSmall = mkFont(S(10), FW_NORMAL, icons);
}

// ---- layout ----------------------------------------------------------------------

static int navWidth() { return g_navWide ? S(210) : S(52); }
static const int kBarH = 56;

static RECT searchRect();

static HWND g_tips;
struct BarButton { wchar_t glyph; const wchar_t* label; int cmd; bool enabled; RECT rc; };
static std::vector<BarButton> barButtons();
static RECT navItemRect(int i);

// Tooltips name the icon-only command buttons and the collapsed navigation items.
static void updateTips() {
    if (!g_tips) return;
    TTTOOLINFOW ti{ sizeof ti };
    while (SendMessageW(g_tips, TTM_ENUMTOOLSW, 0, (LPARAM)&ti)) SendMessageW(g_tips, TTM_DELTOOLW, 0, (LPARAM)&ti);
    auto add = [](HWND owner, UINT id, RECT r, const wchar_t* text) {
        TTTOOLINFOW t{ sizeof t };
        t.uFlags = TTF_SUBCLASS;
        t.hwnd = owner;
        t.uId = id;
        t.rect = r;
        t.lpszText = (wchar_t*)text;
        SendMessageW(g_tips, TTM_ADDTOOLW, 0, (LPARAM)&t);
    };
    auto bs = barButtons();
    for (UINT i = 0; i < bs.size(); i++) add(g_bar, i, bs[i].rc, bs[i].label);
    add(g_nav, 100, navItemRect(-1), g_navWide ? L"Collapse navigation" : L"Expand navigation");
    if (!g_navWide) {
        for (int i = 0; i < kNavCount; i++) add(g_nav, 101 + i, navItemRect(i), kNav[i].name);
        add(g_nav, 120, navItemRect(kNavCount), L"Settings");
    }
}

static void layout() {
    RECT cr;
    GetClientRect(g_main, &cr);
    int nw = navWidth();
    MoveWindow(g_nav, 0, 0, nw, cr.bottom, TRUE);
    MoveWindow(g_bar, nw, 0, cr.right - nw, S(kBarH), TRUE);
    RECT s = searchRect();
    MoveWindow(g_search, nw + s.left + S(32), s.top + S(7), s.right - s.left - S(40), s.bottom - s.top - S(13), TRUE);
    ShowWindow(g_search, g_page == P_PERF ? SW_HIDE : SW_SHOW);
    for (int p = 0; p < P_COUNT; p++) {
        HWND w = p == P_PERF ? g_perf : g_tables[p].lv;
        if (!w) continue;
        MoveWindow(w, nw, S(kBarH), cr.right - nw, cr.bottom - S(kBarH), TRUE);
        ShowWindow(w, p == g_page ? SW_SHOW : SW_HIDE);
    }
    updateTips();
}

// ---- refreshing ------------------------------------------------------------------

static void refreshPage() {
    if (g_page == P_PERF) perfUpdate();
    else g_tables[g_page].refresh();
    InvalidateRect(g_bar, nullptr, FALSE);
}

static void setTimerSpeed() {
    static const UINT ms[] = { 500, 1000, 4000 };
    KillTimer(g_main, 1);
    if (g_speed < 3) SetTimer(g_main, 1, ms[g_speed], nullptr);
}

// CPU speed and GPU figures come from performance counters, which are loaded only when shown.
static void wantCounters() {
    int gpuCol = g_page == P_PROC || g_page == P_USERS ? 5 : g_page == P_DETAILS ? 24 : -1;
    if (g_page == P_PERF || (gpuCol >= 0 && g_tables[g_page].cols[gpuCol].visible)) sampleWantPdh();
}

static void tick() {
    wantCounters();
    g_perfVisible = g_page == P_PERF && !IsIconic(g_main);
    sampleRequest();  // answered by WM_APP_SAMPLED
}

static void onSampled() {
    if (!sampleAdopt()) return;
    if (IsIconic(g_main) || g_modal) return;  // keep sampling for the graphs, skip the painting
    refreshPage();
    if (g_page != P_PERF) perfUpdate();  // keeps the item list current for when it is opened
}

static void setPage(int p) {
    if (p < 0 || p >= P_COUNT) return;
    if (g_page != P_PERF) g_tables[g_page].syncWidths();
    g_page = p;
    regSetInt(L"Page", (DWORD)p);
    wantCounters();
    if (p != P_PERF) {
        wchar_t q[256];
        GetWindowTextW(g_search, q, 256);
        g_tables[p].filter = q;
        if (p == P_STARTUP) loadStartup();
        if (p == P_SERVICES) loadServices();
    }
    refreshPage();
    layout();
    InvalidateRect(g_nav, nullptr, FALSE);
    SetFocus(p == P_PERF ? g_perf : g_tables[p].lv);
}

// ---- the selection, captured so menus and dialogs never hold Row pointers ------------

struct Target {
    int kind = -1;                  // -1 nothing selected
    std::wstring key, name, path;
    std::vector<DWORD> pids;
    DWORD pid = 0;                  // the single process, 0 for groups
    bool single() const { return pids.size() == 1 && kind == 2; }
};

static Target target() {
    Target t;
    if (g_page == P_PERF) return t;
    Table& tb = g_tables[g_page];
    const Row* r = tb.sel();
    if (!r || r->kind == 0) return t;
    t.kind = r->kind;
    t.key = r->key;
    t.name = r->text[0];
    t.path = r->iconPath;
    t.pids = tb.selPids();
    if (r->kind == 2 && (r->pid || r->key == L"p0")) t.pid = r->pid;
    if (g_page == P_SERVICES || g_page == P_STARTUP) t.pids.clear();
    if (g_page == P_SERVICES) { t.pid = r->pid; t.name = r->key.substr(1); }
    if (g_page == P_USERS && r->kind == 1) t.pids.clear();
    return t;
}

static StartupItem* startupOf(const Target& t) {
    for (auto& s : g_startup) if (L"t" + s.location + L"|" + s.valueName == t.key) return &s;
    return nullptr;
}

static SvcItem* serviceOf(const Target& t) {
    for (auto& s : g_services) if (s.name == t.name) return &s;
    return nullptr;
}

// ---- command bar -------------------------------------------------------------------

static std::vector<BarButton> barButtons() {
    Target t = target();
    std::vector<BarButton> b;
    bool proc = !t.pids.empty();
    switch (g_page) {
    case P_PROC:
    case P_DETAILS:
        b = { { 0xE710, L"Run new task", ID_RUN, true }, { 0xE711, L"End task", ID_ENDTASK, proc } };
        break;
    case P_PERF:
        b = { { 0xE710, L"Run new task", ID_RUN, true } };
        break;
    case P_STARTUP: {
        StartupItem* s = startupOf(t);
        b = { { 0xE710, L"Run new task", ID_RUN, true }, { 0xE73E, L"Enable", ID_ENABLE, s && !s->enabled },
              { 0xE711, L"Disable", ID_DISABLE, s && s->enabled }, { 0xE946, L"Properties", ID_PROPS, s && !s->exe.empty() } };
        break;
    }
    case P_USERS: {
        bool user = t.kind == 1;
        b = { { 0xE8F7 /*disconnect*/, L"Disconnect", ID_DISCONNECT, user }, { 0xE7E8, L"Sign out", ID_SIGNOUT, user },
              { 0xE711, L"End task", ID_ENDTASK, proc } };
        break;
    }
    case P_SERVICES: {
        SvcItem* s = serviceOf(t);
        bool run = s && s->state == SERVICE_RUNNING, stop = s && s->state == SERVICE_STOPPED;
        b = { { 0xE710, L"Run new task", ID_RUN, true }, { 0xE768, L"Start", ID_SVC_START, stop },
              { 0xE71A, L"Stop", ID_SVC_STOP, run }, { 0xE72C, L"Restart", ID_SVC_RESTART, run },
              { 0xE8A7, L"Open Services", ID_OPENSERVICES, true } };
        break;
    }
    }
    // Right-aligned and measured with the label font; icons only when the labels do not fit.
    RECT cr;
    GetClientRect(g_bar, &cr);
    HDC dc = GetDC(g_bar);
    HGDIOBJ o = SelectObject(dc, g_font);
    std::vector<int> widths;
    int total = 0;
    for (auto& x : b) {
        SIZE sz;
        GetTextExtentPoint32W(dc, x.label, (int)wcslen(x.label), &sz);
        widths.push_back(sz.cx + S(16) + S(26));
        total += widths.back() + S(4);
    }
    SelectObject(dc, o);
    ReleaseDC(g_bar, dc);
    bool compact = g_page != P_PERF && cr.right - S(12) - total < S(180) + S(260);
    int x = cr.right - S(12);
    for (int i = (int)b.size() - 1; i >= 0; i--) {
        int w = compact ? S(40) : widths[i];
        b[i].rc = { x - w, S(12), x, S(12) + S(32) };
        x -= w + S(4);
    }
    return b;
}

// Between the page title and the command buttons, at most 420 px wide.
static RECT searchRect() {
    RECT r;
    GetClientRect(g_bar, &r);
    auto bs = barButtons();
    int right = bs.empty() ? r.right - S(12) : bs.front().rc.left - S(16);
    int w = (std::max)(S(140), (std::min)(S(420), right - S(180)));
    return { S(180), S(12), S(180) + w, S(12) + S(32) };
}

static const wchar_t* pageTitle(int p) {
    for (auto& n : kNav) if (n.page == p) return n.name;
    return L"";
}

static LRESULT CALLBACK barProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT cr;
        GetClientRect(h, &cr);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        fillRect(mem, cr, T.bg);
        RECT tr = { S(20), 0, S(176), cr.bottom };
        drawText(mem, pageTitle(g_page), tr, T.text, g_fontTitle, DT_LEFT | DT_VCENTER);
        if (g_page != P_PERF) {
            RECT s = searchRect();
            roundFill(mem, s, S(8), T.edit, T.line);
            RECT gl = { s.left + S(8), s.top, s.left + S(30), s.bottom };
            drawText(mem, L"\xE721", gl, T.sub, g_fontIcon, DT_CENTER | DT_VCENTER);
        }
        auto bs = barButtons();
        for (int i = 0; i < (int)bs.size(); i++) {
            auto& b = bs[i];
            if (b.enabled && (i == g_barHover || i == g_barDown))
                roundFill(mem, b.rc, S(8), i == g_barDown ? blend(T.hover, T.text, 0.06f) : T.hover, i == g_barDown ? blend(T.hover, T.text, 0.06f) : T.hover);
            COLORREF c = b.enabled ? T.text : blend(T.sub, T.bg, 0.45f);
            bool iconOnly = b.rc.right - b.rc.left <= S(40);
            RECT gr = iconOnly ? b.rc : RECT{ b.rc.left + S(8), b.rc.top, b.rc.left + S(28), b.rc.bottom };
            drawText(mem, std::wstring(1, b.glyph), gr, c, g_fontIcon, DT_CENTER | DT_VCENTER);
            RECT lr = { gr.right + S(6), b.rc.top, b.rc.right, b.rc.bottom };
            if (!iconOnly) drawText(mem, b.label, lr, c, g_font, DT_LEFT | DT_VCENTER);
        }
        BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        auto bs = barButtons();
        int hov = -1;
        for (int i = 0; i < (int)bs.size(); i++) if (PtInRect(&bs[i].rc, pt)) hov = i;
        if (hov != g_barHover) { g_barHover = hov; InvalidateRect(h, nullptr, FALSE); }
        TRACKMOUSEEVENT tm{ sizeof tm, TME_LEAVE, h, 0 };
        TrackMouseEvent(&tm);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_barHover = -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:  // a quick second click is still a click
        g_barDown = g_barHover;
        SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        ReleaseCapture();
        int d = g_barDown;
        g_barDown = -1;
        InvalidateRect(h, nullptr, FALSE);
        auto bs = barButtons();
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (d >= 0 && d < (int)bs.size() && bs[d].enabled && PtInRect(&bs[d].rc, pt)) PostMessageW(g_main, WM_COMMAND, bs[d].cmd, 0);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- navigation pane ----------------------------------------------------------------

static RECT navItemRect(int i) {  // i = -1 hamburger, 0..5 pages, kNavCount settings
    RECT cr;
    GetClientRect(g_nav, &cr);
    int h = S(40), x = S(4), r = navWidth() - S(4);
    if (i < 0) return { x, S(8), x + S(44), S(8) + h };
    if (i == kNavCount) return { x, cr.bottom - S(8) - h, r, cr.bottom - S(8) };
    int top = S(60) + i * (h + S(4));
    return { x, top, r, top + h };
}

static LRESULT CALLBACK navProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT cr;
        GetClientRect(h, &cr);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        fillRect(mem, cr, T.nav);
        for (int i = -1; i <= kNavCount; i++) {
            RECT r = navItemRect(i);
            bool selected = i >= 0 && i < kNavCount && kNav[i].page == g_page;
            if (selected || i == g_navHover) roundFill(mem, r, S(8), selected ? blend(T.nav, T.text, T.dark ? 0.09f : 0.06f) : blend(T.nav, T.text, 0.04f), selected ? blend(T.nav, T.text, T.dark ? 0.09f : 0.06f) : blend(T.nav, T.text, 0.04f));
            if (selected) {
                RECT pill = { r.left, r.top + S(12), r.left + S(3), r.bottom - S(12) };
                roundFill(mem, pill, S(3), T.accent, T.accent);
            }
            wchar_t g = i < 0 ? 0xE700 : i == kNavCount ? 0xE713 : kNav[i].glyph;
            RECT gr = { r.left + S(4), r.top, r.left + S(40), r.bottom };
            drawText(mem, std::wstring(1, g), gr, T.text, g_fontIcon, DT_CENTER | DT_VCENTER);
            if (g_navWide && i >= 0) {
                RECT tr = { gr.right + S(8), r.top, r.right - S(4), r.bottom };
                drawText(mem, i == kNavCount ? L"Settings" : kNav[i].name, tr, T.text, g_font, DT_LEFT | DT_VCENTER);
            }
        }
        BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int hov = -2;
        for (int i = -1; i <= kNavCount; i++) { RECT r = navItemRect(i); if (PtInRect(&r, pt)) hov = i; }
        if (hov != g_navHover) { g_navHover = hov; InvalidateRect(h, nullptr, FALSE); }
        TRACKMOUSEEVENT tm{ sizeof tm, TME_LEAVE, h, 0 };
        TrackMouseEvent(&tm);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_navHover = -2;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        for (int i = -1; i <= kNavCount; i++) {
            RECT r = navItemRect(i);
            if (!PtInRect(&r, pt)) continue;
            if (i < 0) PostMessageW(g_main, WM_COMMAND, ID_NAVTOGGLE, 0);
            else if (i == kNavCount) PostMessageW(g_main, WM_COMMAND, ID_SETTINGS, 0);
            else PostMessageW(g_main, WM_COMMAND, ID_PAGE_FIRST + kNav[i].page, 0);
        }
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- dialogs -------------------------------------------------------------------------

static bool runExists(const std::wstring& s) {
    wchar_t ex[MAX_PATH * 2], found[MAX_PATH];
    ExpandEnvironmentStringsW(s.c_str(), ex, MAX_PATH * 2);
    return PathFileExistsW(ex) || SearchPathW(nullptr, ex, L".exe", MAX_PATH, found, nullptr);
}

static INT_PTR CALLBACK runProc(HWND d, UINT m, WPARAM w, LPARAM) {
    switch (m) {
    case WM_INITDIALOG: {
        SHAutoComplete(GetDlgItem(d, IDC_RUNCMD), SHACF_FILESYSTEM | SHACF_URLALL);
        wchar_t last[1024] = L"";
        DWORD n = sizeof last;
        RegGetValueW(HKEY_CURRENT_USER, kKey, L"LastRun", RRF_RT_REG_SZ, nullptr, last, &n);
        SetDlgItemTextW(d, IDC_RUNCMD, last);
        SendDlgItemMessageW(d, IDC_RUNCMD, EM_SETSEL, 0, -1);
        if (g_elevated) {
            CheckDlgButton(d, IDC_RUNADMIN, BST_CHECKED);
            EnableWindow(GetDlgItem(d, IDC_RUNADMIN), FALSE);  // tasks inherit our elevation
        }
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDC_BROWSE) {
            wchar_t file[MAX_PATH] = L"";
            OPENFILENAMEW of{ sizeof of };
            of.hwndOwner = d;
            of.lpstrFilter = L"Programs\0*.exe;*.com;*.bat;*.cmd;*.lnk\0All files\0*.*\0";
            of.lpstrFile = file;
            of.nMaxFile = MAX_PATH;
            of.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
            if (GetOpenFileNameW(&of)) SetDlgItemTextW(d, IDC_RUNCMD, (L"\"" + std::wstring(file) + L"\"").c_str());
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            wchar_t cmd[1024];
            GetDlgItemTextW(d, IDC_RUNCMD, cmd, 1024);
            std::wstring file, args;
            splitRunCommand(cmd, runExists, file, args);
            if (file.empty()) return TRUE;
            wchar_t ex[MAX_PATH * 2];
            ExpandEnvironmentStringsW(file.c_str(), ex, MAX_PATH * 2);
            SHELLEXECUTEINFOW se{ sizeof se };
            se.hwnd = d;
            se.fMask = SEE_MASK_FLAG_NO_UI;
            se.lpVerb = IsDlgButtonChecked(d, IDC_RUNADMIN) && !g_elevated ? L"runas" : nullptr;
            se.lpFile = ex;
            se.lpParameters = args.empty() ? nullptr : args.c_str();
            se.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&se)) {
                DWORD e = GetLastError();
                if (e == ERROR_CANCELLED) return TRUE;
                std::wstring msg = L"Windows cannot find '" + file + L"'. Make sure you typed the name correctly, and then try again.\n\n" + lastErrorText(e);
                MessageBoxW(d, msg.c_str(), L"Create new task", MB_ICONERROR);
                return TRUE;
            }
            RegSetKeyValueW(HKEY_CURRENT_USER, kKey, L"LastRun", REG_SZ, cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

struct AffinityState { DWORD pid; std::wstring name; DWORD_PTR sys = 0, cur = 0; bool syncing = false; };

static INT_PTR CALLBACK affinityProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* st = (AffinityState*)GetWindowLongPtrW(d, DWLP_USER);
    HWND lv = GetDlgItem(d, IDC_CPULIST);
    switch (m) {
    case WM_INITDIALOG: {
        st = (AffinityState*)l;
        SetWindowLongPtrW(d, DWLP_USER, l);
        SetDlgItemTextW(d, IDC_AFFTEXT, (L"Which processors are allowed to run \"" + st->name + L"\"?").c_str());
        ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
        RECT r;
        GetClientRect(lv, &r);
        LVCOLUMNW c{ LVCF_WIDTH };
        c.cx = r.right - GetSystemMetrics(SM_CXVSCROLL);
        ListView_InsertColumn(lv, 0, &c);
        st->syncing = true;
        LVITEMW it{ LVIF_TEXT };
        it.pszText = (wchar_t*)L"<All Processors>";
        ListView_InsertItem(lv, &it);
        int n = 0;
        for (int i = 0; i < (int)sizeof(DWORD_PTR) * 8; i++) {
            if (!(st->sys >> i & 1)) continue;
            std::wstring s = L"CPU " + std::to_wstring(i);
            it.iItem = ++n;
            it.lParam = i;
            it.mask = LVIF_TEXT | LVIF_PARAM;
            it.pszText = s.data();
            ListView_InsertItem(lv, &it);
            ListView_SetCheckState(lv, n, (st->cur >> i & 1) != 0);
        }
        ListView_SetCheckState(lv, 0, st->cur == st->sys);
        st->syncing = false;
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* nm = (NMLISTVIEW*)l;
        if (nm->hdr.idFrom != IDC_CPULIST || nm->hdr.code != LVN_ITEMCHANGED || !(nm->uChanged & LVIF_STATE) || st->syncing) break;
        if (((nm->uNewState ^ nm->uOldState) & LVIS_STATEIMAGEMASK) == 0) break;
        st->syncing = true;
        int n = ListView_GetItemCount(lv);
        if (nm->iItem == 0) {
            BOOL all = ListView_GetCheckState(lv, 0);
            for (int i = 1; i < n; i++) ListView_SetCheckState(lv, i, all);
        } else {
            bool all = true;
            for (int i = 1; i < n; i++) all &= ListView_GetCheckState(lv, i) != 0;
            ListView_SetCheckState(lv, 0, all);
        }
        st->syncing = false;
        break;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            DWORD_PTR mask = 0;
            int n = ListView_GetItemCount(lv);
            for (int i = 1; i < n; i++) {
                LVITEMW it{ LVIF_PARAM };
                it.iItem = i;
                ListView_GetItem(lv, &it);
                if (ListView_GetCheckState(lv, i)) mask |= (DWORD_PTR)1 << it.lParam;
            }
            if (!mask) { MessageBoxW(d, L"The process must be allowed to run on at least one processor.", L"Processor affinity", MB_ICONWARNING); return TRUE; }
            HANDLE h = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, st->pid);
            if (!h || !SetProcessAffinityMask(h, mask)) {
                std::wstring e = L"Unable to change affinity: " + lastErrorText(GetLastError());
                MessageBoxW(d, e.c_str(), L"Processor affinity", MB_ICONERROR);
                if (h) CloseHandle(h);
                return TRUE;
            }
            CloseHandle(h);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

// ---- actions ---------------------------------------------------------------------------

static void errorBox(const std::wstring& what, const std::wstring& err) {
    std::wstring msg = err;
    if (!g_elevated) msg += L"\n\nSome processes and settings need administrator rights. Use Settings > Restart as administrator.";
    TASKDIALOGCONFIG tc{ sizeof tc };
    tc.hwndParent = g_main;
    tc.pszWindowTitle = L"Aktivitet";
    tc.pszMainIcon = TD_ERROR_ICON;
    tc.pszMainInstruction = what.c_str();
    tc.pszContent = msg.c_str();
    tc.dwCommonButtons = TDCBF_OK_BUTTON;
    g_modal++;
    TaskDialogIndirect(&tc, nullptr, nullptr, nullptr);
    g_modal--;
}

static bool confirm(const std::wstring& title, const std::wstring& body, const wchar_t* yes) {
    TASKDIALOG_BUTTON b[] = { { 1001, yes } };
    TASKDIALOGCONFIG tc{ sizeof tc };
    tc.hwndParent = g_main;
    tc.pszWindowTitle = L"Aktivitet";
    tc.pszMainIcon = TD_WARNING_ICON;
    tc.pszMainInstruction = title.c_str();
    tc.pszContent = body.c_str();
    tc.pButtons = b;
    tc.cButtons = 1;
    tc.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    tc.nDefaultButton = IDCANCEL;
    int r = 0;
    g_modal++;
    TaskDialogIndirect(&tc, &r, nullptr, nullptr);
    g_modal--;
    return r == 1001;
}

static void doEnd(const Target& t, bool tree) {
    if (t.pids.empty()) return;
    std::wstring title = (tree ? L"Do you want to end the process tree of " : L"Do you want to end ") + t.name + L"?";
    std::wstring body = tree ? L"This ends the process and every process it started. If an open program is associated with these processes, "
                               L"it will close and you will lose any unsaved data."
                             : L"If an open program is associated with this process, it will close and you will lose any unsaved data. "
                               L"If you end a system process, it might result in system instability.";
    if (t.pids.size() > 1) body = std::to_wstring(t.pids.size()) + L" processes will end. " + body;
    if (!confirm(title, body, tree ? L"End process tree" : L"End process")) return;
    std::wstring err, e;
    for (DWORD pid : t.pids) if (!(tree ? endTree(pid, e) : endProcess(pid, e)) && err.empty()) err = e;
    if (!err.empty()) errorBox(L"Unable to end " + t.name, err);
    tick();
}

static void showPriorityAffinity(const Target& t, int cmd) {
    if (cmd == ID_AFFINITY) {
        AffinityState st{ t.pid, t.name };
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, t.pid);
        if (!h || !GetProcessAffinityMask(h, &st.cur, &st.sys)) {
            errorBox(L"Unable to read the affinity of " + t.name, lastErrorText(GetLastError()));
            if (h) CloseHandle(h);
            return;
        }
        CloseHandle(h);
        g_modal++;
        DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_AFFINITY), g_main, affinityProc, (LPARAM)&st);
        g_modal--;
        return;
    }
    static const DWORD cls[] = { REALTIME_PRIORITY_CLASS, HIGH_PRIORITY_CLASS, ABOVE_NORMAL_PRIORITY_CLASS,
                                 NORMAL_PRIORITY_CLASS, BELOW_NORMAL_PRIORITY_CLASS, IDLE_PRIORITY_CLASS };
    if (!confirm(L"Do you want to change the priority of " + t.name + L"?",
                 L"Changing the priority of certain processes could cause system instability.", L"Change priority"))
        return;
    std::wstring err;
    if (!setPriority(t.pid, cls[cmd - ID_PRIO_FIRST], err)) errorBox(L"Unable to change priority", err);
    tick();
}

static void restartAsAdmin() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    SHELLEXECUTEINFOW se{ sizeof se };
    se.hwnd = g_main;
    se.lpVerb = L"runas";
    se.lpFile = self;
    se.lpParameters = L"/restart";
    se.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&se)) DestroyWindow(g_main);
}

static void settingsMenu(POINT pt) {
    HMENU m = CreatePopupMenu(), speed = CreatePopupMenu(), theme = CreatePopupMenu();
    const wchar_t* sp[] = { L"&High", L"&Normal", L"&Low", L"&Paused" };
    for (int i = 0; i < 4; i++) AppendMenuW(speed, MF_STRING, ID_SPEED_HIGH + i, sp[i]);
    CheckMenuRadioItem(speed, ID_SPEED_HIGH, ID_SPEED_PAUSED, ID_SPEED_HIGH + g_speed, MF_BYCOMMAND);
    const wchar_t* th[] = { L"Use &system setting", L"&Light", L"&Dark" };
    for (int i = 0; i < 3; i++) AppendMenuW(theme, MF_STRING, ID_THEME_SYSTEM + i, th[i]);
    CheckMenuRadioItem(theme, ID_THEME_SYSTEM, ID_THEME_DARK, ID_THEME_SYSTEM + g_themeMode, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)speed, L"Real-time &update speed");
    AppendMenuW(m, MF_STRING, ID_REFRESH, L"&Refresh now\tF5");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_onTop ? MF_CHECKED : 0), ID_ONTOP, L"Always on &top");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)theme, L"App t&heme");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_elevated ? MF_GRAYED : 0), ID_ADMIN, g_elevated ? L"Running as administrator" : L"Restart as &administrator");
    AppendMenuW(m, MF_STRING, ID_ABOUT, L"&About Aktivitet");
    g_modal++;
    TrackPopupMenu(m, TPM_LEFTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_main, nullptr);
    g_modal--;
    DestroyMenu(m);
}

static void contextMenu(POINT pt) {
    Target t = target();
    if (t.kind < 0) return;
    HMENU m = CreatePopupMenu();
    auto add = [&](int id, const wchar_t* s, bool on = true) { AppendMenuW(m, MF_STRING | (on ? 0 : MF_GRAYED), id, s); };
    auto sep = [&] { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); };
    bool hasPath = !t.path.empty();
    auto priority = [&] {
        HMENU p = CreatePopupMenu();
        const wchar_t* names[] = { L"&Realtime", L"&High", L"&Above normal", L"&Normal", L"&Below normal", L"&Low" };
        static const DWORD cls[] = { REALTIME_PRIORITY_CLASS, HIGH_PRIORITY_CLASS, ABOVE_NORMAL_PRIORITY_CLASS,
                                     NORMAL_PRIORITY_CLASS, BELOW_NORMAL_PRIORITY_CLASS, IDLE_PRIORITY_CLASS };
        DWORD cur = getPriority(t.pid);
        for (int i = 0; i < 6; i++) AppendMenuW(p, MF_STRING, ID_PRIO_FIRST + i, names[i]);
        for (int i = 0; i < 6; i++) if (cls[i] == cur) CheckMenuRadioItem(p, ID_PRIO_FIRST, ID_PRIO_LAST, ID_PRIO_FIRST + i, MF_BYCOMMAND);
        AppendMenuW(m, MF_POPUP | (t.single() ? 0 : MF_GRAYED), (UINT_PTR)p, L"Set &priority");
        add(ID_AFFINITY, L"Set &affinity...", t.single());
    };
    switch (g_page) {
    case P_PROC:
    case P_USERS:
        if (t.kind == 1) {
            bool open = g_tables[g_page].expanded.count(t.key) && g_tables[g_page].expanded[t.key];
            add(ID_EXPAND, open ? L"Co&llapse" : L"E&xpand");
            if (g_page == P_USERS) { add(ID_DISCONNECT, L"&Disconnect"); add(ID_SIGNOUT, L"&Sign out"); break; }
        }
        add(ID_ENDTASK, L"&End task\tDel", !t.pids.empty());
        add(ID_ENDTREE, L"End process &tree", t.single());
        sep();
        priority();
        sep();
        add(ID_GODETAILS, L"&Go to details", t.single());
        add(ID_OPENLOC, L"&Open file location", hasPath);
        add(ID_PROPS, L"P&roperties", hasPath);
        break;
    case P_DETAILS:
        add(ID_ENDTASK, L"&End task\tDel", !t.pids.empty());
        add(ID_ENDTREE, L"End process &tree", t.single());
        sep();
        priority();
        sep();
        add(ID_GOSERVICES, L"Go to ser&vice(s)", g_svcByPid.count(t.pid) > 0);
        add(ID_OPENLOC, L"&Open file location", hasPath);
        add(ID_PROPS, L"P&roperties", hasPath);
        sep();
        add(ID_COPY, L"&Copy\tCtrl+C");
        break;
    case P_SERVICES: {
        SvcItem* s = serviceOf(t);
        add(ID_SVC_START, L"&Start", s && s->state == SERVICE_STOPPED);
        add(ID_SVC_STOP, L"S&top", s && s->state == SERVICE_RUNNING);
        add(ID_SVC_RESTART, L"&Restart", s && s->state == SERVICE_RUNNING);
        sep();
        add(ID_OPENSERVICES, L"&Open Services");
        add(ID_GODETAILS, L"&Go to details", t.pid != 0);
        sep();
        add(ID_COPY, L"&Copy\tCtrl+C");
        break;
    }
    case P_STARTUP: {
        StartupItem* s = startupOf(t);
        if (s && s->enabled) add(ID_DISABLE, L"&Disable"); else add(ID_ENABLE, L"&Enable", s != nullptr);
        sep();
        add(ID_OPENLOC, L"&Open file location", hasPath);
        add(ID_PROPS, L"P&roperties", hasPath);
        sep();
        add(ID_COPY, L"&Copy\tCtrl+C");
        break;
    }
    }
    g_modal++;
    TrackPopupMenu(m, TPM_LEFTALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_main, nullptr);
    g_modal--;
    DestroyMenu(m);
}

static void about() {
    std::wstring s = L"Aktivitet 1.0\n\nA small, fast replacement for Task Manager.\n\n";
    s += g_elevated ? L"Running as administrator." : L"Running as a standard user.";
    MessageBoxW(g_main, s.c_str(), L"About Aktivitet", MB_ICONINFORMATION);
}

static void command(int id) {
    if (id >= ID_PAGE_FIRST && id < ID_PAGE_FIRST + P_COUNT) { setPage(id - ID_PAGE_FIRST); return; }
    Target t = target();
    switch (id) {
    case ID_RUN:
        g_modal++;
        DialogBoxW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_RUN), g_main, runProc);
        g_modal--;
        break;
    case ID_ENDTASK: doEnd(t, false); break;
    case ID_ENDTREE: if (t.single()) doEnd(t, true); break;
    case ID_EXPAND: {
        Table& tb = g_tables[g_page];
        for (int i = 0; i < (int)tb.flat.size(); i++) if (tb.flat[i]->key == t.key) { tb.toggle(i); break; }
        break;
    }
    case ID_OPENLOC: if (!t.path.empty()) openFileLocation(t.path); break;
    case ID_PROPS: if (!t.path.empty()) showProperties(g_main, t.path); break;
    case ID_GODETAILS: if (t.pid || t.single()) PostMessageW(g_main, WM_APP_SELECTPID, t.pid, P_DETAILS); break;
    case ID_GOSERVICES: {
        auto it = g_svcByPid.find(t.pid);
        if (it == g_svcByPid.end()) break;
        setPage(P_SERVICES);
        for (auto& s : g_services) if (s.pid == t.pid) { g_tables[P_SERVICES].select(L"s" + s.name); break; }
        break;
    }
    case ID_AFFINITY:
        if (t.single()) showPriorityAffinity(t, id);
        break;
    case ID_ENABLE:
    case ID_DISABLE:
        if (StartupItem* s = startupOf(t)) {
            std::wstring err;
            if (!setStartupEnabled(*s, id == ID_ENABLE, err)) errorBox(L"Unable to change " + s->name, err);
            refreshPage();
        }
        break;
    case ID_SVC_START:
    case ID_SVC_STOP:
    case ID_SVC_RESTART:
        if (!t.name.empty()) serviceControl(g_main, t.name, id - ID_SVC_START);
        break;
    case ID_OPENSERVICES: ShellExecuteW(g_main, nullptr, L"services.msc", nullptr, nullptr, SW_SHOWNORMAL); break;
    case ID_DISCONNECT:
    case ID_SIGNOUT:
        if (t.kind == 1 && g_page == P_USERS) {
            DWORD sid = (DWORD)_wtoi(t.key.c_str() + 1);
            bool out = id == ID_SIGNOUT;
            if (!confirm(std::wstring(out ? L"Do you want to sign out " : L"Do you want to disconnect ") + t.name + L"?",
                         out ? L"Any unsaved data in that session will be lost." : L"The session keeps running and can be reconnected later.",
                         out ? L"Sign out user" : L"Disconnect user"))
                break;
            BOOL ok = out ? WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, sid, FALSE) : WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE, sid, FALSE);
            if (!ok) errorBox(L"Unable to change the session", lastErrorText(GetLastError()));
        }
        break;
    case ID_SPEED_HIGH: case ID_SPEED_NORMAL: case ID_SPEED_LOW: case ID_SPEED_PAUSED:
        g_speed = id - ID_SPEED_HIGH;
        regSetInt(L"Speed", (DWORD)g_speed);
        setTimerSpeed();
        break;
    case ID_REFRESH: tick(); break;
    case ID_ONTOP:
        g_onTop = !g_onTop;
        regSetInt(L"OnTop", g_onTop);
        SetWindowPos(g_main, g_onTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        break;
    case ID_THEME_SYSTEM: case ID_THEME_LIGHT: case ID_THEME_DARK:
        g_themeMode = id - ID_THEME_SYSTEM;
        regSetInt(L"Theme", (DWORD)g_themeMode);
        applyTheme();
        break;
    case ID_ADMIN: if (!g_elevated) restartAsAdmin(); break;
    case ID_ABOUT: g_modal++; about(); g_modal--; break;
    case ID_FIND: if (g_page != P_PERF) { SetFocus(g_search); SendMessageW(g_search, EM_SETSEL, 0, -1); } break;
    case ID_COPY: if (g_page != P_PERF) g_tables[g_page].copySelection(g_main); break;
    case ID_NEXTPAGE: case ID_PREVPAGE: {
        int i = 0;
        while (kNav[i].page != g_page) i++;
        i = (i + (id == ID_NEXTPAGE ? 1 : kNavCount - 1)) % kNavCount;
        setPage(kNav[i].page);
        break;
    }
    case ID_NAVTOGGLE:
        g_navWide = !g_navWide;
        regSetInt(L"NavWide", g_navWide);
        layout();
        InvalidateRect(g_nav, nullptr, FALSE);
        break;
    case ID_SETTINGS: {
        RECT r = navItemRect(kNavCount);
        POINT pt = { r.left, r.top };
        ClientToScreen(g_nav, &pt);
        settingsMenu(pt);
        break;
    }
    default:
        if (id >= ID_PRIO_FIRST && id <= ID_PRIO_LAST && t.single()) showPriorityAffinity(t, id);
    }
    InvalidateRect(g_bar, nullptr, FALSE);
}

// ---- main window -----------------------------------------------------------------------

static LRESULT CALLBACK searchProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { SetWindowTextW(h, L""); return 0; }
    if (m == WM_KEYDOWN && (w == VK_DOWN || w == VK_RETURN) && g_page != P_PERF) {
        Table& t = g_tables[g_page];
        SetFocus(t.lv);
        if (!t.sel() && !t.flat.empty()) {
            for (auto* r : t.flat) if (r->kind != 0) { t.select(r->key); break; }
        }
        return 0;
    }
    if (m == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE)) return 0;  // no beep
    return DefSubclassProc(h, m, w, l);
}

static void saveWindow() {
    WINDOWPLACEMENT wp{ sizeof wp };
    if (GetWindowPlacement(g_main, &wp)) regSetBin(L"Placement", &wp, sizeof wp);
    for (auto& t : g_tables) if (t.lv) { t.syncWidths(); saveTableSettings(t); }
}

static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_main = h;
        g_dpi = GetDpiForWindow(h);
        makeFonts();
        HINSTANCE hi = GetModuleHandleW(nullptr);
        g_nav = CreateWindowExW(0, L"AktivitetNav", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, h, nullptr, hi, nullptr);
        g_bar = CreateWindowExW(0, L"AktivitetBar", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 0, 0, h, nullptr, hi, nullptr);
        g_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)50, hi, nullptr);
        SetWindowPos(g_search, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SendMessageW(g_search, WM_SETFONT, (WPARAM)g_font, FALSE);
        SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Type a name, publisher, or PID to search");
        SetWindowSubclass(g_search, searchProc, 1, 0);
        for (int p = 0; p < P_COUNT; p++) if (p != P_PERF) g_tables[p].create(h, p, 1000 + p);
        g_perf = createPerfView(h);
        g_tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                 0, 0, 0, 0, h, nullptr, hi, nullptr);
        applyTheme();
        return 0;
    }
    case WM_SIZE:
        layout();
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mm = (MINMAXINFO*)l;
        mm->ptMinTrackSize = { S(640), S(420) };
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(w);
        for (auto& t : g_tables) if (t.lv) t.syncWidths();
        makeFonts();
        SendMessageW(g_search, WM_SETFONT, (WPARAM)g_font, FALSE);
        for (auto& t : g_tables) if (t.lv) t.columnsChanged();
        RECT* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        InvalidateRect(h, nullptr, TRUE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (l && !wcscmp((const wchar_t*)l, L"ImmersiveColorSet")) applyTheme();
        break;
    case WM_ERASEBKGND: {
        RECT cr;
        GetClientRect(h, &cr);
        fillRect((HDC)w, cr, T.bg);
        return 1;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, T.text);
        SetBkColor((HDC)w, T.edit);
        {
            static HBRUSH b = nullptr;
            static COLORREF bc = 0;
            if (!b || bc != T.edit) { if (b) DeleteObject(b); b = CreateSolidBrush(T.edit); bc = T.edit; }
            return (LRESULT)b;
        }
    case WM_MEASUREITEM: {
        auto* mi = (MEASUREITEMSTRUCT*)l;
        if (mi->CtlType == ODT_LISTVIEW) { mi->itemHeight = S(28); return TRUE; }
        break;
    }
    case WM_DRAWITEM: {
        auto* d = (DRAWITEMSTRUCT*)l;
        int p = (int)d->CtlID - 1000;
        if (p >= 0 && p < P_COUNT && g_tables[p].lv) { g_tables[p].draw(d); return TRUE; }
        break;
    }
    case WM_NOTIFY: {
        auto* nm = (NMHDR*)l;
        int p = (int)nm->idFrom - 1000;
        if (p < 0 || p >= P_COUNT || !g_tables[p].lv || nm->hwndFrom != g_tables[p].lv) break;
        Table& t = g_tables[p];
        if (nm->code == LVN_ITEMCHANGED) {
            auto* lv = (NMLISTVIEW*)l;
            if (lv->uChanged & LVIF_STATE) { t.onSelChanged(); InvalidateRect(g_bar, nullptr, FALSE); }
        } else if (nm->code == LVN_ODSTATECHANGED) {
            t.onSelChanged();
        } else if (nm->code == LVN_COLUMNCLICK) {
            t.onColumnClick(((NMLISTVIEW*)l)->iSubItem);
            saveTableSettings(t);
        } else if (nm->code == NM_DBLCLK && p == P_STARTUP) {
            command(ID_PROPS);
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        HWND from = (HWND)w;
        if (g_page == P_PERF || from != g_tables[g_page].lv) break;
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (pt.x == -1) {  // keyboard: open at the selected row
            Table& t = g_tables[g_page];
            int i = ListView_GetNextItem(t.lv, -1, LVNI_SELECTED);
            RECT r{};
            if (i >= 0) ListView_GetItemRect(t.lv, i, &r, LVIR_LABEL);
            pt = { r.left + S(24), r.bottom };
            ClientToScreen(t.lv, &pt);
        }
        contextMenu(pt);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(w) == 50 && HIWORD(w) == EN_CHANGE) {
            wchar_t q[256];
            GetWindowTextW(g_search, q, 256);
            if (g_page != P_PERF) { g_tables[g_page].filter = q; g_tables[g_page].refresh(); }
            return 0;
        }
        if (!l || HIWORD(w) == 1 || (HWND)l == g_main) command(LOWORD(w));
        return 0;
    case WM_TIMER:
        if (w == 1) tick();
        return 0;
    case WM_APP_SAMPLED:
        onSampled();
        return 0;
    case WM_APP_FIRSTSAMPLE:
        tick();
        setTimerSpeed();
        return 0;
    case WM_APP_SELECTPID:
        if ((int)l != g_page) setPage((int)l);
        if (g_page != P_PERF) {
            Table& t = g_tables[g_page];
            if (!t.filter.empty()) { SetWindowTextW(g_search, L""); }
            t.refresh();
            t.selectPid((DWORD)w);
            SetFocus(t.lv);
        }
        return 0;
    case WM_APP_SERVICEDONE: {
        std::unique_ptr<std::wstring> name((std::wstring*)l);
        if (w) errorBox(L"Unable to change " + *name, lastErrorText((DWORD)w));
        loadServices();
        if (g_page == P_SERVICES) refreshPage();
        return 0;
    }
    case WM_CLOSE:
        saveWindow();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void registerClass(const wchar_t* name, WNDPROC proc, HICON icon = nullptr) {
    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = name;
    wc.hIcon = icon;
    wc.style = CS_DBLCLKS;
    RegisterClassExW(&wc);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR cmdLine, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool restart = wcsstr(cmdLine, L"/restart") != nullptr;
    if (!restart) {  // one window, like Task Manager
        if (HWND other = FindWindowW(L"AktivitetMain", nullptr)) {
            if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
            return 0;
        }
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX ic{ sizeof ic, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    wchar_t buf[8];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, buf, 8)) g_dec = buf[0];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, buf, 8)) g_grp = buf[0];
    g_page = (int)regInt(L"Page", P_PROC);
    if (g_page < 0 || g_page >= P_COUNT) g_page = P_PROC;
    g_speed = (int)regInt(L"Speed", 1) % 4;
    g_themeMode = (int)regInt(L"Theme", 0) % 3;
    g_onTop = regInt(L"OnTop", 0) != 0;
    g_navWide = regInt(L"NavWide", 1) != 0;
    // Like Task Manager: stay responsive when other programs keep every core busy. Not inherited by children.
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    sampleInit();

    HICON icon = LoadIconW(hi, MAKEINTRESOURCEW(IDI_APP));
    registerClass(L"AktivitetMain", mainProc, icon);
    registerClass(L"AktivitetNav", navProc);
    registerClass(L"AktivitetBar", barProc);
    std::wstring title = g_elevated ? L"Aktivitet (Administrator)" : L"Aktivitet";
    HWND h = CreateWindowExW(g_onTop ? WS_EX_TOPMOST : 0, L"AktivitetMain", title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 1000, 700, nullptr, nullptr, hi, nullptr);
    WINDOWPLACEMENT wp{};
    if (regBin(L"Placement", &wp, sizeof wp) && wp.length == sizeof wp) {
        if (wp.showCmd == SW_SHOWMINIMIZED) wp.showCmd = SW_SHOWNORMAL;
        if (show != SW_SHOWDEFAULT && show != SW_SHOWNORMAL) wp.showCmd = show;
        SetWindowPlacement(h, &wp);
    } else {
        UINT dpi = GetDpiForWindow(h);
        SetWindowPos(h, nullptr, 0, 0, MulDiv(1000, dpi, 96), MulDiv(700, dpi, 96), SWP_NOMOVE | SWP_NOZORDER);
        ShowWindow(h, show);
    }
    setPage(g_page);
    UpdateWindow(h);
    sampleStart(h, WM_APP_SAMPLED);
    PostMessageW(h, WM_APP_FIRSTSAMPLE, 0, 0);  // paint first, then fill in the numbers

    ACCEL acc[] = {
        { FCONTROL | FVIRTKEY, 'F', ID_FIND }, { FVIRTKEY, VK_F5, ID_REFRESH }, { FVIRTKEY, VK_DELETE, ID_ENDTASK },
        { FCONTROL | FVIRTKEY, 'C', ID_COPY }, { FCONTROL | FVIRTKEY, VK_TAB, ID_NEXTPAGE },
        { FCONTROL | FSHIFT | FVIRTKEY, VK_TAB, ID_PREVPAGE }, { FCONTROL | FVIRTKEY, 'E', ID_FIND },
        { FCONTROL | FVIRTKEY, 'N', ID_RUN },
    };
    g_accel = CreateAcceleratorTableW(acc, ARRAYSIZE(acc));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        HWND focus = GetFocus();
        bool inEdit = focus == g_search;
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB && GetKeyState(VK_CONTROL) >= 0 && (inEdit || (g_page != P_PERF && focus == g_tables[g_page].lv))) {
            SetFocus(inEdit && g_page != P_PERF ? g_tables[g_page].lv : g_search);
            continue;
        }
        // Text editing keys belong to the search box; page shortcuts still work from there.
        bool skip = inEdit && msg.message == WM_KEYDOWN && (msg.wParam == VK_DELETE || msg.wParam == 'C');
        if (!skip && GetAncestor(msg.hwnd, GA_ROOT) == g_main && TranslateAcceleratorW(g_main, g_accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    ExitProcess((UINT)msg.wParam);  // skips static destructors, which the sampler thread may still be using
}
