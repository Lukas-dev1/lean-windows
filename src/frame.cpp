// frame.cpp - main window: toolbar, formula bar, sheet tabs, status bar, menus and WinMain.
#include "app.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "comdlg32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "advapi32")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static const COLORREF C_BAR = RGB(243, 243, 243), C_HOVER = RGB(225, 225, 225), C_ON = RGB(206, 228, 214),
                      C_TEXT = RGB(40, 40, 40), C_ACCENT = RGB(33, 115, 70), C_LINE = RGB(214, 214, 214);

// ---------------- toolbar model ----------------
struct Tool {
    int cmd;
    const wchar_t *glyph;   // Segoe MDL2 Assets code point, or nullptr
    const wchar_t *text;    // text label when no glyph (or after it)
    const wchar_t *tip;
    int width;              // in 96-dpi px; 0 = separator; -1 = font box; -2 = size box
    RECT rc;
};
static Tool tools[] = {
    {CM_NEW, L"\xE8A5", nullptr, L"New (Ctrl+N)", 32},
    {CM_OPEN, L"\xE8E5", nullptr, L"Open (Ctrl+O)", 32},
    {CM_SAVE, L"\xE74E", nullptr, L"Save (Ctrl+S)", 32},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_UNDO, L"\xE7A7", nullptr, L"Undo (Ctrl+Z)", 32},
    {CM_REDO, L"\xE7A6", nullptr, L"Redo (Ctrl+Y)", 32},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_CUT, L"\xE8C6", nullptr, L"Cut (Ctrl+X)", 32},
    {CM_COPY, L"\xE8C8", nullptr, L"Copy (Ctrl+C)", 32},
    {CM_PASTE, L"\xE77F", nullptr, L"Paste (Ctrl+V)", 32},
    {0, nullptr, nullptr, nullptr, 0},
    {0, nullptr, nullptr, L"Font", -1},
    {0, nullptr, nullptr, L"Font size", -2},
    {CM_FONTGROW, nullptr, L"A\x25B2", L"Increase font size", 30},
    {CM_FONTSHRINK, nullptr, L"A\x25BC", L"Decrease font size", 30},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_BOLD, L"\xE8DD", nullptr, L"Bold (Ctrl+B)", 30},
    {CM_ITALIC, L"\xE8DB", nullptr, L"Italic (Ctrl+I)", 30},
    {CM_UNDERLINE, L"\xE8DC", nullptr, L"Underline (Ctrl+U)", 30},
    {CM_FILLCOLOR, L"\xE7E6", nullptr, L"Fill color", 30},
    {CM_FILLCOLORPICK, nullptr, L"\x25BE", L"Choose fill color", 14},
    {CM_FONTCOLOR, L"\xE8D3", nullptr, L"Font color", 30},
    {CM_FONTCOLORPICK, nullptr, L"\x25BE", L"Choose font color", 14},
    {CM_BORDERALL, nullptr, L"\x25A6 \x25BE", L"Borders", 36},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_ALIGNLEFT, L"\xE8E4", nullptr, L"Align left", 30},
    {CM_ALIGNCENTER, L"\xE8E3", nullptr, L"Center", 30},
    {CM_ALIGNRIGHT, L"\xE8E2", nullptr, L"Align right", 30},
    {CM_WRAP, nullptr, L"Wrap", L"Wrap text", 44},
    {CM_MERGE, nullptr, L"Merge", L"Merge & Center", 50},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_FMTGENERAL, nullptr, L"123 \x25BE", L"Number format", 50},
    {CM_FMTCURRENCY, nullptr, L"kr", L"Currency format", 30},
    {CM_FMTPERCENT, nullptr, L"%", L"Percent style (Ctrl+Shift+%)", 28},
    {CM_FMTCOMMA, nullptr, L"000", L"Thousands separator", 34},
    {CM_DECINC, nullptr, L".0\x2192.00", L"Increase decimals", 48},
    {CM_DECDEC, nullptr, L".00\x2192.0", L"Decrease decimals", 48},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_AUTOSUM, nullptr, L"\x03A3", L"AutoSum (Alt+=)", 30},
    {CM_SORTASC, nullptr, L"A\x2192Z", L"Sort A to Z", 38},
    {CM_SORTDESC, nullptr, L"Z\x2192" L"A", L"Sort Z to A", 38},
    {CM_FIND, L"\xE721", nullptr, L"Find (Ctrl+F)", 32},
    {CM_FREEZE, nullptr, L"Freeze", L"Freeze panes", 52},
};
static const int NTOOLS = sizeof tools / sizeof *tools;

static HWND tip;
static int hoverTool = -1, pressedTool = -1;
static RECT rcToolbar, rcFormula, rcTabs, rcStatus, rcZoomOut, rcZoomIn, rcZoomText, rcFx;
static std::vector<RECT> tabRects;
static RECT rcAddTab;
static int tabScroll = 0;
static HWND tabEdit;
static int renaming = -1;
static HACCEL accel;
static HMENU menuBar;
static std::wstring statusRight;

static const int CB_ENTER = 0x7000;   // private notification: Enter pressed in a combo's edit

static HFONT uiFontPx(int px, int weight = FW_NORMAL, const wchar_t *face = L"Segoe UI") {
    struct Key { int px, w; std::wstring f; HFONT h; };
    static std::vector<Key> cache;
    for (auto &k : cache) if (k.px == px && k.w == weight && k.f == face) return k.h;
    HFONT h = CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    cache.push_back({px, weight, face, h});
    return h;
}
static HFONT glyphFont(int px) {
    static bool fluent = [] {
        bool found = false;
        HDC dc = GetDC(nullptr);
        LOGFONTW lf{};
        wcscpy(lf.lfFaceName, L"Segoe Fluent Icons");
        lf.lfCharSet = DEFAULT_CHARSET;
        EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM p) -> int { *(bool *)p = true; return 0; }, (LPARAM)&found, 0);
        ReleaseDC(nullptr, dc);
        return found;
    }();
    return uiFontPx(px, FW_NORMAL, fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets");
}

// ---------------- toolbar state ----------------
static bool toolOn(int cmd) {
    if (!app.wb.sheets.size()) return false;
    const Style &s = styleAt(view().r, view().c);
    switch (cmd) {
    case CM_BOLD: return s.bold;
    case CM_ITALIC: return s.italic;
    case CM_UNDERLINE: return s.underline;
    case CM_ALIGNLEFT: return s.halign == H_LEFT;
    case CM_ALIGNCENTER: return s.halign == H_CENTER;
    case CM_ALIGNRIGHT: return s.halign == H_RIGHT;
    case CM_WRAP: return s.wrap;
    case CM_MERGE: return sheet().mergeAt(view().r, view().c) != nullptr;
    case CM_FREEZE: return sheet().freezeR || sheet().freezeC;
    }
    return false;
}
static bool toolEnabled(int cmd) {
    if (cmd == CM_UNDO) return !app.undo.empty();
    if (cmd == CM_REDO) return !app.redo.empty();
    return true;
}

static void layoutFrame() {
    RECT rc;
    GetClientRect(app.frame, &rc);
    int tb = dpiScale(40), fb = dpiScale(30), th = dpiScale(30), sb = dpiScale(24);
    rcToolbar = {0, 0, rc.right, tb};
    rcFormula = {0, tb, rc.right, tb + fb};
    rcStatus = {0, rc.bottom - sb, rc.right, rc.bottom};
    rcTabs = {0, rc.bottom - sb - th, rc.right, rc.bottom - sb};
    int x = dpiScale(6), pad = dpiScale(4);
    for (int i = 0; i < NTOOLS; i++) {
        Tool &t = tools[i];
        if (t.width == 0) { t.rc = {x + pad / 2, pad * 2, x + pad / 2 + 1, tb - pad * 2}; x += pad * 2; continue; }
        if (t.width == -1) { t.rc = {x, pad + dpiScale(3), x + dpiScale(150), tb}; MoveWindow(app.fontBox, t.rc.left, t.rc.top, dpiScale(150), dpiScale(300), TRUE); x += dpiScale(154); continue; }
        if (t.width == -2) { t.rc = {x, pad + dpiScale(3), x + dpiScale(52), tb}; MoveWindow(app.sizeBox, t.rc.left, t.rc.top, dpiScale(52), dpiScale(300), TRUE); x += dpiScale(58); continue; }
        t.rc = {x, pad, x + dpiScale(t.width), tb - pad};
        x += dpiScale(t.width) + dpiScale(1);
    }
    int nameW = dpiScale(110), h = fb - dpiScale(8);
    MoveWindow(app.nameBox, dpiScale(6), tb + dpiScale(4), nameW, h, TRUE);
    rcFx = {dpiScale(6) + nameW, tb, dpiScale(6) + nameW + dpiScale(40), tb + fb};
    MoveWindow(app.formulaEdit, rcFx.right, tb + dpiScale(4), std::max(10, (int)rc.right - (int)rcFx.right - dpiScale(6)), h, TRUE);
    MoveWindow(app.grid, 0, tb + fb, rc.right, std::max(0, (int)rcTabs.top - (tb + fb)), TRUE);
    // tooltips
    for (int i = 0; i < NTOOLS; i++) {
        TOOLINFOW ti{sizeof ti};
        ti.hwnd = app.frame;
        ti.uId = i + 1;
        ti.rect = tools[i].rc;
        SendMessageW(tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
}

// ---------------- status ----------------
static std::wstring fmtStat(double d) {
    std::string s = generalNumber(d, 14);
    return wide(s);
}
static void computeStatus() {
    statusRight.clear();
    Sheet &sh = sheet();
    Rect s = view().sel;
    if (s.r1 == s.r2 && s.c1 == s.c2) return;
    double sum = 0;
    long long count = 0, nums = 0;
    auto visit = [&](const Cell &cl) {
        if (cl.v.t == VT::Empty) return;
        count++;
        if (cl.v.t == VT::Num) { nums++; sum += cl.v.n; }
    };
    double area = double(s.r2 - s.r1 + 1) * (s.c2 - s.c1 + 1);
    if (area <= 2.0 * sh.cells.size() + 64) {
        for (int r = s.r1; r <= s.r2; r++)
            for (int c = s.c1; c <= s.c2; c++)
                if (const Cell *cl = sh.get(r, c)) visit(*cl);
    } else {
        for (auto &kv : sh.cells)
            if (s.has(krow(kv.first), kcol(kv.first))) visit(kv.second);
    }
    if (count < 2 && nums < 1) return;
    if (nums) statusRight = L"Average: " + fmtStat(sum / nums) + L"    ";
    statusRight += L"Count: " + std::to_wstring(count);
    if (nums) statusRight += L"    Sum: " + fmtStat(sum);
}

// ---------------- painting ----------------
static void fillRect(HDC dc, RECT r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

static void paintFrame(HDC out, const RECT &clip) {
    RECT rc;
    GetClientRect(app.frame, &rc);
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bm = CreateCompatibleBitmap(out, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT);
    fillRect(dc, rc, C_BAR);

    // toolbar
    for (int i = 0; i < NTOOLS; i++) {
        Tool &t = tools[i];
        if (t.width == 0) { fillRect(dc, t.rc, C_LINE); continue; }
        if (t.width < 0) continue;
        bool on = toolOn(t.cmd), en = toolEnabled(t.cmd);
        if (i == pressedTool) fillRect(dc, t.rc, RGB(200, 200, 200));
        else if (i == hoverTool && en) fillRect(dc, t.rc, C_HOVER);
        else if (on) fillRect(dc, t.rc, C_ON);
        SetTextColor(dc, en ? C_TEXT : RGB(170, 170, 170));
        RECT r = t.rc;
        if (t.glyph) {
            SelectObject(dc, glyphFont(dpiScale(16)));
            DrawTextW(dc, t.glyph, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            bool big = t.cmd == CM_AUTOSUM;
            SelectObject(dc, uiFontPx(dpiScale(big ? 18 : 13), t.cmd == CM_FONTGROW || t.cmd == CM_FONTSHRINK ? FW_SEMIBOLD : FW_NORMAL));
            DrawTextW(dc, t.text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        if (t.cmd == CM_FILLCOLOR || t.cmd == CM_FONTCOLOR) {   // color swatch under the glyph
            uint32_t c = t.cmd == CM_FILLCOLOR ? app.fillColor : app.fontColor;
            RECT sw{r.left + dpiScale(7), r.bottom - dpiScale(6), r.right - dpiScale(7), r.bottom - dpiScale(3)};
            fillRect(dc, sw, RGB((c >> 16) & 255, (c >> 8) & 255, c & 255));
        }
    }
    fillRect(dc, {0, rcToolbar.bottom - 1, rc.right, rcToolbar.bottom}, C_LINE);

    // formula bar
    fillRect(dc, rcFormula, RGB(255, 255, 255));
    fillRect(dc, {0, rcFormula.bottom - 1, rc.right, rcFormula.bottom}, C_LINE);
    fillRect(dc, {rcFx.left + dpiScale(4), rcFormula.top + dpiScale(5), rcFx.left + dpiScale(5), rcFormula.bottom - dpiScale(5)}, C_LINE);
    SelectObject(dc, uiFontPx(dpiScale(14), FW_NORMAL, L"Cambria"));
    SetTextColor(dc, app.editing ? C_ACCENT : RGB(100, 100, 100));
    {
        RECT r = rcFx;
        r.left += dpiScale(8);
        DrawTextW(dc, L"\x0192x", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // sheet tabs
    fillRect(dc, rcTabs, C_BAR);
    fillRect(dc, {0, rcTabs.top, rc.right, rcTabs.top + 1}, C_LINE);
    tabRects.assign(app.wb.sheets.size(), RECT{});
    int x = dpiScale(8);
    SelectObject(dc, uiFontPx(dpiScale(13)));
    for (int i = 0; i < (int)app.wb.sheets.size(); i++) {
        if (i < tabScroll) continue;
        std::wstring name = wide(app.wb.sheets[i].name);
        SelectObject(dc, uiFontPx(dpiScale(13), i == app.cur ? FW_SEMIBOLD : FW_NORMAL));
        SIZE sz;
        GetTextExtentPoint32W(dc, name.c_str(), (int)name.size(), &sz);
        RECT t{x, rcTabs.top + 1, x + sz.cx + dpiScale(28), rcTabs.bottom - dpiScale(3)};
        tabRects[i] = t;
        if (i == app.cur) {
            fillRect(dc, t, RGB(255, 255, 255));
            fillRect(dc, {t.left + dpiScale(8), t.bottom - dpiScale(3), t.right - dpiScale(8), t.bottom}, C_ACCENT);
            SetTextColor(dc, C_ACCENT);
        } else SetTextColor(dc, C_TEXT);
        DrawTextW(dc, name.c_str(), -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        fillRect(dc, {t.right, t.top + dpiScale(6), t.right + 1, t.bottom - dpiScale(4)}, C_LINE);
        x = t.right + 1;
    }
    rcAddTab = {x + dpiScale(4), rcTabs.top + dpiScale(4), x + dpiScale(30), rcTabs.bottom - dpiScale(4)};
    SelectObject(dc, glyphFont(dpiScale(12)));
    SetTextColor(dc, RGB(90, 90, 90));
    DrawTextW(dc, L"\xE710", -1, &rcAddTab, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // status bar
    fillRect(dc, rcStatus, RGB(240, 240, 240));
    fillRect(dc, {0, rcStatus.top, rc.right, rcStatus.top + 1}, C_LINE);
    SelectObject(dc, uiFontPx(dpiScale(12)));
    SetTextColor(dc, RGB(70, 70, 70));
    const wchar_t *mode = !app.editing ? L"Ready" : app.enterMode ? L"Enter" : L"Edit";
    RECT sl = rcStatus;
    sl.left += dpiScale(10);
    DrawTextW(dc, app.wb.circular ? L"Ready    Circular reference" : mode, -1, &sl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    int zx = rc.right - dpiScale(10);
    rcZoomIn = {zx - dpiScale(22), rcStatus.top, zx, rcStatus.bottom};
    rcZoomText = {rcZoomIn.left - dpiScale(48), rcStatus.top, rcZoomIn.left, rcStatus.bottom};
    rcZoomOut = {rcZoomText.left - dpiScale(22), rcStatus.top, rcZoomText.left, rcStatus.bottom};
    DrawTextW(dc, L"\x2212", -1, &rcZoomOut, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, L"+", -1, &rcZoomIn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, (std::to_wstring(app.zoom) + L"%").c_str(), -1, &rcZoomText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    RECT sr = rcStatus;
    sr.right = rcZoomOut.left - dpiScale(20);
    DrawTextW(dc, statusRight.c_str(), -1, &sr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    BitBlt(out, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, dc, clip.left, clip.top, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

// ---------------- refresh ----------------
void frameRefresh() {
    if (!app.frame || app.wb.sheets.empty()) return;
    View &v = view();
    if (GetFocus() != app.nameBox) {
        std::wstring nm;
        bool big = v.sel.r1 != v.sel.r2 || v.sel.c1 != v.sel.c2;
        if (big && GetCapture() == app.grid)
            nm = std::to_wstring(v.sel.r2 - v.sel.r1 + 1) + L"R x " + std::to_wstring(v.sel.c2 - v.sel.c1 + 1) + L"C";
        else nm = wide(cellName(v.r, v.c));
        SetWindowTextW(app.nameBox, nm.c_str());
    }
    if (!app.editing) {
        std::wstring t = wide(editTextFor(v.r, v.c));
        for (auto &ch : t) if (ch == L'\r' || ch == L'\n') ch = L' ';
        app.syncing = true;
        SetWindowTextW(app.formulaEdit, t.c_str());
        app.syncing = false;
    }
    const Style &st = styleAt(v.r, v.c);
    if (GetFocus() != app.fontBox && !SendMessageW(app.fontBox, CB_GETDROPPEDSTATE, 0, 0)) {
        int i = (int)SendMessageW(app.fontBox, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)wide(st.font).c_str());
        if (i >= 0) SendMessageW(app.fontBox, CB_SETCURSEL, i, 0);
        else SetWindowTextW(app.fontBox, wide(st.font).c_str());
    }
    if (GetFocus() != app.sizeBox && GetParent(GetFocus()) != app.sizeBox && !SendMessageW(app.sizeBox, CB_GETDROPPEDSTATE, 0, 0)) {
        wchar_t b[16];
        swprintf(b, 16, L"%g", st.size);
        SetWindowTextW(app.sizeBox, b);
    }
    computeStatus();
    InvalidateRect(app.frame, nullptr, FALSE);
}

// ---------------- formatting helpers ----------------
static std::string adjustDecimals(const std::string &fmt, int delta, double sample) {
    if (fmt.empty() || fmt == "General") {
        std::string g = generalNumber(sample);
        size_t dot = g.find('.');
        int d = dot == std::string::npos || g.find('E') != std::string::npos ? 0 : (int)(g.size() - dot - 1);
        d = std::max(0, d + delta);
        return d ? "0." + std::string(d, '0') : "0";
    }
    std::string out, sec;
    auto fix = [&](std::string s) {
        bool q = false;
        int last = -1, dot = -1;
        for (int i = 0; i < (int)s.size(); i++) {
            if (s[i] == '"') q = !q;
            if (q) continue;
            if (s[i] == '[') { while (i < (int)s.size() && s[i] != ']') i++; continue; }
            if (s[i] == '.') dot = i;
            if (s[i] == '0' || s[i] == '#') last = i;
            if (s[i] == 'E' || s[i] == 'e') break;
        }
        if (last < 0) return s;
        if (delta > 0) s.insert(last + 1, dot >= 0 && dot < last ? "0" : (dot == last + 1 ? "0" : ".0"));
        else if (dot >= 0 && dot < last) {
            s.erase(last, 1);
            if (last - 1 == dot) s.erase(dot, 1);
        }
        return s;
    };
    bool q = false;
    for (char ch : fmt) {
        if (ch == '"') q = !q;
        if (!q && ch == ';') { out += fix(sec) + ";"; sec.clear(); continue; }
        sec += ch;
    }
    return out + fix(sec);
}

std::string localeCurrencyFormat(int decimals) {
    wchar_t sym[16] = L"kr", pos[4] = L"3";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SCURRENCY, sym, 16);
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_ICURRENCY, pos, 4);
    std::string q = "\"" + utf8(sym) + "\"", n = "#,##0" + (decimals > 0 ? "." + std::string(decimals, '0') : "");
    int p = _wtoi(pos);   // 0 $1, 1 1$, 2 $ 1, 3 1 $
    return p == 0 ? q + n : p == 1 ? n + q : p == 2 ? q + " " + n : n + " " + q;
}
std::string localeDateFormat() {
    wchar_t b[64] = L"yyyy-MM-dd";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SSHORTDATE, b, 64);
    std::string s = utf8(b);
    for (auto &ch : s) if (ch == 'M') ch = 'm';
    return s;
}

static void numberFormatMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_FMTGENERAL, L"&General");
    AppendMenuW(m, MF_STRING, CM_FMTNUMBER, L"&Number  (1234.10)");
    AppendMenuW(m, MF_STRING, CM_FMTCOMMA, L"&Thousands  (1,234.10)");
    AppendMenuW(m, MF_STRING, CM_FMTCURRENCY, L"&Currency");
    AppendMenuW(m, MF_STRING, CM_FMTPERCENT, L"&Percentage");
    AppendMenuW(m, MF_STRING, CM_FMTDATE, L"&Date");
    AppendMenuW(m, MF_STRING, CM_FMTTIME, L"T&ime");
    AppendMenuW(m, MF_STRING, CM_FMTTEXT, L"Te&xt");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_FORMATCELLS, L"&More Number Formats...");
    Tool *t = nullptr;
    for (auto &x : tools) if (x.cmd == CM_FMTGENERAL) t = &x;
    POINT p{t->rc.left, t->rc.bottom};
    ClientToScreen(app.frame, &p);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(app.frame, WM_COMMAND, cmd, 0);
}

static void borderMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_BORDERBOTTOM, L"&Bottom Border");
    AppendMenuW(m, MF_STRING, CM_BORDERALL, L"&All Borders");
    AppendMenuW(m, MF_STRING, CM_BORDEROUTLINE, L"&Outside Borders");
    AppendMenuW(m, MF_STRING, CM_BORDERNONE, L"&No Border");
    Tool *t = nullptr;
    for (auto &x : tools) if (x.cmd == CM_BORDERALL) t = &x;
    POINT p{t->rc.left, t->rc.bottom};
    ClientToScreen(app.frame, &p);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(app.frame, WM_COMMAND, cmd, 0);
}

static bool pickColor(uint32_t &color) {
    static COLORREF custom[16];
    CHOOSECOLORW cc{sizeof cc};
    cc.hwndOwner = app.frame;
    cc.rgbResult = RGB((color >> 16) & 255, (color >> 8) & 255, color & 255);
    cc.lpCustColors = custom;
    cc.Flags = CC_RGBINIT | CC_FULLOPEN;
    if (!ChooseColorW(&cc)) return false;
    color = (GetRValue(cc.rgbResult) << 16) | (GetGValue(cc.rgbResult) << 8) | GetBValue(cc.rgbResult);
    return true;
}

static void openDialog() {
    if (!confirmClose()) return;
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"All Spreadsheets (*.xlsx;*.xlsm;*.csv;*.txt)\0*.xlsx;*.xlsm;*.csv;*.txt\0Excel Workbook (*.xlsx)\0*.xlsx\0CSV (*.csv)\0*.csv\0All Files (*.*)\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&of)) openFile(file);
}

static void showShortcuts() {
    MessageBoxW(app.frame,
                L"Navigation\n"
                L"  Arrows, Tab, Enter\tmove\n  Ctrl+Arrow\tedge of data\n  Shift+Arrow\textend selection\n"
                L"  Ctrl+Home / Ctrl+End\tfirst / last cell\n  Ctrl+PgUp / PgDn\tprevious / next sheet\n  Ctrl+G or F5\tgo to\n\n"
                L"Editing\n"
                L"  F2\tedit cell\n  Alt+Enter\tline break in cell\n  Ctrl+Enter\tfill selection with entry\n  F4\ttoggle $ in reference\n"
                L"  Ctrl+D / Ctrl+R\tfill down / right\n  Ctrl+; / Ctrl+Shift+;\tinsert date / time\n  Alt+=\tAutoSum\n  Delete\tclear contents\n\n"
                L"Formatting\n"
                L"  Ctrl+B / I / U / 5\tbold / italic / underline / strike\n  Ctrl+1\tformat cells\n"
                L"  Ctrl+Shift+1..5\tnumber, time, date, currency, percent\n\n"
                L"Workbook\n"
                L"  Ctrl+N / O / S, F12\tnew / open / save / save as\n  Ctrl+Z / Ctrl+Y\tundo / redo\n  Ctrl+F / Ctrl+H\tfind / replace\n"
                L"  Ctrl+Space / Shift+Space\tselect column / row\n  Ctrl+- / Ctrl+Shift++\tdelete / insert rows or columns\n"
                L"  Shift+F11\tnew sheet\n  Ctrl+Wheel\tzoom\n  F9\trecalculate",
                L"Keyboard shortcuts", MB_OK);
}

// ---------------- commands ----------------
static const LPARAM FROM_TOOLBAR = 2;   // toolbar buttons with a dropdown open it instead of applying

static void command(int id, LPARAM lp) {
    View &v = view();
    bool keepEdit = id == CM_UNDO || id == CM_REDO;
    if (app.editing && !keepEdit && id != CM_EXIT) {
        if (!gridCommitEdit(0, 0)) return;
    }
    auto toggle = [&](auto get, auto set) {
        bool val = !get(styleAt(v.r, v.c));
        applyStyle([&](Style &s) { set(s, val); });
    };
    auto align = [&](uint8_t a) {
        uint8_t val = styleAt(v.r, v.c).halign == a ? (uint8_t)H_GENERAL : a;
        applyStyle([&](Style &s) { s.halign = val; });
    };
    auto setFmt = [&](const std::string &f) { applyStyle([&](Style &s) { s.fmt = f; }); };
    switch (id) {
    case CM_NEW: if (confirmClose()) newWorkbook(); break;
    case CM_OPEN: openDialog(); break;
    case CM_SAVE: saveFile(); break;
    case CM_SAVEAS: saveAs(); break;
    case CM_EXIT: PostMessageW(app.frame, WM_CLOSE, 0, 0); break;
    case CM_UNDO: doUndo(); break;
    case CM_REDO: doRedo(); break;
    case CM_CUT: copySelection(true); break;
    case CM_COPY: copySelection(false); break;
    case CM_PASTE: pasteClipboard(0); break;
    case CM_PASTEVALUES: pasteClipboard(1); break;
    case CM_PASTEFORMATS: pasteClipboard(2); break;
    case CM_CLEARCONTENTS: clearSelection(0); break;
    case CM_CLEARFORMATS: clearSelection(1); break;
    case CM_CLEARALL: clearSelection(2); break;
    case CM_FILLDOWN: fillSelection(true); break;
    case CM_FILLRIGHT: fillSelection(false); break;
    case CM_FIND: showFindDialog(false); break;
    case CM_REPLACE: showFindDialog(true); break;
    case CM_GOTO: showGotoDialog(); break;
    case CM_SELECTALL: v.sel = {0, 0, MAXROWS - 1, MAXCOLS - 1}; refresh(); break;
    case CM_FREEZE: toggleFreeze(); break;
    case CM_ZOOMIN: gridZoom(app.zoom + 10); break;
    case CM_ZOOMOUT: gridZoom(app.zoom - 10); break;
    case CM_ZOOM100: gridZoom(100); break;
    case CM_GRIDLINES: app.gridlines = !app.gridlines; refresh(); break;
    case CM_INSROWS: insertDelete(true, true); break;
    case CM_INSCOLS: insertDelete(false, true); break;
    case CM_DELROWS: insertDelete(true, false); break;
    case CM_DELCOLS: insertDelete(false, false); break;
    case CM_INSSHEET: addSheet(); break;
    case CM_DELSHEET: deleteSheet(app.cur); break;
    case CM_RENAMESHEET: frameRenameTab(app.cur); break;
    case CM_NEXTSHEET: activateSheet(std::min(app.cur + 1, (int)app.wb.sheets.size() - 1)); break;
    case CM_PREVSHEET: activateSheet(std::max(app.cur - 1, 0)); break;
    case CM_INSDATE: case CM_INSTIME: {
        double now = nowSerial();
        std::string t = id == CM_INSDATE ? formatValue(Value::num(floor(now)), "yyyy-mm-dd") : formatValue(Value::num(now - floor(now)), "h:mm");
        gridStartEdit(wide(t), true);
        break;
    }
    case CM_FORMATCELLS: showFormatDialog(); break;
    case CM_BOLD: toggle([](const Style &s) { return s.bold; }, [](Style &s, bool b) { s.bold = b; }); break;
    case CM_ITALIC: toggle([](const Style &s) { return s.italic; }, [](Style &s, bool b) { s.italic = b; }); break;
    case CM_UNDERLINE: toggle([](const Style &s) { return s.underline; }, [](Style &s, bool b) { s.underline = b; }); break;
    case CM_STRIKE: toggle([](const Style &s) { return s.strike; }, [](Style &s, bool b) { s.strike = b; }); break;
    case CM_WRAP: toggle([](const Style &s) { return s.wrap; }, [](Style &s, bool b) { s.wrap = b; }); break;
    case CM_ALIGNLEFT: align(H_LEFT); break;
    case CM_ALIGNCENTER: align(H_CENTER); break;
    case CM_ALIGNRIGHT: align(H_RIGHT); break;
    case CM_MERGE: toggleMerge(); break;
    case CM_FILLCOLOR: { uint32_t c = app.fillColor; applyStyle([c](Style &s) { s.fill = 0x01000000 | c; }); break; }
    case CM_FONTCOLOR: { uint32_t c = app.fontColor; applyStyle([c](Style &s) { s.color = c; }); break; }
    case CM_FILLCOLORPICK: {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, L"&No Fill");
        AppendMenuW(m, MF_STRING, 2, L"&More Colors...");
        POINT p;
        GetCursorPos(&p);
        int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
        DestroyMenu(m);
        if (r == 1) applyStyle([](Style &s) { s.fill = 0; });
        else if (r == 2 && pickColor(app.fillColor)) command(CM_FILLCOLOR, 0);
        break;
    }
    case CM_FONTCOLORPICK:
        if (pickColor(app.fontColor)) command(CM_FONTCOLOR, 0);
        break;
    case CM_BORDERALL:
        if (lp == FROM_TOOLBAR) { borderMenu(); break; }
        applyStyle([](Style &s) { s.border = B_LEFT | B_RIGHT | B_TOP | B_BOTTOM; });
        break;
    case CM_BORDERNONE: applyStyle([](Style &s) { s.border = 0; }); break;
    case CM_BORDERBOTTOM: {
        int r2 = v.sel.r2;
        applyStyleAt([r2](Style &s, int r, int) { if (r == r2) s.border |= B_BOTTOM; });
        break;
    }
    case CM_BORDEROUTLINE: {
        Rect sel = v.sel;
        applyStyleAt([sel](Style &s, int r, int c) {
            if (r == sel.r1) s.border |= B_TOP;
            if (r == sel.r2) s.border |= B_BOTTOM;
            if (c == sel.c1) s.border |= B_LEFT;
            if (c == sel.c2) s.border |= B_RIGHT;
        });
        break;
    }
    case CM_FMTGENERAL: if (lp == FROM_TOOLBAR) numberFormatMenu(); else setFmt("General"); break;
    case CM_FMTNUMBER: setFmt("0.00"); break;
    case CM_FMTCOMMA: setFmt("#,##0.00"); break;
    case CM_FMTCURRENCY: setFmt(localeCurrencyFormat(2)); break;
    case CM_FMTPERCENT: setFmt("0%"); break;
    case CM_FMTDATE: setFmt(localeDateFormat()); break;
    case CM_FMTTIME: setFmt("hh:mm:ss"); break;
    case CM_FMTTEXT: setFmt("@"); break;
    case CM_DECINC: case CM_DECDEC: {
        const Cell *cl = sheet().get(v.r, v.c);
        double sample = cl && cl->v.t == VT::Num ? cl->v.n : 0;
        std::string f = adjustDecimals(styleAt(v.r, v.c).fmt, id == CM_DECINC ? 1 : -1, sample);
        setFmt(f);
        break;
    }
    case CM_FONTGROW: case CM_FONTSHRINK: {
        static const double sizes[] = {8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72};
        double cur = styleAt(v.r, v.c).size, next = cur;
        if (id == CM_FONTGROW) { for (double s : sizes) if (s > cur) { next = s; break; } if (next == cur) next = cur + 10; }
        else { for (int i = 15; i >= 0; i--) if (sizes[i] < cur) { next = sizes[i]; break; } if (next == cur) next = std::max(1.0, cur - 1); }
        applyStyle([next](Style &s) { s.size = next; });
        break;
    }
    case CM_COLWIDTH: {
        double w = std::round((sheet().cw(v.c) - 5) / 7 * 100) / 100;
        if (askNumber(L"Column Width", L"Column width (characters):", w)) setColWidth(std::max(0.0, std::round(w * 7 + 5)), false);
        break;
    }
    case CM_ROWHEIGHT: {
        double h = std::round(sheet().rh(v.r) * 0.75 * 100) / 100;
        if (askNumber(L"Row Height", L"Row height (points):", h)) setRowHeight(std::max(0.0, std::round(h * 4 / 3)), false);
        break;
    }
    case CM_AUTOFITCOL: setColWidth(0, true); break;
    case CM_AUTOFITROW: setRowHeight(0, true); break;
    case CM_HIDEROWS: hideSelection(true, true); break;
    case CM_HIDECOLS: hideSelection(false, true); break;
    case CM_UNHIDEROWS: hideSelection(true, false); break;
    case CM_UNHIDECOLS: hideSelection(false, false); break;
    case CM_SORTASC: sortSelection(true); break;
    case CM_SORTDESC: sortSelection(false); break;
    case CM_AUTOSUM: autoSum(); break;
    case CM_RECALC: app.wb.recalc(); refresh(); break;
    case CM_SHORTCUTS: showShortcuts(); break;
    case CM_ABOUT:
        MessageBoxW(app.frame, L"Kalkylark 1.0\n\nA fast, lightweight spreadsheet for Windows.\nOpens and saves Excel (.xlsx) and CSV files.\n\nUses miniz and pugixml (MIT licensed).", L"About Kalkylark", MB_ICONINFORMATION);
        break;
    }
    SetFocus(app.editing ? app.cellEdit : app.grid);
}

// ---------------- menus & accelerators ----------------
static HMENU buildMenu() {
    HMENU bar = CreateMenu();
    auto popup = [&](const wchar_t *name, std::initializer_list<std::pair<int, const wchar_t *>> items) {
        HMENU m = CreatePopupMenu();
        for (auto &it : items) {
            if (it.first == 0) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            else AppendMenuW(m, MF_STRING, it.first, it.second);
        }
        AppendMenuW(bar, MF_POPUP, (UINT_PTR)m, name);
        return m;
    };
    popup(L"&File", {{CM_NEW, L"&New\tCtrl+N"}, {CM_OPEN, L"&Open...\tCtrl+O"}, {CM_SAVE, L"&Save\tCtrl+S"},
                     {CM_SAVEAS, L"Save &As...\tF12"}, {0, nullptr}, {CM_EXIT, L"E&xit"}});
    HMENU edit = popup(L"&Edit", {{CM_UNDO, L"&Undo\tCtrl+Z"}, {CM_REDO, L"&Redo\tCtrl+Y"}, {0, nullptr},
                                  {CM_CUT, L"Cu&t\tCtrl+X"}, {CM_COPY, L"&Copy\tCtrl+C"}, {CM_PASTE, L"&Paste\tCtrl+V"},
                                  {CM_PASTEVALUES, L"Paste &Values\tCtrl+Shift+V"}, {CM_PASTEFORMATS, L"Paste F&ormatting"}, {0, nullptr},
                                  {CM_FILLDOWN, L"Fill &Down\tCtrl+D"}, {CM_FILLRIGHT, L"Fill R&ight\tCtrl+R"}, {0, nullptr},
                                  {CM_CLEARCONTENTS, L"Clear Co&ntents\tDel"}, {CM_CLEARFORMATS, L"Clear For&mats"}, {CM_CLEARALL, L"Clear &All"}, {0, nullptr},
                                  {CM_FIND, L"&Find...\tCtrl+F"}, {CM_REPLACE, L"R&eplace...\tCtrl+H"}, {CM_GOTO, L"&Go To...\tCtrl+G"},
                                  {CM_SELECTALL, L"Select A&ll\tCtrl+A"}});
    (void)edit;
    popup(L"&View", {{CM_FREEZE, L"&Freeze Panes"}, {CM_GRIDLINES, L"&Gridlines"}, {0, nullptr},
                     {CM_ZOOMIN, L"Zoom &In"}, {CM_ZOOMOUT, L"Zoom &Out"}, {CM_ZOOM100, L"&100%"}});
    popup(L"&Insert", {{CM_INSROWS, L"&Rows\tCtrl+Shift++"}, {CM_INSCOLS, L"&Columns"}, {CM_INSSHEET, L"&Sheet\tShift+F11"}, {0, nullptr},
                       {CM_AUTOSUM, L"&AutoSum\tAlt+="}, {CM_INSDATE, L"Today's &Date\tCtrl+;"}, {CM_INSTIME, L"Current &Time\tCtrl+Shift+;"}});
    popup(L"F&ormat", {{CM_FORMATCELLS, L"&Cells...\tCtrl+1"}, {0, nullptr},
                       {CM_BOLD, L"&Bold\tCtrl+B"}, {CM_ITALIC, L"&Italic\tCtrl+I"}, {CM_UNDERLINE, L"&Underline\tCtrl+U"}, {CM_STRIKE, L"&Strikethrough\tCtrl+5"}, {0, nullptr},
                       {CM_WRAP, L"&Wrap Text"}, {CM_MERGE, L"&Merge && Center"}, {0, nullptr},
                       {CM_COLWIDTH, L"Column &Width..."}, {CM_AUTOFITCOL, L"AutoFit Co&lumn Width"},
                       {CM_ROWHEIGHT, L"Row &Height..."}, {CM_AUTOFITROW, L"AutoFit R&ow Height"}, {0, nullptr},
                       {CM_HIDEROWS, L"Hide Rows"}, {CM_UNHIDEROWS, L"Unhide Rows"}, {CM_HIDECOLS, L"Hide Columns"}, {CM_UNHIDECOLS, L"Unhide Columns"}, {0, nullptr},
                       {CM_DELROWS, L"&Delete Rows\tCtrl+-"}, {CM_DELCOLS, L"Delete Col&umns"}, {CM_DELSHEET, L"Delete S&heet"}, {CM_RENAMESHEET, L"&Rename Sheet"}});
    popup(L"&Data", {{CM_SORTASC, L"Sort &A to Z"}, {CM_SORTDESC, L"Sort &Z to A"}, {0, nullptr}, {CM_RECALC, L"&Calculate Now\tF9"}});
    popup(L"&Help", {{CM_SHORTCUTS, L"&Keyboard Shortcuts"}, {CM_ABOUT, L"&About Kalkylark"}});
    return bar;
}

static HACCEL buildAccel() {
    ACCEL a[] = {
        {FCONTROL | FVIRTKEY, 'N', CM_NEW}, {FCONTROL | FVIRTKEY, 'O', CM_OPEN}, {FCONTROL | FVIRTKEY, 'S', CM_SAVE},
        {FVIRTKEY, VK_F12, CM_SAVEAS}, {FCONTROL | FVIRTKEY, 'Z', CM_UNDO}, {FCONTROL | FVIRTKEY, 'Y', CM_REDO},
        {FCONTROL | FVIRTKEY, 'X', CM_CUT}, {FCONTROL | FVIRTKEY, 'C', CM_COPY}, {FCONTROL | FVIRTKEY, 'V', CM_PASTE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'V', CM_PASTEVALUES}, {FCONTROL | FVIRTKEY, VK_INSERT, CM_COPY}, {FSHIFT | FVIRTKEY, VK_INSERT, CM_PASTE},
        {FCONTROL | FVIRTKEY, 'D', CM_FILLDOWN}, {FCONTROL | FVIRTKEY, 'R', CM_FILLRIGHT},
        {FCONTROL | FVIRTKEY, 'F', CM_FIND}, {FCONTROL | FVIRTKEY, 'H', CM_REPLACE}, {FCONTROL | FVIRTKEY, 'G', CM_GOTO}, {FVIRTKEY, VK_F5, CM_GOTO},
        {FCONTROL | FVIRTKEY, 'A', CM_SELECTALL}, {FCONTROL | FVIRTKEY, 'B', CM_BOLD}, {FCONTROL | FVIRTKEY, 'I', CM_ITALIC},
        {FCONTROL | FVIRTKEY, 'U', CM_UNDERLINE}, {FCONTROL | FVIRTKEY, '5', CM_STRIKE}, {FCONTROL | FVIRTKEY, '1', CM_FORMATCELLS},
        {FCONTROL | FVIRTKEY, VK_OEM_1, CM_INSDATE}, {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_1, CM_INSTIME},
        {FSHIFT | FVIRTKEY, VK_F11, CM_INSSHEET}, {FALT | FVIRTKEY, VK_OEM_PLUS, CM_AUTOSUM}, {FALT | FSHIFT | FVIRTKEY, '0', CM_AUTOSUM},
        {FCONTROL | FVIRTKEY, VK_OEM_MINUS, CM_DELROWS}, {FCONTROL | FVIRTKEY, VK_SUBTRACT, CM_DELROWS},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PLUS, CM_INSROWS}, {FCONTROL | FVIRTKEY, VK_ADD, CM_INSROWS},
        {FCONTROL | FSHIFT | FVIRTKEY, '1', CM_FMTCOMMA}, {FCONTROL | FSHIFT | FVIRTKEY, '2', CM_FMTTIME},
        {FCONTROL | FSHIFT | FVIRTKEY, '3', CM_FMTDATE}, {FCONTROL | FSHIFT | FVIRTKEY, '4', CM_FMTCURRENCY},
        {FCONTROL | FSHIFT | FVIRTKEY, '5', CM_FMTPERCENT}, {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_3, CM_FMTGENERAL},
        {FVIRTKEY, VK_F9, CM_RECALC},
    };
    return CreateAcceleratorTableW(a, sizeof a / sizeof *a);
}

// Ctrl+- / Ctrl+Shift++ act on rows or columns depending on what is selected.
static int structuralTarget(int cmd) {
    View &v = view();
    bool wholeCols = v.sel.r1 == 0 && v.sel.r2 == MAXROWS - 1;
    if (cmd == CM_DELROWS && wholeCols) return CM_DELCOLS;
    if (cmd == CM_INSROWS && wholeCols) return CM_INSCOLS;
    return cmd;
}

// ---------------- sheet tab rename ----------------
static LRESULT CALLBACK tabEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    auto finish = [&](bool ok) {
        int i = renaming;
        renaming = -1;
        if (ok && i >= 0) {
            int n = GetWindowTextLengthW(h);
            std::wstring t(n + 1, 0);
            GetWindowTextW(h, &t[0], n + 1);
            t.resize(n);
            ShowWindow(h, SW_HIDE);
            if (!renameSheet(i, utf8(t))) return;
        }
        ShowWindow(h, SW_HIDE);
        SetFocus(app.grid);
        frameRefresh();
    };
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { finish(true); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { finish(false); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    if (msg == WM_KILLFOCUS && renaming >= 0) finish(true);
    return DefSubclassProc(h, msg, wp, lp);
}

void frameRenameTab(int i) {
    if (i < 0 || i >= (int)tabRects.size()) return;
    RECT r = tabRects[i];
    renaming = i;
    SetWindowTextW(tabEdit, wide(app.wb.sheets[i].name).c_str());
    SetWindowPos(tabEdit, HWND_TOP, r.left + 2, r.top + 3, std::max((int)(r.right - r.left), dpiScale(90)), r.bottom - r.top - 5, SWP_SHOWWINDOW);
    SetFocus(tabEdit);
    SendMessageW(tabEdit, EM_SETSEL, 0, -1);
}

static void tabMenu(int i, POINT p) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_INSSHEET, L"&Insert Sheet");
    AppendMenuW(m, MF_STRING, CM_DELSHEET, L"&Delete");
    AppendMenuW(m, MF_STRING, CM_RENAMESHEET, L"&Rename");
    ClientToScreen(app.frame, &p);
    activateSheet(i);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (cmd) command(cmd, 0);
}

// ---------------- name box ----------------
static LRESULT CALLBACK nameBoxProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        int n = GetWindowTextLengthW(h);
        std::wstring t(n + 1, 0);
        GetWindowTextW(h, &t[0], n + 1);
        t.resize(n);
        if (goToReference(utf8(t))) SetFocus(app.grid);
        else MessageBoxW(app.frame, L"Enter a cell reference such as B7 or a range such as A1:D20.", L"Kalkylark", MB_ICONINFORMATION);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { SetFocus(app.grid); frameRefresh(); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    if (msg == WM_SETFOCUS) PostMessageW(h, EM_SETSEL, 0, -1);
    return DefSubclassProc(h, msg, wp, lp);
}

// Font / size combo: apply on pick or Enter.
static LRESULT CALLBACK comboEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        SendMessageW(app.frame, WM_COMMAND, MAKEWPARAM(id, CB_ENTER), (LPARAM)GetParent(h));
        SetFocus(app.grid);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { SetFocus(app.grid); frameRefresh(); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

// Installed fonts are listed on first use; enumerating them at startup costs hundreds of ms.
void ensureFontList() {
    if (SendMessageW(app.fontBox, CB_GETCOUNT, 0, 0) > 0) return;
    std::vector<std::wstring> names;
    HDC dc = GetDC(nullptr);
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW *f, const TEXTMETRICW *, DWORD, LPARAM p) -> int {
        if (f->lfFaceName[0] != L'@') ((std::vector<std::wstring> *)p)->push_back(f->lfFaceName);
        return 1;
    }, (LPARAM)&names, 0);
    ReleaseDC(nullptr, dc);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    for (auto &n : names) SendMessageW(app.fontBox, CB_ADDSTRING, 0, (LPARAM)n.c_str());
}

// ---------------- window procedure ----------------
static int toolAt(POINT p) {
    for (int i = 0; i < NTOOLS; i++)
        if (tools[i].width > 0 && PtInRect(&tools[i].rc, p)) return i;
    return -1;
}

static void saveWindowPlacement() {
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(app.frame, &wp);
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Kalkylark", L"window", REG_BINARY, &wp, sizeof wp);
}

static LRESULT CALLBACK frameProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        app.frame = h;
        HFONT f = uiFontPx(dpiScale(14));
        app.nameBox = CreateWindowExW(0, L"EDIT", L"A1", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)9, app.inst, nullptr);
        app.formulaEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)10, app.inst, nullptr);
        app.fontBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWN | CBS_SORT | CBS_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)11, app.inst, nullptr);
        app.sizeBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)12, app.inst, nullptr);
        for (HWND w : {app.nameBox, app.formulaEdit, app.fontBox, app.sizeBox}) SendMessageW(w, WM_SETFONT, (WPARAM)f, FALSE);
        SetWindowSubclass(app.nameBox, nameBoxProc, 1, 0);
        gridSubclassEdit(app.formulaEdit);
        COMBOBOXINFO ci{sizeof ci};
        if (GetComboBoxInfo(app.fontBox, &ci)) SetWindowSubclass(ci.hwndItem, comboEditProc, 11, 0);
        if (GetComboBoxInfo(app.sizeBox, &ci)) SetWindowSubclass(ci.hwndItem, comboEditProc, 12, 0);
        for (int s : {8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72})
            SendMessageW(app.sizeBox, CB_ADDSTRING, 0, (LPARAM)std::to_wstring(s).c_str());
        CreateWindowExW(0, L"KalkylarkGrid", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_CLIPCHILDREN, 0, 0, 0, 0, h, nullptr, app.inst, nullptr);
        tabEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 0, 0, h, nullptr, app.inst, nullptr);
        SendMessageW(tabEdit, WM_SETFONT, (WPARAM)uiFontPx(dpiScale(13)), FALSE);
        SetWindowSubclass(tabEdit, tabEditProc, 1, 0);
        tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, h, nullptr, app.inst, nullptr);
        for (int i = 0; i < NTOOLS; i++) {
            if (!tools[i].tip || tools[i].width <= 0) continue;
            TOOLINFOW ti{sizeof ti};
            ti.uFlags = TTF_SUBCLASS;
            ti.hwnd = h;
            ti.uId = i + 1;
            ti.lpszText = (LPWSTR)tools[i].tip;
            SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
        menuBar = buildMenu();
        SetMenu(h, menuBar);
        DragAcceptFiles(h, TRUE);
        return 0;
    }
    case WM_SIZE:
        layoutFrame();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize = {dpiScale(480), dpiScale(320)};
        return 0;
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        HFONT f = uiFontPx(dpiScale(14));
        for (HWND w : {app.nameBox, app.formulaEdit, app.fontBox, app.sizeBox}) SendMessageW(w, WM_SETFONT, (WPARAM)f, TRUE);
        layoutFrame();
        refresh();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintFrame(dc, ps.rcPaint);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int t = toolAt(p);
        if (t != hoverTool) {
            hoverTool = t;
            InvalidateRect(h, &rcToolbar, FALSE);
            TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, h};
            TrackMouseEvent(&tme);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        hoverTool = -1;
        InvalidateRect(h, &rcToolbar, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int t = toolAt(p);
        if (t >= 0 && toolEnabled(tools[t].cmd)) {
            pressedTool = t;
            InvalidateRect(h, &rcToolbar, FALSE);
            UpdateWindow(h);
            pressedTool = -1;
            command(tools[t].cmd, FROM_TOOLBAR);
            InvalidateRect(h, &rcToolbar, FALSE);
            return 0;
        }
        for (int i = 0; i < (int)tabRects.size(); i++)
            if (PtInRect(&tabRects[i], p)) { activateSheet(i); SetFocus(app.grid); return 0; }
        if (PtInRect(&rcAddTab, p)) { addSheet(); return 0; }
        if (PtInRect(&rcZoomIn, p)) { gridZoom(app.zoom + 10); return 0; }
        if (PtInRect(&rcZoomOut, p)) { gridZoom(app.zoom - 10); return 0; }
        if (PtInRect(&rcZoomText, p)) { gridZoom(100); return 0; }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (int i = 0; i < (int)tabRects.size(); i++)
            if (PtInRect(&tabRects[i], p)) { activateSheet(i); frameRenameTab(i); return 0; }
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (int i = 0; i < (int)tabRects.size(); i++)
            if (PtInRect(&tabRects[i], p)) { tabMenu(i, p); return 0; }
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if ((HWND)lp == app.formulaEdit) {
            if (code == EN_CHANGE && app.editing && !app.syncing) gridSyncEdits(app.formulaEdit);
            return 0;
        }
        if ((HWND)lp == app.fontBox || (HWND)lp == app.sizeBox) {
            HWND box = (HWND)lp;
            if (code == CBN_SELENDOK || code == CB_ENTER) {
                wchar_t b[128] = L"";
                int i = (int)SendMessageW(box, CB_GETCURSEL, 0, 0);
                if (code == CBN_SELENDOK && i >= 0) SendMessageW(box, CB_GETLBTEXT, i, (LPARAM)b);
                else GetWindowTextW(box, b, 128);
                if (app.editing) gridCommitEdit(0, 0);
                if (box == app.fontBox && b[0]) { std::string n = utf8(b); applyStyle([n](Style &s) { s.font = n; }); }
                double sz = _wtof(b);
                if (box == app.sizeBox && sz >= 1 && sz <= 409) applyStyle([sz](Style &s) { s.size = sz; });
            } else if (code == CBN_DROPDOWN && box == app.fontBox) ensureFontList();
            else if (code == CBN_CLOSEUP) SetFocus(app.grid);
            return 0;
        }
        if (lp == 0) command(structuralTarget(id), 0);
        return 0;
    }
    case WM_INITMENUPOPUP: {
        HMENU m = (HMENU)wp;
        EnableMenuItem(m, CM_UNDO, app.undo.empty() ? MF_GRAYED : MF_ENABLED);
        EnableMenuItem(m, CM_REDO, app.redo.empty() ? MF_GRAYED : MF_ENABLED);
        CheckMenuItem(m, CM_FREEZE, sheet().freezeR || sheet().freezeC ? MF_CHECKED : MF_UNCHECKED);
        CheckMenuItem(m, CM_GRIDLINES, app.gridlines ? MF_CHECKED : MF_UNCHECKED);
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t file[MAX_PATH];
        if (DragQueryFileW((HDROP)wp, 0, file, MAX_PATH) && confirmClose()) openFile(file);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_SETFOCUS:
        SetFocus(app.editing ? app.cellEdit : app.grid);
        return 0;
    case WM_CLOSE:
        if (!confirmClose()) return 0;
        saveWindowPlacement();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);
    app.inst = inst;
    app.wb.sheets.resize(1);
    app.wb.sheets[0].name = "Sheet1";
    app.views.resize(1);
    registerGrid();
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = frameProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Kalkylark";
    RegisterClassW(&wc);
    int w = MulDiv(1200, GetDpiForSystem(), 96), h = MulDiv(760, GetDpiForSystem(), 96);
    HWND frame = CreateWindowExW(0, L"Kalkylark", L"Kalkylark", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
    WINDOWPLACEMENT wpl{};
    DWORD sz = sizeof wpl;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Kalkylark", L"window", RRF_RT_REG_BINARY, nullptr, &wpl, &sz) == ERROR_SUCCESS &&
        sz == sizeof wpl && MonitorFromRect(&wpl.rcNormalPosition, MONITOR_DEFAULTTONULL)) {
        wpl.showCmd = wpl.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        if (show == SW_SHOWMINIMIZED || show == SW_MINIMIZE) wpl.showCmd = (UINT)show;
        SetWindowPlacement(frame, &wpl);
    } else ShowWindow(frame, show);
    newWorkbook();
    int argc;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1) openFile(argv[1]);
    LocalFree(argv);
    accel = buildAccel();
    SetFocus(app.grid);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (g_findDlg && IsDialogMessageW(g_findDlg, &msg)) continue;
        HWND f = GetFocus();
        bool gridFocus = f == app.grid || f == app.frame;
        if (gridFocus && TranslateAcceleratorW(frame, accel, &msg)) continue;
        if (!gridFocus && app.editing && msg.message == WM_KEYDOWN && (msg.wParam == 'S' || msg.wParam == 'B' || msg.wParam == 'I' || msg.wParam == 'U') && GetKeyState(VK_CONTROL) < 0) {
            if (TranslateAcceleratorW(frame, accel, &msg)) continue;   // a few commands also work while editing
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
