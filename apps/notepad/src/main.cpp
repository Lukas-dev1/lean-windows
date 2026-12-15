// Anteckna: a small, fast Notepad. One RichEdit control in plain-text mode (multi-level undo,
// large files) inside a window with a menu and a self-drawn status bar.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <richole.h>
#include <tom.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <memory>
#include <string>
#include "bigview.h"
#include "doc.h"
#include "text.h"
#include "resource.h"

#ifndef ST_PLAINTEXTONLY
#define ST_PLAINTEXTONLY 0x20  // never parse RTF out of a .txt that happens to start with {\rtf
#endif

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "comdlg32")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "uxtheme")

static const wchar_t* kApp = L"Anteckna";
static const wchar_t* kRegKey = L"Software\\Anteckna";
static const GUID kIID_ITextDocument = {0x8CC497C0, 0xA1DF, 0x11CE, {0x80, 0x98, 0x00, 0xAA, 0x00, 0x47, 0xBE, 0x5D}};

// ---------------------------------------------------------------------------------------------
// state

static HINSTANCE g_inst;
static HWND g_wnd, g_edit, g_find;
static HACCEL g_accel;
static ITextDocument* g_doc;
static std::wstring g_path;
static Enc g_enc = Enc::Utf8;
static Eol g_eol = Eol::Crlf;
static bool g_shownModified;
static int g_zoom = 100;
static int g_wheelAcc;
static UINT g_dpi = 96;
static HFONT g_uiFont;
static bool g_dark;

static struct Settings {
    wchar_t face[LF_FACESIZE] = L"Consolas";
    int size10 = 110;  // font size in tenths of a point
    int weight = FW_NORMAL;
    bool italic = false;
    bool wrap = true;
    bool status = true;
    int theme = 0;     // 0 system, 1 light, 2 dark
    RECT margins = {1080, 1440, 1080, 1440};  // page margins in twips
} g_set;

static struct Find {
    std::wstring what, with;
    bool matchCase = false, wholeWord = false, wrap = true, down = true;
} g_fnd;

static HGLOBAL g_devMode, g_devNames;

static std::wstring g_stPos, g_stChars;

// Files from 8 MB up open in the large-file view (memory-mapped, nothing loaded up front).
// Smaller ones use RichEdit, which also gives screen readers full access to the text.
static const LONGLONG kBigFile = 8LL << 20;
static const int kViewId = 2, kIndexTimer = 7;
static HWND g_view;
static std::unique_ptr<Doc> g_big;  // the document while the large-file view is in use
static bool g_eolChanged;           // the user picked a line ending: convert every break on save

static HWND editor() { return g_big ? g_view : g_edit; }

// The shell's recent list is slow to update (~100 ms); timers run after painting, so do it then.
static const int kRecentTimer = 8;
static std::wstring g_recent;
static void addRecent(const std::wstring& path) {
    g_recent = path;
    SetTimer(g_wnd, kRecentTimer, 1, nullptr);
}

static int S(int px) { return MulDiv(px, static_cast<int>(g_dpi), 96); }
static int statusHeight() { return g_set.status ? S(26) : 0; }

// ---------------------------------------------------------------------------------------------
// registry settings

static void loadSettings() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    auto dw = [&](const wchar_t* name, int& out) {
        DWORD v, cb = sizeof v, type;
        if (RegQueryValueExW(k, name, nullptr, &type, reinterpret_cast<BYTE*>(&v), &cb) == ERROR_SUCCESS && type == REG_DWORD)
            out = static_cast<int>(v);
    };
    auto flag = [&](const wchar_t* name, bool& out) { int v = out; dw(name, v); out = v != 0; };
    wchar_t face[LF_FACESIZE];
    DWORD cb = sizeof face, type;
    if (RegQueryValueExW(k, L"FontFace", nullptr, &type, reinterpret_cast<BYTE*>(face), &cb) == ERROR_SUCCESS && type == REG_SZ) {
        face[LF_FACESIZE - 1] = 0;
        wcscpy_s(g_set.face, face);
    }
    dw(L"FontSize", g_set.size10);
    if (g_set.size10 < 10 || g_set.size10 > 4000) g_set.size10 = 110;
    dw(L"FontWeight", g_set.weight);
    flag(L"FontItalic", g_set.italic);
    flag(L"WordWrap", g_set.wrap);
    flag(L"StatusBar", g_set.status);
    dw(L"Theme", g_set.theme);
    if (g_set.theme < 0 || g_set.theme > 2) g_set.theme = 0;
    dw(L"MarginLeft", reinterpret_cast<int&>(g_set.margins.left));
    dw(L"MarginTop", reinterpret_cast<int&>(g_set.margins.top));
    dw(L"MarginRight", reinterpret_cast<int&>(g_set.margins.right));
    dw(L"MarginBottom", reinterpret_cast<int&>(g_set.margins.bottom));
    RegCloseKey(k);
}

static void saveSettings() {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    auto dw = [&](const wchar_t* name, long v) {
        DWORD d = static_cast<DWORD>(v);
        RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<BYTE*>(&d), sizeof d);
    };
    RegSetValueExW(k, L"FontFace", 0, REG_SZ, reinterpret_cast<const BYTE*>(g_set.face),
                   static_cast<DWORD>((wcslen(g_set.face) + 1) * sizeof(wchar_t)));
    dw(L"FontSize", g_set.size10);
    dw(L"FontWeight", g_set.weight);
    dw(L"FontItalic", g_set.italic);
    dw(L"WordWrap", g_set.wrap);
    dw(L"StatusBar", g_set.status);
    dw(L"Theme", g_set.theme);
    dw(L"MarginLeft", g_set.margins.left);
    dw(L"MarginTop", g_set.margins.top);
    dw(L"MarginRight", g_set.margins.right);
    dw(L"MarginBottom", g_set.margins.bottom);
    WINDOWPLACEMENT wp{sizeof wp};
    if (GetWindowPlacement(g_wnd, &wp))
        RegSetValueExW(k, L"Window", 0, REG_BINARY, reinterpret_cast<BYTE*>(&wp), sizeof wp);
    RegCloseKey(k);
}

static bool loadPlacement(WINDOWPLACEMENT& wp) {
    DWORD cb = sizeof wp, type;
    return RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"Window", RRF_RT_REG_BINARY, &type, &wp, &cb) == ERROR_SUCCESS &&
           cb == sizeof wp && wp.length == sizeof wp;
}

// ---------------------------------------------------------------------------------------------
// editor helpers

static std::wstring getText() {
    GETTEXTLENGTHEX gl{GTL_NUMCHARS | GTL_PRECISE, 1200};
    LRESULT n = SendMessageW(g_edit, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gl), 0);
    std::wstring s(static_cast<size_t>(n) + 1, L'\0');
    GETTEXTEX gt{static_cast<DWORD>((n + 1) * sizeof(wchar_t)), GT_DEFAULT, 1200, nullptr, nullptr};
    LRESULT got = SendMessageW(g_edit, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&gt), reinterpret_cast<LPARAM>(s.data()));
    s.resize(static_cast<size_t>(got));
    return s;
}

static long textLength() {
    GETTEXTLENGTHEX gl{GTL_NUMCHARS | GTL_PRECISE, 1200};
    return static_cast<long>(SendMessageW(g_edit, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gl), 0));
}

static std::wstring textRange(long a, long b) {
    std::wstring s(static_cast<size_t>(b - a) + 1, L'\0');
    TEXTRANGEW tr{{a, b}, s.data()};
    s.resize(static_cast<size_t>(SendMessageW(g_edit, EM_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&tr))));
    return s;
}

// keepUndo: the change is one undoable step replacing the selection; otherwise the whole
// document is replaced and the undo history cleared
static void putText(const std::wstring& s, bool keepUndo) {
    SETTEXTEX st{static_cast<DWORD>(ST_UNICODE | ST_PLAINTEXTONLY | (keepUndo ? ST_KEEPUNDO | ST_SELECTION : ST_DEFAULT)), 1200};
    SendMessageW(g_edit, EM_SETTEXTEX, reinterpret_cast<WPARAM>(&st), reinterpret_cast<LPARAM>(s.c_str()));
}

static CHARRANGE selection() {
    CHARRANGE cr;
    SendMessageW(g_edit, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    return cr;
}

static void select(long a, long b) {
    CHARRANGE cr{a, b};
    SendMessageW(g_edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    SendMessageW(g_edit, EM_SCROLLCARET, 0, 0);
}

static bool isModified() { return g_big ? g_big->modified() : SendMessageW(g_edit, EM_GETMODIFY, 0, 0) != 0; }

static void pushLook() {
    ViewLook look;
    look.face = g_set.face;
    look.size10 = g_set.size10;
    look.weight = g_set.weight;
    look.italic = g_set.italic;
    look.zoom = g_zoom;
    look.wrap = g_set.wrap;
    look.dark = g_dark;
    bigview::setLook(look, g_dpi);
}

static std::wstring number(Pos n) {
    std::wstring raw = std::to_wstring(n);
    wchar_t out[64];
    NUMBERFMTW fmt{0, 0, 3, const_cast<wchar_t*>(L"."), const_cast<wchar_t*>(L"\x00A0"), 0};
    wchar_t sep[8] = L" ";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, sep, 8);
    fmt.lpThousandSep = sep;
    return GetNumberFormatEx(LOCALE_NAME_USER_DEFAULT, 0, raw.c_str(), &fmt, out, 64) ? out : raw;
}

// progress of a long operation in the status bar; Esc cancels
static bool showProgress(const wchar_t* what, double f) {
    static int last = -1;
    int pct = static_cast<int>(f * 100);
    if (pct != last) {
        last = pct;
        g_stChars = std::wstring(what) + L" " + std::to_wstring(pct) + L"%  (Esc to cancel)";
        RECT rc;
        GetClientRect(g_wnd, &rc);
        rc.top = rc.bottom - (g_set.status ? MulDiv(26, static_cast<int>(g_dpi), 96) : 0);
        RedrawWindow(g_wnd, &rc, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }
    MSG m;
    if (PeekMessageW(&m, nullptr, WM_KEYDOWN, WM_KEYDOWN, PM_NOREMOVE) && m.wParam == VK_ESCAPE) {
        PeekMessageW(&m, nullptr, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE);
        last = -1;
        return false;
    }
    if (f >= 1.0) last = -1;
    return true;
}

// Font and colour are view settings, not document edits: keep them out of undo and the dirty flag.
template <class F> static void outsideUndo(F f) {
    bool mod = isModified();
    if (g_doc) g_doc->Undo(tomSuspend, nullptr);
    f();
    if (g_doc) g_doc->Undo(tomResume, nullptr);
    SendMessageW(g_edit, EM_SETMODIFY, mod, 0);
}

static void applyCharFormat(bool forPrint = false) {
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof cf;
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_WEIGHT | CFM_BOLD | CFM_ITALIC | CFM_COLOR;
    wcscpy_s(cf.szFaceName, g_set.face);
    cf.yHeight = g_set.size10 * 2;
    cf.wWeight = static_cast<WORD>(g_set.weight);
    // no CFM_CHARSET: DEFAULT_CHARSET makes RichEdit font-bind every character, 20x slower loads
    cf.dwEffects = (g_set.weight >= FW_SEMIBOLD ? CFE_BOLD : 0) | (g_set.italic ? CFE_ITALIC : 0);
    if (g_dark && !forPrint) cf.crTextColor = RGB(230, 230, 230);
    else cf.dwEffects |= CFE_AUTOCOLOR;
    // tabs are 8 characters wide, as in Notepad: measure the font at 1440 dpi to get twips
    HDC dc = GetDC(nullptr);
    HFONT f = CreateFontW(-g_set.size10 * 2, 0, 0, 0, g_set.weight, g_set.italic, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, g_set.face);
    HGDIOBJ old = SelectObject(dc, f);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    DeleteObject(f);
    ReleaseDC(nullptr, dc);
    float tabPts = 8.0f * static_cast<float>(tm.tmAveCharWidth) / 20.0f;
    outsideUndo([&] {
        SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
        SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
        if (g_doc) g_doc->SetDefaultTabStop(tabPts);
    });
    if (!forPrint) pushLook();
}

static std::wstring displayName() {
    if (g_path.empty()) return L"Untitled";
    size_t slash = g_path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? g_path : g_path.substr(slash + 1);
}

static void updateTitle() {
    g_shownModified = isModified();
    std::wstring t = (g_shownModified ? L"*" : L"") + displayName() + L" - " + kApp;
    SetWindowTextW(g_wnd, t.c_str());
}

static RECT statusRect() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    rc.top = rc.bottom - statusHeight();
    return rc;
}

static void updateStatus() {
    if (!g_set.status || !g_doc) return;
    if (g_big) {
        Pos c = bigview::caret(), an = bigview::anchor(), ls = g_big->lineStart(c);
        Pos line = g_big->lineOf(c), col = static_cast<Pos>(g_big->text(ls, c).size()) + 1;
        g_stPos = (line >= 0 ? L"Ln " + number(line + 1) : std::wstring(L"Ln \x2026")) + L", Col " + number(col);
        Pos a = std::min(c, an), b = std::max(c, an);
        if (!g_big->linesReady()) SetTimer(g_wnd, kIndexTimer, 250, nullptr);  // refresh until counted
        if (!g_big->linesReady())
            g_stChars = L"Counting lines\x2026 " + std::to_wstring(static_cast<int>(g_big->linesProgress() * 100)) + L"%";
        else if (b > a)
            g_stChars = b - a <= (4 << 20) ? number(static_cast<Pos>(g_big->text(a, b).size())) + L" characters selected"
                                           : number(b - a) + (g_big->wide() ? L" characters selected" : L" bytes selected");
        else {
            Pos lines = g_big->lineOf(g_big->length()) + 1;
            g_stChars = number(lines) + (lines == 1 ? L" line" : L" lines");
        }
        RECT rc = statusRect();
        InvalidateRect(g_wnd, &rc, FALSE);
        return;
    }
    long cp = 0, para = 1, col = 1;
    ITextSelection* sel = nullptr;
    if (SUCCEEDED(g_doc->GetSelection(&sel)) && sel) {
        long st, en, fl;
        sel->GetStart(&st);
        sel->GetEnd(&en);
        sel->GetFlags(&fl);
        cp = (fl & tomSelStartActive) ? st : en;
        sel->Release();
    }
    ITextRange* r = nullptr;
    if (SUCCEEDED(g_doc->Range(cp, cp, &r)) && r) {
        long ps = cp;
        r->GetIndex(tomParagraph, &para);
        r->StartOf(tomParagraph, 0, nullptr);
        r->GetStart(&ps);
        col = cp - ps + 1;
        r->Release();
    }
    g_stPos = L"Ln " + std::to_wstring(para) + L", Col " + std::to_wstring(col);
    CHARRANGE cr = selection();
    long total = textLength();
    if (cr.cpMax > cr.cpMin)
        g_stChars = std::to_wstring(cr.cpMax - cr.cpMin) + L" of " + std::to_wstring(total) + L" characters";
    else
        g_stChars = std::to_wstring(total) + (total == 1 ? L" character" : L" characters");
    RECT rc = statusRect();
    InvalidateRect(g_wnd, &rc, FALSE);
}

static void setZoom(int z) {
    g_zoom = z < 10 ? 10 : z > 500 ? 500 : z;
    if (g_zoom == 100) SendMessageW(g_edit, EM_SETZOOM, 0, 0);
    else SendMessageW(g_edit, EM_SETZOOM, g_zoom, 100);
    pushLook();
    updateStatus();
}

static void applyWrap() {
    SendMessageW(g_edit, EM_SETTARGETDEVICE, 0, g_set.wrap ? 0 : 1);
    pushLook();
}

static void layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    MoveWindow(g_edit, 0, 0, rc.right, rc.bottom - statusHeight(), TRUE);
    MoveWindow(g_view, 0, 0, rc.right, rc.bottom - statusHeight(), TRUE);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

static void makeUiFont() {
    if (g_uiFont) DeleteObject(g_uiFont);
    NONCLIENTMETRICSW ncm{sizeof ncm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, g_dpi);
    g_uiFont = CreateFontIndirectW(&ncm.lfStatusFont);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6)));
}

// ---------------------------------------------------------------------------------------------
// dark mode: undocumented uxtheme ordinals, the same ones Explorer and Notepad use

#define WM_UAHDRAWMENU 0x0091
#define WM_UAHDRAWMENUITEM 0x0092
struct UAHMENU { HMENU hmenu; HDC hdc; DWORD dwFlags; };
union UAHMENUITEMMETRICS { struct { DWORD cx, cy; } rgsizeBar[2]; struct { DWORD cx, cy; } rgsizePopup[4]; };
struct UAHMENUPOPUPMETRICS { DWORD rgcx[4]; DWORD fUpdateMaxWidths : 2; };
struct UAHMENUITEM { int iPosition; UAHMENUITEMMETRICS umim; UAHMENUPOPUPMETRICS umpm; };
struct UAHDRAWMENUITEM { DRAWITEMSTRUCT dis; UAHMENU um; UAHMENUITEM umi; };

static const COLORREF kDarkBg = RGB(32, 32, 32), kDarkBar = RGB(43, 43, 43), kDarkHot = RGB(65, 65, 65),
                      kDarkText = RGB(230, 230, 230), kDarkDim = RGB(160, 160, 160);

static bool systemDark() {
    DWORD v = 1, cb = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &cb);
    return v == 0;
}

static void applyTheme() {
    g_dark = g_set.theme == 2 || (g_set.theme == 0 && systemDark());
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (ux) {
        using SetMode = int(WINAPI*)(int);
        using AllowWnd = BOOL(WINAPI*)(HWND, BOOL);
        using Flush = void(WINAPI*)();
        auto setMode = reinterpret_cast<SetMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
        auto allow = reinterpret_cast<AllowWnd>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
        auto flush = reinterpret_cast<Flush>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
        if (setMode) setMode(g_set.theme == 2 ? 2 : g_set.theme == 1 ? 3 : 1);
        if (allow) allow(g_wnd, g_dark);
        if (flush) flush();
    }
    BOOL dark = g_dark;
    DwmSetWindowAttribute(g_wnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    SetWindowTheme(g_edit, g_dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    if (g_dark) SendMessageW(g_edit, EM_SETBKGNDCOLOR, 0, kDarkBg);
    else SendMessageW(g_edit, EM_SETBKGNDCOLOR, 1, 0);
    applyCharFormat();
    // the caption only repaints on activation changes
    SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    DrawMenuBar(g_wnd);
    InvalidateRect(g_wnd, nullptr, TRUE);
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
// status bar

static void paintStatus(HDC target) {
    RECT rc = statusRect();
    if (rc.bottom <= rc.top) return;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, w, h);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    COLORREF bg = g_dark ? kDarkBar : RGB(243, 243, 243), fg = g_dark ? kDarkText : RGB(30, 30, 30),
             line = g_dark ? RGB(60, 60, 60) : RGB(222, 222, 222);
    RECT r = {0, 0, w, h};
    HBRUSH b = CreateSolidBrush(bg);
    FillRect(dc, &r, b);
    DeleteObject(b);
    HBRUSH lb = CreateSolidBrush(line);
    RECT top = {0, 0, w, 1};
    FillRect(dc, &top, lb);
    HGDIOBJ oldFont = SelectObject(dc, g_uiFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    wchar_t zoom[16];
    swprintf_s(zoom, L"%d%%", g_zoom);
    // right-aligned columns: zoom, line ending, encoding; left: position and character count
    struct Col { const wchar_t* text; int width; } right[] = {{zoom, S(70)}, {eolName(g_eol), S(130)}, {encName(g_enc), S(130)}};
    int x = w;
    for (int i = 2; i >= 0; i--) {
        x -= right[i].width;
        RECT cell = {x + S(12), 1, x + right[i].width, h};
        DrawTextW(dc, right[i].text, -1, &cell, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        RECT sep = {x, S(6), x + 1, h - S(5)};
        FillRect(dc, &sep, lb);
    }
    RECT pos = {S(12), 1, S(150), h};
    DrawTextW(dc, g_stPos.c_str(), -1, &pos, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    RECT sep = {S(150), S(6), S(150) + 1, h - S(5)};
    FillRect(dc, &sep, lb);
    RECT chars = {S(162), 1, x, h};
    DrawTextW(dc, g_stChars.c_str(), -1, &chars, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    DeleteObject(lb);
    BitBlt(target, rc.left, rc.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// ---------------------------------------------------------------------------------------------
// files

static std::wstring systemMessage(DWORD err) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   err, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring s = buf ? buf : L"Unknown error.";
    LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
    return s;
}

static void errorBox(const std::wstring& msg) { MessageBoxW(g_wnd, msg.c_str(), kApp, MB_OK | MB_ICONERROR); }

static void leaveBig() {
    if (!g_big) return;
    KillTimer(g_wnd, kIndexTimer);
    bigview::setDoc(nullptr);
    ShowWindow(g_view, SW_HIDE);
    ShowWindow(g_edit, SW_SHOW);
    g_big.reset();
    if (GetFocus() == g_view || !GetFocus()) SetFocus(g_edit);
}

static const wchar_t* eolText(Eol e) { return e == Eol::Crlf ? L"\r\n" : e == Eol::Lf ? L"\n" : L"\r"; }

static bool openBig(const std::wstring& path) {
    auto d = std::make_unique<Doc>();
    std::wstring err;
    if (!d->open(path, err)) {
        errorBox(path + L"\n\n" + err);
        return false;
    }
    leaveBig();
    putText(L"", false);  // free whatever RichEdit held
    g_big = std::move(d);
    g_path = path;
    g_enc = g_big->encoding();
    g_eol = g_big->eol();
    g_eolChanged = false;
    bigview::setEol(eolText(g_eol));
    bigview::setDoc(g_big.get());
    ShowWindow(g_view, SW_SHOW);
    ShowWindow(g_edit, SW_HIDE);
    SetFocus(g_view);
    updateTitle();
    updateStatus();
    addRecent(path);
    return true;
}

static bool openFile(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) &&
        (static_cast<LONGLONG>(fa.nFileSizeHigh) << 32 | fa.nFileSizeLow) >= kBigFile)
        return openBig(path);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        errorBox(path + L"\n\n" + systemMessage(GetLastError()));
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    if (size.QuadPart >= kBigFile) {  // it grew since we looked
        CloseHandle(f);
        return openBig(path);
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    size_t at = 0;
    while (at < bytes.size() && ReadFile(f, bytes.data() + at, static_cast<DWORD>(bytes.size() - at), &got, nullptr) && got)
        at += got;
    CloseHandle(f);
    bytes.resize(at);

    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    leaveBig();
    Decoded d = decodeFile(bytes);
    bytes.clear();
    bytes.shrink_to_fit();
    SendMessageW(g_edit, WM_SETREDRAW, FALSE, 0);
    putText(d.text, false);
    applyCharFormat();
    select(0, 0);
    SendMessageW(g_edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_edit, nullptr, TRUE);
    SendMessageW(g_edit, EM_SETMODIFY, FALSE, 0);
    SetCursor(old);
    g_path = path;
    g_enc = d.enc;
    g_eol = d.eol;
    updateTitle();
    updateStatus();
    addRecent(path);
    if (d.hadNul)
        MessageBoxW(g_wnd, L"This file contains NUL characters. They are shown as spaces and will be saved as spaces.",
                    kApp, MB_OK | MB_ICONWARNING);
    return true;
}

static const wchar_t* kLossyAnsi =
    L"This file contains characters that ANSI cannot store. They will be replaced with question "
    L"marks if you save it as ANSI.\n\nTo keep them, click Cancel and choose a Unicode encoding "
    L"(Format > Encoding, or Save As).";

static void savedAs(const std::wstring& path, Enc enc, Eol eol) {
    g_path = path;
    g_enc = enc;
    g_eol = eol;
    if (g_big) {
        g_big->setSaved();
        bigview::setEol(eolText(eol));
    } else SendMessageW(g_edit, EM_SETMODIFY, FALSE, 0);
    updateTitle();
    updateStatus();
    addRecent(path);
}

// Streams the large document to a temp file and swaps it in. If that replaces the very file we
// map, ReplaceFile moves the old one aside; we keep reading it (undo still works) and it is
// deleted when the document closes.
static bool saveBig(const std::wstring& path, Enc enc, Eol eol) {
    std::wstring tmp = path + L".anteckna-tmp", err;
    bool lossy = false, normalize = g_eolChanged || eol != g_big->eol();
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok = g_big->save(tmp, enc, eol, normalize, lossy, err, [](double f) { return showProgress(L"Saving\x2026", f); });
    SetCursor(old);
    updateStatus();
    if (!ok) {
        if (!err.empty()) errorBox(L"Could not save " + path + L"\n\n" + err);
        return false;
    }
    if (lossy && MessageBoxW(g_wnd, kLossyAnsi, kApp, MB_OKCANCEL | MB_ICONWARNING) != IDOK) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    DWORD e = 0;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) e = GetLastError();
    } else if (g_big->mapsFile(path)) {
        std::wstring backup = path + L".anteckna-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(GetTickCount64()) + L".old";
        if (ReplaceFileW(path.c_str(), tmp.c_str(), backup.c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
            g_big->adoptBackup(backup);
        else e = GetLastError();
    } else if (!ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
        e = GetLastError();
    if (e) {
        DeleteFileW(tmp.c_str());
        errorBox(L"Could not save " + path + L"\n\n" + systemMessage(e));
        return false;
    }
    savedAs(path, enc, eol);
    return true;
}

static bool saveTo(const std::wstring& path, Enc enc, Eol eol) {
    if (g_big) return saveBig(path, enc, eol);
    bool lossy = false;
    std::string bytes = encodeFile(toEditorForm(getText()), enc, eol, &lossy);
    if (lossy && MessageBoxW(g_wnd, kLossyAnsi, kApp, MB_OKCANCEL | MB_ICONWARNING) != IDOK) return false;

    // write next to the target and swap it in, so a failed save never truncates the original
    std::wstring tmp = path + L".anteckna-tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD err = 0;
    if (f == INVALID_HANDLE_VALUE) err = GetLastError();
    else {
        size_t at = 0;
        DWORD put = 0;
        while (at < bytes.size()) {
            DWORD chunk = static_cast<DWORD>(bytes.size() - at > (1u << 30) ? (1u << 30) : bytes.size() - at);
            if (!WriteFile(f, bytes.data() + at, chunk, &put, nullptr)) { err = GetLastError(); break; }
            at += put;
        }
        if (!err && !FlushFileBuffers(f)) err = GetLastError();
        CloseHandle(f);
        if (!err && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            // ReplaceFile keeps the original's attributes, ACL and creation time
            if (!ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
                err = GetLastError();
        } else if (!err && !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            err = GetLastError();
        if (err) DeleteFileW(tmp.c_str());
    }
    if (err) {
        errorBox(L"Could not save " + path + L"\n\n" + systemMessage(err));
        return false;
    }
    savedAs(path, enc, eol);
    return true;
}

static const COMDLG_FILTERSPEC kTypes[] = {{L"Text Documents (*.txt)", L"*.txt"}, {L"All Files (*.*)", L"*.*"}};

static void setDialogFolder(IFileDialog* d) {
    if (g_path.empty()) return;
    size_t slash = g_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    IShellItem* folder = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(g_path.substr(0, slash).c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
        d->SetFolder(folder);
        folder->Release();
    }
}

static std::wstring dialogResult(IFileDialog* d) {
    std::wstring out;
    IShellItem* item = nullptr;
    if (SUCCEEDED(d->GetResult(&item))) {
        wchar_t* p = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            out = p;
            CoTaskMemFree(p);
        }
        item->Release();
    }
    return out;
}

static bool saveAs() {
    IFileSaveDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    d->SetTitle(L"Save As");
    d->SetFileTypes(2, kTypes);
    d->SetDefaultExtension(L"txt");
    d->SetFileName(g_path.empty() ? L"*.txt" : displayName().c_str());
    setDialogFolder(d);
    IFileDialogCustomize* c = nullptr;
    enum { kEncGroup = 1, kEnc, kEolGroup, kEol };
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&c)))) {
        c->StartVisualGroup(kEncGroup, L"Encoding:");
        c->AddComboBox(kEnc);
        for (int i = 0; i < 5; i++) c->AddControlItem(kEnc, i, encName(static_cast<Enc>(i)));
        c->SetSelectedControlItem(kEnc, static_cast<DWORD>(g_enc));
        c->EndVisualGroup();
        c->StartVisualGroup(kEolGroup, L"Line ending:");
        c->AddComboBox(kEol);
        for (int i = 0; i < 3; i++) c->AddControlItem(kEol, i, eolName(static_cast<Eol>(i)));
        c->SetSelectedControlItem(kEol, static_cast<DWORD>(g_eol));
        c->EndVisualGroup();
    }
    bool ok = false;
    if (d->Show(g_wnd) == S_OK) {
        std::wstring path = dialogResult(d);
        DWORD enc = static_cast<DWORD>(g_enc), eol = static_cast<DWORD>(g_eol);
        if (c) {
            c->GetSelectedControlItem(kEnc, &enc);
            c->GetSelectedControlItem(kEol, &eol);
        }
        if (!path.empty()) ok = saveTo(path, static_cast<Enc>(enc), static_cast<Eol>(eol));
    }
    if (c) c->Release();
    d->Release();
    return ok;
}

static bool save() { return g_path.empty() ? saveAs() : saveTo(g_path, g_enc, g_eol); }

// true when it is fine to throw the current text away
static bool confirmDiscard() {
    if (!isModified()) return true;
    std::wstring q = L"Do you want to save changes to " + displayName() + L"?";
    TASKDIALOG_BUTTON buttons[] = {{IDYES, L"&Save"}, {IDNO, L"Do&n't save"}, {IDCANCEL, L"Cancel"}};
    TASKDIALOGCONFIG tc{sizeof tc};
    tc.hwndParent = g_wnd;
    tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.pszWindowTitle = kApp;
    tc.pszMainInstruction = q.c_str();
    tc.pButtons = buttons;
    tc.cButtons = 3;
    tc.nDefaultButton = IDYES;
    int pick = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&tc, &pick, nullptr, nullptr))) return false;
    if (pick == IDYES) return save();
    return pick == IDNO;
}

static void newDocument() {
    leaveBig();
    putText(L"", false);
    applyCharFormat();
    SendMessageW(g_edit, EM_SETMODIFY, FALSE, 0);
    g_path.clear();
    g_enc = Enc::Utf8;
    g_eol = Eol::Crlf;
    updateTitle();
    updateStatus();
}

static void openDialog() {
    if (!confirmDiscard()) return;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    d->SetTitle(L"Open");
    d->SetFileTypes(2, kTypes);
    setDialogFolder(d);
    if (d->Show(g_wnd) == S_OK) {
        std::wstring path = dialogResult(d);
        if (!path.empty()) openFile(path);
    }
    d->Release();
}

// ---------------------------------------------------------------------------------------------
// find and replace

static void cannotFind() {
    std::wstring m = L"Cannot find \"" + g_fnd.what + L"\"";
    MessageBoxW(g_find && IsWindowVisible(g_find) ? g_find : g_wnd, m.c_str(), kApp, MB_OK | MB_ICONINFORMATION);
}

static DWORD findFlags(bool down) {
    return (down ? FR_DOWN : 0) | (g_fnd.matchCase ? FR_MATCHCASE : 0) | (g_fnd.wholeWord ? FR_WHOLEWORD : 0);
}

static FindOpts findOpts() {
    FindOpts o;
    o.needle = g_fnd.what;
    o.matchCase = g_fnd.matchCase;
    o.wholeWord = g_fnd.wholeWord;
    return o;
}

static bool findNextBig(bool down, bool quiet) {
    Pos c = bigview::caret(), an = bigview::anchor(), selA = std::min(c, an), selB = std::max(c, an), len = g_big->length(), a, b;
    FindOpts o = findOpts();
    auto progress = [](double f) { return showProgress(L"Searching\x2026", f); };
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool found = down ? g_big->find(o, selB, len, false, a, b, progress) : g_big->find(o, 0, selA, true, a, b, progress);
    if (!found && g_fnd.wrap) found = g_big->find(o, 0, len, !down, a, b, progress);
    SetCursor(old);
    updateStatus();
    if (!found) {
        if (!quiet) cannotFind();
        return false;
    }
    bigview::select(a, b);
    return true;
}

static bool findNext(bool down, bool quiet = false) {
    if (g_fnd.what.empty()) return false;
    if (g_big) return findNextBig(down, quiet);
    CHARRANGE sel = selection();
    FINDTEXTEXW ft{};
    ft.lpstrText = g_fnd.what.c_str();
    ft.chrg = down ? CHARRANGE{sel.cpMax, -1} : CHARRANGE{sel.cpMin, 0};
    LRESULT at = SendMessageW(g_edit, EM_FINDTEXTEXW, findFlags(down), reinterpret_cast<LPARAM>(&ft));
    if (at < 0 && g_fnd.wrap) {
        ft.chrg = down ? CHARRANGE{0, -1} : CHARRANGE{textLength(), 0};
        at = SendMessageW(g_edit, EM_FINDTEXTEXW, findFlags(down), reinterpret_cast<LPARAM>(&ft));
    }
    if (at < 0) {
        if (!quiet) cannotFind();
        return false;
    }
    select(ft.chrgText.cpMin, ft.chrgText.cpMax);
    return true;
}

static bool sameText(const std::wstring& a, const std::wstring& b) {
    if (g_fnd.matchCase) return a == b;
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

static void replaceOne() {
    if (g_fnd.what.empty()) return;
    if (g_big) {
        Pos a = std::min(bigview::caret(), bigview::anchor()), b = std::max(bigview::caret(), bigview::anchor());
        if (b > a && b - a < (1 << 20) && sameText(g_big->text(a, b), g_fnd.what)) bigview::replaceSelection(g_fnd.with);
        findNext(g_fnd.down);
        return;
    }
    CHARRANGE sel = selection();
    if (sel.cpMax > sel.cpMin && sameText(textRange(sel.cpMin, sel.cpMax), g_fnd.what))
        SendMessageW(g_edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(g_fnd.with.c_str()));
    findNext(g_fnd.down);
}

static bool isWordChar(wchar_t c) { return c == L'_' || IsCharAlphaNumericW(c); }

static void replaceAll() {
    if (g_fnd.what.empty()) return;
    if (g_big) {
        HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
        Pos n = g_big->replaceAll(findOpts(), g_fnd.with, [](double f) { return showProgress(L"Replacing\x2026", f); });
        SetCursor(old);
        if (n == 0) cannotFind();
        if (n > 0) {
            bigview::refresh();
            updateTitle();
        }
        updateStatus();
        return;
    }
    std::wstring text = getText(), hay = text, needle = g_fnd.what;
    if (!g_fnd.matchCase) {
        CharLowerBuffW(hay.data(), static_cast<DWORD>(hay.size()));
        CharLowerBuffW(needle.data(), static_cast<DWORD>(needle.size()));
    }
    std::wstring out;
    size_t from = 0, count = 0;
    for (size_t at = hay.find(needle); at != std::wstring::npos; at = hay.find(needle, at)) {
        size_t end = at + needle.size();
        if (g_fnd.wholeWord && ((at > 0 && isWordChar(hay[at - 1])) || (end < hay.size() && isWordChar(hay[end])))) {
            at++;
            continue;
        }
        out.append(text, from, at - from);
        out += g_fnd.with;
        from = at = end;
        count++;
    }
    if (!count) {
        cannotFind();
        return;
    }
    out.append(text, from, std::wstring::npos);
    long caret = selection().cpMin;
    SendMessageW(g_edit, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
    putText(out, true);  // one undo step
    select(caret < static_cast<long>(out.size()) ? caret : static_cast<long>(out.size()),
           caret < static_cast<long>(out.size()) ? caret : static_cast<long>(out.size()));
    SendMessageW(g_edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_edit, nullptr, TRUE);
}

static std::wstring dlgText(HWND d, int id) {
    HWND c = GetDlgItem(d, id);
    std::wstring s(static_cast<size_t>(GetWindowTextLengthW(c)) + 1, L'\0');
    s.resize(static_cast<size_t>(GetWindowTextW(c, s.data(), static_cast<int>(s.size()))));
    return s;
}

static void readFindDialog(HWND d) {
    g_fnd.what = dlgText(d, IDC_FINDWHAT);
    g_fnd.with = dlgText(d, IDC_REPLACEWITH);
    g_fnd.matchCase = IsDlgButtonChecked(d, IDC_MATCHCASE) == BST_CHECKED;
    g_fnd.wholeWord = IsDlgButtonChecked(d, IDC_WHOLEWORD) == BST_CHECKED;
    g_fnd.wrap = IsDlgButtonChecked(d, IDC_WRAP) == BST_CHECKED;
    g_fnd.down = IsDlgButtonChecked(d, IDC_DOWN) == BST_CHECKED;
}

static INT_PTR CALLBACK findProc(HWND d, UINT msg, WPARAM wp, LPARAM) {
    switch (msg) {
    case WM_INITDIALOG:
        CheckDlgButton(d, IDC_MATCHCASE, g_fnd.matchCase);
        CheckDlgButton(d, IDC_WHOLEWORD, g_fnd.wholeWord);
        CheckDlgButton(d, IDC_WRAP, g_fnd.wrap);
        CheckRadioButton(d, IDC_UP, IDC_DOWN, g_fnd.down ? IDC_DOWN : IDC_UP);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_FINDWHAT:
            if (HIWORD(wp) == EN_CHANGE) {
                BOOL any = GetWindowTextLengthW(GetDlgItem(d, IDC_FINDWHAT)) > 0;
                for (int id : {IDC_FINDNEXT, IDC_REPLACE, IDC_REPLACEALL}) EnableWindow(GetDlgItem(d, id), any);
            }
            return TRUE;
        case IDC_FINDNEXT: readFindDialog(d); findNext(g_fnd.down); return TRUE;
        case IDC_REPLACE: readFindDialog(d); replaceOne(); return TRUE;
        case IDC_REPLACEALL: readFindDialog(d); replaceAll(); return TRUE;
        case IDCANCEL: readFindDialog(d); ShowWindow(d, SW_HIDE); SetFocus(editor()); return TRUE;
        }
        break;
    case WM_CLOSE:
        SendMessageW(d, WM_COMMAND, IDCANCEL, 0);
        return TRUE;
    }
    return FALSE;
}

static void showFind(bool replace) {
    // controls under the Replace row move up by one row in Find mode, and the dialog shrinks with them
    static const int below[] = {IDC_MATCHCASE, IDC_WHOLEWORD, IDC_WRAP, IDC_DIRGROUP, IDC_UP, IDC_DOWN};
    static RECT home[6], cancelHome;
    static SIZE full;
    static int row;
    auto clientRect = [](int id) {
        RECT r;
        GetWindowRect(GetDlgItem(g_find, id), &r);
        MapWindowPoints(nullptr, g_find, reinterpret_cast<POINT*>(&r), 2);
        return r;
    };
    if (!g_find) {
        g_find = CreateDialogW(g_inst, MAKEINTRESOURCEW(IDD_FIND), g_wnd, findProc);
        for (int i = 0; i < 6; i++) home[i] = clientRect(below[i]);
        cancelHome = clientRect(IDCANCEL);
        row = clientRect(IDC_REPLACEWITH).top - clientRect(IDC_FINDWHAT).top;
        RECT rw, rf;
        GetWindowRect(g_wnd, &rw);
        GetWindowRect(g_find, &rf);
        full = {rf.right - rf.left, rf.bottom - rf.top};
        SetWindowPos(g_find, nullptr, rw.right - full.cx - S(40), rw.top + S(90), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    for (int id : {IDC_REPLACELABEL, IDC_REPLACEWITH, IDC_REPLACE, IDC_REPLACEALL})
        ShowWindow(GetDlgItem(g_find, id), replace ? SW_SHOW : SW_HIDE);
    int dy = replace ? 0 : row;
    for (int i = 0; i < 6; i++)
        SetWindowPos(GetDlgItem(g_find, below[i]), nullptr, home[i].left, home[i].top - dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    // in Find mode Cancel takes the Replace button's slot
    RECT cr = replace ? cancelHome : clientRect(IDC_REPLACE);
    SetWindowPos(GetDlgItem(g_find, IDCANCEL), nullptr, cr.left, cr.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    SetWindowPos(g_find, nullptr, 0, 0, full.cx, full.cy - dy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowTextW(g_find, replace ? L"Replace" : L"Find");
    // seed with the selection when it is a short single line
    if (g_big) {
        Pos a = std::min(bigview::caret(), bigview::anchor()), b = std::max(bigview::caret(), bigview::anchor());
        if (b > a && b - a < 256) {
            std::wstring s = g_big->text(a, b);
            if (s.find_first_of(L"\r\n") == std::wstring::npos) g_fnd.what = s;
        }
    } else {
        CHARRANGE sel = selection();
        if (sel.cpMax > sel.cpMin && sel.cpMax - sel.cpMin < 256) {
            std::wstring s = textRange(sel.cpMin, sel.cpMax);
            if (s.find(L'\r') == std::wstring::npos) g_fnd.what = s;
        }
    }
    SetDlgItemTextW(g_find, IDC_FINDWHAT, g_fnd.what.c_str());
    SetDlgItemTextW(g_find, IDC_REPLACEWITH, g_fnd.with.c_str());
    ShowWindow(g_find, SW_SHOW);
    HWND what = GetDlgItem(g_find, IDC_FINDWHAT);
    SetFocus(what);
    SendMessageW(what, EM_SETSEL, 0, -1);
}

// ---------------------------------------------------------------------------------------------
// go to line

static long paragraphCount() {
    long n = 1, len = textLength();
    ITextRange* r = nullptr;
    if (SUCCEEDED(g_doc->Range(len, len, &r)) && r) {
        r->GetIndex(tomParagraph, &n);
        r->Release();
    }
    return n;
}

static INT_PTR CALLBACK gotoProc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemInt(d, IDC_LINE, static_cast<UINT>(lp), FALSE);
        SendDlgItemMessageW(d, IDC_LINE, EM_SETSEL, 0, -1);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            BOOL ok = FALSE;
            UINT line = GetDlgItemInt(d, IDC_LINE, &ok, FALSE);
            if (g_big) {
                if (!g_big->linesReady()) {
                    std::wstring m = L"Lines are still being counted (" +
                                     std::to_wstring(static_cast<int>(g_big->linesProgress() * 100)) + L"%). Try again in a moment.";
                    MessageBoxW(d, m.c_str(), L"Anteckna - Go To Line", MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
                Pos p = ok && line >= 1 ? g_big->lineStartOf(static_cast<Pos>(line) - 1) : -1;
                if (p < 0) {
                    MessageBoxW(d, L"The line number is beyond the total number of lines.", L"Anteckna - Go To Line",
                                MB_OK | MB_ICONINFORMATION);
                    SetFocus(GetDlgItem(d, IDC_LINE));
                    SendDlgItemMessageW(d, IDC_LINE, EM_SETSEL, 0, -1);
                    return TRUE;
                }
                EndDialog(d, IDOK);
                bigview::select(p, p);
                return TRUE;
            }
            long count = paragraphCount();
            if (!ok || line < 1 || static_cast<long>(line) > count) {
                MessageBoxW(d, L"The line number is beyond the total number of lines.", L"Anteckna - Go To Line",
                            MB_OK | MB_ICONINFORMATION);
                SetFocus(GetDlgItem(d, IDC_LINE));
                SendDlgItemMessageW(d, IDC_LINE, EM_SETSEL, 0, -1);
                return TRUE;
            }
            ITextRange* r = nullptr;
            if (SUCCEEDED(g_doc->Range(0, 0, &r)) && r) {
                r->SetIndex(tomParagraph, static_cast<long>(line), 0);
                long cp = 0;
                r->GetStart(&cp);
                r->Release();
                select(cp, cp);
            }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static long currentLine() {
    if (g_big) {
        Pos line = g_big->lineOf(bigview::caret());
        return line < 0 ? 1 : static_cast<long>(std::min<Pos>(line + 1, LONG_MAX));
    }
    long para = 1;
    CHARRANGE sel = selection();
    ITextRange* r = nullptr;
    if (SUCCEEDED(g_doc->Range(sel.cpMin, sel.cpMin, &r)) && r) {
        r->GetIndex(tomParagraph, &para);
        r->Release();
    }
    return para;
}

// ---------------------------------------------------------------------------------------------
// printing

static bool metricLocale() {
    DWORD m = 0;
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IMEASURE | LOCALE_RETURN_NUMBER, reinterpret_cast<LPWSTR>(&m), 2);
    return m == 0;
}

static void pageSetup() {
    PAGESETUPDLGW ps{sizeof ps};
    ps.hwndOwner = g_wnd;
    ps.hDevMode = g_devMode;
    ps.hDevNames = g_devNames;
    bool metric = metricLocale();
    // dialog units: hundredths of a millimetre or thousandths of an inch
    auto toDlg = [&](long tw) { return metric ? MulDiv(tw, 2540, 1440) : MulDiv(tw, 1000, 1440); };
    auto fromDlg = [&](long v) { return metric ? MulDiv(v, 1440, 2540) : MulDiv(v, 1440, 1000); };
    ps.Flags = PSD_MARGINS | (metric ? PSD_INHUNDREDTHSOFMILLIMETERS : PSD_INTHOUSANDTHSOFINCHES);
    ps.rtMargin = {toDlg(g_set.margins.left), toDlg(g_set.margins.top), toDlg(g_set.margins.right), toDlg(g_set.margins.bottom)};
    if (PageSetupDlgW(&ps)) {
        g_set.margins = {fromDlg(ps.rtMargin.left), fromDlg(ps.rtMargin.top), fromDlg(ps.rtMargin.right), fromDlg(ps.rtMargin.bottom)};
        g_devMode = ps.hDevMode;
        g_devNames = ps.hDevNames;
    }
}

// Lays the text (or a range of it) out on pages of a printer DC and prints it.
static bool printOn(HDC dc, CHARRANGE range, bool selectionOnly) {
    std::wstring title = displayName();
    DOCINFOW di{sizeof di};
    di.lpszDocName = title.c_str();
    if (StartDocW(dc, &di) <= 0) return GetLastError() == ERROR_CANCELLED;  // e.g. the PDF save prompt was cancelled
    if (g_big) {
        Pos a = 0, b = g_big->length();
        if (selectionOnly) {
            a = std::min(bigview::caret(), bigview::anchor());
            b = std::max(bigview::caret(), bigview::anchor());
        }
        bool ok = bigview::print(dc, g_set.margins, a, b);
        if (ok) EndDoc(dc);
        else AbortDoc(dc);
        return ok;
    }
    int dpx = GetDeviceCaps(dc, LOGPIXELSX), dpy = GetDeviceCaps(dc, LOGPIXELSY);
    auto twX = [&](int px) { return MulDiv(px, 1440, dpx); };
    auto twY = [&](int px) { return MulDiv(px, 1440, dpy); };
    // FORMATRANGE coordinates start at the printable area, which is inset by the physical offset
    int offX = twX(GetDeviceCaps(dc, PHYSICALOFFSETX)), offY = twY(GetDeviceCaps(dc, PHYSICALOFFSETY));
    int pageW = twX(GetDeviceCaps(dc, PHYSICALWIDTH)), pageH = twY(GetDeviceCaps(dc, PHYSICALHEIGHT));
    FORMATRANGE fr{};
    fr.hdc = fr.hdcTarget = dc;
    fr.rcPage = {0, 0, pageW, pageH};
    fr.rc = {g_set.margins.left - offX, g_set.margins.top - offY, pageW - g_set.margins.right - offX,
             pageH - g_set.margins.bottom - offY};
    fr.chrg = range;
    long end = range.cpMax < 0 ? textLength() : range.cpMax;
    applyCharFormat(true);  // black text on paper even in dark mode
    bool ok = true;
    do {
        if (StartPage(dc) <= 0) { ok = false; break; }
        long next = static_cast<long>(SendMessageW(g_edit, EM_FORMATRANGE, TRUE, reinterpret_cast<LPARAM>(&fr)));
        if (EndPage(dc) <= 0) { ok = false; break; }
        if (next <= fr.chrg.cpMin) break;
        fr.chrg.cpMin = next;
    } while (fr.chrg.cpMin < end);
    SendMessageW(g_edit, EM_FORMATRANGE, FALSE, 0);
    applyCharFormat();
    if (ok) EndDoc(dc);
    else AbortDoc(dc);
    return ok;
}

static void print() {
    PRINTDLGW pd{sizeof pd};
    pd.hwndOwner = g_wnd;
    pd.hDevMode = g_devMode;
    pd.hDevNames = g_devNames;
    CHARRANGE sel = g_big ? CHARRANGE{0, 0} : selection();
    bool hasSel = g_big ? bigview::caret() != bigview::anchor() : sel.cpMax > sel.cpMin;
    pd.Flags = PD_RETURNDC | PD_USEDEVMODECOPIESANDCOLLATE | PD_NOPAGENUMS | (hasSel ? 0 : PD_NOSELECTION);
    if (!PrintDlgW(&pd)) {
        if (DWORD e = CommDlgExtendedError()) errorBox(L"The print dialog could not be opened (error " + std::to_wstring(e) + L").");
        return;
    }
    g_devMode = pd.hDevMode;
    g_devNames = pd.hDevNames;
    bool ok = printOn(pd.hDC, (pd.Flags & PD_SELECTION) ? sel : CHARRANGE{0, -1}, (pd.Flags & PD_SELECTION) != 0);
    DeleteDC(pd.hDC);
    if (!ok) errorBox(L"Printing failed.");
}

// /p and /pt on the command line, as in Notepad: print without asking, to the default or a named printer
static bool printDirect(const wchar_t* printer) {
    HDC dc = nullptr;
    if (printer) dc = CreateDCW(L"WINSPOOL", printer, nullptr, nullptr);
    else {
        PRINTDLGW pd{sizeof pd};
        pd.Flags = PD_RETURNDEFAULT | PD_RETURNDC;
        if (PrintDlgW(&pd)) {
            dc = pd.hDC;
            GlobalFree(pd.hDevMode);
            GlobalFree(pd.hDevNames);
        }
    }
    if (!dc) {
        errorBox(printer ? std::wstring(L"Cannot find the printer \"") + printer + L"\"." : L"No default printer is set.");
        return false;
    }
    bool ok = printOn(dc, CHARRANGE{0, -1}, false);
    DeleteDC(dc);
    if (!ok) errorBox(L"Printing failed.");
    return ok;
}

// ---------------------------------------------------------------------------------------------
// commands

static void chooseFont() {
    LOGFONTW lf{};
    HDC dc = GetDC(nullptr);
    lf.lfHeight = -MulDiv(g_set.size10, GetDeviceCaps(dc, LOGPIXELSY), 720);
    ReleaseDC(nullptr, dc);
    wcscpy_s(lf.lfFaceName, g_set.face);
    lf.lfWeight = g_set.weight;
    lf.lfItalic = g_set.italic;
    lf.lfCharSet = DEFAULT_CHARSET;
    CHOOSEFONTW cf{sizeof cf};
    cf.hwndOwner = g_wnd;
    cf.lpLogFont = &lf;
    cf.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOVERTFONTS;
    if (!ChooseFontW(&cf)) return;
    wcscpy_s(g_set.face, lf.lfFaceName);
    g_set.size10 = cf.iPointSize;
    g_set.weight = lf.lfWeight;
    g_set.italic = lf.lfItalic != 0;
    applyCharFormat();
    saveSettings();
}

static void insertTimeDate() {
    wchar_t t[64] = L"", d[64] = L"";
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, nullptr, nullptr, t, 64);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, nullptr, nullptr, d, 64, nullptr);
    std::wstring s = std::wstring(t) + L" " + d;
    if (g_big) bigview::replaceSelection(s);
    else SendMessageW(g_edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(s.c_str()));
}

static void newWindow() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
    if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static void setFormat(Enc enc, Eol eol) {
    if (enc == g_enc && eol == g_eol) return;
    g_enc = enc;
    g_eol = eol;
    // the file on disk no longer matches
    if (g_big) {
        g_big->setModified();
        bigview::setEol(eolText(eol));
    } else SendMessageW(g_edit, EM_SETMODIFY, TRUE, 0);
    updateTitle();
    updateStatus();
}

static void command(int id) {
    switch (id) {
    case CM_NEW: if (confirmDiscard()) newDocument(); break;
    case CM_NEWWINDOW: newWindow(); break;
    case CM_OPEN: openDialog(); break;
    case CM_SAVE: save(); break;
    case CM_SAVEAS: saveAs(); break;
    case CM_PAGESETUP: pageSetup(); break;
    case CM_PRINT: print(); break;
    case CM_EXIT: PostMessageW(g_wnd, WM_CLOSE, 0, 0); break;
    case CM_UNDO: if (g_big) bigview::undo(); else SendMessageW(g_edit, EM_UNDO, 0, 0); break;
    case CM_REDO: if (g_big) bigview::redo(); else SendMessageW(g_edit, EM_REDO, 0, 0); break;
    case CM_CUT: if (g_big) bigview::cut(); else SendMessageW(g_edit, WM_CUT, 0, 0); break;
    case CM_COPY: if (g_big) bigview::copy(); else SendMessageW(g_edit, WM_COPY, 0, 0); break;
    case CM_PASTE: if (g_big) bigview::paste(); else SendMessageW(g_edit, EM_PASTESPECIAL, CF_UNICODETEXT, 0); break;
    case CM_DELETE: if (g_big) bigview::clear(); else SendMessageW(g_edit, WM_CLEAR, 0, 0); break;
    case CM_FIND: showFind(false); break;
    case CM_REPLACE: showFind(true); break;
    case CM_FINDNEXT:
    case CM_FINDPREV:
        if (g_fnd.what.empty()) showFind(false);
        else findNext(id == CM_FINDNEXT);
        break;
    case CM_GOTO:
        DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_GOTO), g_wnd, gotoProc, currentLine());
        break;
    case CM_SELECTALL: if (g_big) bigview::selectAll(); else SendMessageW(g_edit, EM_SETSEL, 0, -1); break;
    case CM_TIMEDATE: insertTimeDate(); break;
    case CM_WORDWRAP: g_set.wrap = !g_set.wrap; applyWrap(); saveSettings(); break;
    case CM_FONT: chooseFont(); break;
    case CM_EOL_CRLF: case CM_EOL_LF: case CM_EOL_CR:
        g_eolChanged = true;  // even the same choice converts a mixed file
        setFormat(g_enc, static_cast<Eol>(id - CM_EOL_CRLF));
        if (g_big) g_big->setModified(), updateTitle();
        break;
    case CM_ENC_UTF8: case CM_ENC_UTF8BOM: case CM_ENC_UTF16LE: case CM_ENC_UTF16BE: case CM_ENC_ANSI:
        setFormat(static_cast<Enc>(id - CM_ENC_UTF8), g_eol);
        break;
    case CM_ZOOMIN: setZoom(g_zoom + 10); break;
    case CM_ZOOMOUT: setZoom(g_zoom - 10); break;
    case CM_ZOOMRESET: setZoom(100); break;
    case CM_STATUSBAR: g_set.status = !g_set.status; layout(); updateStatus(); saveSettings(); break;
    case CM_THEME_SYSTEM: case CM_THEME_LIGHT: case CM_THEME_DARK:
        g_set.theme = id - CM_THEME_SYSTEM;
        applyTheme();
        saveSettings();
        break;
    case CM_ABOUT:
        MessageBoxW(g_wnd, L"Anteckna 1.1.0\n\nA small, fast text editor for Windows.", L"About Anteckna",
                    MB_OK | MB_ICONINFORMATION);
        break;
    }
    SetFocus(editor());
    if (g_find && IsWindowVisible(g_find) && (id == CM_FIND || id == CM_REPLACE)) SetFocus(GetDlgItem(g_find, IDC_FINDWHAT));
}

static void initMenu(HMENU m) {
    CHARRANGE sel = g_big ? CHARRANGE{0, 0} : selection();
    bool hasSel = g_big ? bigview::caret() != bigview::anchor() : sel.cpMax > sel.cpMin;
    auto enable = [&](int id, bool on) { EnableMenuItem(m, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED)); };
    enable(CM_UNDO, g_big ? g_big->canUndo() : SendMessageW(g_edit, EM_CANUNDO, 0, 0) != 0);
    enable(CM_REDO, g_big ? g_big->canRedo() : SendMessageW(g_edit, EM_CANREDO, 0, 0) != 0);
    enable(CM_CUT, hasSel);
    enable(CM_COPY, hasSel);
    enable(CM_DELETE, hasSel);
    enable(CM_PASTE, IsClipboardFormatAvailable(CF_UNICODETEXT) != 0);
    CheckMenuItem(m, CM_WORDWRAP, MF_BYCOMMAND | (g_set.wrap ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, CM_STATUSBAR, MF_BYCOMMAND | (g_set.status ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(m, CM_EOL_CRLF, CM_EOL_CR, CM_EOL_CRLF + static_cast<int>(g_eol), MF_BYCOMMAND);
    CheckMenuRadioItem(m, CM_ENC_UTF8, CM_ENC_ANSI, CM_ENC_UTF8 + static_cast<int>(g_enc), MF_BYCOMMAND);
    CheckMenuRadioItem(m, CM_THEME_SYSTEM, CM_THEME_DARK, CM_THEME_SYSTEM + g_set.theme, MF_BYCOMMAND);
}

// ---------------------------------------------------------------------------------------------
// the edit control: keep RichEdit's rich-text hotkeys (alignment, font size, line spacing...)
// away from a plain-text editor, and make Ctrl+wheel use our zoom steps

static LRESULT CALLBACK editProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
            g_wheelAcc += GET_WHEEL_DELTA_WPARAM(wp);
            while (g_wheelAcc >= WHEEL_DELTA) { setZoom(g_zoom + 10); g_wheelAcc -= WHEEL_DELTA; }
            while (g_wheelAcc <= -WHEEL_DELTA) { setZoom(g_zoom - 10); g_wheelAcc += WHEEL_DELTA; }
            return 0;
        }
        break;
    case WM_KEYDOWN: {
        bool ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
        // Shift+Enter would insert a vertical tab (a RichEdit soft break); a text file wants a line break
        if (wp == VK_RETURN && !ctrl && !alt && GetKeyState(VK_SHIFT) < 0) {
            SendMessageW(h, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"\r"));
            return 0;
        }
        if (ctrl && !alt) {
            switch (wp) {
            case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_HOME: case VK_END:
            case VK_PRIOR: case VK_NEXT: case VK_BACK: case VK_DELETE: case VK_INSERT: case VK_TAB:
            case VK_CONTROL: case VK_SHIFT: case VK_MENU:
            case 'A': case 'C': case 'V': case 'X': case 'Z': case 'Y':
                break;
            default:
                return 0;
            }
        }
        break;
    }
    case WM_CHAR:

        if (wp < 0x20 && wp != L'\t' && wp != L'\r' && wp != L'\b') return 0;
        if (wp == 0x7F) return 0;  // Ctrl+Backspace already deleted the word on WM_KEYDOWN
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// main window

static void createEditor(HWND h) {
    LoadLibraryW(L"msftedit.dll");
    g_edit = CreateWindowExW(0, MSFTEDIT_CLASS, nullptr,
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
                                 ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN,
                             0, 0, 0, 0, h, nullptr, g_inst, nullptr);
    SendMessageW(g_edit, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE, 0);
    SendMessageW(g_edit, EM_EXLIMITTEXT, 0, 0x7FFFFFFE);
    SendMessageW(g_edit, EM_SETUNDOLIMIT, 1000, 0);
    LRESULT lang = SendMessageW(g_edit, EM_GETLANGOPTIONS, 0, 0);
    SendMessageW(g_edit, EM_SETLANGOPTIONS, 0, lang & ~(IMF_AUTOKEYBOARD | IMF_AUTOFONTSIZEADJUST));
    SendMessageW(g_edit, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE | ENM_DROPFILES);
    IRichEditOle* ole = nullptr;
    if (SendMessageW(g_edit, EM_GETOLEINTERFACE, 0, reinterpret_cast<LPARAM>(&ole)) && ole) {
        ole->QueryInterface(kIID_ITextDocument, reinterpret_cast<void**>(&g_doc));
        ole->Release();
    }
    DragAcceptFiles(g_edit, TRUE);
    SetWindowSubclass(g_edit, editProc, 1, 0);
    g_view = bigview::create(h, kViewId);
}

static void openDropped(HDROP drop) {
    UINT n = DragQueryFileW(drop, 0, nullptr, 0);
    std::wstring path(n + 1, L'\0');
    DragQueryFileW(drop, 0, path.data(), n + 1);
    path.resize(n);
    DragFinish(drop);
    SetForegroundWindow(g_wnd);
    if (!path.empty() && confirmDiscard()) openFile(path);
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_wnd = h;
        g_dpi = GetDpiForWindow(h);
        createEditor(h);
        makeUiFont();
        applyTheme();
        applyWrap();
        DragAcceptFiles(h, TRUE);
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_SETFOCUS:
        SetFocus(editor());
        return 0;
    case WM_TIMER:
        if (wp == kRecentTimer) {
            KillTimer(h, kRecentTimer);
            SHAddToRecentDocs(SHARD_PATHW, g_recent.c_str());
        }
        if (wp == kIndexTimer) {  // line counting runs in the background; show its progress
            if (!g_big || g_big->linesReady()) KillTimer(h, kIndexTimer);
            updateStatus();
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintStatus(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == g_edit) {
            if (HIWORD(wp) == EN_CHANGE) {
                if (isModified() != g_shownModified) updateTitle();
                updateStatus();
            }
            return 0;
        }
        if (reinterpret_cast<HWND>(lp) == g_view) {
            if (HIWORD(wp) == EN_CHANGE && isModified() != g_shownModified) updateTitle();
            updateStatus();
            return 0;
        }
        command(LOWORD(wp));
        return 0;
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(lp);
        if (nm->hwndFrom == g_edit) {
            if (nm->code == EN_SELCHANGE) updateStatus();
            if (nm->code == EN_DROPFILES) {
                openDropped(static_cast<HDROP>(reinterpret_cast<ENDROPFILES*>(lp)->hDrop));
                return 0;  // we opened it; RichEdit must not insert anything
            }
        }
        return 0;
    }
    case WM_DROPFILES:
        openDropped(reinterpret_cast<HDROP>(wp));
        return 0;
    case WM_INITMENUPOPUP:
        initMenu(GetMenu(h));
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        makeUiFont();
        pushLook();
        auto* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && !lstrcmpW(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") && g_set.theme == 0) applyTheme();
        break;
    case WM_UAHDRAWMENU:
        if (g_dark) {
            auto* um = reinterpret_cast<UAHMENU*>(lp);
            MENUBARINFO mbi{sizeof mbi};
            GetMenuBarInfo(h, OBJID_MENU, 0, &mbi);
            RECT rw;
            GetWindowRect(h, &rw);
            OffsetRect(&mbi.rcBar, -rw.left, -rw.top);
            HBRUSH b = CreateSolidBrush(kDarkBar);
            FillRect(um->hdc, &mbi.rcBar, b);
            DeleteObject(b);
            return 0;
        }
        break;
    case WM_UAHDRAWMENUITEM:
        if (g_dark) {
            auto* di = reinterpret_cast<UAHDRAWMENUITEM*>(lp);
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
    case WM_QUERYENDSESSION:
        return confirmDiscard();
    case WM_CLOSE:
        if (confirmDiscard()) {
            saveSettings();
            DestroyWindow(h);
        }
        return 0;
    case WM_DESTROY:
        if (g_doc) g_doc->Release();
        g_doc = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Skips one command-line token the way CommandLineToArgvW splits the program name, then the blanks after it.
static const wchar_t* skipArg(const wchar_t* s) {
    while (*s == L' ' || *s == L'\t') s++;
    if (*s == L'"') {
        s++;
        while (*s && *s != L'"') s++;
        if (*s) s++;
    }
    while (*s && *s != L' ' && *s != L'\t') s++;
    while (*s == L' ' || *s == L'\t') s++;
    return s;
}

static bool isNotepadExe(const wchar_t* a) {
    const wchar_t* b = wcsrchr(a, L'\\');
    b = b ? b + 1 : a;
    return !_wcsicmp(b, L"notepad.exe") || !_wcsicmp(b, L"notepad");
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);  // RichEdit drag and drop and the shell file dialogs
    loadSettings();

    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), 0));
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"AntecknaWindow";
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MENU);
    RegisterClassExW(&wc);
    g_accel = LoadAcceleratorsW(inst, MAKEINTRESOURCEW(IDR_ACCEL));

    HWND h = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, kApp, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, inst, nullptr);
    if (!h) return 1;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    // As notepad.exe's replacement (an Image File Execution Options "Debugger"), Windows starts
    // `anteckna.exe <notepad's own command line>`: skip that notepad.exe token.
    const wchar_t* rest = skipArg(GetCommandLineW());
    int first = 1;
    if (argv && argc > 1 && isNotepadExe(argv[1])) first = 2, rest = skipArg(rest);
    // anteckna [file] | /p file | /pt file printer
    int fileArg = first;
    const wchar_t* printer = nullptr;
    bool printOnly = false;
    if (argv && argc > first + 1 && !_wcsicmp(argv[first], L"/p")) printOnly = true, fileArg = first + 1;
    else if (argv && argc > first + 2 && !_wcsicmp(argv[first], L"/pt"))
        printOnly = true, fileArg = first + 1, printer = argv[first + 2];
    std::wstring path;
    if (argv && argc > fileArg) {
        std::wstring arg = argv[fileArg];
        if (!printOnly && argc > fileArg + 1) {  // like Notepad: `notepad C:\my notes.txt` without quotes
            std::wstring all = rest;
            while (!all.empty() && iswspace(all.back())) all.pop_back();
            if (GetFileAttributesW(all.c_str()) != INVALID_FILE_ATTRIBUTES) arg = all;
        }
        wchar_t full[32768];
        DWORD n = GetFullPathNameW(arg.c_str(), 32768, full, nullptr);
        path = n && n < 32768 ? full : arg;
    }
    if (printOnly) {
        int rc = openFile(path) && printDirect(printer) ? 0 : 1;
        LocalFree(argv);
        DestroyWindow(h);
        OleUninitialize();
        return rc;
    }
    if (argv) LocalFree(argv);

    WINDOWPLACEMENT wp;
    if (loadPlacement(wp)) {
        if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_MINIMIZE) wp.showCmd = SW_SHOWNORMAL;
        if (show != SW_SHOWDEFAULT && show != SW_SHOWNORMAL) wp.showCmd = show;
        SetWindowPlacement(h, &wp);
    } else ShowWindow(h, show);

    bool opened = false;
    if (!path.empty()) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) opened = openFile(path);
        else {
            std::wstring q = L"Cannot find the " + path + L" file.\n\nDo you want to create a new file?";
            if (MessageBoxW(h, q.c_str(), kApp, MB_YESNO | MB_ICONQUESTION) == IDYES) {
                newDocument();
                g_path = path;
                updateTitle();
                opened = true;
            }
        }
    }
    if (!opened) newDocument();

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (g_find && (m.hwnd == g_find || IsChild(g_find, m.hwnd))) {
            // F3 keeps working from the Find dialog
            if (m.message == WM_KEYDOWN && m.wParam == VK_F3) {
                readFindDialog(g_find);
                findNext(GetKeyState(VK_SHIFT) >= 0);
                continue;
            }
            if (IsDialogMessageW(g_find, &m)) continue;
        }
        if (TranslateAcceleratorW(g_wnd, g_accel, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    OleUninitialize();
    return 0;
}
