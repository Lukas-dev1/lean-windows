// Hitta - instant file search for Windows. Win32 front end.
#include "index.h"
#include "resource.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <malloc.h>
#include <share.h>
#include <deque>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <thread>
#include <unordered_map>

#pragma comment(lib, "comctl32")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "shell32")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "uxtheme")
#pragma comment(lib, "ole32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")

// ---------------------------------------------------------------------------------------------
// state

enum : UINT { WM_APP_RESULTS = WM_APP + 1, WM_APP_INDEX, WM_APP_BOOTED, WM_APP_SCANDONE, WM_APP_TRAY, WM_APP_OVERFLOW };
enum { T_PROGRESS = 1, T_REFRESH, T_RANKS };

struct Settings {
    int colW[4] = {260, 420, 90, 140};  // at 96 dpi
    int sortCol = S_NAME;
    bool sortDesc = false, matchCase = false, matchPath = false, regex = false, hotkey = false;
    std::wstring excluded;  // drive letters not indexed
} g_set;

static HINSTANCE g_inst;
static HWND g_wnd, g_edit, g_list;
static HFONT g_uiFont, g_searchFont, g_iconFont;
static UINT g_dpi = 96;
static bool g_dark, g_offscreen, g_quitting, g_editFocus, g_forceExit, g_refreshPending, g_ranksPending;
static HWND g_lastFocus;
static Index g_idx;
static std::wstring g_dataDir, g_indexFile;
static FILE* g_log;

static std::vector<uint32_t> g_rows;       // ids shown in the list
static std::mutex g_resMu;
static std::vector<uint32_t> g_pending;    // finished search waiting for the UI thread
static double g_pendingMs = 0, g_lastMs = 0;
static std::wstring g_queryError;

static std::atomic<uint64_t> g_ticket{0};
static std::mutex g_searchMu;
static std::condition_variable g_searchCv;
struct SearchReq { std::wstring text; bool mc, mp, re; int col; bool desc; uint64_t ticket; bool keep; };
static std::optional<SearchReq> g_req;
static bool g_keepSel;
static std::thread g_searchThread;

static std::thread g_bgThread;
static std::mutex g_bgMu;
static std::condition_variable g_bgCv;
static std::deque<int> g_bgTasks;  // BG_*
enum { BG_RESCAN = 1, BG_RANKS, BG_SAVE };
static ScanState* g_scan;          // current rescan, if any
static std::atomic<bool> g_scanning{false}, g_booting{true};
static std::atomic<uint64_t> g_savedGen{0}, g_rankedGen{0};
static std::vector<Watcher*> g_watchers;
static std::vector<std::wstring> g_drives;
static uint64_t g_firstIndexMs = 0;
static std::chrono::steady_clock::time_point g_scanStart;

static IContextMenu2* g_ctx2;
static IContextMenu3* g_ctx3;

static const COLORREF kDarkBg = RGB(25, 25, 25), kDarkBar = RGB(38, 38, 38), kDarkHot = RGB(65, 65, 65),
                      kDarkText = RGB(232, 232, 232), kDarkDim = RGB(155, 155, 155), kAccent = RGB(0, 120, 212);

static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }

static void logf(const char* fmt, ...) {
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static std::wstring fmtNum(uint64_t n) {
    wchar_t raw[32], out[48];
    swprintf_s(raw, L"%llu", n);
    NUMBERFMTW nf{};
    wchar_t sep[8] = L" ", dec[8] = L",";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, sep, 8);
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, dec, 8);
    nf.Grouping = 3; nf.lpThousandSep = sep; nf.lpDecimalSep = dec;
    if (!GetNumberFormatEx(LOCALE_NAME_USER_DEFAULT, 0, raw, &nf, out, 48)) return raw;
    return out;
}

// ---------------------------------------------------------------------------------------------
// settings

static const wchar_t* kKey = L"Software\\Hitta";

static DWORD regDword(HKEY k, const wchar_t* name, DWORD def) {
    DWORD v = def, cb = sizeof v;
    RegGetValueW(k, nullptr, name, RRF_RT_REG_DWORD, nullptr, &v, &cb);
    return v;
}

static void loadSettings(WINDOWPLACEMENT& wp, bool& havePlace) {
    HKEY k;
    havePlace = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKey, 0, KEY_READ, &k)) return;
    for (int i = 0; i < 4; i++) {
        wchar_t n[16];
        swprintf_s(n, L"Col%d", i);
        g_set.colW[i] = std::clamp((int)regDword(k, n, g_set.colW[i]), 30, 2000);
    }
    g_set.sortCol = std::clamp((int)regDword(k, L"SortCol", 0), 0, 3);
    g_set.sortDesc = regDword(k, L"SortDesc", 0) != 0;
    g_set.matchCase = regDword(k, L"MatchCase", 0) != 0;
    g_set.matchPath = regDword(k, L"MatchPath", 0) != 0;
    g_set.regex = regDword(k, L"Regex", 0) != 0;
    g_set.hotkey = regDword(k, L"Hotkey", 0) != 0;
    wchar_t ex[32] = L"";
    DWORD cb = sizeof ex;
    if (!RegGetValueW(k, nullptr, L"ExcludedDrives", RRF_RT_REG_SZ, nullptr, ex, &cb)) g_set.excluded = ex;
    cb = sizeof wp;
    havePlace = !RegGetValueW(k, nullptr, L"Placement", RRF_RT_REG_BINARY, nullptr, &wp, &cb) && cb == sizeof wp;
    RegCloseKey(k);
}

static void saveSettings() {
    if (g_offscreen) return;  // test runs leave no trace
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) return;
    auto put = [&](const wchar_t* n, DWORD v) { RegSetValueExW(k, n, 0, REG_DWORD, (BYTE*)&v, sizeof v); };
    for (int i = 0; i < 4; i++) {
        wchar_t n[16];
        swprintf_s(n, L"Col%d", i);
        put(n, (DWORD)g_set.colW[i]);
    }
    put(L"SortCol", g_set.sortCol);
    put(L"SortDesc", g_set.sortDesc);
    put(L"MatchCase", g_set.matchCase);
    put(L"MatchPath", g_set.matchPath);
    put(L"Regex", g_set.regex);
    put(L"Hotkey", g_set.hotkey);
    RegSetValueExW(k, L"ExcludedDrives", 0, REG_SZ, (BYTE*)g_set.excluded.c_str(), (DWORD)(g_set.excluded.size() + 1) * 2);
    WINDOWPLACEMENT wp{sizeof wp};
    if (GetWindowPlacement(g_wnd, &wp)) RegSetValueExW(k, L"Placement", 0, REG_BINARY, (BYTE*)&wp, sizeof wp);
    RegCloseKey(k);
}

// ---------------------------------------------------------------------------------------------
// drives

static std::vector<std::wstring> indexableDrives(bool includeExcluded) {
    std::vector<std::wstring> r;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        wchar_t fs[32] = L"";
        if (!GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs, 32)) continue;
        if (wcscmp(fs, L"NTFS") && wcscmp(fs, L"exFAT") && wcscmp(fs, L"FAT32") && wcscmp(fs, L"FAT") && wcscmp(fs, L"ReFS")) continue;
        if (!includeExcluded && g_set.excluded.find(wchar_t(L'A' + i)) != std::wstring::npos) continue;
        r.push_back(std::wstring{wchar_t(L'A' + i), L':'});
    }
    return r;
}

// ---------------------------------------------------------------------------------------------
// search worker

static void searchLoop() {
    for (;;) {
        SearchReq r;
        {
            std::unique_lock lk(g_searchMu);
            g_searchCv.wait(lk, [] { return g_req.has_value() || g_quitting; });
            if (g_quitting) return;
            r = std::move(*g_req);
            g_req.reset();
        }
        auto t0 = std::chrono::steady_clock::now();
        Query q = parseQuery(r.text, r.mc, r.mp, r.re);
        std::vector<uint32_t> out;
        bool done = true;
        if (q.error.empty()) {
            std::shared_lock lk(g_idx.mu);
            done = search(g_idx, q, r.col, r.desc, out, &g_ticket, r.ticket);
        }
        if (!done || g_ticket.load() != r.ticket) continue;
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        {
            std::lock_guard lk(g_resMu);
            g_pending = std::move(out);
            g_pendingMs = ms;
            g_queryError = q.error;
            g_keepSel = r.keep;
        }
        logf("search \"%s\" -> %zu results in %.1f ms", toUtf8(r.text).c_str(), g_pending.size(), ms);
        PostMessageW(g_wnd, WM_APP_RESULTS, (WPARAM)r.ticket, 0);
    }
}

static void runSearch(bool keepSelection) {
    int n = GetWindowTextLengthW(g_edit);
    std::wstring t(n, L'\0');
    GetWindowTextW(g_edit, t.data(), n + 1);
    std::lock_guard lk(g_searchMu);
    g_req = SearchReq{t, g_set.matchCase, g_set.matchPath, g_set.regex, g_set.sortCol, g_set.sortDesc, ++g_ticket, keepSelection};
    g_searchCv.notify_one();
}

// ---------------------------------------------------------------------------------------------
// background maintenance: rescans, ranks, saving

static void bgPost(int task) {
    std::lock_guard lk(g_bgMu);
    if (std::find(g_bgTasks.begin(), g_bgTasks.end(), task) == g_bgTasks.end()) g_bgTasks.push_back(task);
    g_bgCv.notify_one();
}

static void doRanks() {
    uint64_t gen = g_idx.gen.load();
    Ranks r;
    {
        std::shared_lock lk(g_idx.mu);
        r = g_idx.computeRanks();
    }
    {
        std::unique_lock lk(g_idx.mu);
        g_idx.installRanks(std::move(r));
    }
    g_rankedGen = gen;
}

static void doSave() {
    uint64_t gen = g_idx.gen.load();
    if (gen == g_savedGen) return;
    CreateDirectoryW(g_dataDir.c_str(), nullptr);
    auto t0 = std::chrono::steady_clock::now();
    bool ok;
    {
        std::shared_lock lk(g_idx.mu);
        ok = g_idx.save(g_indexFile);
    }
    if (ok) g_savedGen = gen;
    logf("save %s in %.0f ms", ok ? "ok" : "FAILED",
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

static void startWatchers() {
    for (auto* w : g_watchers) stopWatcher(w);
    g_watchers.clear();
    for (auto& d : g_drives)
        g_watchers.push_back(startWatcher(g_idx, d, [](bool overflow) {
            PostMessageW(g_wnd, overflow ? WM_APP_OVERFLOW : WM_APP_INDEX, 0, 0);
        }));
}

static void bgLoop() {
    // boot: cached index first, so results are there at once
    auto t0 = std::chrono::steady_clock::now();
    bool cached = g_idx.load(g_indexFile);
    if (cached) {
        g_savedGen = g_idx.gen.load();
        logf("cache loaded: %zu entries in %.0f ms", g_idx.alive,
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        if (!g_idx.ranked) doRanks();  // entries newer than the saved ranks are simply listed after them until the next re-rank
        else g_rankedGen = g_idx.gen.load();
        logf("ranks ready at %.0f ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    g_booting = false;
    PostMessageW(g_wnd, WM_APP_BOOTED, cached, 0);
    bgPost(BG_RESCAN);
    for (;;) {
        int task;
        {
            std::unique_lock lk(g_bgMu);
            g_bgCv.wait(lk, [] { return !g_bgTasks.empty() || g_quitting; });
            if (g_quitting) return;
            task = g_bgTasks.front();
            g_bgTasks.pop_front();
        }
        if (task == BG_RESCAN) {
            ScanState st;
            g_scan = &st;
            g_scanning = true;
            g_scanStart = std::chrono::steady_clock::now();
            bool first = g_idx.alive == 0;
            st.background = !first;
            g_drives = indexableDrives(false);
            startWatchers();  // before the walk, so nothing that changes during it is missed
            rescan(g_idx, g_drives, isElevated(), st);
            auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_scanStart).count();
            logf("rescan %s: %llu listed, %zu alive, %.0f ms, index %.1f MB", st.cancel ? "cancelled" : "done",
                 (unsigned long long)st.found.load(), g_idx.alive, ms, g_idx.memoryBytes() / 1048576.0);
            g_scan = nullptr;
            g_scanning = false;
            if (st.cancel) continue;
            if (first) g_firstIndexMs = (uint64_t)ms;
            {
                std::unique_lock lk(g_idx.mu);
                g_idx.trim();
            }
            doRanks();
            _heapmin();  // hand the scan's scratch memory back to Windows
            HeapCompact(GetProcessHeap(), 0);
            logf("index after trim and ranks: %.1f MB", g_idx.memoryBytes() / 1048576.0);
            PostMessageW(g_wnd, WM_APP_SCANDONE, 0, 0);
            doSave();
        } else if (task == BG_RANKS) {
            if (g_idx.gen.load() != g_rankedGen) doRanks();
            PostMessageW(g_wnd, WM_APP_INDEX, 1, 0);
        } else if (task == BG_SAVE) {
            doSave();
        }
    }
}

// ---------------------------------------------------------------------------------------------
// theme

#define WM_UAHDRAWMENU 0x0091
#define WM_UAHDRAWMENUITEM 0x0092
struct UAHMENU { HMENU hmenu; HDC hdc; DWORD dwFlags; };
union UAHMENUITEMMETRICS { struct { DWORD cx, cy; } rgsizeBar[2]; struct { DWORD cx, cy; } rgsizePopup[4]; };
struct UAHMENUPOPUPMETRICS { DWORD rgcx[4]; DWORD fUpdateMaxWidths : 2; };
struct UAHMENUITEM { int iPosition; UAHMENUITEMMETRICS umim; UAHMENUPOPUPMETRICS umpm; };
struct UAHDRAWMENUITEM { DRAWITEMSTRUCT dis; UAHMENU um; UAHMENUITEM umi; };

static bool systemDark() {
    wchar_t forced[8];
    if (GetEnvironmentVariableW(L"HITTA_THEME", forced, 8)) return !wcscmp(forced, L"dark");  // for screenshots
    DWORD v = 1, cb = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &cb);
    return v == 0;
}

static HBRUSH g_bgBrush, g_editBrush;

static void applyTheme() {
    g_dark = systemDark();
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (ux) {
        using SetMode = int(WINAPI*)(int);
        using AllowWnd = BOOL(WINAPI*)(HWND, BOOL);
        using Flush = void(WINAPI*)();
        auto setMode = reinterpret_cast<SetMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
        auto allow = reinterpret_cast<AllowWnd>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
        auto flush = reinterpret_cast<Flush>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
        if (setMode) setMode(1);  // follow the system for menus
        if (allow) { allow(g_wnd, g_dark); allow(g_list, g_dark); }
        if (flush) flush();
    }
    BOOL dark = g_dark;
    DwmSetWindowAttribute(g_wnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    if (g_bgBrush) DeleteObject(g_bgBrush);
    if (g_editBrush) DeleteObject(g_editBrush);
    g_bgBrush = CreateSolidBrush(g_dark ? kDarkBar : RGB(243, 243, 243));
    g_editBrush = CreateSolidBrush(g_dark ? kDarkBg : RGB(255, 255, 255));
    SetWindowTheme(g_list, g_dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    HWND hdr = ListView_GetHeader(g_list);
    SetWindowTheme(hdr, g_dark ? L"DarkMode_ItemsView" : L"ItemsView", nullptr);
    SetWindowTheme(g_edit, g_dark ? L"DarkMode_CFD" : L"CFD", nullptr);
    ListView_SetBkColor(g_list, g_dark ? kDarkBg : RGB(255, 255, 255));
    ListView_SetTextBkColor(g_list, g_dark ? kDarkBg : RGB(255, 255, 255));
    ListView_SetTextColor(g_list, g_dark ? kDarkText : RGB(25, 25, 25));
    SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    DrawMenuBar(g_wnd);
    InvalidateRect(g_wnd, nullptr, TRUE);
    InvalidateRect(g_list, nullptr, TRUE);
}

static void drawMenuBottomLine(HWND h) {
    MENUBARINFO mbi{sizeof mbi};
    if (!g_dark || !GetMenuBarInfo(h, OBJID_MENU, 0, &mbi)) return;
    RECT rc, rw;
    GetClientRect(h, &rc);
    MapWindowPoints(h, nullptr, reinterpret_cast<POINT*>(&rc), 2);
    GetWindowRect(h, &rw);
    OffsetRect(&rc, -rw.left, -rw.top);
    RECT line = {rc.left, rc.top - 1, rc.right, rc.top};
    HDC dc = GetWindowDC(h);
    HBRUSH b = CreateSolidBrush(kDarkBar);
    FillRect(dc, &line, b);
    DeleteObject(b);
    ReleaseDC(h, dc);
}

// ---------------------------------------------------------------------------------------------
// layout and painting

static int searchBarH() { return S(52); }
static int statusH() { return S(26); }

static RECT searchBoxRect() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    return {S(10), S(10), rc.right - S(10), S(10) + S(32)};
}

static void makeFonts() {
    if (g_uiFont) DeleteObject(g_uiFont);
    if (g_searchFont) DeleteObject(g_searchFont);
    if (g_iconFont) DeleteObject(g_iconFont);
    auto mk = [](int pt10, const wchar_t* face, int weight = FW_NORMAL) {
        return CreateFontW(-MulDiv(pt10, (int)g_dpi, 720), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
    };
    g_uiFont = mk(90, L"Segoe UI");
    g_searchFont = mk(110, L"Segoe UI");
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, L"Segoe Fluent Icons");
    HDC dc = GetDC(nullptr);
    bool fluent = false;
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int { *(bool*)p = true; return 0; }, (LPARAM)&fluent, 0);
    ReleaseDC(nullptr, dc);
    g_iconFont = mk(110, fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets");
}

static void layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    RECT sb = searchBoxRect();
    int iconW = S(34);
    HDC dc = GetDC(g_edit);
    HGDIOBJ of = SelectObject(dc, g_searchFont);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, of);
    ReleaseDC(g_edit, dc);
    int eh = tm.tmHeight;
    MoveWindow(g_edit, sb.left + iconW, sb.top + (sb.bottom - sb.top - eh) / 2, sb.right - sb.left - iconW - S(10), eh, TRUE);
    MoveWindow(g_list, 0, searchBarH(), rc.right, std::max(0, (int)rc.bottom - searchBarH() - statusH()), TRUE);
}

static std::wstring statusLeft() {
    if (!g_queryError.empty()) return g_queryError;
    return fmtNum(g_rows.size()) + (g_rows.size() == 1 ? L" object" : L" objects");
}

static std::wstring statusMid() {
    if (g_booting) return L"Loading index…";
    if (g_scanning && g_scan) {
        std::wstring s = g_rankedGen == 0 ?L"Indexing… " : L"Checking for changes… ";
        return s + fmtNum(g_scan->found.load()) + L" files";
    }
    size_t alive;
    {
        std::shared_lock lk(g_idx.mu);
        alive = g_idx.alive;
    }
    static const bool elevated = isElevated();
    return fmtNum(alive) + L" files indexed" + (elevated ? L" (administrator)" : L"");
}

static void paintStatus(HDC target) {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    rc.top = rc.bottom - statusH();
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, w, h);
    HGDIOBJ ob = SelectObject(dc, bmp);
    RECT r = {0, 0, w, h};
    FillRect(dc, &r, g_bgBrush);
    HBRUSH lb = CreateSolidBrush(g_dark ? RGB(60, 60, 60) : RGB(222, 222, 222));
    RECT top = {0, 0, w, 1};
    FillRect(dc, &top, lb);
    HGDIOBJ of = SelectObject(dc, g_uiFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, !g_queryError.empty() ? RGB(220, 70, 60) : g_dark ? kDarkText : RGB(30, 30, 30));
    RECT a = {S(12), 1, w / 2, h};
    DrawTextW(dc, statusLeft().c_str(), -1, &a, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(dc, g_dark ? kDarkDim : RGB(96, 96, 96));
    wchar_t ms[32] = L"";
    if (g_queryError.empty()) swprintf_s(ms, L"%.0f ms", g_lastMs < 1 ? 1.0 : g_lastMs);
    RECT c = {w - S(80), 1, w - S(12), h};
    DrawTextW(dc, ms, -1, &c, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
    RECT b = {w / 3, 1, w - S(90), h};
    DrawTextW(dc, statusMid().c_str(), -1, &b, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX | DT_END_ELLIPSIS);
    BitBlt(target, rc.left, rc.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, of);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteObject(lb);
    DeleteDC(dc);
}

static void paintSearchBar(HDC dc) {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    RECT bar = {0, 0, rc.right, searchBarH()};
    FillRect(dc, &bar, g_bgBrush);
    RECT sb = searchBoxRect();
    COLORREF border = g_editFocus ? kAccent : g_dark ? RGB(70, 70, 70) : RGB(200, 200, 200);
    HPEN pen = CreatePen(PS_SOLID, g_editFocus ? std::max(1, S(1)) : 1, border);
    HGDIOBJ op = SelectObject(dc, pen), obr = SelectObject(dc, g_editBrush);
    RoundRect(dc, sb.left, sb.top, sb.right, sb.bottom, S(8), S(8));
    SelectObject(dc, op);
    SelectObject(dc, obr);
    DeleteObject(pen);
    HGDIOBJ of = SelectObject(dc, g_iconFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, g_dark ? kDarkDim : RGB(110, 110, 110));
    RECT ir = {sb.left, sb.top, sb.left + S(34), sb.bottom};
    DrawTextW(dc, L"\xE721", 1, &ir, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    SelectObject(dc, of);
}

// ---------------------------------------------------------------------------------------------
// list view

static void setupColumns() {
    const wchar_t* names[4] = {L"Name", L"Path", L"Size", L"Date modified"};
    for (int i = 0; i < 4; i++) {
        LVCOLUMNW c{LVCF_TEXT | LVCF_WIDTH | LVCF_FMT};
        c.pszText = (wchar_t*)names[i];
        c.cx = S(g_set.colW[i]);
        c.fmt = i == 2 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        ListView_InsertColumn(g_list, i, &c);
    }
}

static void updateSortArrows() {
    HWND hdr = ListView_GetHeader(g_list);
    for (int i = 0; i < 4; i++) {
        HDITEMW it{HDI_FORMAT};
        Header_GetItem(hdr, i, &it);
        it.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == g_set.sortCol) it.fmt |= g_set.sortDesc ? HDF_SORTDOWN : HDF_SORTUP;
        Header_SetItem(hdr, i, &it);
    }
}

static void rememberColumns() {
    for (int i = 0; i < 4; i++) g_set.colW[i] = MulDiv(ListView_GetColumnWidth(g_list, i), 96, (int)g_dpi);
}

static int iconFor(uint32_t id) {
    static std::unordered_map<std::string, int> cache;
    std::string key;
    std::wstring probe;
    DWORD attr = FILE_ATTRIBUTE_NORMAL;
    UINT flags = SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES;
    const Entry& x = g_idx.e[id];
    if (x.flags & F_ROOT) {
        key = "|root|" + std::string(g_idx.name(id));
        probe = toWide(g_idx.name(id)) + L"\\";
        flags &= ~SHGFI_USEFILEATTRIBUTES;
    } else if (x.flags & F_DIR) {
        key = "|dir|";
        probe = L"folder";
        attr = FILE_ATTRIBUTE_DIRECTORY;
    } else {
        auto f = g_idx.fold(id);
        size_t dot = f.rfind('.');
        key = dot == std::string_view::npos ? "" : std::string(f.substr(dot));
        probe = L"x" + toWide(key);
    }
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    SHFILEINFOW fi{};
    SHGetFileInfoW(probe.c_str(), attr, &fi, sizeof fi, flags);
    cache[key] = fi.iIcon;
    return fi.iIcon;
}

static std::wstring fmtDate(int64_t t) {
    if (!t) return L"";
    FILETIME ft{(DWORD)t, (DWORD)(t >> 32)};
    SYSTEMTIME ut, lt;
    FileTimeToSystemTime(&ft, &ut);
    SystemTimeToTzSpecificLocalTime(nullptr, &ut, &lt);
    wchar_t d[64], tm[32];
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &lt, nullptr, d, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &lt, nullptr, tm, 32);
    return std::wstring(d) + L" " + tm;
}

static void fillDispInfo(NMLVDISPINFOW* di) {
    LVITEMW& it = di->item;
    if ((size_t)it.iItem >= g_rows.size()) return;
    uint32_t id = g_rows[it.iItem];
    std::shared_lock lk(g_idx.mu);
    if (it.mask & LVIF_IMAGE) it.iImage = iconFor(id);
    if (!(it.mask & LVIF_TEXT) || !it.pszText || it.cchTextMax <= 0) return;
    std::wstring s;
    const Entry& x = g_idx.e[id];
    switch (it.iSubItem) {
    case 0: s = toWide(g_idx.name(id)); if (x.flags & F_ROOT) s += L"\\"; break;
    case 1: s = toWide(g_idx.dirOf(id)); break;
    case 2:
        if (!(x.flags & F_DIR) && x.size >= 0) {
            wchar_t b[64];
            StrFormatKBSizeW(x.size, b, 64);
            s = b;
        }
        break;
    case 3: s = fmtDate(x.mtime); break;
    }
    wcsncpy_s(it.pszText, it.cchTextMax, s.c_str(), _TRUNCATE);
}

static std::vector<uint32_t> selectedIds(size_t limit = SIZE_MAX) {
    std::vector<uint32_t> r;
    for (int i = ListView_GetNextItem(g_list, -1, LVNI_SELECTED); i >= 0 && r.size() < limit;
         i = ListView_GetNextItem(g_list, i, LVNI_SELECTED))
        if ((size_t)i < g_rows.size()) r.push_back(g_rows[i]);
    return r;
}

static std::vector<std::wstring> selectedPaths(size_t limit = SIZE_MAX) {
    auto ids = selectedIds(limit);
    std::vector<std::wstring> r;
    std::shared_lock lk(g_idx.mu);
    for (uint32_t id : ids) r.push_back(g_idx.wpath(id));
    return r;
}

static void applyResults() {
    uint32_t focusId = NONE;
    int focusRow = ListView_GetNextItem(g_list, -1, LVNI_FOCUSED);
    int topRow = ListView_GetTopIndex(g_list);
    if (focusRow >= 0 && (size_t)focusRow < g_rows.size()) focusId = g_rows[focusRow];
    std::unordered_set<uint32_t> sel;
    bool keep;
    {
        std::lock_guard lk(g_resMu);
        keep = g_keepSel;
        if (keep) for (uint32_t id : selectedIds(1000)) sel.insert(id);
        g_rows.swap(g_pending);
        g_pending.clear();
        g_lastMs = g_pendingMs;
    }
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_list, (int)g_rows.size(), keep ? LVSICF_NOSCROLL : 0);
    if (keep) {
        int newFocus = -1;
        for (size_t i = 0; i < g_rows.size() && (!sel.empty() || focusId != NONE); i++) {
            if (sel.count(g_rows[i])) ListView_SetItemState(g_list, (int)i, LVIS_SELECTED, LVIS_SELECTED);
            if (g_rows[i] == focusId) newFocus = (int)i;
        }
        if (newFocus >= 0) ListView_SetItemState(g_list, newFocus, LVIS_FOCUSED, LVIS_FOCUSED);
        int nowTop = ListView_GetTopIndex(g_list);
        if (topRow != nowTop && topRow < (int)g_rows.size()) {
            RECT ir{LVIR_BOUNDS};
            ListView_GetItemRect(g_list, 0, &ir, LVIR_BOUNDS);
            ListView_Scroll(g_list, 0, (topRow - nowTop) * (ir.bottom - ir.top));
        }
    } else if (!g_rows.empty()) {
        ListView_EnsureVisible(g_list, 0, FALSE);
    }
    InvalidateRect(g_list, nullptr, FALSE);
    RECT rc;
    GetClientRect(g_wnd, &rc);
    rc.top = rc.bottom - statusH();
    InvalidateRect(g_wnd, &rc, FALSE);
}

// ---------------------------------------------------------------------------------------------
// actions

static void openSelected() {
    auto paths = selectedPaths(51);
    if (paths.empty() && !g_rows.empty()) {
        std::shared_lock lk(g_idx.mu);
        paths.push_back(g_idx.wpath(g_rows[0]));
    }
    if (paths.size() > 10 &&
        MessageBoxW(g_wnd, (L"Open " + std::to_wstring(paths.size()) + L" items?").c_str(), L"Hitta", MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
        return;
    for (auto& p : paths) {
        SHELLEXECUTEINFOW sei{sizeof sei};
        sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI;
        sei.hwnd = g_wnd;
        sei.lpFile = p.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei)) {
            MessageBoxW(g_wnd, (L"Can't open\n" + p).c_str(), L"Hitta", MB_OK | MB_ICONWARNING);
            break;
        }
    }
}

static void openFolders() {
    auto paths = selectedPaths(10);
    if (paths.empty() && !g_rows.empty()) {
        std::shared_lock lk(g_idx.mu);
        paths.push_back(g_idx.wpath(g_rows[0]));
    }
    for (auto& p : paths) {
        PIDLIST_ABSOLUTE pidl;
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr))) {
            SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
            CoTaskMemFree(pidl);
        }
    }
}

static void copyPaths() {
    auto paths = selectedPaths();
    if (paths.empty()) return;
    std::wstring s;
    for (auto& p : paths) { if (!s.empty()) s += L"\r\n"; s += p; }
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * 2);
    if (g) {
        memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * 2);
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

// PIDLs of the selection, all relative to one parent folder (the focused item's parent wins)
struct ShellSel {
    IShellFolder* folder = nullptr;
    std::vector<PIDLIST_ABSOLUTE> abs;
    std::vector<PCUITEMID_CHILD> kids;
    ~ShellSel() {
        if (folder) folder->Release();
        for (auto p : abs) CoTaskMemFree(p);
    }
};

static bool shellSelection(ShellSel& s) {
    auto ids = selectedIds(2000);
    if (ids.empty()) return false;
    std::vector<std::wstring> paths;
    {
        std::shared_lock lk(g_idx.mu);
        uint32_t parent = g_idx.e[ids[0]].parent;
        int focus = ListView_GetNextItem(g_list, -1, LVNI_FOCUSED);
        if (focus >= 0 && (size_t)focus < g_rows.size()) parent = g_idx.e[g_rows[focus]].parent;
        for (uint32_t id : ids) if (g_idx.e[id].parent == parent) paths.push_back(g_idx.wpath(id));
    }
    for (auto& p : paths) {
        PIDLIST_ABSOLUTE pidl;
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr))) s.abs.push_back(pidl);
    }
    if (s.abs.empty()) return false;
    PCUITEMID_CHILD child;
    if (FAILED(SHBindToParent(s.abs[0], IID_PPV_ARGS(&s.folder), &child))) return false;
    for (auto p : s.abs) s.kids.push_back(ILFindLastID(p));
    return true;
}

static void showContextMenu(POINT pt) {
    ShellSel s;
    if (!shellSelection(s)) return;
    IContextMenu* cm = nullptr;
    if (FAILED(s.folder->GetUIObjectOf(g_wnd, (UINT)s.kids.size(), s.kids.data(), IID_IContextMenu, nullptr, (void**)&cm))) return;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Open folder location");
    AppendMenuW(m, MF_STRING, 2, L"Copy full path");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    UINT flags = CMF_NORMAL | (GetKeyState(VK_SHIFT) < 0 ? CMF_EXTENDEDVERBS : 0);
    cm->QueryContextMenu(m, 3, 100, 0x7FFF, flags);
    cm->QueryInterface(IID_PPV_ARGS(&g_ctx2));
    cm->QueryInterface(IID_PPV_ARGS(&g_ctx3));
    int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_wnd, nullptr);
    if (g_ctx2) { g_ctx2->Release(); g_ctx2 = nullptr; }
    if (g_ctx3) { g_ctx3->Release(); g_ctx3 = nullptr; }
    if (cmd == 1) openFolders();
    else if (cmd == 2) copyPaths();
    else if (cmd >= 100) {
        CMINVOKECOMMANDINFOEX ci{sizeof ci};
        ci.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        if (GetKeyState(VK_CONTROL) < 0) ci.fMask |= CMIC_MASK_CONTROL_DOWN;
        if (GetKeyState(VK_SHIFT) < 0) ci.fMask |= CMIC_MASK_SHIFT_DOWN;
        ci.hwnd = g_wnd;
        ci.lpVerb = MAKEINTRESOURCEA(cmd - 100);
        ci.lpVerbW = MAKEINTRESOURCEW(cmd - 100);
        ci.nShow = SW_SHOWNORMAL;
        ci.ptInvoke = pt;
        cm->InvokeCommand((CMINVOKECOMMANDINFO*)&ci);
    }
    DestroyMenu(m);
    cm->Release();
}

static void beginDrag() {
    ShellSel s;
    if (!shellSelection(s)) return;
    IDataObject* data = nullptr;
    if (FAILED(s.folder->GetUIObjectOf(g_wnd, (UINT)s.kids.size(), s.kids.data(), IID_IDataObject, nullptr, (void**)&data))) return;
    DWORD eff = 0;
    SHDoDragDrop(g_wnd, data, nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &eff);
    data->Release();
}

static void updateMenu() {
    HMENU m = GetMenu(g_wnd);
    CheckMenuItem(m, CM_MATCHCASE, g_set.matchCase ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, CM_MATCHPATH, g_set.matchPath ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, CM_REGEX, g_set.regex ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, CM_HOTKEY, g_set.hotkey ? MF_CHECKED : MF_UNCHECKED);
    bool elev = isElevated();
    EnableMenuItem(m, CM_RUNADMIN, elev ? MF_GRAYED : MF_ENABLED);
    CheckMenuItem(m, CM_RUNADMIN, elev ? MF_CHECKED : MF_UNCHECKED);
    HMENU idxMenu = GetSubMenu(m, 2), drives = GetSubMenu(idxMenu, 0);
    while (GetMenuItemCount(drives) > 0) DeleteMenu(drives, 0, MF_BYPOSITION);
    for (auto& d : indexableDrives(true)) {
        wchar_t label[MAX_PATH + 8], vol[MAX_PATH] = L"";
        GetVolumeInformationW((d + L"\\").c_str(), vol, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0);
        swprintf_s(label, L"%s  %s", d.c_str(), vol);
        bool on = g_set.excluded.find(d[0]) == std::wstring::npos;
        AppendMenuW(drives, MF_STRING | (on ? MF_CHECKED : 0), CM_DRIVE0 + (d[0] - L'A'), label);
    }
    if (!GetMenuItemCount(drives)) AppendMenuW(drives, MF_STRING | MF_GRAYED, CM_DRIVE0, L"(no fixed drives)");
}

static NOTIFYICONDATAW g_nid;

static void setTray(bool on) {
    if (on && !g_nid.cbSize) {
        g_nid = {sizeof g_nid};
        g_nid.hWnd = g_wnd;
        g_nid.uID = 1;
        g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_nid.uCallbackMessage = WM_APP_TRAY;
        g_nid.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                        GetSystemMetrics(SM_CYSMICON), 0);
        wcscpy_s(g_nid.szTip, L"Hitta - Ctrl+Alt+Space");
        Shell_NotifyIconW(NIM_ADD, &g_nid);
    } else if (!on && g_nid.cbSize) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        DestroyIcon(g_nid.hIcon);
        g_nid = {};
    }
}

static void applyHotkey() {
    UnregisterHotKey(g_wnd, 1);
    if (g_set.hotkey && !RegisterHotKey(g_wnd, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE)) {
        MessageBoxW(g_wnd, L"Ctrl+Alt+Space is already used by another program.", L"Hitta", MB_OK | MB_ICONWARNING);
        g_set.hotkey = false;
    }
    setTray(g_set.hotkey);
}

static void summon() {
    ShowWindow(g_wnd, IsIconic(g_wnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_wnd);
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
}

static const wchar_t* kSyntax =
    L"Type any part of a file or folder name. Several words must all match.\n\n"
    L"a b\tboth a and b\n"
    L"a|b\ta or b\n"
    L"!a\tnot a\n"
    L"\"a b\"\texact phrase with a space\n"
    L"*.pdf\twildcards * and ? match the whole name\n"
    L"docs\\rep\ta backslash matches against the full path\n\n"
    L"ext:pdf;docx\tby extension\n"
    L"path:projekt\tin a folder whose path contains projekt\n"
    L"size:>10mb\tsize:<1kb, size:1mb..1gb, size:2kb\n"
    L"dm:today\tmodified: today, yesterday, 7d, 4w, 2025, 2025-12, 2025-12-24, >2025-01-01\n"
    L"file:  folder:\tonly files or only folders\n"
    L"regex:^IMG_\\d+\ta regular expression\n\n"
    L"Enter opens, Ctrl+Enter opens the folder, Ctrl+Shift+C copies the path,\n"
    L"right-click for the Explorer menu, drag items out to copy or move them.";

// ---------------------------------------------------------------------------------------------
// subclassed controls

static LRESULT CALLBACK editProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_DOWN || wp == VK_NEXT) {
            if (!g_rows.empty()) {
                SetFocus(g_list);
                if (ListView_GetNextItem(g_list, -1, LVNI_SELECTED) < 0) {
                    ListView_SetItemState(g_list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                    ListView_EnsureVisible(g_list, 0, FALSE);
                }
            }
            return 0;
        }
        if (wp == VK_RETURN) { GetKeyState(VK_CONTROL) < 0 ? openFolders() : openSelected(); return 0; }
        if (wp == VK_ESCAPE) {
            if (GetWindowTextLengthW(h)) SetWindowTextW(h, L"");
            else if (g_set.hotkey) ShowWindow(g_wnd, SW_HIDE);
            return 0;
        }
        if (wp == 'A' && GetKeyState(VK_CONTROL) < 0) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
        if (wp == VK_BACK && GetKeyState(VK_CONTROL) < 0) {  // delete the word before the caret
            DWORD a = 0, b = 0;
            SendMessageW(h, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
            int n = GetWindowTextLengthW(h);
            std::wstring t(n, L'\0');
            GetWindowTextW(h, t.data(), n + 1);
            if (a == b) {
                while (a > 0 && iswspace(t[a - 1])) a--;
                while (a > 0 && !iswspace(t[a - 1])) a--;
            }
            SendMessageW(h, EM_SETSEL, a, b);
            SendMessageW(h, EM_REPLACESEL, TRUE, (LPARAM)L"");
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == 0x7F || (wp == 1 && GetKeyState(VK_CONTROL) < 0)) return 0;
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: {
        g_editFocus = msg == WM_SETFOCUS;
        RECT r = {0, 0, 0, 0};
        GetClientRect(g_wnd, &r);
        r.bottom = searchBarH();
        InvalidateRect(g_wnd, &r, FALSE);
        break;
    }
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static LRESULT CALLBACK listProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_NOTIFY: {  // the header's custom draw comes here: light text on the dark header
        auto* cd = (NMCUSTOMDRAW*)lp;
        if (g_dark && cd->hdr.hwndFrom == ListView_GetHeader(h) && cd->hdr.code == NM_CUSTOMDRAW) {
            if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->dwDrawStage == CDDS_ITEMPREPAINT) { SetTextColor(cd->hdc, kDarkText); return CDRF_DODEFAULT; }
        }
        break;
    }
    case WM_KEYDOWN:
        if (wp == VK_RETURN) { GetKeyState(VK_CONTROL) < 0 ? openFolders() : openSelected(); return 0; }
        if (wp == 'C' && GetKeyState(VK_CONTROL) < 0) { copyPaths(); return 0; }
        if (wp == 'A' && GetKeyState(VK_CONTROL) < 0) { ListView_SetItemState(h, -1, LVIS_SELECTED, LVIS_SELECTED); return 0; }
        if (wp == VK_UP && ListView_GetNextItem(h, -1, LVNI_FOCUSED) <= 0) { SetFocus(g_edit); return 0; }
        if (wp == VK_ESCAPE) { SetFocus(g_edit); return 0; }
        if (wp == VK_APPS || (wp == VK_F10 && GetKeyState(VK_SHIFT) < 0)) {
            int i = ListView_GetNextItem(h, -1, LVNI_FOCUSED);
            RECT r{LVIR_LABEL};
            POINT pt = {0, 0};
            if (i >= 0 && ListView_GetItemRect(h, i, &r, LVIR_LABEL)) pt = {r.left, r.bottom};
            ClientToScreen(h, &pt);
            showContextMenu(pt);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp >= 32 && wp != 127 && GetKeyState(VK_CONTROL) >= 0) {  // typing goes to the search box
            SetFocus(g_edit);
            SendMessageW(g_edit, EM_SETSEL, GetWindowTextLengthW(g_edit), -1);
            SendMessageW(g_edit, WM_CHAR, wp, lp);
            return 0;
        }
        if (wp < 32) return 0;  // no beeps for Ctrl+letters
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// main window

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_ctx3) {
        LRESULT r = 0;
        if ((msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM || msg == WM_MENUCHAR) &&
            SUCCEEDED(g_ctx3->HandleMenuMsg2(msg, wp, lp, &r)))
            return r;
    } else if (g_ctx2 && (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM)) {
        if (SUCCEEDED(g_ctx2->HandleMenuMsg(msg, wp, lp))) return 0;
    }
    switch (msg) {
    case WM_CREATE: {
        g_wnd = h;
        g_dpi = GetDpiForWindow(h);
        makeFonts();
        g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 0, 0, h,
                                 (HMENU)10, g_inst, nullptr);
        SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_searchFont, FALSE);
        SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search files and folders");
        SetWindowSubclass(g_edit, editProc, 1, 0);
        g_list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                                 LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS, 0, 0, 0, 0, h, (HMENU)11, g_inst, nullptr);
        ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        SendMessageW(g_list, WM_SETFONT, (WPARAM)g_uiFont, FALSE);
        SHFILEINFOW fi{};
        auto il = (HIMAGELIST)SHGetFileInfoW(L"x.txt", FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi,
                                             SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
        ListView_SetImageList(g_list, il, LVSIL_SMALL);
        SetWindowSubclass(g_list, listProc, 1, 0);
        setupColumns();
        updateSortArrows();
        applyTheme();
        layout();
        updateMenu();
        return 0;
    }
    case WM_SIZE:
        layout();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)lp)->ptMinTrackSize = {S(420), S(260)};
        return 0;
    case WM_DPICHANGED: {
        rememberColumns();
        g_dpi = HIWORD(wp);
        makeFonts();
        SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_searchFont, FALSE);
        SendMessageW(g_list, WM_SETFONT, (WPARAM)g_uiFont, FALSE);
        for (int i = 0; i < 4; i++) ListView_SetColumnWidth(g_list, i, S(g_set.colW[i]));
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        InvalidateRect(h, nullptr, TRUE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintSearchBar(dc);
        paintStatus(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, g_dark ? kDarkText : RGB(20, 20, 20));
        SetBkColor((HDC)wp, g_dark ? kDarkBg : RGB(255, 255, 255));
        return (LRESULT)g_editBrush;
    case WM_SETFOCUS:
        SetFocus(g_lastFocus == g_list ? g_list : g_edit);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            HWND f = GetFocus();
            if (f == g_list || f == g_edit) g_lastFocus = f;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == 10 && HIWORD(wp) == EN_CHANGE) { runSearch(false); return 0; }
        switch (LOWORD(wp)) {
        case CM_OPEN: openSelected(); break;
        case CM_OPENFOLDER: openFolders(); break;
        case CM_COPYPATH: copyPaths(); break;
        case CM_EXIT: g_forceExit = true; DestroyWindow(h); break;
        case CM_FOCUSSEARCH: SetFocus(g_edit); SendMessageW(g_edit, EM_SETSEL, 0, -1); break;
        case CM_MATCHCASE: g_set.matchCase = !g_set.matchCase; updateMenu(); runSearch(true); break;
        case CM_MATCHPATH: g_set.matchPath = !g_set.matchPath; updateMenu(); runSearch(true); break;
        case CM_REGEX: g_set.regex = !g_set.regex; updateMenu(); runSearch(true); break;
        case CM_RESCAN: if (!g_scanning) bgPost(BG_RESCAN); break;
        case CM_RUNADMIN: {
            wchar_t exe[MAX_PATH];
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            SHELLEXECUTEINFOW sei{sizeof sei};
            sei.lpVerb = L"runas";
            sei.lpFile = exe;
            sei.lpParameters = L"--restart";
            sei.nShow = SW_SHOWNORMAL;
            sei.hwnd = h;
            if (ShellExecuteExW(&sei)) { g_forceExit = true; DestroyWindow(h); }
            break;
        }
        case CM_HOTKEY: g_set.hotkey = !g_set.hotkey; applyHotkey(); updateMenu(); saveSettings(); break;
        case CM_SYNTAX: MessageBoxW(h, kSyntax, L"Hitta search syntax", MB_OK); break;
        case CM_ABOUT:
            MessageBoxW(h, L"Hitta 1.0.0\nInstant file and folder search.\n\nIndex kept in %LOCALAPPDATA%\\Hitta.", L"About Hitta", MB_OK | MB_ICONINFORMATION);
            break;
        case CM_TRAYSHOW: summon(); break;
        default:
            if (LOWORD(wp) >= CM_DRIVE0 && LOWORD(wp) < CM_DRIVE0 + 26) {
                wchar_t letter = wchar_t(L'A' + LOWORD(wp) - CM_DRIVE0);
                size_t p = g_set.excluded.find(letter);
                if (p == std::wstring::npos) g_set.excluded += letter; else g_set.excluded.erase(p, 1);
                updateMenu();
                saveSettings();
                bgPost(BG_RESCAN);
            }
        }
        return 0;
    case WM_NOTIFY: {
        auto* nh = (NMHDR*)lp;
        if (nh->hwndFrom == g_list) {
            switch (nh->code) {
            case LVN_GETDISPINFOW: fillDispInfo((NMLVDISPINFOW*)lp); return 0;
            case LVN_ODFINDITEMW: return -1;
            case NM_DBLCLK: if (((NMITEMACTIVATE*)lp)->iItem >= 0) openSelected(); return 0;
            case NM_RCLICK: {
                POINT pt;
                GetCursorPos(&pt);
                showContextMenu(pt);
                return 0;
            }
            case LVN_BEGINDRAG:
            case LVN_BEGINRDRAG: beginDrag(); return 0;
            case LVN_COLUMNCLICK: {
                int col = ((NMLISTVIEW*)lp)->iSubItem;
                if (col == g_set.sortCol) g_set.sortDesc = !g_set.sortDesc;
                else { g_set.sortCol = col; g_set.sortDesc = col >= S_SIZE; }
                updateSortArrows();
                runSearch(true);
                return 0;
            }
            }
        }
        break;
    }
    case WM_APP_RESULTS:
        if ((uint64_t)wp == g_ticket.load()) applyResults();
        return 0;
    case WM_APP_INDEX:
        // the index changed under a visible result list: refresh it soon, keep the selection
        if (!g_refreshPending) { g_refreshPending = true; SetTimer(h, T_REFRESH, wp == 1 ? 50 : 400, nullptr); }
        if (wp != 1 && !g_ranksPending) { g_ranksPending = true; SetTimer(h, T_RANKS, 5000, nullptr); }
        return 0;
    case WM_APP_OVERFLOW:
        if (!g_scanning) bgPost(BG_RESCAN);
        return 0;
    case WM_APP_BOOTED:
        runSearch(true);
        SetTimer(h, T_PROGRESS, 250, nullptr);
        return 0;
    case WM_APP_SCANDONE:
        logf("first index: %llu ms", (unsigned long long)g_firstIndexMs);
        runSearch(true);
        return 0;
    case WM_TIMER:
        if (wp == T_PROGRESS) {
            static bool wasScanning = false;
            if (g_scanning || wasScanning) {
                RECT rc;
                GetClientRect(h, &rc);
                rc.top = rc.bottom - statusH();
                InvalidateRect(h, &rc, FALSE);
                // first index: show results as they come in, once a second
                static int tick = 0;
                if (g_scanning && g_rankedGen == 0 && ++tick % 8 == 0 && IsWindowVisible(h)) runSearch(true);
            }
            wasScanning = g_scanning;
        } else if (wp == T_REFRESH) {
            KillTimer(h, T_REFRESH);
            g_refreshPending = false;
            if (IsWindowVisible(h)) runSearch(true);
        } else if (wp == T_RANKS) {
            KillTimer(h, T_RANKS);
            g_ranksPending = false;
            if (!g_scanning) bgPost(BG_RANKS);
        }
        return 0;
    case WM_HOTKEY:
        if (IsWindowVisible(h) && GetForegroundWindow() == h) ShowWindow(h, SW_HIDE);
        else summon();
        return 0;
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) summon();
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, CM_TRAYSHOW, L"Show Hitta");
            AppendMenuW(m, MF_STRING, CM_EXIT, L"Exit");
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(h);
            TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, nullptr);
            DestroyMenu(m);
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (lp && !lstrcmpW((const wchar_t*)lp, L"ImmersiveColorSet")) applyTheme();
        break;
    case WM_UAHDRAWMENU:
        if (g_dark) {
            auto* um = (UAHMENU*)lp;
            MENUBARINFO mbi{sizeof mbi};
            GetMenuBarInfo(h, OBJID_MENU, 0, &mbi);
            RECT rw;
            GetWindowRect(h, &rw);
            OffsetRect(&mbi.rcBar, -rw.left, -rw.top);
            FillRect(um->hdc, &mbi.rcBar, g_bgBrush);
            return 0;
        }
        break;
    case WM_UAHDRAWMENUITEM:
        if (g_dark) {
            auto* di = (UAHDRAWMENUITEM*)lp;
            wchar_t text[128] = L"";
            MENUITEMINFOW mii{sizeof mii};
            mii.fMask = MIIM_STRING;
            mii.dwTypeData = text;
            mii.cch = 127;
            GetMenuItemInfoW(di->um.hmenu, di->umi.iPosition, TRUE, &mii);
            UINT st = di->dis.itemState;
            bool hot = (st & (ODS_HOTLIGHT | ODS_SELECTED)) != 0;
            HBRUSH b = CreateSolidBrush(hot ? kDarkHot : kDarkBar);
            FillRect(di->um.hdc, &di->dis.rcItem, b);
            DeleteObject(b);
            SetBkMode(di->um.hdc, TRANSPARENT);
            SetTextColor(di->um.hdc, (st & (ODS_GRAYED | ODS_DISABLED)) ? kDarkDim : kDarkText);
            DrawTextW(di->um.hdc, text, -1, &di->dis.rcItem,
                      DT_CENTER | DT_SINGLELINE | DT_VCENTER | ((st & ODS_NOACCEL) ? DT_HIDEPREFIX : 0));
            return 0;
        }
        break;
    case WM_NCPAINT:
    case WM_NCACTIVATE: {
        LRESULT r = DefWindowProcW(h, msg, wp, lp);
        drawMenuBottomLine(h);
        return r;
    }
    case WM_INITMENUPOPUP:
        updateMenu();
        break;
    case WM_ENDSESSION:
        if (wp) doSave();  // logging off: the message loop will not get to run its shutdown
        return 0;
    case WM_CLOSE:
        if (g_set.hotkey && !g_forceExit) { ShowWindow(h, SW_HIDE); return 0; }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        rememberColumns();
        saveSettings();
        ShowWindow(h, SW_HIDE);
        setTray(false);
        UnregisterHotKey(h, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int show) {
    g_inst = inst;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring initial;
    bool waitForOld = false, background = false;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--offscreen")) g_offscreen = true;  // test runs: never take focus, never move into view
        else if (!wcscmp(argv[i], L"--restart")) waitForOld = true;  // relaunched elevated: the old instance is exiting
        else if (!wcscmp(argv[i], L"--background")) background = true;  // started at sign-in: wait in the tray
        else initial += (initial.empty() ? L"" : L" ") + std::wstring(argv[i]);  // hitta.exe some words = search for them
    }
    LocalFree(argv);
    wchar_t buf[MAX_PATH * 2];
    if (GetEnvironmentVariableW(L"HITTA_DATA", buf, MAX_PATH * 2)) g_dataDir = buf;
    else {
        PWSTR la = nullptr;
        SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &la);
        g_dataDir = std::wstring(la ? la : L".") + L"\\Hitta";
        CoTaskMemFree(la);
    }
    g_indexFile = g_dataDir + L"\\index.bin";
    if (GetEnvironmentVariableW(L"HITTA_LOG", buf, MAX_PATH * 2)) g_log = _wfsopen(buf, L"a", _SH_DENYNO);

    // one instance: a second launch brings the first forward
    HANDLE single = CreateMutexW(nullptr, TRUE, g_offscreen ? nullptr : L"Local\\HittaSingleInstance");
    if (!g_offscreen && GetLastError() == ERROR_ALREADY_EXISTS && waitForOld) {
        DWORD r = WaitForSingleObject(single, 20000);
        if (r != WAIT_OBJECT_0 && r != WAIT_ABANDONED) return 0;
    } else if (!g_offscreen && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"HittaMain", nullptr);
        if (other) {
            ShowWindow(other, IsIconic(other) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(other);
        }
        return 0;
    }
    OleInitialize(nullptr);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);

    WINDOWPLACEMENT wp{sizeof wp};
    bool havePlace;
    loadSettings(wp, havePlace);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"HittaMain";
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MENU);
    RegisterClassExW(&wc);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (g_offscreen) { x = -6000; y = -6000; }
    UINT sdpi = GetDpiForSystem();
    HWND h = CreateWindowExW(g_offscreen ? WS_EX_TOOLWINDOW : 0, L"HittaMain", L"Hitta", WS_OVERLAPPEDWINDOW, x, y,
                             MulDiv(1000, sdpi, 96), MulDiv(640, sdpi, 96),
                             nullptr, nullptr, inst, nullptr);
    if (!h) return 1;
    if (g_offscreen) {
        UINT d = GetDpiForWindow(h);
        SetWindowPos(h, nullptr, -6000, -6000, MulDiv(1000, d, 96), MulDiv(640, d, 96), SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(h, SW_SHOWNOACTIVATE);
    } else if (background && g_set.hotkey) {
        if (havePlace) wp.showCmd = SW_HIDE, SetWindowPlacement(h, &wp);  // Ctrl+Alt+Space or the tray icon shows it
    } else {
        if (havePlace) {
            wp.showCmd = wp.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : show == SW_SHOWMINNOACTIVE ? show : SW_SHOWNORMAL;
            SetWindowPlacement(h, &wp);
        } else {
            ShowWindow(h, show);
        }
        SetFocus(g_edit);
    }
    UpdateWindow(h);
    if (g_set.hotkey) applyHotkey();
    if (!initial.empty()) SetWindowTextW(g_edit, initial.c_str());

    g_searchThread = std::thread(searchLoop);
    g_bgThread = std::thread(bgLoop);

    HACCEL acc = LoadAcceleratorsW(inst, MAKEINTRESOURCEW(IDR_ACCEL));
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (TranslateAcceleratorW(h, acc, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    // shut down: stop watching, stop scanning, keep what we have
    {
        std::lock_guard a(g_searchMu), b(g_bgMu);
        g_quitting = true;
        if (g_scan) g_scan->cancel = true;
    }
    g_searchCv.notify_all();
    g_bgCv.notify_all();
    g_searchThread.join();
    g_bgThread.join();
    for (auto* w : g_watchers) stopWatcher(w);
    if (g_rankedGen) {  // only once the index is complete enough to be worth keeping
        if (g_idx.ranksStale) doRanks();  // so the next start has its sort order ready
        doSave();
    }
    if (g_log) fclose(g_log);
    OleUninitialize();
    if (single) CloseHandle(single);
    return 0;
}
