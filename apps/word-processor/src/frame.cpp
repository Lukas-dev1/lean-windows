// frame.cpp - main window: toolbar, page canvas, status bar, menus and WinMain.
#include "app.h"
#include <commctrl.h>
#include <commdlg.h>
#include <richole.h>
#include <shellapi.h>
#include <tom.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "comdlg32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "ole32")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static const COLORREF C_BAR = RGB(243, 243, 243), C_HOVER = RGB(224, 224, 224), C_ON = RGB(204, 222, 245), C_PRESS = RGB(200, 200, 200),
                      C_TEXT = RGB(38, 38, 38), C_ACCENT = RGB(43, 87, 154), C_LINE = RGB(212, 212, 212), C_CANVAS = RGB(229, 229, 229);
static const int ID_FONT = 11, ID_SIZE = 12, ID_STYLE = 13, ID_EDITOR = 20;
static const int CB_ENTER = 0x7000;          // private notification: Enter pressed in a combo's edit
static const LPARAM FROM_TOOLBAR = 2;        // toolbar buttons with a dropdown open it instead of applying

static int dpi = 96;
int dpiScale(int px) { return MulDiv(px, dpi, 96); }

// ---------------- toolbar model ----------------
enum Draw { D_GLYPH, D_TEXT, D_ICON };
struct Tool {
    int cmd;
    int row;
    Draw draw;
    const wchar_t *s;      // glyph code point or text
    const wchar_t *tip;
    int width;             // 96-dpi px; 0 separator; -1 font box; -2 size box; -3 style box
    RECT rc;
};
static Tool tools[] = {
    {CM_NEW, 0, D_GLYPH, L"\xE8A5", L"New document (Ctrl+N)", 32},
    {CM_OPEN, 0, D_GLYPH, L"\xE8E5", L"Open (Ctrl+O)", 32},
    {CM_SAVE, 0, D_GLYPH, L"\xE74E", L"Save (Ctrl+S)", 32},
    {CM_PRINT, 0, D_GLYPH, L"\xE749", L"Print (Ctrl+P)", 32},
    {0, 0, D_TEXT, nullptr, nullptr, 0},
    {CM_UNDO, 0, D_GLYPH, L"\xE7A7", L"Undo (Ctrl+Z)", 32},
    {CM_REDO, 0, D_GLYPH, L"\xE7A6", L"Redo (Ctrl+Y)", 32},
    {0, 0, D_TEXT, nullptr, nullptr, 0},
    {0, 0, D_TEXT, nullptr, L"Font (Ctrl+Shift+F)", -1},
    {0, 0, D_TEXT, nullptr, L"Font size", -2},
    {CM_FONTGROW, 0, D_TEXT, L"A\x25B4", L"Increase font size (Ctrl+Shift+>)", 30},
    {CM_FONTSHRINK, 0, D_TEXT, L"A\x25BE", L"Decrease font size (Ctrl+Shift+<)", 30},
    {CM_CLEARFMT, 0, D_ICON, nullptr, L"Clear all formatting", 30},
    {0, 0, D_TEXT, nullptr, nullptr, 0},
    {CM_BULLETS, 0, D_ICON, nullptr, L"Bullets (Ctrl+Shift+L)", 32},
    {CM_NUMBERING, 0, D_ICON, nullptr, L"Numbering", 32},
    {CM_NUMBERINGPICK, 0, D_TEXT, L"\x25BE", L"Numbering formats", 14},
    {CM_OUTDENT, 0, D_ICON, nullptr, L"Decrease indent (Ctrl+Shift+M)", 32},
    {CM_INDENT, 0, D_ICON, nullptr, L"Increase indent (Ctrl+M)", 32},
    {0, 0, D_TEXT, nullptr, nullptr, 0},
    {0, 0, D_TEXT, nullptr, L"Styles", -3},
    {0, 0, D_TEXT, nullptr, nullptr, 0},
    {CM_FIND, 0, D_GLYPH, L"\xE721", L"Find (Ctrl+F)", 32},
    {CM_REPLACE, 0, D_TEXT, L"ab\x2192" L"ac", L"Replace (Ctrl+H)", 40},

    {CM_CUT, 1, D_GLYPH, L"\xE8C6", L"Cut (Ctrl+X)", 32},
    {CM_COPY, 1, D_GLYPH, L"\xE8C8", L"Copy (Ctrl+C)", 32},
    {CM_PASTE, 1, D_GLYPH, L"\xE77F", L"Paste (Ctrl+V)", 32},
    {0, 1, D_TEXT, nullptr, nullptr, 0},
    {CM_BOLD, 1, D_TEXT, L"B", L"Bold (Ctrl+B)", 30},
    {CM_ITALIC, 1, D_TEXT, L"I", L"Italic (Ctrl+I)", 30},
    {CM_UNDERLINE, 1, D_TEXT, L"U", L"Underline (Ctrl+U)", 30},
    {CM_STRIKE, 1, D_TEXT, L"ab", L"Strikethrough", 30},
    {CM_SUBSCRIPT, 1, D_TEXT, L"x\x2082", L"Subscript (Ctrl+=)", 30},
    {CM_SUPERSCRIPT, 1, D_TEXT, L"x\x00B2", L"Superscript (Ctrl+Shift++)", 30},
    {CM_HIGHLIGHT, 1, D_ICON, nullptr, L"Text highlight color", 30},
    {CM_HIGHLIGHTPICK, 1, D_TEXT, L"\x25BE", L"Choose highlight color", 14},
    {CM_FONTCOLOR, 1, D_ICON, nullptr, L"Font color", 30},
    {CM_FONTCOLORPICK, 1, D_TEXT, L"\x25BE", L"Choose font color", 14},
    {0, 1, D_TEXT, nullptr, nullptr, 0},
    {CM_ALIGNLEFT, 1, D_ICON, nullptr, L"Align left (Ctrl+L)", 30},
    {CM_ALIGNCENTER, 1, D_ICON, nullptr, L"Center (Ctrl+E)", 30},
    {CM_ALIGNRIGHT, 1, D_ICON, nullptr, L"Align right (Ctrl+R)", 30},
    {CM_JUSTIFY, 1, D_ICON, nullptr, L"Justify (Ctrl+J)", 30},
    {CM_LINESPACING, 1, D_ICON, nullptr, L"Line and paragraph spacing", 38},
    {0, 1, D_TEXT, nullptr, nullptr, 0},
    {CM_INSPICTURE, 1, D_ICON, nullptr, L"Insert picture", 32},
    {CM_INSTABLE, 1, D_ICON, nullptr, L"Insert table", 32},
    {CM_INSLINK, 1, D_GLYPH, L"\xE71B", L"Insert link (Ctrl+K)", 32},
    {CM_PAGEBREAK, 1, D_ICON, nullptr, L"Page break (Ctrl+Enter)", 32},
};
static const int NTOOLS = sizeof tools / sizeof *tools;

static HWND tip;
static int hoverTool = -1, pressedTool = -1;
static RECT rcToolbar, rcStatus, rcZoomOut, rcZoomIn, rcZoomText, rcWords, rcPageInfo;
static HACCEL accel;
static std::vector<int> styleItems;   // style index of each style-box entry
static int styleCount = -1;
static RECT pageRect;                 // page column in canvas coordinates

// cached formatting at the caret, for the toolbar
static CHARFORMAT2W curChar;
static PARAFORMAT2 curPara;
static int curStyle;

static HFONT uiFontPx(int px, int weight = FW_NORMAL, const wchar_t *face = L"Segoe UI", bool italic = false, bool underline = false, bool strike = false) {
    struct Key { int px, w; std::wstring f; bool i, u, s; HFONT h; };
    static std::vector<Key> cache;
    for (auto &k : cache)
        if (k.px == px && k.w == weight && k.f == face && k.i == italic && k.u == underline && k.s == strike) return k.h;
    HFONT h = CreateFontW(-px, 0, 0, 0, weight, italic, underline, strike, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    cache.push_back({px, weight, face, italic, underline, strike, h});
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
static void fillRect(HDC dc, RECT r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
static COLORREF cref(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

// ---------------- toolbar state ----------------
static bool toolOn(int cmd) {
    DWORD m = curChar.dwMask, e = curChar.dwEffects;
    bool numbered = (curPara.dwMask & PFM_NUMBERING) && curPara.wNumbering;
    switch (cmd) {
    case CM_BOLD: return (m & CFM_BOLD) && (e & CFE_BOLD);
    case CM_ITALIC: return (m & CFM_ITALIC) && (e & CFE_ITALIC);
    case CM_UNDERLINE: return (m & CFM_UNDERLINE) && (e & CFE_UNDERLINE);
    case CM_STRIKE: return (m & CFM_STRIKEOUT) && (e & CFE_STRIKEOUT);
    case CM_SUBSCRIPT: return (m & CFM_SUBSCRIPT) && (e & CFE_SUBSCRIPT);
    case CM_SUPERSCRIPT: return (m & CFM_SUPERSCRIPT) && (e & CFE_SUPERSCRIPT);
    case CM_ALIGNLEFT: return (curPara.dwMask & PFM_ALIGNMENT) && curPara.wAlignment == PFA_LEFT;
    case CM_ALIGNCENTER: return (curPara.dwMask & PFM_ALIGNMENT) && curPara.wAlignment == PFA_CENTER;
    case CM_ALIGNRIGHT: return (curPara.dwMask & PFM_ALIGNMENT) && curPara.wAlignment == PFA_RIGHT;
    case CM_JUSTIFY: return (curPara.dwMask & PFM_ALIGNMENT) && curPara.wAlignment == PFA_JUSTIFY;
    case CM_BULLETS: return numbered && curPara.wNumbering == PFN_BULLET;
    case CM_NUMBERING: return numbered && curPara.wNumbering != PFN_BULLET;
    }
    return false;
}
static bool toolEnabled(int cmd) {
    if (!app.re) return true;
    if (cmd == CM_UNDO) return SendMessageW(app.re, EM_CANUNDO, 0, 0) != 0;
    if (cmd == CM_REDO) return SendMessageW(app.re, EM_CANREDO, 0, 0) != 0;
    return true;
}

// ---------------- layout ----------------
static int toolbarHeight() { return dpiScale(2 * 36 + 10); }

void frameLayout() {
    if (!app.frame) return;
    RECT rc;
    GetClientRect(app.frame, &rc);
    int tb = toolbarHeight(), sb = dpiScale(26);
    rcToolbar = {0, 0, rc.right, tb};
    rcStatus = {0, rc.bottom - sb, rc.right, rc.bottom};
    int pad = dpiScale(4);
    int xs[2] = {dpiScale(8), dpiScale(8)};
    for (int i = 0; i < NTOOLS; i++) {
        Tool &t = tools[i];
        int &x = xs[t.row];
        int top = dpiScale(5) + t.row * dpiScale(36), bottom = top + dpiScale(34);
        if (t.width == 0) { t.rc = {x + pad / 2, top + dpiScale(6), x + pad / 2 + 1, bottom - dpiScale(6)}; x += pad * 2; continue; }
        if (t.width < 0) {
            int w = dpiScale(t.width == -1 ? 168 : t.width == -2 ? 56 : 150);
            HWND box = t.width == -1 ? app.fontBox : t.width == -2 ? app.sizeBox : app.styleBox;
            t.rc = {x, top + dpiScale(5), x + w, bottom};
            MoveWindow(box, x, top + dpiScale(5), w, dpiScale(400), TRUE);
            x += w + dpiScale(4);
            continue;
        }
        t.rc = {x, top, x + dpiScale(t.width), bottom};
        x += dpiScale(t.width) + dpiScale(1);
    }
    for (int i = 0; i < NTOOLS; i++) {
        TOOLINFOW ti{sizeof ti};
        ti.hwnd = app.frame;
        ti.uId = i + 1;
        ti.rect = tools[i].rc;
        SendMessageW(tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
    int ch = std::max(0, (int)(rcStatus.top - tb));
    MoveWindow(app.canvas, 0, tb, rc.right, ch, TRUE);

    // page column: the page width at the current zoom, centred; narrower windows wrap to fit
    RECT cc;
    GetClientRect(app.canvas, &cc);
    const Section &s = app.doc.sect;
    double scale = dpi / 1440.0 * app.zoom / 100.0;
    int pageW = (int)std::lround(s.w * scale);
    int ml = (int)std::lround(s.left * scale), mr = (int)std::lround(s.right * scale);
    int avail = std::max(dpiScale(120), (int)cc.right - dpiScale(40));
    if (pageW > avail) {   // narrower than the page: keep the margins, wrap the text to what fits
        if (avail - ml - mr < dpiScale(60)) ml = mr = dpiScale(12);
        pageW = avail;
    }
    int gap = dpiScale(18);
    int x = std::max(dpiScale(20), (int)(cc.right - pageW) / 2);
    pageRect = {x, gap, x + pageW, std::max(gap + 1, (int)cc.bottom)};
    MoveWindow(app.page, pageRect.left, pageRect.top, pageW, pageRect.bottom - pageRect.top, TRUE);
    int sbw = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
    MoveWindow(app.re, 0, 0, pageW + sbw, pageRect.bottom - pageRect.top, TRUE);
    SendMessageW(app.re, EM_SETZOOM, app.zoom, 100);
    SendMessageW(app.re, EM_SETTARGETDEVICE, 0, 0);   // wrap at the formatting rectangle (the text width at this zoom)
    RECT fr{ml, (int)std::lround(std::min(s.top, 1440) * scale * 0.5), pageW - mr, pageRect.bottom - pageRect.top};
    SendMessageW(app.re, EM_SETRECT, 0, (LPARAM)&fr);
    InvalidateRect(app.canvas, nullptr, TRUE);
    InvalidateRect(app.frame, nullptr, FALSE);
}

// ---------------- scrolling: the canvas scrollbar mirrors the (hidden) editor scrollbar ----------------
static void syncScroll() {
    SCROLLINFO si{sizeof si, SIF_ALL};
    if (!GetScrollInfo(app.re, SB_VERT, &si)) { si.nMin = si.nMax = si.nPos = 0; si.nPage = 1; }
    si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
    SetScrollInfo(app.canvas, SB_VERT, &si, TRUE);
}

// ---------------- status ----------------
static void paintStatus(HDC dc, const RECT &rc) {
    fillRect(dc, rcStatus, RGB(240, 240, 240));
    fillRect(dc, {0, rcStatus.top, rc.right, rcStatus.top + 1}, C_LINE);
    SelectObject(dc, uiFontPx(dpiScale(12)));
    SetTextColor(dc, RGB(70, 70, 70));
    wchar_t b[96];
    swprintf(b, 96, L"Page %d of %d", app.page1, app.pages);
    RECT r = rcStatus;
    r.left += dpiScale(12);
    SIZE sz;
    GetTextExtentPoint32W(dc, b, (int)wcslen(b), &sz);
    rcPageInfo = {r.left, rcStatus.top, r.left + sz.cx, rcStatus.bottom};
    DrawTextW(dc, b, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    r.left += sz.cx + dpiScale(24);
    if (app.selWords >= 0) swprintf(b, 96, L"%d of %d words", app.selWords, app.words);
    else swprintf(b, 96, app.words == 1 ? L"%d word" : L"%d words", app.words);
    GetTextExtentPoint32W(dc, b, (int)wcslen(b), &sz);
    rcWords = {r.left, rcStatus.top, r.left + sz.cx, rcStatus.bottom};
    DrawTextW(dc, b, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (!app.doc.kept.empty()) {
        r.left += sz.cx + dpiScale(24);
        DrawTextW(dc, L"Headers and footers are kept, not shown", -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    int zx = rc.right - dpiScale(12);
    rcZoomIn = {zx - dpiScale(22), rcStatus.top, zx, rcStatus.bottom};
    rcZoomText = {rcZoomIn.left - dpiScale(50), rcStatus.top, rcZoomIn.left, rcStatus.bottom};
    rcZoomOut = {rcZoomText.left - dpiScale(22), rcStatus.top, rcZoomText.left, rcStatus.bottom};
    SelectObject(dc, uiFontPx(dpiScale(14)));
    DrawTextW(dc, L"\x2212", -1, &rcZoomOut, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, L"+", -1, &rcZoomIn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, uiFontPx(dpiScale(12)));
    DrawTextW(dc, (std::to_wstring(app.zoom) + L"%").c_str(), -1, &rcZoomText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// ---------------- toolbar icons ----------------
static void line(HDC dc, int x1, int y1, int x2, int y2) {
    MoveToEx(dc, x1, y1, nullptr);
    LineTo(dc, x2, y2);
}
static void drawIcon(HDC dc, const Tool &t, COLORREF fg) {
    RECT r = t.rc;
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, u = dpiScale(1);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, dpiScale(1) + (dpi >= 144 ? 1 : 0)), fg);
    HGDIOBJ old = SelectObject(dc, pen);
    auto lines = [&](int x0, std::initializer_list<std::pair<int, int>> ls) {   // (offset, length) for 4 rows
        int y = cy - 6 * u;
        for (auto &l : ls) { line(dc, x0 + l.first * u, y, x0 + (l.first + l.second) * u, y); y += 4 * u; }
    };
    int x0 = cx - 8 * u;
    switch (t.cmd) {
    case CM_ALIGNLEFT: lines(x0, {{0, 16}, {0, 10}, {0, 16}, {0, 10}}); break;
    case CM_ALIGNCENTER: lines(x0, {{0, 16}, {3, 10}, {0, 16}, {3, 10}}); break;
    case CM_ALIGNRIGHT: lines(x0, {{0, 16}, {6, 10}, {0, 16}, {6, 10}}); break;
    case CM_JUSTIFY: lines(x0, {{0, 16}, {0, 16}, {0, 16}, {0, 16}}); break;
    case CM_BULLETS: case CM_NUMBERING: {
        for (int k = 0; k < 3; k++) {
            int y = cy - 5 * u + k * 5 * u;
            if (t.cmd == CM_BULLETS) {
                RECT d{x0, y - u, x0 + 3 * u, y + 2 * u};
                fillRect(dc, d, fg);
            } else {
                SelectObject(dc, uiFontPx(dpiScale(7), FW_SEMIBOLD));
                wchar_t n[2] = {(wchar_t)(L'1' + k), 0};
                RECT d{x0 - u, y - 4 * u, x0 + 4 * u, y + 4 * u};
                SetTextColor(dc, fg);
                DrawTextW(dc, n, 1, &d, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            line(dc, x0 + 6 * u, y, x0 + 16 * u, y);
        }
        break;
    }
    case CM_INDENT: case CM_OUTDENT: {
        lines(x0, {{0, 16}, {7, 9}, {7, 9}, {0, 16}});
        int y = cy - 2 * u + u;
        if (t.cmd == CM_INDENT) { line(dc, x0, y - 3 * u, x0 + 3 * u, y); line(dc, x0 + 3 * u, y, x0 - u, y + 4 * u); }
        else { line(dc, x0 + 4 * u, y - 3 * u, x0 + u, y); line(dc, x0 + u, y, x0 + 5 * u, y + 4 * u); }
        break;
    }
    case CM_LINESPACING: {
        lines(x0 + 6 * u, {{0, 12}, {0, 12}, {0, 12}, {0, 12}});
        int ax = x0 + u;
        line(dc, ax, cy - 7 * u, ax, cy + 7 * u);
        line(dc, ax - 3 * u, cy - 4 * u, ax, cy - 7 * u); line(dc, ax, cy - 7 * u, ax + 3 * u + 1, cy - 4 * u + 1);
        line(dc, ax - 3 * u, cy + 4 * u, ax, cy + 7 * u); line(dc, ax, cy + 7 * u, ax + 3 * u + 1, cy + 4 * u - 1);
        SelectObject(dc, uiFontPx(dpiScale(9)));
        RECT d{r.right - dpiScale(11), r.top, r.right, r.bottom};
        SetTextColor(dc, fg);
        DrawTextW(dc, L"\x25BE", 1, &d, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        break;
    }
    case CM_INSTABLE: {
        RECT g{x0, cy - 7 * u, x0 + 16 * u, cy + 7 * u};
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, g.left, g.top, g.right, g.bottom);
        SelectObject(dc, ob);
        fillRect(dc, {g.left, g.top, g.right, g.top + 4 * u}, fg);
        line(dc, g.left + 5 * u, g.top, g.left + 5 * u, g.bottom);
        line(dc, g.left + 10 * u, g.top, g.left + 10 * u, g.bottom);
        line(dc, g.left, cy + 2 * u, g.right, cy + 2 * u);
        break;
    }
    case CM_INSPICTURE: {
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, x0, cy - 7 * u, x0 + 17 * u, cy + 7 * u);
        Ellipse(dc, x0 + 10 * u, cy - 5 * u, x0 + 14 * u, cy - u);
        SelectObject(dc, ob);
        line(dc, x0 + u, cy + 5 * u, x0 + 6 * u, cy - u);
        line(dc, x0 + 6 * u, cy - u, x0 + 10 * u, cy + 3 * u);
        line(dc, x0 + 9 * u, cy + 2 * u, x0 + 12 * u, cy);
        line(dc, x0 + 12 * u, cy, x0 + 16 * u, cy + 5 * u);
        break;
    }
    case CM_PAGEBREAK: {
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, x0 + 2 * u, cy - 9 * u, x0 + 14 * u, cy - 3 * u);
        Rectangle(dc, x0 + 2 * u, cy + 3 * u, x0 + 14 * u, cy + 9 * u);
        SelectObject(dc, ob);
        for (int x = x0; x < x0 + 16 * u; x += 3 * u) line(dc, x, cy, x + 2 * u, cy);
        break;
    }
    case CM_HIGHLIGHT: case CM_FONTCOLOR: {
        SetTextColor(dc, fg);
        if (t.cmd == CM_HIGHLIGHT) {
            SelectObject(dc, glyphFont(dpiScale(15)));
            RECT d{r.left, r.top - dpiScale(3), r.right, r.bottom - dpiScale(3)};
            DrawTextW(dc, L"\xE7E6", 1, &d, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            SelectObject(dc, uiFontPx(dpiScale(16), FW_NORMAL));
            RECT d{r.left, r.top - dpiScale(4), r.right, r.bottom - dpiScale(4)};
            DrawTextW(dc, L"A", 1, &d, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        uint32_t c = t.cmd == CM_HIGHLIGHT ? app.highlight : app.fontColor;
        fillRect(dc, {r.left + dpiScale(7), r.bottom - dpiScale(8), r.right - dpiScale(7), r.bottom - dpiScale(4)}, cref(c));
        break;
    }
    case CM_CLEARFMT: {
        SetTextColor(dc, fg);
        SelectObject(dc, uiFontPx(dpiScale(16)));
        RECT d{r.left - dpiScale(3), r.top, r.right - dpiScale(3), r.bottom};
        DrawTextW(dc, L"A", 1, &d, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        HPEN red = CreatePen(PS_SOLID, std::max(1, dpiScale(2)), RGB(210, 60, 90));
        HGDIOBJ op = SelectObject(dc, red);
        int ex = cx + 4 * u, ey = cy + 3 * u;
        line(dc, ex, ey, ex + 6 * u, ey + 6 * u);
        line(dc, ex + 6 * u, ey, ex, ey + 6 * u);
        SelectObject(dc, op);
        DeleteObject(red);
        break;
    }
    }
    SelectObject(dc, old);
    DeleteObject(pen);
}

static void paintFrame(HDC out, const RECT &clip) {
    RECT rc;
    GetClientRect(app.frame, &rc);
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bm = CreateCompatibleBitmap(out, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT);
    fillRect(dc, rc, C_BAR);
    for (int i = 0; i < NTOOLS; i++) {
        Tool &t = tools[i];
        if (t.width == 0) { fillRect(dc, t.rc, C_LINE); continue; }
        if (t.width < 0) continue;
        bool on = toolOn(t.cmd), en = toolEnabled(t.cmd);
        if (i == pressedTool) fillRect(dc, t.rc, C_PRESS);
        else if (i == hoverTool && en) fillRect(dc, t.rc, on ? RGB(184, 206, 238) : C_HOVER);
        else if (on) fillRect(dc, t.rc, C_ON);
        COLORREF fg = en ? C_TEXT : RGB(170, 170, 170);
        SetTextColor(dc, fg);
        RECT r = t.rc;
        if (t.draw == D_GLYPH) {
            SelectObject(dc, glyphFont(dpiScale(16)));
            DrawTextW(dc, t.s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (t.draw == D_TEXT) {
            HFONT f;
            switch (t.cmd) {
            case CM_BOLD: f = uiFontPx(dpiScale(16), FW_BOLD, L"Segoe UI"); break;
            case CM_ITALIC: f = uiFontPx(dpiScale(16), FW_NORMAL, L"Georgia", true); break;
            case CM_UNDERLINE: f = uiFontPx(dpiScale(16), FW_NORMAL, L"Segoe UI", false, true); break;
            case CM_STRIKE: f = uiFontPx(dpiScale(15), FW_NORMAL, L"Segoe UI", false, false, true); break;
            case CM_SUBSCRIPT: case CM_SUPERSCRIPT: f = uiFontPx(dpiScale(15)); break;
            case CM_FONTGROW: case CM_FONTSHRINK: f = uiFontPx(dpiScale(14), FW_SEMIBOLD); break;
            default: f = uiFontPx(dpiScale(t.width <= 14 ? 10 : 13));
            }
            SelectObject(dc, f);
            DrawTextW(dc, t.s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else drawIcon(dc, t, fg);
    }
    fillRect(dc, {0, rcToolbar.bottom - 1, rc.right, rcToolbar.bottom}, C_LINE);
    paintStatus(dc, rc);
    BitBlt(out, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, dc, clip.left, clip.top, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

// ---------------- refresh ----------------
static std::wstring styleLabel(const StyleDef &s) {
    std::wstring n = wide(s.name);
    if (!n.empty()) n[0] = (wchar_t)towupper(n[0]);
    return n;
}
static void fillStyleBox() {
    if ((int)app.doc.styles.size() == styleCount) return;
    styleCount = (int)app.doc.styles.size();
    SendMessageW(app.styleBox, CB_RESETCONTENT, 0, 0);
    styleItems.clear();
    static const char *order[] = {"Normal", "No Spacing", "heading 1", "heading 2", "heading 3", "heading 4", "Title", "Subtitle", "Quote", "Intense Quote", "List Paragraph"};
    std::vector<bool> shown(app.doc.styles.size());
    auto add = [&](int i) {
        if (i < 0 || shown[i]) return;
        shown[i] = true;
        styleItems.push_back(i);
        SendMessageW(app.styleBox, CB_ADDSTRING, 0, (LPARAM)styleLabel(app.doc.styles[i]).c_str());
    };
    for (auto n : order) add(styleIndex(app.doc, n));
    std::vector<StyleDef> base = builtinStyles();
    for (int i = (int)base.size(); i < (int)app.doc.styles.size(); i++) {
        const std::string &n = app.doc.styles[i].name;
        if (n != "header" && n != "footer") add(i);
    }
}

void frameRefresh() {
    if (!app.frame || !app.re) return;
    curChar = CHARFORMAT2W{};
    curChar.cbSize = sizeof curChar;
    SendMessageW(app.re, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&curChar);
    curPara = PARAFORMAT2{};
    curPara.cbSize = sizeof curPara;
    SendMessageW(app.re, EM_GETPARAFORMAT, 0, (LPARAM)&curPara);
    curStyle = styleAtCaret();
    HWND focus = GetFocus();
    if (focus != app.fontBox && GetParent(focus) != app.fontBox && !SendMessageW(app.fontBox, CB_GETDROPPEDSTATE, 0, 0))
        SetWindowTextW(app.fontBox, (curChar.dwMask & CFM_FACE) ? curChar.szFaceName : L"");
    if (focus != app.sizeBox && GetParent(focus) != app.sizeBox && !SendMessageW(app.sizeBox, CB_GETDROPPEDSTATE, 0, 0)) {
        wchar_t b[16] = L"";
        if (curChar.dwMask & CFM_SIZE) swprintf(b, 16, L"%g", curChar.yHeight / 20.0);
        SetWindowTextW(app.sizeBox, b);
    }
    fillStyleBox();
    if (!SendMessageW(app.styleBox, CB_GETDROPPEDSTATE, 0, 0)) {
        int sel = -1;
        for (int i = 0; i < (int)styleItems.size(); i++)
            if (styleItems[i] == curStyle) sel = i;
        SendMessageW(app.styleBox, CB_SETCURSEL, sel, 0);
    }
    std::wstring title = (isDirty() ? L"*" : L"") + docTitle() + L" - Skrivark";
    wchar_t cur[512];
    GetWindowTextW(app.frame, cur, 512);
    if (title != cur) SetWindowTextW(app.frame, title.c_str());
    InvalidateRect(app.frame, nullptr, FALSE);
}

void scheduleStats() {
    app.statsDirty = true;
    if (app.frame) SetTimer(app.frame, 1, 350, nullptr);
}

// ---------------- popups ----------------
static HBITMAP swatch(uint32_t rgb, bool none = false) {
    int s = dpiScale(14);
    HDC sc = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(sc);
    HBITMAP bm = CreateCompatibleBitmap(sc, s, s);
    HGDIOBJ o = SelectObject(dc, bm);
    fillRect(dc, {0, 0, s, s}, RGB(120, 120, 120));
    fillRect(dc, {1, 1, s - 1, s - 1}, none ? RGB(255, 255, 255) : cref(rgb));
    if (none) {
        HPEN p = CreatePen(PS_SOLID, 1, RGB(200, 40, 40));
        HGDIOBJ op = SelectObject(dc, p);
        line(dc, 1, s - 2, s - 2, 1);
        SelectObject(dc, op);
        DeleteObject(p);
    }
    SelectObject(dc, o);
    DeleteDC(dc);
    ReleaseDC(nullptr, sc);
    return bm;
}
static POINT belowTool(int cmd) {
    for (auto &t : tools)
        if (t.cmd == cmd) {
            POINT p{t.rc.left, t.rc.bottom};
            ClientToScreen(app.frame, &p);
            return p;
        }
    POINT p;
    GetCursorPos(&p);
    return p;
}
static bool pickColor(uint32_t &color) {
    static COLORREF custom[16];
    CHOOSECOLORW cc{sizeof cc};
    cc.hwndOwner = app.frame;
    cc.rgbResult = cref(color == AUTO ? 0 : color);
    cc.lpCustColors = custom;
    cc.Flags = CC_RGBINIT | CC_FULLOPEN;
    if (!ChooseColorW(&cc)) return false;
    color = (GetRValue(cc.rgbResult) << 16) | (GetGValue(cc.rgbResult) << 8) | GetBValue(cc.rgbResult);
    return true;
}
static void colorMenu(bool highlight) {
    struct C { const wchar_t *name; uint32_t rgb; };
    static const C hl[] = {{L"Yellow", 0xFFFF00}, {L"Bright Green", 0x00FF00}, {L"Turquoise", 0x00FFFF}, {L"Pink", 0xFF00FF}, {L"Blue", 0x0000FF},
                           {L"Red", 0xFF0000}, {L"Dark Blue", 0x000080}, {L"Teal", 0x008080}, {L"Green", 0x008000}, {L"Violet", 0x800080},
                           {L"Dark Red", 0x800000}, {L"Dark Yellow", 0x808000}, {L"Gray 50%", 0x808080}, {L"Gray 25%", 0xC0C0C0}, {L"Black", 0x000000}};
    static const C fc[] = {{L"Black", 0x000000}, {L"Dark Red", 0xC00000}, {L"Red", 0xFF0000}, {L"Orange", 0xFFC000}, {L"Yellow", 0xFFFF00},
                           {L"Light Green", 0x92D050}, {L"Green", 0x00B050}, {L"Light Blue", 0x00B0F0}, {L"Blue", 0x0070C0}, {L"Dark Blue", 0x002060},
                           {L"Purple", 0x7030A0}, {L"Gray", 0x7F7F7F}, {L"Blue-Gray", 0x44546A}};
    const C *list = highlight ? hl : fc;
    int n = highlight ? 15 : 13;
    HMENU m = CreatePopupMenu();
    std::vector<HBITMAP> bms;
    auto item = [&](int id, const wchar_t *text, HBITMAP b) {
        MENUITEMINFOW mi{sizeof mi};
        mi.fMask = MIIM_ID | MIIM_STRING | MIIM_BITMAP;
        mi.wID = id;
        mi.dwTypeData = (LPWSTR)text;
        mi.hbmpItem = b;
        InsertMenuItemW(m, GetMenuItemCount(m), TRUE, &mi);
        bms.push_back(b);
    };
    item(1, highlight ? L"&No Color" : L"&Automatic", swatch(0, highlight));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    for (int i = 0; i < n; i++) item(10 + i, list[i].name, swatch(list[i].rgb));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 2, L"&More Colors...");
    POINT p = belowTool(highlight ? CM_HIGHLIGHT : CM_FONTCOLOR);
    int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    for (auto b : bms) DeleteObject(b);
    uint32_t &cur = highlight ? app.highlight : app.fontColor;
    if (r == 1) setCharColor(AUTO, highlight);
    else if (r == 2) { if (pickColor(cur)) setCharColor(cur, highlight); }
    else if (r >= 10) { cur = list[r - 10].rgb; setCharColor(cur, highlight); }
}
static void numberingMenu() {
    HMENU m = CreatePopupMenu();
    static const wchar_t *names[] = {L"1.  2.  3.", L"1)  2)  3)", L"a.  b.  c.", L"a)  b)  c)", L"A.  B.  C.", L"i.  ii.  iii.", L"I.  II.  III."};
    for (int i = 0; i < 7; i++) AppendMenuW(m, MF_STRING, CM_NUM_FIRST + i, names[i]);
    POINT p = belowTool(CM_NUMBERING);
    int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (r) SendMessageW(app.frame, WM_COMMAND, r, 0);
}
static void spacingMenu() {
    HMENU m = CreatePopupMenu();
    static const struct { int id; const wchar_t *t; double v; } items[] = {
        {CM_SPACING10, L"1.0", 1.0}, {CM_SPACING115, L"1.15", 1.15}, {CM_SPACING15, L"1.5", 1.5},
        {CM_SPACING20, L"2.0", 2.0}, {CM_SPACING25, L"2.5", 2.5}, {CM_SPACING30, L"3.0", 3.0}};
    double cur = curPara.bLineSpacingRule == 5 ? curPara.dyLineSpacing / 20.0 : curPara.bLineSpacingRule == 0 ? 1 : curPara.bLineSpacingRule == 1 ? 1.5 : curPara.bLineSpacingRule == 2 ? 2 : -1;
    for (auto &it : items) AppendMenuW(m, MF_STRING | (std::fabs(cur - it.v) < 0.02 ? MF_CHECKED : 0), it.id, it.t);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_PARADLG, L"Line Spacing &Options...");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_SPACEBEFORE, curPara.dySpaceBefore > 0 ? L"Remove Space &Before Paragraph" : L"Add Space &Before Paragraph");
    AppendMenuW(m, MF_STRING, CM_SPACEAFTER, curPara.dySpaceAfter > 0 ? L"Remove Space &After Paragraph" : L"Add Space &After Paragraph");
    POINT p = belowTool(CM_LINESPACING);
    int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (r) SendMessageW(app.frame, WM_COMMAND, r, 0);
}
static void contextMenu(POINT p) {
    HMENU m = CreatePopupMenu();
    CHARRANGE cr;
    SendMessageW(app.re, EM_EXGETSEL, 0, (LPARAM)&cr);
    bool hasSel = cr.cpMax > cr.cpMin;
    AppendMenuW(m, MF_STRING | (hasSel ? 0 : MF_GRAYED), CM_CUT, L"Cu&t\tCtrl+X");
    AppendMenuW(m, MF_STRING | (hasSel ? 0 : MF_GRAYED), CM_COPY, L"&Copy\tCtrl+C");
    AppendMenuW(m, MF_STRING, CM_PASTE, L"&Paste\tCtrl+V");
    AppendMenuW(m, MF_STRING, CM_PASTETEXT, L"Paste &Text Only\tCtrl+Shift+V");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_FONTDLG, L"&Font...\tCtrl+D");
    AppendMenuW(m, MF_STRING, CM_PARADLG, L"P&aragraph...");
    AppendMenuW(m, MF_STRING, CM_INSLINK, L"&Link...\tCtrl+K");
    if (caretInTable()) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        HMENU ins = CreatePopupMenu(), del = CreatePopupMenu();
        AppendMenuW(ins, MF_STRING, CM_TBL_ROWABOVE, L"Rows &Above");
        AppendMenuW(ins, MF_STRING, CM_TBL_ROWBELOW, L"Rows &Below");
        AppendMenuW(ins, MF_STRING, CM_TBL_COLLEFT, L"Columns to the &Left");
        AppendMenuW(ins, MF_STRING, CM_TBL_COLRIGHT, L"Columns to the &Right");
        AppendMenuW(del, MF_STRING, CM_TBL_DELROW, L"Delete &Row");
        AppendMenuW(del, MF_STRING, CM_TBL_DELCOL, L"Delete &Column");
        AppendMenuW(del, MF_STRING, CM_TBL_DELTABLE, L"Delete &Table");
        AppendMenuW(m, MF_POPUP, (UINT_PTR)ins, L"&Insert");
        AppendMenuW(m, MF_POPUP, (UINT_PTR)del, L"&Delete");
    }
    int r = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (r) SendMessageW(app.frame, WM_COMMAND, r, 0);
}

// ---------------- files ----------------
static std::wstring exePath() {
    wchar_t b[MAX_PATH];
    GetModuleFileNameW(nullptr, b, MAX_PATH);
    return b;
}
static void launch(const std::wstring &file) {
    std::wstring cmd = L"\"" + exePath() + L"\"";
    if (!file.empty()) cmd += L" \"" + file + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}
// Like Word: a file opens in this window if it is an untouched new document, otherwise in a new one.
static void openPath(const std::wstring &file) {
    if (app.path.empty() && !isDirty()) openDocument(file);
    else launch(file);
}
static void openDialog() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"All Documents (*.docx;*.rtf;*.txt)\0*.docx;*.rtf;*.txt\0Word Documents (*.docx)\0*.docx\0Rich Text Format (*.rtf)\0*.rtf\0Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&of)) openPath(file);
}

static void openLink(LONG cp) {
    IRichEditOle *ole = nullptr;
    if (!SendMessageW(app.re, EM_GETOLEINTERFACE, 0, (LPARAM)&ole) || !ole) return;
    ITextDocument2 *d = nullptr;
    ole->QueryInterface(__uuidof(ITextDocument2), (void **)&d);
    ole->Release();
    if (!d) return;
    ITextRange2 *r = nullptr;
    BSTR url = nullptr;
    if (SUCCEEDED(d->Range2(cp, cp, &r)) && r) {
        r->GetURL(&url);
        r->Release();
    }
    d->Release();
    if (!url) return;
    std::wstring u = url;
    SysFreeString(url);
    if (u.size() >= 2 && u.front() == L'"' && u.back() == L'"') u = u.substr(1, u.size() - 2);
    std::wstring l = u;
    for (auto &c : l) c = (wchar_t)towlower(c);
    if (l.rfind(L"http://", 0) == 0 || l.rfind(L"https://", 0) == 0 || l.rfind(L"mailto:", 0) == 0)
        ShellExecuteW(app.frame, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------- commands ----------------
static void showShortcuts() {
    MessageBoxW(app.frame,
                L"Files\n  Ctrl+N / O / S\tnew / open / save\n  F12\tsave as\n  Ctrl+P\tprint\n\n"
                L"Editing\n  Ctrl+Z / Ctrl+Y\tundo / redo\n  Ctrl+X / C / V\tcut / copy / paste\n  Ctrl+Shift+V\tpaste text only\n"
                L"  Ctrl+F / Ctrl+H\tfind / replace\n  F3\tfind next\n  Ctrl+A\tselect all\n  Ctrl+Enter\tpage break\n  Shift+Enter\tline break\n  Ctrl+K\tinsert link\n  Alt+Shift+D\tinsert date\n\n"
                L"Formatting\n  Ctrl+B / I / U\tbold / italic / underline\n  Ctrl+= / Ctrl+Shift++\tsubscript / superscript\n  Ctrl+Shift+> / <\tbigger / smaller text\n"
                L"  Ctrl+D\tfont dialog\n  Ctrl+L / E / R / J\talign left / center / right / justify\n  Ctrl+1 / 2 / 5\tline spacing 1, 2, 1.5\n"
                L"  Ctrl+M / Ctrl+Shift+M\tindent / outdent\n  Ctrl+Shift+L\tbullets\n  Tab / Shift+Tab\tlist level (at the start of an item)\n"
                L"  Ctrl+Alt+1 / 2 / 3\tHeading 1 / 2 / 3\n  Ctrl+Shift+N\tNormal style\n  Ctrl+Space\tclear formatting\n\n"
                L"View\n  Ctrl+Wheel\tzoom",
                L"Keyboard shortcuts", MB_OK);
}

static void command(int id, LPARAM lp) {
    switch (id) {
    case CM_NEW: launch(L""); break;
    case CM_OPEN: openDialog(); break;
    case CM_SAVE: saveDocument(false); break;
    case CM_SAVEAS: saveDocument(true); break;
    case CM_PRINT: printDocument(); break;
    case CM_PAGESETUP: pageSetup(); break;
    case CM_EXIT: PostMessageW(app.frame, WM_CLOSE, 0, 0); return;
    case CM_UNDO: SendMessageW(app.re, EM_UNDO, 0, 0); break;
    case CM_REDO: SendMessageW(app.re, EM_REDO, 0, 0); break;
    case CM_CUT: SendMessageW(app.re, WM_CUT, 0, 0); break;
    case CM_COPY: SendMessageW(app.re, WM_COPY, 0, 0); break;
    case CM_PASTE: pasteSpecial(false); break;
    case CM_PASTETEXT: pasteSpecial(true); break;
    case CM_SELECTALL: SendMessageW(app.re, EM_SETSEL, 0, -1); break;
    case CM_FIND: showFind(false); return;
    case CM_REPLACE: showFind(true); return;
    case CM_FINDNEXT: findNext(); break;
    case CM_BOLD: toggleChar(CFM_BOLD, CFE_BOLD); break;
    case CM_ITALIC: toggleChar(CFM_ITALIC, CFE_ITALIC); break;
    case CM_UNDERLINE: toggleChar(CFM_UNDERLINE, CFE_UNDERLINE); break;
    case CM_STRIKE: toggleChar(CFM_STRIKEOUT, CFE_STRIKEOUT); break;
    case CM_SUBSCRIPT: toggleChar(CFM_SUBSCRIPT, CFE_SUBSCRIPT); break;
    case CM_SUPERSCRIPT: toggleChar(CFM_SUPERSCRIPT, CFE_SUPERSCRIPT); break;
    case CM_FONTGROW: growFont(1); break;
    case CM_FONTSHRINK: growFont(-1); break;
    case CM_CLEARFMT: applyStyle(0); break;
    case CM_FONTCOLOR: setCharColor(app.fontColor, false); break;
    case CM_FONTCOLORPICK: colorMenu(false); break;
    case CM_HIGHLIGHT: setCharColor(app.highlight, true); break;
    case CM_HIGHLIGHTPICK: colorMenu(true); break;
    case CM_FONTDLG: showFontDialog(); break;
    case CM_ALIGNLEFT: setAlign(PFA_LEFT); break;
    case CM_ALIGNCENTER: setAlign(PFA_CENTER); break;
    case CM_ALIGNRIGHT: setAlign(PFA_RIGHT); break;
    case CM_JUSTIFY: setAlign(PFA_JUSTIFY); break;
    case CM_BULLETS: toggleList(L_BULLET, 0); break;
    case CM_NUMBERING: toggleList(L_DECIMAL, LS_PERIOD); break;
    case CM_NUMBERINGPICK: numberingMenu(); return;
    case CM_INDENT: changeIndent(1); break;
    case CM_OUTDENT: changeIndent(-1); break;
    case CM_LINESPACING: spacingMenu(); return;
    case CM_PARADLG: paragraphDialog(); break;
    case CM_SPACING10: setLineSpacing(1.0); break;
    case CM_SPACING115: setLineSpacing(1.15); break;
    case CM_SPACING15: setLineSpacing(1.5); break;
    case CM_SPACING20: setLineSpacing(2.0); break;
    case CM_SPACING25: setLineSpacing(2.5); break;
    case CM_SPACING30: setLineSpacing(3.0); break;
    case CM_SPACEBEFORE: toggleSpace(true); break;
    case CM_SPACEAFTER: toggleSpace(false); break;
    case CM_INSPICTURE: insertPicture(); break;
    case CM_INSTABLE: {
        int r, c;
        if (tableDialog(r, c)) insertTable(r, c);
        break;
    }
    case CM_INSLINK: {
        CHARRANGE cr;
        SendMessageW(app.re, EM_EXGETSEL, 0, (LPARAM)&cr);
        std::wstring text, url;
        if (cr.cpMax > cr.cpMin && cr.cpMax - cr.cpMin < 500) {
            text.resize(cr.cpMax - cr.cpMin + 1);
            TEXTRANGEW tr{cr, &text[0]};
            text.resize(SendMessageW(app.re, EM_GETTEXTRANGE, 0, (LPARAM)&tr));
            if (text.find(L'\r') != std::wstring::npos) text.clear();
        }
        if (linkDialog(text, url)) insertLink(text, url);
        break;
    }
    case CM_PAGEBREAK: insertPageBreak(); break;
    case CM_INSDATE: insertDate(); break;
    case CM_TBL_ROWABOVE: case CM_TBL_ROWBELOW: case CM_TBL_COLLEFT: case CM_TBL_COLRIGHT:
    case CM_TBL_DELROW: case CM_TBL_DELCOL: case CM_TBL_DELTABLE:
        if (caretInTable()) tableCommand(id);
        else MessageBoxW(app.frame, L"Put the cursor in a table first.", L"Skrivark", MB_ICONINFORMATION);
        break;
    case CM_ZOOMIN: app.zoom = std::min(500, app.zoom + 10); frameLayout(); break;
    case CM_ZOOMOUT: app.zoom = std::max(10, app.zoom - 10); frameLayout(); break;
    case CM_ZOOM100: app.zoom = 100; frameLayout(); break;
    case CM_ZOOMPAGE: {
        RECT cc;
        GetClientRect(app.canvas, &cc);
        app.zoom = std::clamp((int)((cc.right - dpiScale(40)) * 100.0 / (app.doc.sect.w * dpi / 1440.0)), 10, 500);
        frameLayout();
        break;
    }
    case CM_WORDCOUNT: wordCountDialog(); break;
    case CM_SHORTCUTS: showShortcuts(); break;
    case CM_ABOUT:
        MessageBoxW(app.frame, L"Skrivark 1.0\n\nA fast, lightweight word processor for Windows.\nOpens and saves Word documents (.docx), RTF and plain text.\n\nUses miniz and pugixml (MIT licensed).", L"About Skrivark", MB_ICONINFORMATION);
        break;
    case CM_STYLE_NORMAL: applyStyle(0); break;
    case CM_STYLE_H1: applyStyle(styleIndex(app.doc, "heading 1")); break;
    case CM_STYLE_H2: applyStyle(styleIndex(app.doc, "heading 2")); break;
    case CM_STYLE_H3: applyStyle(styleIndex(app.doc, "heading 3")); break;
    case CM_FOCUSSTYLE: SetFocus(app.fontBox); SendMessageW(app.fontBox, CB_SETEDITSEL, 0, MAKELPARAM(0, -1)); return;
    default:
        if (id >= CM_NUM_FIRST && id < CM_NUM_FIRST + 7) {
            static const int kinds[7][2] = {{L_DECIMAL, LS_PERIOD}, {L_DECIMAL, LS_PAREN}, {L_LOWERLETTER, LS_PERIOD}, {L_LOWERLETTER, LS_PAREN},
                                            {L_UPPERLETTER, LS_PERIOD}, {L_LOWERROMAN, LS_PERIOD}, {L_UPPERROMAN, LS_PERIOD}};
            toggleList(kinds[id - CM_NUM_FIRST][0], kinds[id - CM_NUM_FIRST][1]);
        }
        break;
    }
    (void)lp;
    if (IsWindowEnabled(app.frame)) SetFocus(app.re);
    frameRefresh();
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
    };
    popup(L"&File", {{CM_NEW, L"&New\tCtrl+N"}, {CM_OPEN, L"&Open...\tCtrl+O"}, {CM_SAVE, L"&Save\tCtrl+S"}, {CM_SAVEAS, L"Save &As...\tF12"}, {0, nullptr},
                     {CM_PAGESETUP, L"Page Set&up..."}, {CM_PRINT, L"&Print...\tCtrl+P"}, {0, nullptr}, {CM_EXIT, L"E&xit"}});
    popup(L"&Edit", {{CM_UNDO, L"&Undo\tCtrl+Z"}, {CM_REDO, L"&Redo\tCtrl+Y"}, {0, nullptr}, {CM_CUT, L"Cu&t\tCtrl+X"}, {CM_COPY, L"&Copy\tCtrl+C"},
                     {CM_PASTE, L"&Paste\tCtrl+V"}, {CM_PASTETEXT, L"Paste Te&xt Only\tCtrl+Shift+V"}, {0, nullptr}, {CM_FIND, L"&Find...\tCtrl+F"},
                     {CM_FINDNEXT, L"Find &Next\tF3"}, {CM_REPLACE, L"R&eplace...\tCtrl+H"}, {0, nullptr}, {CM_SELECTALL, L"Select &All\tCtrl+A"}});
    popup(L"&View", {{CM_ZOOMIN, L"Zoom &In"}, {CM_ZOOMOUT, L"Zoom &Out"}, {CM_ZOOM100, L"&100%"}, {CM_ZOOMPAGE, L"Page &Width"}});
    popup(L"&Insert", {{CM_INSPICTURE, L"&Picture..."}, {CM_INSTABLE, L"&Table..."}, {CM_INSLINK, L"&Link...\tCtrl+K"}, {0, nullptr},
                       {CM_PAGEBREAK, L"Page &Break\tCtrl+Enter"}, {CM_INSDATE, L"&Date\tAlt+Shift+D"}});
    popup(L"F&ormat", {{CM_FONTDLG, L"&Font...\tCtrl+D"}, {CM_PARADLG, L"&Paragraph..."}, {0, nullptr}, {CM_BULLETS, L"&Bullets\tCtrl+Shift+L"},
                       {CM_NUMBERING, L"&Numbering"}, {CM_INDENT, L"&Increase Indent\tCtrl+M"}, {CM_OUTDENT, L"&Decrease Indent\tCtrl+Shift+M"}, {0, nullptr},
                       {CM_STYLE_NORMAL, L"Normal St&yle\tCtrl+Shift+N"}, {CM_STYLE_H1, L"Heading &1\tCtrl+Alt+1"}, {CM_STYLE_H2, L"Heading &2\tCtrl+Alt+2"},
                       {CM_STYLE_H3, L"Heading &3\tCtrl+Alt+3"}, {0, nullptr}, {CM_CLEARFMT, L"&Clear All Formatting\tCtrl+Space"}});
    popup(L"T&able", {{CM_INSTABLE, L"&Insert Table..."}, {0, nullptr}, {CM_TBL_ROWABOVE, L"Insert Row &Above"}, {CM_TBL_ROWBELOW, L"Insert Row &Below"},
                      {CM_TBL_COLLEFT, L"Insert Column to the &Left"}, {CM_TBL_COLRIGHT, L"Insert Column to the &Right"}, {0, nullptr},
                      {CM_TBL_DELROW, L"Delete R&ow"}, {CM_TBL_DELCOL, L"Delete &Column"}, {CM_TBL_DELTABLE, L"Delete &Table"}});
    popup(L"&Tools", {{CM_WORDCOUNT, L"&Word Count..."}});
    popup(L"&Help", {{CM_SHORTCUTS, L"&Keyboard Shortcuts"}, {CM_ABOUT, L"&About Skrivark"}});
    return bar;
}

static HACCEL buildAccel() {
    ACCEL a[] = {
        {FCONTROL | FVIRTKEY, 'N', CM_NEW}, {FCONTROL | FVIRTKEY, 'O', CM_OPEN}, {FCONTROL | FVIRTKEY, 'S', CM_SAVE}, {FVIRTKEY, VK_F12, CM_SAVEAS},
        {FCONTROL | FVIRTKEY, 'P', CM_PRINT}, {FCONTROL | FVIRTKEY, 'Z', CM_UNDO}, {FCONTROL | FVIRTKEY, 'Y', CM_REDO},
        {FCONTROL | FVIRTKEY, 'X', CM_CUT}, {FCONTROL | FVIRTKEY, 'C', CM_COPY}, {FCONTROL | FVIRTKEY, 'V', CM_PASTE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'V', CM_PASTETEXT}, {FCONTROL | FVIRTKEY, VK_INSERT, CM_COPY}, {FSHIFT | FVIRTKEY, VK_INSERT, CM_PASTE},
        {FSHIFT | FVIRTKEY, VK_DELETE, CM_CUT}, {FCONTROL | FVIRTKEY, 'A', CM_SELECTALL}, {FCONTROL | FVIRTKEY, 'F', CM_FIND},
        {FCONTROL | FVIRTKEY, 'H', CM_REPLACE}, {FVIRTKEY, VK_F3, CM_FINDNEXT}, {FCONTROL | FVIRTKEY, 'B', CM_BOLD}, {FCONTROL | FVIRTKEY, 'I', CM_ITALIC},
        {FCONTROL | FVIRTKEY, 'U', CM_UNDERLINE}, {FCONTROL | FVIRTKEY, VK_OEM_PLUS, CM_SUBSCRIPT}, {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PLUS, CM_SUPERSCRIPT},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PERIOD, CM_FONTGROW}, {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_COMMA, CM_FONTSHRINK},
        {FCONTROL | FVIRTKEY, VK_OEM_6, CM_FONTGROW}, {FCONTROL | FVIRTKEY, VK_OEM_4, CM_FONTSHRINK},
        {FCONTROL | FVIRTKEY, 'D', CM_FONTDLG}, {FCONTROL | FSHIFT | FVIRTKEY, 'F', CM_FOCUSSTYLE}, {FCONTROL | FVIRTKEY, 'L', CM_ALIGNLEFT},
        {FCONTROL | FVIRTKEY, 'E', CM_ALIGNCENTER}, {FCONTROL | FVIRTKEY, 'R', CM_ALIGNRIGHT}, {FCONTROL | FVIRTKEY, 'J', CM_JUSTIFY},
        {FCONTROL | FVIRTKEY, 'M', CM_INDENT}, {FCONTROL | FSHIFT | FVIRTKEY, 'M', CM_OUTDENT}, {FCONTROL | FSHIFT | FVIRTKEY, 'L', CM_BULLETS},
        {FCONTROL | FVIRTKEY, 'K', CM_INSLINK}, {FCONTROL | FVIRTKEY, VK_RETURN, CM_PAGEBREAK}, {FALT | FSHIFT | FVIRTKEY, 'D', CM_INSDATE},
        {FCONTROL | FALT | FVIRTKEY, '1', CM_STYLE_H1}, {FCONTROL | FALT | FVIRTKEY, '2', CM_STYLE_H2}, {FCONTROL | FALT | FVIRTKEY, '3', CM_STYLE_H3},
        {FCONTROL | FSHIFT | FVIRTKEY, 'N', CM_STYLE_NORMAL}, {FCONTROL | FVIRTKEY, VK_SPACE, CM_CLEARFMT},
        {FCONTROL | FVIRTKEY, '1', CM_SPACING10}, {FCONTROL | FVIRTKEY, '2', CM_SPACING20}, {FCONTROL | FVIRTKEY, '5', CM_SPACING15},
    };
    return CreateAcceleratorTableW(a, sizeof a / sizeof *a);
}

// ---------------- child windows ----------------
static WCHAR swallowChar;
static LRESULT CALLBACK editorProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_KEYDOWN: {
        // RichEdit acts on the key-down for Enter, Tab and Backspace; when we take one over,
        // the character message that follows is swallowed too.
        bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0;
        if (ctrl || alt) break;
        bool handled = false;
        if (wp == VK_RETURN && !shift) {
            autoLink();
            int next = 0;
            int a = enterAction(next);
            if (a == 1) handled = true;
            else if (a == 2) {
                DefSubclassProc(h, msg, wp, lp);
                applyStyle(next);
                handled = true;
            }
        } else if (wp == VK_TAB) handleTab(shift, handled);
        else if (wp == VK_BACK) handleBackspace(handled);
        if (handled) {
            swallowChar = wp == VK_RETURN ? L'\r' : wp == VK_TAB ? L'\t' : 0x08;
            frameRefresh();
            return 0;
        }
        break;
    }
    case WM_CHAR: {
        if (swallowChar && (WCHAR)wp == swallowChar) { swallowChar = 0; return 0; }
        swallowChar = 0;
        bool ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
        if (ctrl || alt) break;
        if (wp == L' ') {
            if (autoList()) { frameRefresh(); return 0; }
            autoLink();
        }
        break;
    }
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
            int d = GET_WHEEL_DELTA_WPARAM(wp);
            app.zoom = std::clamp(app.zoom + (d > 0 ? 10 : -10), 10, 500);
            frameLayout();
            return 0;
        }
        break;
    case WM_CONTEXTMENU: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (p.x == -1 && p.y == -1) {
            CHARRANGE cr;
            SendMessageW(h, EM_EXGETSEL, 0, (LPARAM)&cr);
            POINTL pt{};
            SendMessageW(h, EM_POSFROMCHAR, (WPARAM)&pt, cr.cpMin);
            p = {pt.x, pt.y + dpiScale(16)};
            ClientToScreen(h, &p);
        }
        contextMenu(p);
        return 0;
    }
    case WM_PAINT: case WM_VSCROLL: case WM_SIZE: {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        syncScroll();
        return r;
    }
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// The page window holds the editor; it forwards notifications to the frame and clips the editor's scrollbar.
static LRESULT CALLBACK pageProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NOTIFY || msg == WM_COMMAND) return SendMessageW(app.frame, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK canvasProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HRGN rgn = CreateRectRgnIndirect(&rc);
        HRGN pg = CreateRectRgnIndirect(&pageRect);
        CombineRgn(rgn, rgn, pg, RGN_DIFF);
        SetDCBrushColor(dc, C_CANVAS);
        FillRgn(dc, rgn, (HBRUSH)GetStockObject(DC_BRUSH));
        // soft page shadow
        for (int k = 1; k <= dpiScale(3); k++) {
            COLORREF c = RGB(229 - 22 / k, 229 - 22 / k, 229 - 22 / k);
            RECT s{pageRect.left - k, pageRect.top - k, pageRect.right + k, pageRect.bottom + k};
            SetDCPenColor(dc, c);
            HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, s.left, s.top, s.right, s.bottom + 2);
            SelectObject(dc, op);
            SelectObject(dc, ob);
        }
        DeleteObject(rgn);
        DeleteObject(pg);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        int code = LOWORD(wp);
        if (code == SB_THUMBTRACK || code == SB_THUMBPOSITION) {
            SCROLLINFO si{sizeof si, SIF_TRACKPOS};
            GetScrollInfo(h, SB_VERT, &si);
            POINT pt;
            SendMessageW(app.re, EM_GETSCROLLPOS, 0, (LPARAM)&pt);
            SCROLLINFO ri{sizeof ri, SIF_POS};
            GetScrollInfo(app.re, SB_VERT, &ri);
            // the editor's scroll position may be in unzoomed units; scale the delta
            double k = ri.nPos > 0 ? (double)pt.y / ri.nPos : 100.0 / app.zoom;
            if (ri.nPos <= 0) k = 1;
            pt.y = (LONG)std::lround(si.nTrackPos * (ri.nPos > 0 ? k : 1));
            SendMessageW(app.re, EM_SETSCROLLPOS, 0, (LPARAM)&pt);
        } else SendMessageW(app.re, WM_VSCROLL, wp, 0);
        syncScroll();
        return 0;
    }
    case WM_MOUSEWHEEL: return SendMessageW(app.re, msg, wp, lp);
    case WM_LBUTTONDOWN: SetFocus(app.re); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Font / size combo: apply on pick or Enter.
static LRESULT CALLBACK comboEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        SendMessageW(app.frame, WM_COMMAND, MAKEWPARAM(id, CB_ENTER), (LPARAM)GetParent(h));
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { SetFocus(app.re); frameRefresh(); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

static void ensureFontList() {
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
    std::sort(names.begin(), names.end(), [](const std::wstring &a, const std::wstring &b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    names.erase(std::unique(names.begin(), names.end()), names.end());
    std::wstring cur(64, 0);
    cur.resize(GetWindowTextW(app.fontBox, &cur[0], 64));
    SendMessageW(app.fontBox, WM_SETREDRAW, FALSE, 0);
    for (auto &n : names) SendMessageW(app.fontBox, CB_ADDSTRING, 0, (LPARAM)n.c_str());
    SendMessageW(app.fontBox, WM_SETREDRAW, TRUE, 0);
    SetWindowTextW(app.fontBox, cur.c_str());
}

// ---------------- window placement ----------------
static const wchar_t *REG = L"Software\\Skrivark";
static void savePlacement() {
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(app.frame, &wp);
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"Placement", 0, REG_BINARY, (const BYTE *)&wp, sizeof wp);
        DWORD z = (DWORD)app.zoom;
        RegSetValueExW(k, L"Zoom", 0, REG_DWORD, (const BYTE *)&z, sizeof z);
        RegCloseKey(k);
    }
}
static bool loadPlacement(WINDOWPLACEMENT &wp) {
    HKEY k;
    bool ok = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD n = sizeof wp, t;
        ok = RegQueryValueExW(k, L"Placement", nullptr, &t, (BYTE *)&wp, &n) == ERROR_SUCCESS && n == sizeof wp && wp.length == sizeof wp;
        DWORD z = 0;
        n = sizeof z;
        if (RegQueryValueExW(k, L"Zoom", nullptr, &t, (BYTE *)&z, &n) == ERROR_SUCCESS && z >= 10 && z <= 500) app.zoom = (int)z;
        RegCloseKey(k);
    }
    return ok;
}

// ---------------- frame ----------------
static int toolAt(POINT p) {
    for (int i = 0; i < NTOOLS; i++)
        if (tools[i].width > 0 && PtInRect(&tools[i].rc, p)) return i;
    return -1;
}

static UINT findMsg;

static LRESULT CALLBACK frameProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == findMsg && findMsg) { handleFindMessage(lp); frameRefresh(); return 0; }
    switch (msg) {
    case WM_CREATE: {
        app.frame = h;
        dpi = GetDpiForWindow(h);
        HINSTANCE inst = GetModuleHandleW(nullptr);
        tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, h, nullptr, inst, nullptr);
        for (int i = 0; i < NTOOLS; i++) {
            if (!tools[i].tip) continue;
            TOOLINFOW ti{sizeof ti};
            ti.uFlags = TTF_SUBCLASS;
            ti.hwnd = h;
            ti.uId = i + 1;
            ti.lpszText = (LPWSTR)tools[i].tip;
            SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
        HFONT f = uiFontPx(dpiScale(13));
        app.fontBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)(INT_PTR)ID_FONT, inst, nullptr);
        app.sizeBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)(INT_PTR)ID_SIZE, inst, nullptr);
        app.styleBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 0, 10, 10, h, (HMENU)(INT_PTR)ID_STYLE, inst, nullptr);
        for (HWND c : {app.fontBox, app.sizeBox, app.styleBox}) SendMessageW(c, WM_SETFONT, (WPARAM)f, 0);
        for (auto s : {L"8", L"9", L"10", L"10.5", L"11", L"12", L"14", L"16", L"18", L"20", L"22", L"24", L"26", L"28", L"36", L"48", L"72"})
            SendMessageW(app.sizeBox, CB_ADDSTRING, 0, (LPARAM)s);
        COMBOBOXINFO ci{sizeof ci};
        if (GetComboBoxInfo(app.fontBox, &ci)) SetWindowSubclass(ci.hwndItem, comboEditProc, ID_FONT, 0);
        if (GetComboBoxInfo(app.sizeBox, &ci)) SetWindowSubclass(ci.hwndItem, comboEditProc, ID_SIZE, 0);
        app.canvas = CreateWindowExW(0, L"SkrivarkCanvas", nullptr, WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN, 0, 0, 10, 10, h, nullptr, inst, nullptr);
        app.page = CreateWindowExW(0, L"SkrivarkPage", nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 10, 10, app.canvas, nullptr, inst, nullptr);
        app.re = editorCreate(app.page, ID_EDITOR, WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_DISABLENOSCROLL);
        if (!app.re) { MessageBoxW(h, L"The Windows rich text component (msftedit.dll) could not be loaded.", L"Skrivark", MB_ICONERROR); return -1; }
        SetWindowSubclass(app.re, editorProc, 1, 0);
        SendMessageW(app.re, EM_SETEVENTMASK, 0, ENM_SELCHANGE | ENM_CHANGE | ENM_LINK | ENM_DROPFILES | ENM_SCROLL);
        SendMessageW(app.re, EM_SETEDITSTYLEEX, SES_EX_HANDLEFRIENDLYURL, SES_EX_HANDLEFRIENDLYURL);
        SetTimer(h, 2, 50, nullptr);   // spell checking starts after the first paint (timers come after WM_PAINT)
        DragAcceptFiles(h, TRUE);
        SetMenu(h, buildMenu());
        newDocument();
        return 0;
    }
    case WM_SIZE: frameLayout(); return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO *)lp)->ptMinTrackSize = {dpiScale(520), dpiScale(320)}; return 0;
    case WM_DPICHANGED: {
        dpi = HIWORD(wp);
        RECT *r = (RECT *)lp;
        HFONT f = uiFontPx(dpiScale(13));
        for (HWND c : {app.fontBox, app.sizeBox, app.styleBox}) SendMessageW(c, WM_SETFONT, (WPARAM)f, 0);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        frameLayout();
        return 0;
    }
    case WM_ERASEBKGND: return 1;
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
            TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
        }
        return 0;
    }
    case WM_MOUSELEAVE: hoverTool = -1; InvalidateRect(h, &rcToolbar, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int t = toolAt(p);
        if (t >= 0 && toolEnabled(tools[t].cmd)) { pressedTool = t; SetCapture(h); InvalidateRect(h, &rcToolbar, FALSE); return 0; }
        if (PtInRect(&rcZoomOut, p)) command(CM_ZOOMOUT, 0);
        else if (PtInRect(&rcZoomIn, p)) command(CM_ZOOMIN, 0);
        else if (PtInRect(&rcZoomText, p)) command(CM_ZOOM100, 0);
        else if (PtInRect(&rcWords, p) || PtInRect(&rcPageInfo, p)) command(CM_WORDCOUNT, 0);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (pressedTool < 0) return 0;
        int t = pressedTool;
        pressedTool = -1;
        ReleaseCapture();
        InvalidateRect(h, &rcToolbar, FALSE);
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (toolAt(p) == t) command(tools[t].cmd, FROM_TOOLBAR);
        return 0;
    }
    case WM_TIMER:
        if (wp == 2) {   // loading the spell checker takes a moment; done once the window is on screen
            KillTimer(h, 2);
            LRESULT lang = SendMessageW(app.re, EM_GETLANGOPTIONS, 0, 0);
            SendMessageW(app.re, EM_SETLANGOPTIONS, 0, lang | IMF_SPELLCHECKING);
            return 0;
        }
        if (wp == 1) {
            KillTimer(h, 1);
            computeStats();
            InvalidateRect(h, &rcStatus, FALSE);
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == ID_FONT || id == ID_SIZE) {
            HWND box = id == ID_FONT ? app.fontBox : app.sizeBox;
            if (code == CBN_DROPDOWN && id == ID_FONT) { ensureFontList(); return 0; }
            if (code == CBN_SELENDOK || code == CB_ENTER) {
                wchar_t b[LF_FACESIZE] = L"";
                int i = (int)SendMessageW(box, CB_GETCURSEL, 0, 0);
                if (code == CBN_SELENDOK && i >= 0) SendMessageW(box, CB_GETLBTEXT, i, (LPARAM)b);
                else GetWindowTextW(box, b, LF_FACESIZE);
                if (id == ID_FONT) setFontFace(b);
                else {
                    for (auto *p = b; *p; p++) if (*p == L',') *p = L'.';
                    double v = _wtof(b);
                    if (v >= 1 && v <= 1638) setFontSize(std::round(v * 2) / 2);
                    else MessageBeep(MB_ICONWARNING);
                }
                SetFocus(app.re);
                frameRefresh();
            }
            return 0;
        }
        if (id == ID_STYLE) {
            if (code == CBN_SELENDOK) {
                int i = (int)SendMessageW(app.styleBox, CB_GETCURSEL, 0, 0);
                if (i >= 0 && i < (int)styleItems.size()) applyStyle(styleItems[i]);
                SetFocus(app.re);
            } else if (code == CBN_CLOSEUP) SetFocus(app.re);
            return 0;
        }
        if (id == ID_EDITOR) {
            if (code == EN_CHANGE) { scheduleStats(); frameRefresh(); }
            return 0;
        }
        command(id, lp);
        return 0;
    }
    case WM_NOTIFY: {
        NMHDR *n = (NMHDR *)lp;
        if (n->hwndFrom != app.re) break;
        if (n->code == EN_SELCHANGE) { frameRefresh(); scheduleStats(); syncScroll(); }
        else if (n->code == EN_LINK) {
            ENLINK *l = (ENLINK *)lp;
            if (l->msg == WM_LBUTTONUP && GetKeyState(VK_CONTROL) < 0) { openLink(l->chrg.cpMin); return 1; }
            if (l->msg == WM_SETCURSOR && GetKeyState(VK_CONTROL) < 0) { SetCursor(LoadCursor(nullptr, IDC_HAND)); return 1; }
        } else if (n->code == EN_DROPFILES) {
            ENDROPFILES *d = (ENDROPFILES *)lp;
            wchar_t f[MAX_PATH];
            if (DragQueryFileW((HDROP)d->hDrop, 0, f, MAX_PATH)) openPath(f);
            return 0;
        }
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t f[MAX_PATH];
        if (DragQueryFileW((HDROP)wp, 0, f, MAX_PATH)) openPath(f);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_SETFOCUS: SetFocus(app.re); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE && app.re) SetFocus(app.re);
        return 0;
    case WM_CLOSE:
        if (!confirmClose()) return 0;
        savePlacement();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);
    findMsg = RegisterWindowMessageW(FINDMSGSTRINGW);
    HICON icon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = frameProc;
    wc.hInstance = inst;
    wc.hIcon = icon;
    wc.hIconSm = icon;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Skrivark";
    RegisterClassExW(&wc);
    WNDCLASSEXW cc{sizeof cc};
    cc.lpfnWndProc = canvasProc;
    cc.hInstance = inst;
    cc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    cc.lpszClassName = L"SkrivarkCanvas";
    RegisterClassExW(&cc);
    WNDCLASSEXW pc{sizeof pc};
    pc.lpfnWndProc = pageProc;
    pc.hInstance = inst;
    pc.hCursor = LoadCursor(nullptr, IDC_IBEAM);
    pc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    pc.lpszClassName = L"SkrivarkPage";
    RegisterClassExW(&pc);
    WINDOWPLACEMENT wp{sizeof wp};
    bool placed = loadPlacement(wp);
    HWND h = CreateWindowExW(0, L"Skrivark", L"Skrivark", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1200, 850, nullptr, nullptr, inst, nullptr);
    if (!h) return 1;
    if (placed) {
        if (wp.showCmd == SW_SHOWMINIMIZED) wp.showCmd = SW_SHOWNORMAL;
        if (show != SW_SHOWDEFAULT && show != SW_SHOWNORMAL) wp.showCmd = show;
        SetWindowPlacement(h, &wp);
    } else {
        int w = dpiScale(1200), hh = dpiScale(860);
        SetWindowPos(h, nullptr, 0, 0, w, hh, SWP_NOMOVE | SWP_NOZORDER);
        ShowWindow(h, show);
    }
    frameLayout();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) openDocument(argv[1]);
    if (argv) LocalFree(argv);
    accel = buildAccel();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (findDlg && IsDialogMessageW(findDlg, &m)) continue;
        HWND f = GetFocus();
        if ((f == app.re || f == h || f == app.canvas) && TranslateAcceleratorW(h, accel, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    OleUninitialize();
    return (int)m.wParam;
}
