// frame.cpp - main window: toolbar, slide thumbnails, notes, status bar, menus, colour picker, slide show and WinMain.
#include "app.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <fstream>

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "comdlg32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "advapi32")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static const COLORREF C_BAR = RGB(243, 243, 243), C_HOVER = RGB(225, 225, 225), C_ON = RGB(250, 222, 205), C_TEXT = RGB(40, 40, 40),
                      C_ACCENT = RGB(196, 67, 30), C_LINE = RGB(214, 214, 214), C_PANE = RGB(232, 232, 232);

// ---------------- toolbar ----------------
struct ToolDef {
    int cmd;
    const wchar_t *glyph;   // Segoe MDL2 / Fluent icon, or nullptr
    const wchar_t *text;    // label (after the glyph if both)
    const wchar_t *tip;
    int width;              // 96-dpi px; 0 = separator; -1 font box; -2 size box
    RECT rc;
    bool hidden;            // did not fit: reachable through the overflow button
};
static ToolDef tools[] = {
    {CM_NEW, L"\xE8A5", nullptr, L"New (Ctrl+N)", 32},
    {CM_OPEN, L"\xE8E5", nullptr, L"Open (Ctrl+O)", 32},
    {CM_SAVE, L"\xE74E", nullptr, L"Save (Ctrl+S)", 32},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_UNDO, L"\xE7A7", nullptr, L"Undo (Ctrl+Z)", 32},
    {CM_REDO, L"\xE7A6", nullptr, L"Redo (Ctrl+Y)", 32},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_NEWSLIDE, L"\xE710", L"New Slide \x25BE", L"New slide (Ctrl+M)", 100},
    {CM_LAYOUT, nullptr, L"Layout \x25BE", L"Slide layout", 66},
    {0, nullptr, nullptr, nullptr, 0},
    {0, nullptr, nullptr, L"Font", -1},
    {0, nullptr, nullptr, L"Font size", -2},
    {CM_FONTGROW, nullptr, L"A\x25B2", L"Increase font size (Ctrl+])", 30},
    {CM_FONTSHRINK, nullptr, L"A\x25BC", L"Decrease font size (Ctrl+[)", 30},
    {CM_BOLD, L"\xE8DD", nullptr, L"Bold (Ctrl+B)", 30},
    {CM_ITALIC, L"\xE8DB", nullptr, L"Italic (Ctrl+I)", 30},
    {CM_UNDERLINE, L"\xE8DC", nullptr, L"Underline (Ctrl+U)", 30},
    {CM_STRIKE, nullptr, L"ab", L"Strikethrough", 30},
    {CM_FONTCOLOR, L"\xE8D3", nullptr, L"Font color", 30},
    {CM_FONTCOLORPICK, nullptr, L"\x25BE", L"Choose font color", 14},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_BULLETS, L"\xE8FD", nullptr, L"Bullets", 30},
    {CM_NUMBERING, nullptr, L"1.", L"Numbering", 30},
    {CM_ALIGNLEFT, L"\xE8E4", nullptr, L"Align left (Ctrl+L)", 30},
    {CM_ALIGNCENTER, L"\xE8E3", nullptr, L"Center (Ctrl+E)", 30},
    {CM_ALIGNRIGHT, L"\xE8E2", nullptr, L"Align right (Ctrl+R)", 30},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_TEXTBOX, nullptr, L"Text Box", L"Draw a text box", 62},
    {CM_SHAPES, nullptr, L"Shapes \x25BE", L"Insert a shape", 66},
    {CM_PICTURE, L"\xEB9F", nullptr, L"Insert picture", 32},
    {CM_FILL, L"\xE7E6", nullptr, L"Shape fill", 30},
    {CM_FILLPICK, nullptr, L"\x25BE", L"Choose shape fill", 14},
    {CM_LINE, nullptr, L"\x25AD", L"Shape outline", 30},
    {CM_LINEPICK, nullptr, L"\x25BE", L"Choose outline color and weight", 14},
    {CM_ARRANGE, nullptr, L"Arrange \x25BE", L"Order, align, rotate", 72},
    {0, nullptr, nullptr, nullptr, 0},
    {CM_SHOWSTART, L"\xE768", L"Slide Show", L"Start slide show (F5)", 96},
};
static const int NTOOLS = sizeof tools / sizeof *tools;
static int hoverTool = -1;
static HWND tip;
static RECT rcMore;
static RECT rcToolbar, rcStatus, rcNotesBtn, rcZoomOut, rcZoomIn, rcZoomText, rcFit, rcThumbs, rcNotesSplit;
static HACCEL accel;
static int notesH = 0;
static const LPARAM FROM_TOOLBAR = 1, FROM_MENU2 = 2;
static const int CB_ENTER = 0x7000;

static HFONT uiFont(int px, int weight = FW_NORMAL, const wchar_t *face = L"Segoe UI") {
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
        wcscpy_s(lf.lfFaceName, L"Segoe Fluent Icons");
        lf.lfCharSet = DEFAULT_CHARSET;
        EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM p) -> int { *(bool *)p = true; return 0; }, (LPARAM)&found, 0);
        ReleaseDC(nullptr, dc);
        return found;
    }();
    return uiFont(px, FW_NORMAL, fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets");
}
static void fillRect(HDC dc, RECT r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
static COLORREF toColorref(uint32_t rgb) { return RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

static bool textActive() {
    if (app.edit >= 0) return true;
    for (int i : app.sel) if (i < (int)slide().shapes.size() && slide().shapes[i].hasText) return true;
    return false;
}
static bool toolOn(int cmd) {
    if (!textActive()) return false;
    RunProps r = currentRunProps();
    ParaProps p = currentParaProps();
    switch (cmd) {
    case CM_BOLD: return r.b == 1;
    case CM_ITALIC: return r.i == 1;
    case CM_UNDERLINE: return !r.u.empty() && r.u != "none";
    case CM_STRIKE: return !r.strike.empty() && r.strike != "noStrike";
    case CM_ALIGNLEFT: return p.algn == "l";
    case CM_ALIGNCENTER: return p.algn == "ctr";
    case CM_ALIGNRIGHT: return p.algn == "r";
    case CM_BULLETS: return p.bu == ParaProps::BuChar;
    case CM_NUMBERING: return p.bu == ParaProps::BuAuto;
    case CM_TEXTBOX: return app.tool == Tool::TextBox;
    }
    return false;
}
static bool toolEnabled(int cmd) {
    switch (cmd) {
    case CM_UNDO: return !app.undo.empty() || app.edit >= 0;
    case CM_REDO: return !app.redo.empty();
    case CM_FILL: case CM_FILLPICK: case CM_LINE: case CM_LINEPICK: case CM_ARRANGE: return !app.sel.empty();
    case CM_BOLD: case CM_ITALIC: case CM_UNDERLINE: case CM_STRIKE: case CM_FONTCOLOR: case CM_FONTCOLORPICK: case CM_FONTGROW: case CM_FONTSHRINK:
    case CM_ALIGNLEFT: case CM_ALIGNCENTER: case CM_ALIGNRIGHT: case CM_BULLETS: case CM_NUMBERING:
        return textActive() || (app.sel.size() > 0 && slide().shapes[app.sel[0]].kind == Shape::Sp);
    }
    return true;
}

static void layoutFrame() {
    RECT rc;
    GetClientRect(app.frame, &rc);
    int tb = dpiScale(40), sb = dpiScale(26), tw = dpiScale(196);
    rcToolbar = {0, 0, rc.right, tb};
    rcStatus = {0, rc.bottom - sb, rc.right, rc.bottom};
    int x = dpiScale(6), pad = dpiScale(4), limit = rc.right - dpiScale(34);
    bool full = false;
    for (auto &t : tools) {
        int w = t.width == 0 ? pad * 2 : t.width == -1 ? dpiScale(144) : t.width == -2 ? dpiScale(56) : dpiScale(t.width) + 1;
        t.hidden = full || x + w > limit;
        if (t.hidden) { full = true; t.rc = {}; }
        else if (t.width == 0) t.rc = {x + pad / 2, pad * 2, x + pad / 2 + 1, tb - pad * 2};
        else if (t.width < 0) t.rc = {x, pad + dpiScale(3), x + w - dpiScale(4), tb};
        else t.rc = {x, pad, x + w - 1, tb - pad};
        HWND box = t.width == -1 ? app.fontBox : t.width == -2 ? app.sizeBox : nullptr;
        if (box) {
            ShowWindow(box, t.hidden ? SW_HIDE : SW_SHOW);
            if (!t.hidden) MoveWindow(box, t.rc.left, t.rc.top, t.rc.right - t.rc.left, dpiScale(320), TRUE);
        }
        if (!t.hidden) x += w;
    }
    rcMore = full ? RECT{rc.right - dpiScale(32), pad, rc.right - dpiScale(4), tb - pad} : RECT{};
    int top = tb, bottom = rcStatus.top;
    rcThumbs = {0, top, tw, bottom};
    MoveWindow(app.thumbs, 0, top, tw, bottom - top, TRUE);
    int cx = tw + 1, cw = std::max(0, (int)rc.right - cx);
    notesH = app.notesVisible ? std::clamp((bottom - top) / 6, dpiScale(60), dpiScale(160)) : 0;
    int canvasH = std::max(0, bottom - top - (notesH ? notesH + dpiScale(5) : 0));
    MoveWindow(app.canvas, cx, top, cw, canvasH, TRUE);
    rcNotesSplit = {cx, top + canvasH, rc.right, top + canvasH + dpiScale(5)};
    ShowWindow(app.notes, notesH ? SW_SHOW : SW_HIDE);
    if (notesH) MoveWindow(app.notes, cx + dpiScale(10), rcNotesSplit.bottom, std::max(0, cw - dpiScale(10)), notesH, TRUE);
    for (int i = 0; i < NTOOLS; i++) {
        TOOLINFOW ti{sizeof ti};
        ti.hwnd = app.frame;
        ti.uId = i + 1;
        ti.rect = tools[i].rc;
        SendMessageW(tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
}

static float zoomPercent() { return canvasScale() * 72.f / GetDpiForWindow(app.canvas) * 100.f; }

static void paintFrame(HDC out, const RECT &clip) {
    RECT rc;
    GetClientRect(app.frame, &rc);
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bm = CreateCompatibleBitmap(out, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT);
    fillRect(dc, rc, C_BAR);
    for (auto &t : tools) {
        int i = (int)(&t - tools);
        if (t.hidden) continue;
        if (t.width == 0) { fillRect(dc, t.rc, C_LINE); continue; }
        if (t.width < 0) continue;
        bool on = toolOn(t.cmd), en = toolEnabled(t.cmd);
        if (i == hoverTool && en) fillRect(dc, t.rc, C_HOVER);
        else if (on) fillRect(dc, t.rc, C_ON);
        SetTextColor(dc, en ? C_TEXT : RGB(170, 170, 170));
        RECT r = t.rc;
        if (t.glyph && t.text) {
            r.left += dpiScale(8);
            SelectObject(dc, glyphFont(dpiScale(15)));
            DrawTextW(dc, t.glyph, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            r.left += dpiScale(22);
            SelectObject(dc, uiFont(dpiScale(13)));
            DrawTextW(dc, t.text, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        } else if (t.glyph) {
            SelectObject(dc, glyphFont(dpiScale(16)));
            DrawTextW(dc, t.glyph, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            bool strike = t.cmd == CM_STRIKE;
            HFONT f = strike ? CreateFontW(-dpiScale(14), 0, 0, 0, FW_NORMAL, 0, 0, TRUE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI")
                             : uiFont(dpiScale(t.cmd == CM_FONTGROW || t.cmd == CM_FONTSHRINK || t.cmd == CM_LINE ? 14 : 13), t.cmd == CM_FONTGROW || t.cmd == CM_FONTSHRINK || t.cmd == CM_NUMBERING ? FW_SEMIBOLD : FW_NORMAL);
            SelectObject(dc, f);
            DrawTextW(dc, t.text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (strike) { SelectObject(dc, uiFont(dpiScale(13))); DeleteObject(f); }
        }
        if (t.cmd == CM_FONTCOLOR || t.cmd == CM_FILL || t.cmd == CM_LINE) {
            const ColorSpec &c = t.cmd == CM_FONTCOLOR ? app.fontColor : t.cmd == CM_FILL ? app.fillColor : app.lineColor;
            RECT sw{r.left + dpiScale(7), r.bottom - dpiScale(7), r.right - dpiScale(7), r.bottom - dpiScale(3)};
            fillRect(dc, sw, toColorref(resolveColor(app.deck, slide(), c)));
        }
    }
    if (rcMore.right) {
        if (hoverTool == -2) fillRect(dc, rcMore, C_HOVER);
        SetTextColor(dc, C_TEXT);
        SelectObject(dc, uiFont(dpiScale(15)));
        DrawTextW(dc, L"\x00BB", -1, &rcMore, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    fillRect(dc, {0, rcToolbar.bottom - 1, rc.right, rcToolbar.bottom}, C_LINE);
    // around the panes
    fillRect(dc, {rcThumbs.right, rcToolbar.bottom, rcThumbs.right + 1, rcStatus.top}, C_LINE);
    if (notesH) {
        fillRect(dc, rcNotesSplit, C_PANE);
        fillRect(dc, {rcNotesSplit.left, rcNotesSplit.bottom, rcNotesSplit.left + dpiScale(10), rcStatus.top}, RGB(255, 255, 255));
    }
    // status bar
    fillRect(dc, rcStatus, RGB(240, 240, 240));
    fillRect(dc, {0, rcStatus.top, rc.right, rcStatus.top + 1}, C_LINE);
    SelectObject(dc, uiFont(dpiScale(12)));
    SetTextColor(dc, RGB(70, 70, 70));
    RECT sl = rcStatus;
    sl.left += dpiScale(10);
    std::wstring st = L"Slide " + std::to_wstring(app.cur + 1) + L" of " + std::to_wstring(app.deck.slides.size());
    if (slide().hidden) st += L"   (hidden)";
    if (app.edit >= 0) st += L"   Editing text";
    else if (app.tool != Tool::Select) st += L"   Click and drag to draw";
    else if (app.sel.size() > 1) st += L"   " + std::to_wstring(app.sel.size()) + L" objects selected";
    DrawTextW(dc, st.c_str(), -1, &sl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    int zx = rc.right - dpiScale(8);
    rcFit = {zx - dpiScale(26), rcStatus.top, zx, rcStatus.bottom};
    rcZoomText = {rcFit.left - dpiScale(52), rcStatus.top, rcFit.left - dpiScale(4), rcStatus.bottom};
    rcZoomIn = {rcZoomText.left - dpiScale(22), rcStatus.top, rcZoomText.left, rcStatus.bottom};
    rcZoomOut = {rcZoomIn.left - dpiScale(22), rcStatus.top, rcZoomIn.left, rcStatus.bottom};
    rcNotesBtn = {rcZoomOut.left - dpiScale(80), rcStatus.top + dpiScale(2), rcZoomOut.left - dpiScale(14), rcStatus.bottom - dpiScale(2)};
    if (app.notesVisible) fillRect(dc, rcNotesBtn, RGB(222, 222, 222));
    SelectObject(dc, glyphFont(dpiScale(12)));
    RECT nb = rcNotesBtn;
    nb.left += dpiScale(6);
    DrawTextW(dc, L"\xE70B", -1, &nb, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    nb.left += dpiScale(18);
    SelectObject(dc, uiFont(dpiScale(12)));
    DrawTextW(dc, L"Notes", -1, &nb, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, L"\x2212", -1, &rcZoomOut, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, L"+", -1, &rcZoomIn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, (std::to_wstring((int)lround(zoomPercent())) + L"%").c_str(), -1, &rcZoomText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, glyphFont(dpiScale(12)));
    if (app.zoom <= 0) SetTextColor(dc, C_ACCENT);
    DrawTextW(dc, L"\xE9A6", -1, &rcFit, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    BitBlt(out, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, dc, clip.left, clip.top, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

static bool syncingNotes = false;
void frameRefresh() {
    if (!app.frame || app.deck.slides.empty()) return;
    std::wstring name = app.path.empty() ? L"Presentation" : app.path.substr(app.path.find_last_of(L"\\/") + 1);
    std::wstring title = (app.dirty ? L"*" : L"") + name + L" - Bildspel";
    wchar_t curTitle[512];
    GetWindowTextW(app.frame, curTitle, 512);
    if (title != curTitle) SetWindowTextW(app.frame, title.c_str());
    if (GetFocus() != app.notes) {
        int n = GetWindowTextLengthW(app.notes);
        std::wstring t(n + 1, 0);
        GetWindowTextW(app.notes, &t[0], n + 1);
        t.resize(n);
        if (t != slide().notes) {
            syncingNotes = true;
            SetWindowTextW(app.notes, slide().notes.c_str());
            syncingNotes = false;
        }
    }
    bool combos = textActive();
    RunProps r = currentRunProps();
    HWND f = GetFocus();
    if (f != app.fontBox && GetParent(f) != app.fontBox && !SendMessageW(app.fontBox, CB_GETDROPPEDSTATE, 0, 0)) {
        std::wstring fn = combos ? resolvedFontName(app.deck, slide(), r.latin) : L"";
        SetWindowTextW(app.fontBox, fn.c_str());
    }
    if (f != app.sizeBox && GetParent(f) != app.sizeBox && !SendMessageW(app.sizeBox, CB_GETDROPPEDSTATE, 0, 0)) {
        wchar_t b[16] = L"";
        if (combos) {
            float sz = r.sz / 100.f;
            if (app.edit < 0 && !app.sel.empty()) {
                const Shape &sh = slide().shapes[app.sel[0]];
                BodyProps bp = effectiveBody(app.deck, slide(), sh);
                if (bp.fit == BodyProps::FitNorm) sz *= bp.fontScale / 100000.f;
            } else if (app.edit >= 0) {
                BodyProps bp = effectiveBody(app.deck, slide(), slide().shapes[app.edit]);
                if (bp.fit == BodyProps::FitNorm) sz *= bp.fontScale / 100000.f;
            }
            swprintf_s(b, L"%g", std::round(sz * 2) / 2);
        }
        SetWindowTextW(app.sizeBox, b);
    }
    InvalidateRect(app.frame, &rcToolbar, FALSE);
    InvalidateRect(app.frame, &rcStatus, FALSE);
}

// ---------------- colour picker ----------------
struct PickState {
    HWND wnd = nullptr;
    int hover = -1, result = -1;
    bool done = false;
    const wchar_t *noneLabel = L"No Fill";
    std::vector<ColorSpec> cells;   // 60 theme + 10 standard
};
static PickState pick;
static const int PCOLS = 10;
static RECT pickCell(int i) {
    int c = dpiScale(18), g = dpiScale(4), m = dpiScale(10), top = dpiScale(28);
    int col = i % PCOLS, row = i / PCOLS;
    int y = top + row * (c + (row == 0 ? g * 2 : 1));
    if (row >= 6) y = top + (c + g * 2) + 5 * (c + 1) + dpiScale(30) + (row - 6) * c;
    return {m + col * (c + g), y, m + col * (c + g) + c, y + c};
}
static RECT pickRow(int k) {   // 0: none, 1: more colours
    RECT last = pickCell(69);
    int y = last.bottom + dpiScale(8) + k * dpiScale(26);
    return {dpiScale(6), y, pickCell(9).right + dpiScale(4), y + dpiScale(24)};
}
static LRESULT CALLBACK pickProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        fillRect(dc, rc, RGB(252, 252, 252));
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, uiFont(dpiScale(12), FW_SEMIBOLD));
        SetTextColor(dc, RGB(90, 90, 90));
        RECT t{dpiScale(10), dpiScale(6), rc.right, dpiScale(26)};
        DrawTextW(dc, L"Theme Colors", -1, &t, DT_LEFT | DT_SINGLELINE);
        RECT s0 = pickCell(60);
        t = {dpiScale(10), s0.top - dpiScale(22), rc.right, s0.top - dpiScale(4)};
        DrawTextW(dc, L"Standard Colors", -1, &t, DT_LEFT | DT_SINGLELINE);
        for (int i = 0; i < (int)pick.cells.size(); i++) {
            RECT r = pickCell(i);
            fillRect(dc, r, toColorref(resolveColor(app.deck, slide(), pick.cells[i])));
            if (i == pick.hover) {
                InflateRect(&r, 1, 1);
                FrameRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
                InflateRect(&r, -1, -1);
                SetDCBrushColor(dc, RGB(255, 255, 255));
                FrameRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
            } else if (i < 60 && i % PCOLS < 2) {
                SetDCBrushColor(dc, RGB(200, 200, 200));
                FrameRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
            }
        }
        SelectObject(dc, uiFont(dpiScale(13)));
        SetTextColor(dc, C_TEXT);
        for (int k = 0; k < 2; k++) {
            RECT r = pickRow(k);
            if (pick.hover == 100 + k) fillRect(dc, r, C_HOVER);
            r.left += dpiScale(8);
            DrawTextW(dc, k == 0 ? pick.noneLabel : L"More Colors...", -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int hv = -1;
        for (int i = 0; i < (int)pick.cells.size(); i++) { RECT r = pickCell(i); if (PtInRect(&r, p)) hv = i; }
        for (int k = 0; k < 2; k++) { RECT r = pickRow(k); if (PtInRect(&r, p)) hv = 100 + k; }
        if (hv != pick.hover) { pick.hover = hv; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP:
        if (pick.hover >= 0) { pick.result = pick.hover; pick.done = true; }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) pick.done = true;
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) pick.done = true;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

bool pickColor(HWND owner, POINT at, ColorSpec &out, bool &none, const wchar_t *noneLabel) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = pickProc;
        wc.hInstance = app.inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"BildspelColors";
        wc.style = CS_DROPSHADOW;
        RegisterClassW(&wc);
        reg = true;
    }
    pick = PickState();
    pick.noneLabel = noneLabel;
    static const char *slots[10] = {"bg1", "tx1", "bg2", "tx2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6"};
    std::vector<std::vector<std::pair<std::string, int>>> light = {{{"lumMod", 20000}, {"lumOff", 80000}}, {{"lumMod", 40000}, {"lumOff", 60000}}, {{"lumMod", 60000}, {"lumOff", 40000}}, {{"lumMod", 75000}}, {{"lumMod", 50000}}};
    std::vector<std::vector<std::pair<std::string, int>>> white = {{{"lumMod", 95000}}, {{"lumMod", 85000}}, {{"lumMod", 75000}}, {{"lumMod", 65000}}, {{"lumMod", 50000}}};
    std::vector<std::vector<std::pair<std::string, int>>> black = {{{"lumMod", 50000}, {"lumOff", 50000}}, {{"lumMod", 65000}, {"lumOff", 35000}}, {{"lumMod", 75000}, {"lumOff", 25000}}, {{"lumMod", 85000}, {"lumOff", 15000}}, {{"lumMod", 95000}, {"lumOff", 5000}}};
    pick.cells.resize(60);
    for (int c = 0; c < 10; c++) {
        ColorSpec base = ColorSpec::fromScheme(slots[c]);
        uint32_t rgb = resolveColor(app.deck, slide(), base);
        double lum = ((rgb >> 16 & 255) * 0.3 + (rgb >> 8 & 255) * 0.59 + (rgb & 255) * 0.11) / 255;
        auto &var = lum > 0.85 ? white : lum < 0.15 ? black : light;
        pick.cells[c] = base;
        for (int r = 0; r < 5; r++) {
            ColorSpec v = base;
            v.mods = var[r];
            pick.cells[10 + r * 10 + c] = v;
        }
    }
    for (uint32_t s : {0xC00000u, 0xFF0000u, 0xFFC000u, 0xFFFF00u, 0x92D050u, 0x00B050u, 0x00B0F0u, 0x0070C0u, 0x002060u, 0x7030A0u}) pick.cells.push_back(ColorSpec::fromRgb(s));
    RECT r2 = pickRow(1);
    int w = r2.right + dpiScale(6), h = r2.bottom + dpiScale(6);
    HMONITOR mon = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(mon, &mi);
    at.x = std::min(at.x, mi.rcWork.right - w);
    if (at.y + h > mi.rcWork.bottom) at.y = std::max(mi.rcWork.top, at.y - h);
    pick.wnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"BildspelColors", L"", WS_POPUP | WS_BORDER, at.x, at.y, w, h, owner, nullptr, app.inst, nullptr);
    ShowWindow(pick.wnd, SW_SHOW);
    SetForegroundWindow(pick.wnd);
    SetFocus(pick.wnd);
    MSG m;
    while (!pick.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
        if ((m.message == WM_LBUTTONDOWN || m.message == WM_RBUTTONDOWN || m.message == WM_NCLBUTTONDOWN) && m.hwnd != pick.wnd) { pick.done = true; break; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DestroyWindow(pick.wnd);
    pick.wnd = nullptr;
    none = false;
    if (pick.result >= 0 && pick.result < (int)pick.cells.size()) { out = pick.cells[pick.result]; return true; }
    if (pick.result == 100) { none = true; return true; }
    if (pick.result == 101) {
        static COLORREF custom[16];
        CHOOSECOLORW cc{sizeof cc};
        cc.hwndOwner = owner;
        uint32_t rgb = resolveColor(app.deck, slide(), out);
        cc.rgbResult = toColorref(rgb);
        cc.lpCustColors = custom;
        cc.Flags = CC_RGBINIT | CC_FULLOPEN;
        if (!ChooseColorW(&cc)) return false;
        out = ColorSpec::fromRgb(GetRValue(cc.rgbResult) << 16 | GetGValue(cc.rgbResult) << 8 | GetBValue(cc.rgbResult));
        return true;
    }
    return false;
}

// ---------------- menus from toolbar buttons ----------------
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
static int popupAt(HMENU m, int cmd, LPARAM src) {
    POINT p;
    if (src == FROM_TOOLBAR) p = belowTool(cmd);
    else GetCursorPos(&p);
    int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    return r;
}

static const struct { const char *geom; const wchar_t *name; } SHAPES[] = {
    {"rect", L"&Rectangle"}, {"roundRect", L"R&ounded Rectangle"}, {"ellipse", L"O&val"}, {"triangle", L"&Triangle"}, {"rtTriangle", L"Right Triangle"},
    {"diamond", L"&Diamond"}, {"parallelogram", L"&Parallelogram"}, {"trapezoid", L"Trapezoid"}, {"pentagon", L"Pentagon"}, {"hexagon", L"&Hexagon"},
    {"octagon", L"Octagon"}, {"plus", L"Plus"}, {"heart", L"Heart"}, {"can", L"Cylinder"}, {"star5", L"&Star"}, {"star4", L"4-Point Star"},
    {"rightArrow", L"Right &Arrow"}, {"leftArrow", L"Left Arrow"}, {"upArrow", L"Up Arrow"}, {"downArrow", L"Down Arrow"}, {"leftRightArrow", L"Left-Right Arrow"},
    {"chevron", L"&Chevron"}, {"homePlate", L"Pentagon Arrow"}, {"wedgeRectCallout", L"Speech &Bubble"}, {"wedgeRoundRectCallout", L"Rounded Speech Bubble"},
    {"wedgeEllipseCallout", L"Oval Speech Bubble"}, {"line", L"&Line"}, {"straightConnector1", L"Line &Arrow"},
};

static void shapesMenu(LPARAM src) {
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < (int)(sizeof SHAPES / sizeof *SHAPES); i++) {
        if (i == 16 || i == 23 || i == 26) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, CM_SHAPE_FIRST + i, SHAPES[i].name);
    }
    int r = popupAt(m, CM_SHAPES, src);
    if (r) SendMessageW(app.frame, WM_COMMAND, r, 0);
}

static void layoutMenu(bool forNew, LPARAM src) {
    HMENU m = CreatePopupMenu();
    auto ls = layoutList();
    for (int i = 0; i < (int)ls.size(); i++) {
        std::wstring n = wide(layoutName(app.deck, ls[i]));
        if (n.empty()) n = L"Layout " + std::to_wstring(i + 1);
        AppendMenuW(m, MF_STRING | (!forNew && ls[i] == slide().layout ? MF_CHECKED : 0), (forNew ? CM_NEWSLIDE_FIRST : CM_LAYOUT_FIRST) + i, n.c_str());
    }
    if (forNew) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, CM_DUPSLIDE, L"&Duplicate Selected Slide");
    }
    int r = popupAt(m, forNew ? CM_NEWSLIDE : CM_LAYOUT, src);
    if (r >= CM_LAYOUT_FIRST && r - CM_LAYOUT_FIRST < (int)ls.size()) setLayout(ls[r - CM_LAYOUT_FIRST]);
    else if (r >= CM_NEWSLIDE_FIRST && r - CM_NEWSLIDE_FIRST < (int)ls.size()) newSlide(ls[r - CM_NEWSLIDE_FIRST]);
    else if (r == CM_DUPSLIDE) duplicateSlide();
}

static void arrangeMenu(LPARAM src) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_TOFRONT, L"Bring to &Front\tCtrl+Shift+]");
    AppendMenuW(m, MF_STRING, CM_FORWARD, L"Bring For&ward");
    AppendMenuW(m, MF_STRING, CM_BACKWARD, L"Send Back&ward");
    AppendMenuW(m, MF_STRING, CM_TOBACK, L"Send to &Back\tCtrl+Shift+[");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_OBJ_LEFT, L"Align &Left");
    AppendMenuW(m, MF_STRING, CM_OBJ_CENTER, L"Align &Center");
    AppendMenuW(m, MF_STRING, CM_OBJ_RIGHT, L"Align &Right");
    AppendMenuW(m, MF_STRING, CM_OBJ_TOP, L"Align &Top");
    AppendMenuW(m, MF_STRING, CM_OBJ_MIDDLE, L"Align &Middle");
    AppendMenuW(m, MF_STRING, CM_OBJ_BOTTOM, L"Align B&ottom");
    UINT dist = app.sel.size() >= 3 ? MF_STRING : MF_GRAYED;
    AppendMenuW(m, dist, CM_DIST_H, L"Distribute &Horizontally");
    AppendMenuW(m, dist, CM_DIST_V, L"Distribute &Vertically");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_ROTATE_R, L"Rotate Right 90\x00B0");
    AppendMenuW(m, MF_STRING, CM_ROTATE_L, L"Rotate Left 90\x00B0");
    AppendMenuW(m, MF_STRING, CM_FLIPV, L"Flip &Vertical");
    AppendMenuW(m, MF_STRING, CM_FLIPH, L"Flip Hori&zontal");
    int r = popupAt(m, CM_ARRANGE, src);
    if (r) SendMessageW(app.frame, WM_COMMAND, r, 0);
}

static void lineMenu(LPARAM src) {
    POINT p = src == FROM_TOOLBAR ? belowTool(CM_LINEPICK) : POINT{};
    if (src != FROM_TOOLBAR) GetCursorPos(&p);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"&Color...");
    AppendMenuW(m, MF_STRING, 2, L"&No Outline");
    HMENU w = CreatePopupMenu();
    static const float widths[] = {0.25f, 0.5f, 0.75f, 1, 1.5f, 2.25f, 3, 4.5f, 6};
    for (int i = 0; i < 9; i++) {
        wchar_t b[32];
        swprintf_s(b, L"%g pt", widths[i]);
        AppendMenuW(w, MF_STRING, 10 + i, b);
    }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)w, L"&Weight");
    static const struct { const char *dash; const wchar_t *name; } dashes[] = {
        {"solid", L"Solid"}, {"sysDot", L"Round Dot"}, {"sysDash", L"Square Dot"}, {"dash", L"Dash"}, {"dashDot", L"Dash Dot"}, {"lgDash", L"Long Dash"}, {"lgDashDot", L"Long Dash Dot"}};
    HMENU d = CreatePopupMenu();
    for (int i = 0; i < 7; i++) AppendMenuW(d, MF_STRING, 30 + i, dashes[i].name);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)d, L"&Dashes");
    bool lines = false;
    for (int i : app.sel) if (i < (int)slide().shapes.size() && slide().shapes[i].isLine()) lines = true;
    HMENU a = CreatePopupMenu();
    AppendMenuW(a, MF_STRING, 40, L"No Arrows");
    AppendMenuW(a, MF_STRING, 41, L"Arrow at End");
    AppendMenuW(a, MF_STRING, 42, L"Arrow at Start");
    AppendMenuW(a, MF_STRING, 43, L"Arrows at Both Ends");
    AppendMenuW(m, MF_POPUP | (lines ? 0 : MF_GRAYED), (UINT_PTR)a, L"&Arrows");
    int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (r >= 30 && r < 37) setLineStyle(dashes[r - 30].dash, nullptr, nullptr);
    if (r >= 40 && r <= 43) setLineStyle(nullptr, r == 42 || r == 43 ? "triangle" : "", r == 41 || r == 43 ? "triangle" : "");
    if (r == 1) {
        ColorSpec c = app.lineColor;
        bool none;
        if (pickColor(app.frame, p, c, none, L"No Outline")) setLine(none ? nullptr : &c);
    } else if (r == 2) setLine(nullptr);
    else if (r >= 10 && r < 19) setLineWidth((int)lround(widths[r - 10] * EMU_PT));
}

static void showShortcuts() {
    MessageBoxW(app.frame,
                L"Slides\n"
                L"  Ctrl+M\tnew slide\n  Page Up / Page Down\tprevious / next slide\n  F5 / Shift+F5\tslide show from start / current slide\n\n"
                L"Objects\n"
                L"  Click, Shift+click, drag\tselect\n  Arrows (Ctrl: fine)\tnudge\n  Shift while dragging\tstraight / keep proportions\n"
                L"  Alt while dragging\tno smart guides\n  Ctrl+D\tduplicate\n  Ctrl+Shift+] / [\tbring to front / send to back\n"
                L"  Tab / Shift+Tab\tnext / previous object\n  Enter or F2\tedit text\n\n"
                L"Text\n"
                L"  Ctrl+B / I / U\tbold / italic / underline\n  Ctrl+] / Ctrl+[\tlarger / smaller text\n  Ctrl+L / E / R / J\talign left / center / right / justify\n"
                L"  Tab / Shift+Tab at start of line\tdemote / promote bullet\n  Shift+Enter\tline break\n  Esc\tstop editing text\n\n"
                L"Slide show\n"
                L"  Space, Enter, arrows, click\tnext / previous\n  Number + Enter\tgo to slide\n  B / W\tblack / white screen\n  Esc\tend show",
                L"Keyboard shortcuts", MB_OK);
}

// ---------------- commands ----------------
static void growFont(bool up) {
    static const float sizes[] = {8, 9, 10, 10.5f, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 44, 48, 54, 60, 66, 72, 80, 88, 96};
    float cur = currentRunProps().sz / 100.f, next = cur;
    if (up) { for (float s : sizes) if (s > cur + 0.01f) { next = s; break; } if (next == cur) next = cur + 10; }
    else { for (int i = 23; i >= 0; i--) if (sizes[i] < cur - 0.01f) { next = sizes[i]; break; } if (next == cur) next = std::max(1.f, cur - 1); }
    int v = (int)lround(next * 100);
    formatRuns([v](RunProps &r) { r.sz = v; });
}

static void setBullets(ParaProps::Bullet kind) {
    ParaProps cur = currentParaProps();
    bool off = cur.bu == kind;
    formatParas([&](ParaProps &p) {
        if (off) { p.bu = ParaProps::BuNone; return; }
        p.bu = kind;
        if (kind == ParaProps::BuChar) { p.buChar = L"\x2022"; p.buFont = "Arial"; }
        else { p.buAuto = "arabicPeriod"; p.buStart = 1; }
        if (cur.marL <= 0) { p.marL = 285750; p.indent = -285750; }
    });
}

static void command(int id, LPARAM src) {
    bool editing = app.edit >= 0;
    switch (id) {
    case CM_NEW: if (confirmClose()) newPresentation(); break;
    case CM_OPEN: {
        if (!confirmClose()) break;
        wchar_t file[MAX_PATH] = L"";
        OPENFILENAMEW of{sizeof of};
        of.hwndOwner = app.frame;
        of.lpstrFilter = L"PowerPoint Presentations (*.pptx;*.ppsx;*.potx;*.pptm)\0*.pptx;*.ppsx;*.potx;*.pptm\0All Files (*.*)\0*.*\0";
        of.lpstrFile = file;
        of.nMaxFile = MAX_PATH;
        of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&of)) openFile(file);
        break;
    }
    case CM_SAVE: saveFile(); break;
    case CM_SAVEAS: saveAs(); break;
    case CM_EXPORTPNG: exportPng(false); break;
    case CM_EXPORTALL: exportPng(true); break;
    case CM_EXIT: PostMessageW(app.frame, WM_CLOSE, 0, 0); break;
    case CM_UNDO: doUndo(); break;
    case CM_REDO: doRedo(); break;
    case CM_CUT: copySelection(true); break;
    case CM_COPY: copySelection(false); break;
    case CM_PASTE: paste(); break;
    case CM_DELETE: deleteSelection(); break;
    case CM_DUPLICATE: if (!editing) duplicateSelection(); break;
    case CM_SELECTALL:
        if (editing) {
            app.anchor = {0, 0};
            app.caret = textEnd(slide().shapes[app.edit].text);
            canvasEnsureCaret();
        } else {
            app.sel.clear();
            for (int i = 0; i < (int)slide().shapes.size(); i++) app.sel.push_back(i);
        }
        refresh(false);
        break;
    case CM_EDITTEXT: if (app.sel.size() == 1) enterTextEdit(app.sel[0], false); break;
    case CM_NEWSLIDE: if (src == FROM_TOOLBAR) layoutMenu(true, src); else newSlide(""); break;
    case CM_DUPSLIDE: duplicateSlide(); break;
    case CM_DELSLIDE: deleteSlide(); break;
    case CM_HIDESLIDE: toggleHideSlide(); break;
    case CM_LAYOUT: layoutMenu(false, src); break;
    case CM_SLIDEUP: moveSlide(app.cur, app.cur - 1); break;
    case CM_SLIDEDOWN: moveSlide(app.cur, app.cur + 1); break;
    case CM_TEXTBOX: exitTextEdit(); app.tool = app.tool == Tool::TextBox ? Tool::Select : Tool::TextBox; SetFocus(app.canvas); frameRefresh(); break;
    case CM_SHAPES: shapesMenu(src); break;
    case CM_PICTURE: insertPictureFile(); break;
    case CM_BOLD: { bool v = currentRunProps().b != 1; formatRuns([v](RunProps &r) { r.b = v; }); break; }
    case CM_ITALIC: { bool v = currentRunProps().i != 1; formatRuns([v](RunProps &r) { r.i = v; }); break; }
    case CM_UNDERLINE: { RunProps c = currentRunProps(); bool v = c.u.empty() || c.u == "none"; formatRuns([v](RunProps &r) { r.u = v ? "sng" : "none"; }); break; }
    case CM_STRIKE: { RunProps c = currentRunProps(); bool v = c.strike.empty() || c.strike == "noStrike"; formatRuns([v](RunProps &r) { r.strike = v ? "sngStrike" : "noStrike"; }); break; }
    case CM_FONTGROW: growFont(true); break;
    case CM_FONTSHRINK: growFont(false); break;
    case CM_FONTCOLOR: { ColorSpec c = app.fontColor; formatRuns([c](RunProps &r) { r.color = c; }); break; }
    case CM_FONTCOLORPICK: {
        ColorSpec c = app.fontColor;
        bool none;
        if (pickColor(app.frame, belowTool(CM_FONTCOLORPICK), c, none, L"Automatic")) {
            if (none) c = ColorSpec::fromScheme("tx1");
            app.fontColor = c;
            formatRuns([c](RunProps &r) { r.color = c; });
        }
        break;
    }
    case CM_ALIGNLEFT: formatParas([](ParaProps &p) { p.algn = "l"; }); break;
    case CM_ALIGNCENTER: formatParas([](ParaProps &p) { p.algn = "ctr"; }); break;
    case CM_ALIGNRIGHT: formatParas([](ParaProps &p) { p.algn = "r"; }); break;
    case CM_ALIGNJUSTIFY: formatParas([](ParaProps &p) { p.algn = "just"; }); break;
    case CM_BULLETS: setBullets(ParaProps::BuChar); break;
    case CM_NUMBERING: setBullets(ParaProps::BuAuto); break;
    case CM_INDENT: formatParas([](ParaProps &p) { p.lvl = std::min(8, p.lvl + 1); }); break;
    case CM_OUTDENT: formatParas([](ParaProps &p) { p.lvl = std::max(0, p.lvl - 1); }); break;
    case CM_VALIGNTOP: setAnchor("t"); break;
    case CM_VALIGNMID: setAnchor("ctr"); break;
    case CM_VALIGNBOTTOM: setAnchor("b"); break;
    case CM_FILL: { ColorSpec c = app.fillColor; setFill(&c); break; }
    case CM_FILLPICK: {
        ColorSpec c = app.fillColor;
        bool none;
        POINT p = src == FROM_TOOLBAR ? belowTool(CM_FILLPICK) : POINT{};
        if (src != FROM_TOOLBAR) GetCursorPos(&p);
        if (pickColor(app.frame, p, c, none, L"No Fill")) setFill(none ? nullptr : &c);
        break;
    }
    case CM_LINE: { ColorSpec c = app.lineColor; setLine(&c); break; }
    case CM_LINEPICK: lineMenu(src); break;
    case CM_ARRANGE: arrangeMenu(src); break;
    case CM_TOFRONT: case CM_FORWARD: case CM_BACKWARD: case CM_TOBACK: arrange(id); break;
    case CM_ROTATE_R: case CM_ROTATE_L: case CM_FLIPH: case CM_FLIPV: rotateFlip(id); break;
    case CM_OBJ_LEFT: case CM_OBJ_CENTER: case CM_OBJ_RIGHT: case CM_OBJ_TOP: case CM_OBJ_MIDDLE: case CM_OBJ_BOTTOM: case CM_DIST_H: case CM_DIST_V: alignShapes(id); break;
    case CM_BACKGROUND: case CM_BGALL: {
        ColorSpec c = ColorSpec::fromScheme("bg1");
        bool none;
        POINT p;
        GetCursorPos(&p);
        if (pickColor(app.frame, p, c, none, L"Automatic")) {
            if (none) c = ColorSpec::fromScheme("bg1");
            setBackground(c, id == CM_BGALL);
        }
        break;
    }
    case CM_SHOWSTART: startSlideShow(0); break;
    case CM_SHOWCURRENT: startSlideShow(app.cur); break;
    case CM_NOTES: app.notesVisible = !app.notesVisible; layoutFrame(); InvalidateRect(app.frame, nullptr, FALSE); break;
    case CM_ZOOMIN: canvasZoom(std::round(zoomPercent() * 1.1f)); break;
    case CM_ZOOMOUT: canvasZoom(std::round(zoomPercent() / 1.1f)); break;
    case CM_ZOOMFIT: canvasZoom(0); break;
    case CM_SHORTCUTS: showShortcuts(); break;
    case CM_ABOUT:
        MessageBoxW(app.frame, L"Bildspel 1.0\n\nA fast, lightweight presentation editor for Windows.\nOpens and saves PowerPoint (.pptx) files.\n\nUses miniz and pugixml (MIT licensed).", L"About Bildspel", MB_ICONINFORMATION);
        break;
    }
    if (id >= CM_SHAPE_FIRST && id < CM_SHAPE_FIRST + (int)(sizeof SHAPES / sizeof *SHAPES)) {
        exitTextEdit();
        app.tool = Tool::Shape;
        app.toolGeom = SHAPES[id - CM_SHAPE_FIRST].geom;
        frameRefresh();
    }
    if (GetFocus() == app.frame || !GetFocus()) SetFocus(app.canvas);
}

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
                     {CM_EXPORTPNG, L"&Export Slide as PNG..."}, {CM_EXPORTALL, L"Export All Slides as P&NG..."}, {0, nullptr}, {CM_EXIT, L"E&xit"}});
    popup(L"&Edit", {{CM_UNDO, L"&Undo\tCtrl+Z"}, {CM_REDO, L"&Redo\tCtrl+Y"}, {0, nullptr}, {CM_CUT, L"Cu&t\tCtrl+X"}, {CM_COPY, L"&Copy\tCtrl+C"},
                     {CM_PASTE, L"&Paste\tCtrl+V"}, {CM_DUPLICATE, L"D&uplicate\tCtrl+D"}, {CM_DELETE, L"&Delete\tDel"}, {0, nullptr}, {CM_SELECTALL, L"Select &All\tCtrl+A"}});
    popup(L"&View", {{CM_NOTES, L"&Notes"}, {0, nullptr}, {CM_ZOOMIN, L"Zoom &In\tCtrl+Wheel"}, {CM_ZOOMOUT, L"Zoom &Out"}, {CM_ZOOMFIT, L"&Fit Slide to Window"}});
    popup(L"&Insert", {{CM_NEWSLIDE, L"&New Slide\tCtrl+M"}, {CM_DUPSLIDE, L"&Duplicate Slide"}, {0, nullptr}, {CM_TEXTBOX, L"&Text Box"}, {CM_SHAPES, L"&Shape..."},
                       {CM_PICTURE, L"&Picture..."}});
    popup(L"F&ormat", {{CM_BOLD, L"&Bold\tCtrl+B"}, {CM_ITALIC, L"&Italic\tCtrl+I"}, {CM_UNDERLINE, L"&Underline\tCtrl+U"}, {CM_STRIKE, L"&Strikethrough"},
                       {CM_FONTGROW, L"&Larger Text\tCtrl+]"}, {CM_FONTSHRINK, L"S&maller Text\tCtrl+["}, {CM_FONTCOLORPICK, L"Font &Color..."}, {0, nullptr},
                       {CM_ALIGNLEFT, L"Align &Left\tCtrl+L"}, {CM_ALIGNCENTER, L"C&enter\tCtrl+E"}, {CM_ALIGNRIGHT, L"Align &Right\tCtrl+R"}, {CM_ALIGNJUSTIFY, L"&Justify\tCtrl+J"},
                       {CM_VALIGNTOP, L"Text at &Top"}, {CM_VALIGNMID, L"Text in &Middle"}, {CM_VALIGNBOTTOM, L"Text at B&ottom"}, {0, nullptr},
                       {CM_BULLETS, L"B&ullets"}, {CM_NUMBERING, L"&Numbering"}, {CM_INDENT, L"Increase List Le&vel\tTab"}, {CM_OUTDENT, L"Decrease List Le&vel\tShift+Tab"}, {0, nullptr},
                       {CM_FILLPICK, L"Shape &Fill..."}, {CM_LINEPICK, L"Shape &Outline..."}, {CM_ARRANGE, L"&Arrange..."}, {0, nullptr},
                       {CM_LAYOUT, L"Slide La&yout..."}, {CM_BACKGROUND, L"Slide &Background..."}, {CM_BGALL, L"Background for &All Slides..."}});
    popup(L"&Slide", {{CM_NEWSLIDE, L"&New Slide\tCtrl+M"}, {CM_DUPSLIDE, L"&Duplicate Slide"}, {CM_DELSLIDE, L"De&lete Slide"}, {CM_HIDESLIDE, L"&Hide Slide"}, {0, nullptr},
                      {CM_SLIDEUP, L"Move Slide &Up"}, {CM_SLIDEDOWN, L"Move Slide Do&wn"}, {0, nullptr},
                      {CM_SHOWSTART, L"Slide Show from &Beginning\tF5"}, {CM_SHOWCURRENT, L"Slide Show from &Current Slide\tShift+F5"}});
    popup(L"&Help", {{CM_SHORTCUTS, L"&Keyboard Shortcuts"}, {CM_ABOUT, L"&About Bildspel"}});
    return bar;
}

static HACCEL buildAccel() {
    ACCEL a[] = {
        {FCONTROL | FVIRTKEY, 'N', CM_NEW}, {FCONTROL | FVIRTKEY, 'O', CM_OPEN}, {FCONTROL | FVIRTKEY, 'S', CM_SAVE}, {FVIRTKEY, VK_F12, CM_SAVEAS},
        {FCONTROL | FVIRTKEY, 'Z', CM_UNDO}, {FCONTROL | FVIRTKEY, 'Y', CM_REDO}, {FCONTROL | FVIRTKEY, 'X', CM_CUT}, {FCONTROL | FVIRTKEY, 'C', CM_COPY},
        {FCONTROL | FVIRTKEY, 'V', CM_PASTE}, {FCONTROL | FVIRTKEY, VK_INSERT, CM_COPY}, {FSHIFT | FVIRTKEY, VK_INSERT, CM_PASTE}, {FSHIFT | FVIRTKEY, VK_DELETE, CM_CUT},
        {FCONTROL | FVIRTKEY, 'D', CM_DUPLICATE}, {FCONTROL | FVIRTKEY, 'A', CM_SELECTALL}, {FCONTROL | FVIRTKEY, 'M', CM_NEWSLIDE},
        {FCONTROL | FVIRTKEY, 'B', CM_BOLD}, {FCONTROL | FVIRTKEY, 'I', CM_ITALIC}, {FCONTROL | FVIRTKEY, 'U', CM_UNDERLINE},
        {FCONTROL | FVIRTKEY, 'L', CM_ALIGNLEFT}, {FCONTROL | FVIRTKEY, 'E', CM_ALIGNCENTER}, {FCONTROL | FVIRTKEY, 'R', CM_ALIGNRIGHT}, {FCONTROL | FVIRTKEY, 'J', CM_ALIGNJUSTIFY},
        {FCONTROL | FVIRTKEY, VK_OEM_6, CM_FONTGROW}, {FCONTROL | FVIRTKEY, VK_OEM_4, CM_FONTSHRINK},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PERIOD, CM_FONTGROW}, {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_COMMA, CM_FONTSHRINK},
        {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_6, CM_TOFRONT}, {FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_4, CM_TOBACK},
        {FVIRTKEY, VK_F5, CM_SHOWSTART}, {FSHIFT | FVIRTKEY, VK_F5, CM_SHOWCURRENT},
    };
    return CreateAcceleratorTableW(a, sizeof a / sizeof *a);
}

// ---------------- thumbnails pane ----------------
static ComPtr<ID2D1HwndRenderTarget> thumbRt;
static Renderer thumbRend;
struct ThumbCache { const Slide *slide = nullptr; uint64_t version = 0; int w = 0; ComPtr<ID2D1Bitmap> bmp; };
static std::vector<ThumbCache> thumbCache;
static int thumbScroll = 0, thumbDragFrom = -1, thumbDropAt = -1;
static POINT thumbDown;
static bool thumbDragging = false;

static int thumbItemH() {
    RECT rc;
    GetClientRect(app.thumbs, &rc);
    int w = rc.right - dpiScale(40);
    return (int)(w * (double)app.deck.cy / app.deck.cx) + dpiScale(14);
}
static RECT thumbRect(int i) {
    RECT rc;
    GetClientRect(app.thumbs, &rc);
    int ih = thumbItemH(), y = dpiScale(10) + i * ih - thumbScroll;
    return {dpiScale(28), y, rc.right - dpiScale(12), y + ih - dpiScale(14)};
}
static void thumbScrollInfo() {
    RECT rc;
    GetClientRect(app.thumbs, &rc);
    int total = dpiScale(10) + (int)app.deck.slides.size() * thumbItemH();
    thumbScroll = std::clamp(thumbScroll, 0, std::max(0, total - (int)rc.bottom));
    SCROLLINFO si{sizeof si, SIF_ALL};
    si.nMax = total;
    si.nPage = rc.bottom;
    si.nPos = thumbScroll;
    SetScrollInfo(app.thumbs, SB_VERT, &si, TRUE);
}
void thumbsInvalidate(bool scrollToCurrent) {
    if (!app.thumbs) return;
    if (scrollToCurrent) {
        RECT rc;
        GetClientRect(app.thumbs, &rc);
        RECT r = thumbRect(app.cur);
        if (r.top < dpiScale(6)) thumbScroll += r.top - dpiScale(10);
        else if (r.bottom > rc.bottom - dpiScale(6)) thumbScroll += r.bottom - rc.bottom + dpiScale(10);
    }
    thumbScrollInfo();
    InvalidateRect(app.thumbs, nullptr, FALSE);
}
static int thumbAt(POINT p, bool forDrop) {
    int ih = thumbItemH();
    int y = p.y + thumbScroll - dpiScale(10);
    int i = forDrop ? (y + ih / 2) / ih : y / ih;
    if (forDrop) return std::clamp(i, 0, (int)app.deck.slides.size());
    return y < 0 || i >= (int)app.deck.slides.size() ? -1 : i;
}
static void paintThumbs() {
    if (!thumbRt) {
        RECT rc;
        GetClientRect(app.thumbs, &rc);
        g_d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(), 96, 96),
                                      D2D1::HwndRenderTargetProperties(app.thumbs, D2D1::SizeU(rc.right, rc.bottom)), &thumbRt);
        thumbRend.reset(thumbRt.Get());
        thumbRend.maxImage = 480;
        thumbCache.clear();
        if (!thumbRt) return;
    }
    RECT rc;
    GetClientRect(app.thumbs, &rc);
    thumbRt->BeginDraw();
    thumbRt->SetTransform(D2D1::Matrix3x2F::Identity());
    thumbRt->Clear(D2D1::ColorF(0xF3F3F3));
    thumbCache.resize(app.deck.slides.size());
    static ComPtr<IDWriteTextFormat> num;
    if (!num) g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.f * GetDpiForWindow(app.thumbs) / 96, L"", &num);
    for (int i = 0; i < (int)app.deck.slides.size(); i++) {
        RECT r = thumbRect(i);
        if (r.bottom < 0 || r.top > rc.bottom) continue;
        const Slide &s = *app.deck.slides[i];
        int w = r.right - r.left, h = r.bottom - r.top;
        ThumbCache &tc = thumbCache[i];
        if (tc.slide != &s || tc.version != s.version || tc.w != w || !tc.bmp) {
            ComPtr<ID2D1BitmapRenderTarget> brt;
            if (SUCCEEDED(thumbRt->CreateCompatibleRenderTarget(D2D1::SizeF((float)w, (float)h), &brt))) {
                // a compatible target shares the pane's resources, so pictures and brushes are created once
                thumbRend.rt = brt.Get();
                thumbRend.editView = false;
                brt->BeginDraw();
                brt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                float sc = w / pt(app.deck.cx);
                drawSlide(thumbRend, app.deck, s, i + 1, D2D1::Matrix3x2F::Scale(sc, sc));
                brt->EndDraw();
                thumbRend.rt = thumbRt.Get();
                brt->GetBitmap(&tc.bmp);
                tc.slide = &s;
                tc.version = s.version;
                tc.w = w;
            }
        }
        D2D1_RECT_F fr = D2D1::RectF((float)r.left, (float)r.top, (float)r.right, (float)r.bottom);
        if (tc.bmp) thumbRt->DrawBitmap(tc.bmp.Get(), fr, s.hidden ? 0.45f : 1.f);
        bool cur = i == app.cur;
        D2D1_RECT_F br = fr;
        float bw = cur ? 3.f : 1.f;
        br.left -= bw / 2; br.top -= bw / 2; br.right += bw / 2; br.bottom += bw / 2;
        thumbRt->DrawRectangle(br, thumbRend.brush(cur ? 0x1E43C4 : 0xC8C8C8), bw);
        std::wstring n = std::to_wstring(i + 1);
        thumbRt->DrawText(n.c_str(), (UINT32)n.size(), num.Get(), D2D1::RectF(0, (float)r.top, (float)r.left - dpiScale(6), (float)r.top + dpiScale(20)), thumbRend.brush(cur ? 0x1E43C4 : 0x505050));
        if (s.hidden) {   // PowerPoint strikes the number of a hidden slide
            float y = (float)(r.top + dpiScale(9)), x0 = (float)dpiScale(8), x1 = (float)(r.left - dpiScale(4));
            thumbRt->DrawLine(D2D1::Point2F(x0, y + dpiScale(5)), D2D1::Point2F(x1, y - dpiScale(5)), thumbRend.brush(0x505050), 1.f);
        }
    }
    if (thumbDragging && thumbDropAt >= 0) {
        RECT r = thumbRect(std::min(thumbDropAt, (int)app.deck.slides.size() - 1));
        float y = (float)(thumbDropAt >= (int)app.deck.slides.size() ? r.bottom + dpiScale(7) : r.top - dpiScale(7));
        thumbRt->DrawLine(D2D1::Point2F((float)r.left, y), D2D1::Point2F((float)r.right, y), thumbRend.brush(0x1E43C4), 3);
    }
    if (thumbRt->EndDraw() == D2DERR_RECREATE_TARGET) { thumbRt.Reset(); thumbCache.clear(); }
}
static void thumbMenu(POINT p) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_NEWSLIDE, L"&New Slide\tCtrl+M");
    AppendMenuW(m, MF_STRING, CM_DUPSLIDE, L"&Duplicate Slide");
    AppendMenuW(m, app.deck.slides.size() > 1 ? MF_STRING : MF_GRAYED, CM_DELSLIDE, L"De&lete Slide");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_LAYOUT, L"&Layout...");
    AppendMenuW(m, MF_STRING, CM_BACKGROUND, L"Format &Background...");
    AppendMenuW(m, MF_STRING | (slide().hidden ? MF_CHECKED : 0), CM_HIDESLIDE, L"&Hide Slide");
    ClientToScreen(app.thumbs, &p);
    int r = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (r) command(r, FROM_MENU2);
}
static LRESULT CALLBACK thumbsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: app.thumbs = h; return 0;
    case WM_SIZE:
        if (thumbRt) thumbRt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        thumbScrollInfo();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        paintThumbs();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: {
        SetFocus(h);
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int i = thumbAt(p, false);
        if (i >= 0 && i != app.cur) selectSlide(i);
        if (i >= 0 && msg == WM_LBUTTONDOWN) { thumbDragFrom = i; thumbDown = p; SetCapture(h); }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (thumbDragFrom >= 0) {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (!thumbDragging && abs(p.y - thumbDown.y) > dpiScale(6)) thumbDragging = true;
            if (thumbDragging) {
                thumbDropAt = thumbAt(p, true);
                RECT rc;
                GetClientRect(h, &rc);
                if (p.y < 0) thumbScroll -= dpiScale(10);
                if (p.y > rc.bottom) thumbScroll += dpiScale(10);
                thumbScrollInfo();
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (thumbDragFrom >= 0) {
            int from = thumbDragFrom, at = thumbDropAt;
            bool dragged = thumbDragging;
            thumbDragFrom = thumbDropAt = -1;   // before ReleaseCapture, whose WM_CAPTURECHANGED would cancel
            thumbDragging = false;
            ReleaseCapture();
            if (dragged && at >= 0) moveSlide(from, at > from ? at - 1 : at);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if ((HWND)lp != h) { thumbDragFrom = thumbDropAt = -1; thumbDragging = false; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_RBUTTONUP: thumbMenu({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}); return 0;
    case WM_CONTEXTMENU:
        if (lp == -1) { RECT r = thumbRect(app.cur); thumbMenu({r.left, r.top}); }
        return 0;
    case WM_MOUSEWHEEL:
        thumbScroll -= GET_WHEEL_DELTA_WPARAM(wp) * thumbItemH() / (2 * WHEEL_DELTA);
        thumbScrollInfo();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_VSCROLL: {
        SCROLLINFO si{sizeof si, SIF_ALL};
        GetScrollInfo(h, SB_VERT, &si);
        switch (LOWORD(wp)) {
        case SB_LINEUP: thumbScroll -= dpiScale(30); break;
        case SB_LINEDOWN: thumbScroll += dpiScale(30); break;
        case SB_PAGEUP: thumbScroll -= si.nPage; break;
        case SB_PAGEDOWN: thumbScroll += si.nPage; break;
        case SB_THUMBTRACK: thumbScroll = si.nTrackPos; break;
        }
        thumbScrollInfo();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN: {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        switch (wp) {
        case VK_UP: case VK_LEFT: case VK_PRIOR:
            if (ctrl) moveSlide(app.cur, app.cur - 1); else selectSlide(app.cur - 1);
            return 0;
        case VK_DOWN: case VK_RIGHT: case VK_NEXT:
            if (ctrl) moveSlide(app.cur, app.cur + 1); else selectSlide(app.cur + 1);
            return 0;
        case VK_HOME: selectSlide(0); return 0;
        case VK_END: selectSlide((int)app.deck.slides.size() - 1); return 0;
        case VK_DELETE: case VK_BACK: deleteSlide(); return 0;
        case VK_RETURN: newSlide(""); SetFocus(h); return 0;
        }
        break;
    }
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------- notes ----------------
static LRESULT CALLBACK notesProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_PAINT && GetWindowTextLengthW(h) == 0 && GetFocus() != h) {
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        HDC dc = GetDC(h);
        SelectObject(dc, (HFONT)SendMessageW(h, WM_GETFONT, 0, 0));
        SetTextColor(dc, RGB(140, 140, 140));
        SetBkMode(dc, TRANSPARENT);
        RECT rc;
        GetClientRect(h, &rc);
        rc.left += dpiScale(4);
        rc.top += dpiScale(2);
        DrawTextW(dc, L"Click to add notes", -1, &rc, DT_LEFT | DT_TOP | DT_SINGLELINE);
        ReleaseDC(h, dc);
        return r;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        InvalidateRect(h, nullptr, TRUE);
        if (msg == WM_SETFOCUS) { exitTextEdit(); app.notesUndoPushed = false; }
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { SetFocus(app.canvas); return 0; }
    return DefSubclassProc(h, msg, wp, lp);
}

// ---------------- slide show ----------------
static struct {
    HWND wnd = nullptr;
    ComPtr<ID2D1HwndRenderTarget> rt;
    Renderer rend;
    int index = 0;
    bool ended = false;
    int blank = 0;          // 0 none, 1 black, 2 white
    std::wstring typed;     // digits for "number + Enter"
    POINT lastMouse{};
} show;

static int nextVisible(int from, int dir) {
    for (int i = from + dir; i >= 0 && i < (int)app.deck.slides.size(); i += dir)
        if (!app.deck.slides[i]->hidden) return i;
    return -1;
}
static void showGo(int dir) {
    show.blank = 0;
    if (show.ended) {
        if (dir < 0) show.ended = false;
        else { DestroyWindow(show.wnd); return; }
    } else {
        int n = nextVisible(show.index, dir);
        if (n >= 0) show.index = n;
        else if (dir > 0) show.ended = true;
    }
    InvalidateRect(show.wnd, nullptr, FALSE);
}
static void paintShow() {
    RECT rc;
    GetClientRect(show.wnd, &rc);
    if (!show.rt) {
        g_d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(), 96, 96),
                                      D2D1::HwndRenderTargetProperties(show.wnd, D2D1::SizeU(rc.right, rc.bottom)), &show.rt);
        show.rend.reset(show.rt.Get());
        if (!show.rt) return;
    }
    show.rt->BeginDraw();
    show.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    show.rt->Clear(D2D1::ColorF(show.blank == 2 ? 0xFFFFFF : 0x000000));
    if (show.ended && !show.blank) {
        static ComPtr<IDWriteTextFormat> f;
        if (!f) g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.f * GetDpiForWindow(show.wnd) / 96, L"", &f);
        const wchar_t *t = L"End of slide show, click to exit.";
        show.rt->DrawText(t, (UINT32)wcslen(t), f.Get(), D2D1::RectF(20, 20, (float)rc.right, 80), show.rend.brush(0xFFFFFF));
    } else if (!show.blank) {
        float sw = pt(app.deck.cx), sh = pt(app.deck.cy);
        float sc = std::min(rc.right / sw, rc.bottom / sh);
        float ox = (rc.right - sw * sc) / 2, oy = (rc.bottom - sh * sc) / 2;
        show.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        show.rt->PushAxisAlignedClip(D2D1::RectF(ox, oy, ox + sw * sc, oy + sh * sc), D2D1_ANTIALIAS_MODE_ALIASED);
        show.rend.editView = false;
        drawSlide(show.rend, app.deck, *app.deck.slides[show.index], show.index + 1, D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(ox, oy));
        show.rt->SetTransform(D2D1::Matrix3x2F::Identity());
        show.rt->PopAxisAlignedClip();
    }
    if (show.rt->EndDraw() == D2DERR_RECREATE_TARGET) { show.rt.Reset(); show.rend.reset(nullptr); }
}
static LRESULT CALLBACK showProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        paintShow();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (show.rt) show.rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
        switch (wp) {
        case VK_ESCAPE: case VK_OEM_MINUS: DestroyWindow(h); return 0;
        case VK_RIGHT: case VK_DOWN: case VK_NEXT: case VK_SPACE: case 'N':
            showGo(1);
            return 0;
        case VK_RETURN:
            if (!show.typed.empty()) {
                int n = _wtoi(show.typed.c_str()) - 1;
                show.typed.clear();
                if (n >= 0 && n < (int)app.deck.slides.size()) { show.index = n; show.ended = false; show.blank = 0; InvalidateRect(h, nullptr, FALSE); }
            } else showGo(1);
            return 0;
        case VK_LEFT: case VK_UP: case VK_PRIOR: case VK_BACK: case 'P': showGo(-1); return 0;
        case VK_HOME: show.index = std::max(0, nextVisible(-1, 1)); show.ended = false; InvalidateRect(h, nullptr, FALSE); return 0;
        case VK_END: { int i = nextVisible((int)app.deck.slides.size(), -1); if (i >= 0) show.index = i; show.ended = false; InvalidateRect(h, nullptr, FALSE); return 0; }
        case 'B': case VK_OEM_PERIOD: show.blank = show.blank == 1 ? 0 : 1; InvalidateRect(h, nullptr, FALSE); return 0;
        case 'W': case VK_OEM_COMMA: show.blank = show.blank == 2 ? 0 : 2; InvalidateRect(h, nullptr, FALSE); return 0;
        }
        if (wp >= '0' && wp <= '9') show.typed += (wchar_t)wp;
        else if (wp >= VK_NUMPAD0 && wp <= VK_NUMPAD9) show.typed += (wchar_t)('0' + wp - VK_NUMPAD0);
        return 0;
    case WM_LBUTTONUP: showGo(1); return 0;
    case WM_MOUSEWHEEL: showGo(GET_WHEEL_DELTA_WPARAM(wp) < 0 ? 1 : -1); return 0;
    case WM_RBUTTONUP: {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, L"&Next");
        AppendMenuW(m, MF_STRING, 2, L"&Previous");
        HMENU go = CreatePopupMenu();
        for (int i = 0; i < (int)app.deck.slides.size() && i < 60; i++) AppendMenuW(go, MF_STRING | (i == show.index ? MF_CHECKED : 0), 100 + i, (std::to_wstring(i + 1)).c_str());
        AppendMenuW(m, MF_POPUP, (UINT_PTR)go, L"&Go to Slide");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 3, L"&End Show");
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(h, &p);
        ShowCursor(TRUE);
        int r = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
        DestroyMenu(m);
        if (r == 1) showGo(1);
        else if (r == 2) showGo(-1);
        else if (r == 3) DestroyWindow(h);
        else if (r >= 100) { show.index = r - 100; show.ended = false; show.blank = 0; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (p.x != show.lastMouse.x || p.y != show.lastMouse.y) {
            show.lastMouse = p;
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            SetTimer(h, 1, 2500, nullptr);
        }
        return 0;
    }
    case WM_TIMER:
        KillTimer(h, 1);
        SetCursor(nullptr);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) return TRUE;   // hidden until the mouse moves
        break;
    case WM_DESTROY:
        show.rt.Reset();
        show.rend.reset(nullptr);
        show.wnd = nullptr;
        if (!show.ended && show.index != app.cur) selectSlide(show.index);
        SetForegroundWindow(app.frame);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void startSlideShow(int from) {
    exitTextEdit();
    if (show.wnd) return;
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = showProc;
        wc.hInstance = app.inst;
        wc.hCursor = nullptr;
        wc.lpszClassName = L"BildspelShow";
        wc.hIcon = LoadIconW(app.inst, MAKEINTRESOURCEW(IDI_APP));
        RegisterClassW(&wc);
        reg = true;
    }
    show.index = from;
    if (from == 0 && app.deck.slides[0]->hidden) show.index = std::max(0, nextVisible(0, 1));
    show.ended = false;
    show.blank = 0;
    show.typed.clear();
    HMONITOR mon = MonitorFromWindow(app.frame, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(mon, &mi);
    RECT r = mi.rcMonitor;
    show.wnd = CreateWindowExW(WS_EX_TOPMOST, L"BildspelShow", L"Bildspel Slide Show", WS_POPUP | WS_VISIBLE, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, app.inst, nullptr);
    SetForegroundWindow(show.wnd);
    SetFocus(show.wnd);
}

// ---------------- fonts ----------------
static const wchar_t *const HEADINGS = L" (Headings)", *const BODY = L" (Body)";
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
    std::sort(names.begin(), names.end(), [](const std::wstring &a, const std::wstring &b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    names.erase(std::unique(names.begin(), names.end()), names.end());
    SendMessageW(app.fontBox, CB_ADDSTRING, 0, (LPARAM)(resolvedFontName(app.deck, slide(), "+mj-lt") + HEADINGS).c_str());
    SendMessageW(app.fontBox, CB_ADDSTRING, 0, (LPARAM)(resolvedFontName(app.deck, slide(), "+mn-lt") + BODY).c_str());
    for (auto &n : names) SendMessageW(app.fontBox, CB_ADDSTRING, 0, (LPARAM)n.c_str());
}
static LRESULT CALLBACK comboEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        SendMessageW(app.frame, WM_COMMAND, MAKEWPARAM(id, CB_ENTER), (LPARAM)GetParent(h));
        SetFocus(app.canvas);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { SetFocus(app.canvas); frameRefresh(); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

// ---------------- main window ----------------
static int toolAt(POINT p) {
    for (int i = 0; i < NTOOLS; i++)
        if (tools[i].width > 0 && !tools[i].hidden && PtInRect(&tools[i].rc, p)) return i;
    return PtInRect(&rcMore, p) ? -2 : -1;
}
// The buttons that did not fit, as a menu.
static void overflowMenu() {
    HMENU m = CreatePopupMenu();
    for (auto &t : tools)
        if (t.hidden && t.width > 0 && t.tip) AppendMenuW(m, toolEnabled(t.cmd) ? MF_STRING : MF_GRAYED, t.cmd, t.tip);
    POINT p{rcMore.left, rcMore.bottom};
    ClientToScreen(app.frame, &p);
    int r = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (r) command(r, FROM_MENU2);
}

static void saveWindowPlacement() {
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(app.frame, &wp);
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Bildspel", L"window", REG_BINARY, &wp, sizeof wp);
    DWORD notes = app.notesVisible;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Bildspel", L"notes", REG_DWORD, &notes, sizeof notes);
}

static void openDropped(HDROP drop) {
    wchar_t file[MAX_PATH];
    for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; i++) {
        if (!DragQueryFileW(drop, i, file, MAX_PATH)) continue;
        std::wstring f = file, e = f.substr(f.find_last_of(L'.') + 1);
        for (auto &c : e) c = (wchar_t)towlower(c);
        if (e == L"pptx" || e == L"ppsx" || e == L"potx" || e == L"pptm") {
            if (confirmClose()) openFile(f);
            break;
        }
        std::ifstream in(f, std::ios::binary);
        std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        insertPictureBytes(b, utf8(e), f.substr(f.find_last_of(L"\\/") + 1));
    }
    DragFinish(drop);
}

static LRESULT CALLBACK frameProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        app.frame = h;
        HFONT f = uiFont(dpiScale(14));
        app.fontBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)11, app.inst, nullptr);
        app.sizeBox = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)12, app.inst, nullptr);
        for (HWND w : {app.fontBox, app.sizeBox}) SendMessageW(w, WM_SETFONT, (WPARAM)f, FALSE);
        COMBOBOXINFO ci{sizeof ci};
        if (GetComboBoxInfo(app.fontBox, &ci)) SetWindowSubclass(ci.hwndItem, comboEditProc, 11, 0);
        if (GetComboBoxInfo(app.sizeBox, &ci)) SetWindowSubclass(ci.hwndItem, comboEditProc, 12, 0);
        for (const wchar_t *s : {L"8", L"9", L"10", L"10.5", L"11", L"12", L"14", L"16", L"18", L"20", L"24", L"28", L"32", L"36", L"40", L"44", L"48", L"54", L"60", L"66", L"72", L"80", L"88", L"96"})
            SendMessageW(app.sizeBox, CB_ADDSTRING, 0, (LPARAM)s);
        CreateWindowExW(0, L"BildspelThumbs", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL, 0, 0, 0, 0, h, nullptr, app.inst, nullptr);
        CreateWindowExW(0, L"BildspelCanvas", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0, h, nullptr, app.inst, nullptr);
        app.notes = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, 0, 0, 0, 0, h, (HMENU)13, app.inst, nullptr);
        SendMessageW(app.notes, WM_SETFONT, (WPARAM)uiFont(dpiScale(15)), FALSE);
        SendMessageW(app.notes, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(dpiScale(2), dpiScale(6)));
        SetWindowSubclass(app.notes, notesProc, 1, 0);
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
        SetMenu(h, buildMenu());
        DragAcceptFiles(h, TRUE);
        return 0;
    }
    case WM_SIZE:
        layoutFrame();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize = {dpiScale(640), dpiScale(400)};
        return 0;
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        HFONT f = uiFont(dpiScale(14));
        for (HWND w : {app.fontBox, app.sizeBox}) SendMessageW(w, WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(app.notes, WM_SETFONT, (WPARAM)uiFont(dpiScale(15)), TRUE);
        layoutFrame();
        refresh();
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
        if (t == -2) { overflowMenu(); return 0; }
        if (t >= 0 && toolEnabled(tools[t].cmd)) { command(tools[t].cmd, FROM_TOOLBAR); InvalidateRect(h, &rcToolbar, FALSE); return 0; }
        if (PtInRect(&rcZoomIn, p)) command(CM_ZOOMIN, 0);
        else if (PtInRect(&rcZoomOut, p)) command(CM_ZOOMOUT, 0);
        else if (PtInRect(&rcFit, p)) command(CM_ZOOMFIT, 0);
        else if (PtInRect(&rcZoomText, p)) canvasZoom(100);
        else if (PtInRect(&rcNotesBtn, p)) command(CM_NOTES, 0);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if ((HWND)lp == app.notes) {
            if (code == EN_CHANGE && !syncingNotes) {
                int n = GetWindowTextLengthW(app.notes);
                std::wstring t(n + 1, 0);
                GetWindowTextW(app.notes, &t[0], n + 1);
                t.resize(n);
                if (t != slide().notes) {
                    if (!app.notesUndoPushed) { pushUndo(); app.notesUndoPushed = true; }
                    mutSlide().notes = t;
                    InvalidateRect(app.frame, &rcStatus, FALSE);
                }
            }
            return 0;
        }
        if ((HWND)lp == app.fontBox || (HWND)lp == app.sizeBox) {
            HWND box = (HWND)lp;
            if (code == CBN_SELENDOK || code == CB_ENTER) {
                wchar_t b[128] = L"";
                int i = (int)SendMessageW(box, CB_GETCURSEL, 0, 0);
                if (code == CBN_SELENDOK && i >= 0) SendMessageW(box, CB_GETLBTEXT, i, (LPARAM)b);
                else GetWindowTextW(box, b, 128);
                std::wstring s = b;
                if (box == app.fontBox && !s.empty()) {
                    std::string face = utf8(s);
                    auto ends = [&](const wchar_t *suf) { size_t n = wcslen(suf); return s.size() > n && s.compare(s.size() - n, n, suf) == 0; };
                    if (ends(HEADINGS)) face = "+mj-lt";
                    else if (ends(BODY)) face = "+mn-lt";
                    formatRuns([face](RunProps &r) { r.latin = face; });
                }
                double sz = _wtof(b);
                if (box == app.sizeBox && sz >= 1 && sz <= 4000) {
                    int v = (int)lround(sz * 100);
                    formatRuns([v](RunProps &r) { r.sz = v; });
                }
                SetFocus(app.canvas);
            } else if (code == CBN_DROPDOWN && box == app.fontBox) ensureFontList();
            else if (code == CBN_CLOSEUP) SetFocus(app.canvas);
            return 0;
        }
        if (lp == 0 || lp == FROM_MENU2) command(id, lp);
        return 0;
    }
    case WM_INITMENUPOPUP: {
        HMENU m = (HMENU)wp;
        EnableMenuItem(m, CM_UNDO, app.undo.empty() && app.edit < 0 ? MF_GRAYED : MF_ENABLED);
        EnableMenuItem(m, CM_REDO, app.redo.empty() ? MF_GRAYED : MF_ENABLED);
        UINT objs = app.sel.empty() ? MF_GRAYED : MF_ENABLED;
        for (int c : {CM_DELETE, CM_DUPLICATE, CM_FILLPICK, CM_LINEPICK, CM_ARRANGE}) EnableMenuItem(m, c, objs);
        EnableMenuItem(m, CM_DELSLIDE, app.deck.slides.size() > 1 ? MF_ENABLED : MF_GRAYED);
        CheckMenuItem(m, CM_NOTES, app.notesVisible ? MF_CHECKED : MF_UNCHECKED);
        CheckMenuItem(m, CM_HIDESLIDE, slide().hidden ? MF_CHECKED : MF_UNCHECKED);
        return 0;
    }
    case WM_DROPFILES: openDropped((HDROP)wp); return 0;
    case WM_SETFOCUS: SetFocus(app.canvas); return 0;
    case WM_CLOSE:
        if (!confirmClose()) return 0;
        saveWindowPlacement();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int showCmd) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);
    if (!renderInit()) {
        MessageBoxW(nullptr, L"Direct2D is not available on this computer.", L"Bildspel", MB_ICONERROR);
        return 1;
    }
    app.inst = inst;
    newDeck(app.deck);
    registerCanvas();
    WNDCLASSW tc{};
    tc.style = CS_DBLCLKS;
    tc.lpfnWndProc = thumbsProc;
    tc.hInstance = inst;
    tc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    tc.lpszClassName = L"BildspelThumbs";
    RegisterClassW(&tc);
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = frameProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Bildspel";
    RegisterClassW(&wc);
    DWORD notes = 1, sz = sizeof notes;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Bildspel", L"notes", RRF_RT_REG_DWORD, nullptr, &notes, &sz) == ERROR_SUCCESS) app.notesVisible = notes != 0;
    int w = MulDiv(1280, GetDpiForSystem(), 96), hgt = MulDiv(800, GetDpiForSystem(), 96);
    HWND frame = CreateWindowExW(0, L"Bildspel", L"Bildspel", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, hgt, nullptr, nullptr, inst, nullptr);
    WINDOWPLACEMENT wpl{};
    sz = sizeof wpl;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Bildspel", L"window", RRF_RT_REG_BINARY, nullptr, &wpl, &sz) == ERROR_SUCCESS && sz == sizeof wpl &&
        MonitorFromRect(&wpl.rcNormalPosition, MONITOR_DEFAULTTONULL)) {
        wpl.showCmd = wpl.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        if (showCmd == SW_SHOWMINIMIZED || showCmd == SW_MINIMIZE) wpl.showCmd = (UINT)showCmd;
        SetWindowPlacement(frame, &wpl);
    } else ShowWindow(frame, showCmd);
    int argc;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1) openFile(argv[1]);
    else refresh();
    LocalFree(argv);
    accel = buildAccel();
    SetFocus(app.canvas);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        HWND f = GetFocus();
        bool ours = f == app.canvas || f == app.thumbs || f == app.frame;
        bool always = msg.message == WM_KEYDOWN && GetKeyState(VK_CONTROL) < 0 && (msg.wParam == 'S' || msg.wParam == 'N' || msg.wParam == 'O' || msg.wParam == 'M');
        if ((ours || always || (msg.message == WM_KEYDOWN && msg.wParam == VK_F5)) && !show.wnd && TranslateAcceleratorW(frame, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
