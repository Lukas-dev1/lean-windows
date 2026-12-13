// grid.cpp - the worksheet grid window: painting, mouse, keyboard and in-cell editing.
#include "app.h"
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <map>

static const COLORREF C_GRIDLINE = RGB(218, 220, 224), C_HEADER = RGB(245, 245, 245), C_HEADER_SEL = RGB(210, 210, 210),
                      C_HEADER_TEXT = RGB(70, 70, 70), C_ACCENT = RGB(33, 115, 70), C_HEADER_LINE = RGB(200, 200, 200);
static const COLORREF REF_COLORS[] = {RGB(68, 114, 196), RGB(192, 0, 0), RGB(112, 48, 160), RGB(0, 128, 0),
                                      RGB(237, 125, 49), RGB(0, 112, 192), RGB(191, 143, 0)};

// ---------------- geometry ----------------
struct Geo {
    double s = 1;
    int W = 0, H = 0, hdrW = 0, hdrH = 0;
    std::vector<int> rows, rowY, rowH;   // visible rows with their top and height
    std::vector<int> cols, colX, colW;
    int frozenBottom = 0, frozenRight = 0;
};
static Geo g;

static int rpx(int r) { return (int)lround(sheet().rh(r) * g.s); }
static int cpx(int c) { return (int)lround(sheet().cw(c) * g.s); }

static void computeGeo() {
    RECT rc;
    GetClientRect(app.grid, &rc);
    Sheet &sh = sheet();
    View &v = view();
    g.s = cellScale();
    g.W = rc.right; g.H = rc.bottom;
    g.hdrH = (int)lround(20 * g.s);
    g.rows.clear(); g.rowY.clear(); g.rowH.clear();
    g.cols.clear(); g.colX.clear(); g.colW.clear();
    int y = g.hdrH;
    for (int r = 0; r < sh.freezeR; r++) { int h = rpx(r); if (h > 0) { g.rows.push_back(r); g.rowY.push_back(y); g.rowH.push_back(h); y += h; } }
    g.frozenBottom = y;
    for (int r = std::max(v.top, sh.freezeR); r < MAXROWS && y < g.H; r++) {
        int h = rpx(r);
        if (h <= 0) continue;
        g.rows.push_back(r); g.rowY.push_back(y); g.rowH.push_back(h); y += h;
    }
    int last = g.rows.empty() ? 1 : g.rows.back() + 1;
    int digits = std::max(3, (int)std::to_string(last).size());
    g.hdrW = (int)lround((digits * 7 + 12) * g.s);
    int x = g.hdrW;
    for (int c = 0; c < sh.freezeC; c++) { int w = cpx(c); if (w > 0) { g.cols.push_back(c); g.colX.push_back(x); g.colW.push_back(w); x += w; } }
    g.frozenRight = x;
    for (int c = std::max(v.left, sh.freezeC); c < MAXCOLS && x < g.W; c++) {
        int w = cpx(c);
        if (w <= 0) continue;
        g.cols.push_back(c); g.colX.push_back(x); g.colW.push_back(w); x += w;
    }
}

static int rowIndex(int r) {
    auto it = std::lower_bound(g.rows.begin(), g.rows.end(), r);
    return it != g.rows.end() && *it == r ? (int)(it - g.rows.begin()) : -1;
}
static int colIndex(int c) {
    auto it = std::lower_bound(g.cols.begin(), g.cols.end(), c);
    return it != g.cols.end() && *it == c ? (int)(it - g.cols.begin()) : -1;
}

// Visible pixel rect of a cell range (clipped to what's on screen). False if nothing is visible.
static bool rangeRect(const Rect &rg, RECT &out) {
    int x1 = INT_MAX, x2 = INT_MIN, y1 = INT_MAX, y2 = INT_MIN;
    for (size_t i = 0; i < g.rows.size(); i++)
        if (g.rows[i] >= rg.r1 && g.rows[i] <= rg.r2) { y1 = std::min(y1, g.rowY[i]); y2 = std::max(y2, g.rowY[i] + g.rowH[i]); }
    for (size_t i = 0; i < g.cols.size(); i++)
        if (g.cols[i] >= rg.c1 && g.cols[i] <= rg.c2) { x1 = std::min(x1, g.colX[i]); x2 = std::max(x2, g.colX[i] + g.colW[i]); }
    if (x1 > x2 || y1 > y2) return false;
    out = {x1, y1, x2, y2};
    return true;
}

static Rect cellArea(int r, int c) {
    if (const Rect *m = sheet().mergeAt(r, c)) return *m;
    return {r, c, r, c};
}

// Row / column under a point; extrapolates beyond the visible area for drags.
static int rowAt(int y) {
    if (g.rows.empty()) return 0;
    for (size_t i = 0; i < g.rows.size(); i++)
        if (y < g.rowY[i] + g.rowH[i]) return y < g.hdrH ? std::max(0, g.rows[i] - (y < 0 ? 1 : 0)) : g.rows[i];
    int r = g.rows.back(), yy = g.rowY.back() + g.rowH.back();
    while (yy <= y && r < MAXROWS - 1) { r++; yy += std::max(rpx(r), 1); }
    return r;
}
static int colAt(int x) {
    if (g.cols.empty()) return 0;
    for (size_t i = 0; i < g.cols.size(); i++)
        if (x < g.colX[i] + g.colW[i]) return g.cols[i];
    int c = g.cols.back(), xx = g.colX.back() + g.colW.back();
    while (xx <= x && c < MAXCOLS - 1) { c++; xx += std::max(cpx(c), 1); }
    return c;
}

static int visibleRows() { int n = 0; for (int y : g.rowY) if (y >= g.frozenBottom) n++; return std::max(1, n - 1); }
static int visibleCols() { int n = 0; for (int x : g.colX) if (x >= g.frozenRight) n++; return std::max(1, n - 1); }

// ---------------- fonts ----------------
static HFONT fontFor(const Style &st, double scale) {
    static std::map<std::string, HFONT> cache;
    std::string key = st.font + "|" + std::to_string(st.size) + "|" + char('0' + st.bold) + char('0' + st.italic) +
                      char('0' + st.underline) + char('0' + st.strike) + "|" + std::to_string((int)lround(scale * 1000));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    int h = -(int)lround(st.size * 96.0 / 72.0 * scale);
    HFONT f = CreateFontW(h, 0, 0, 0, st.bold ? FW_BOLD : FW_NORMAL, st.italic, st.underline, st.strike, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, wide(st.font).c_str());
    cache[key] = f;
    return f;
}
static HFONT uiFont(double px, bool bold = false) {
    static std::map<int, HFONT> cache;
    int h = -(int)lround(px) * (bold ? -1 : 1);
    auto it = cache.find(h);
    if (it != cache.end()) return it->second;
    HFONT f = CreateFontW(-(int)lround(px), 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    cache[h] = f;
    return f;
}

int measureText(const Style &st, const std::string &text) {
    HDC dc = GetDC(nullptr);
    HFONT old = (HFONT)SelectObject(dc, fontFor(st, 1.0));
    std::wstring w = wide(text);
    SIZE sz{};
    GetTextExtentPoint32W(dc, w.c_str(), (int)w.size(), &sz);
    SelectObject(dc, old);
    ReleaseDC(nullptr, dc);
    return sz.cx;
}

// ---------------- editing state ----------------
static std::wstring editOriginal;
static bool pointMode = false;             // the last inserted reference can be replaced by clicking / arrowing
static int pointPos = 0, pointLen = 0, pointR = 0, pointC = 0, pointR2 = 0, pointC2 = 0;
static HWND acList;                        // function-name autocomplete
static int acStart = 0;

std::vector<std::pair<Rect, int>> editRefs;   // references in the formula being edited, for highlighting

static bool isFormulaEdit() {
    if (!app.editing) return false;
    wchar_t b[2] = {0};
    GetWindowTextW(app.cellEdit, b, 2);
    return b[0] == L'=';
}

// Reference can be inserted at the caret: right after an operator, '(' or ','.
static bool canPoint() {
    if (!isFormulaEdit()) return false;
    DWORD s = 0, e = 0;
    SendMessageW(app.cellEdit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int len = GetWindowTextLengthW(app.cellEdit);
    std::wstring t(len + 1, 0);
    GetWindowTextW(app.cellEdit, &t[0], len + 1);
    t.resize(len);
    if (pointMode && (int)s == pointPos + pointLen) return true;
    if (e != (DWORD)len && s != e) return false;
    int i = (int)s - 1;
    while (i >= 0 && t[i] == L' ') i--;
    return i >= 0 && wcschr(L"=+-*/^&(,<>:;", t[i]);
}

static std::string refText(int r1, int c1, int r2, int c2) {
    std::string s = cellName(std::min(r1, r2), std::min(c1, c2));
    if (r1 != r2 || c1 != c2) s += ":" + cellName(std::max(r1, r2), std::max(c1, c2));
    return s;
}

static void setPointRef(int r1, int c1, int r2, int c2) {
    std::wstring ref = wide(refText(r1, c1, r2, c2));
    app.syncing = true;
    if (pointMode) SendMessageW(app.cellEdit, EM_SETSEL, pointPos, pointPos + pointLen);
    else {
        DWORD s = 0, e = 0;
        SendMessageW(app.cellEdit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
        pointPos = (int)s;
    }
    SendMessageW(app.cellEdit, EM_REPLACESEL, TRUE, (LPARAM)ref.c_str());
    app.syncing = false;
    pointMode = true;
    pointLen = (int)ref.size();
    pointR = r1; pointC = c1; pointR2 = r2; pointC2 = c2;
    SendMessageW(app.cellEdit, EM_SETSEL, pointPos + pointLen, pointPos + pointLen);
    SendMessageW(app.grid, WM_COMMAND, MAKEWPARAM(1, EN_CHANGE), (LPARAM)app.cellEdit);
}

void gridEditInsert(const std::wstring &text) {
    if (!app.editing) return;
    SendMessageW(app.cellEdit, EM_REPLACESEL, TRUE, (LPARAM)text.c_str());
}

void gridLayoutEdit() {
    if (!app.editing) return;
    computeGeo();
    View &v = view();
    Rect area = cellArea(v.r, v.c);
    RECT rc;
    if (!rangeRect(area, rc)) { rc = {-1000, -1000, -900, -980}; }
    const Style &st = styleAt(area.r1, area.c1);
    HFONT f = fontFor(st, g.s);
    SendMessageW(app.cellEdit, WM_SETFONT, (WPARAM)f, FALSE);
    int len = GetWindowTextLengthW(app.cellEdit);
    std::wstring t(len + 1, 0);
    GetWindowTextW(app.cellEdit, &t[0], len + 1);
    t.resize(len);
    HDC dc = GetDC(app.cellEdit);
    HFONT old = (HFONT)SelectObject(dc, f);
    int w = 0, lines = 1;
    size_t p = 0;
    for (;;) {
        size_t e = t.find(L'\n', p);
        std::wstring line = t.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
        SIZE sz{};
        GetTextExtentPoint32W(dc, line.c_str(), (int)line.size(), &sz);
        w = std::max(w, (int)sz.cx);
        if (e == std::wstring::npos) break;
        lines++;
        p = e + 1;
    }
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(app.cellEdit, dc);
    int width = std::max((int)(rc.right - rc.left), w + (int)tm.tmAveCharWidth * 2 + 6);
    width = std::min(width, std::max((int)(rc.right - rc.left), g.W - (int)rc.left - 2));
    int height = std::max((int)(rc.bottom - rc.top), (int)(lines * tm.tmHeight + 4));
    SetWindowPos(app.cellEdit, HWND_TOP, rc.left + 1, rc.top + 1, width - 2, height - 2, SWP_SHOWWINDOW | SWP_NOACTIVATE);
    SendMessageW(app.cellEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM((int)lround(2 * g.s), 2));
}

static void hideAutocomplete() { if (acList) ShowWindow(acList, SW_HIDE); }

static void updateAutocomplete() {
    if (!isFormulaEdit()) { hideAutocomplete(); return; }
    DWORD s = 0, e = 0;
    SendMessageW(app.cellEdit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int len = GetWindowTextLengthW(app.cellEdit);
    std::wstring t(len + 1, 0);
    GetWindowTextW(app.cellEdit, &t[0], len + 1);
    t.resize(len);
    int i = (int)s;
    while (i > 0 && (iswalnum(t[i - 1]) || t[i - 1] == L'.' || t[i - 1] == L'_')) i--;
    if (i == (int)s || (i > 0 && !wcschr(L"=+-*/^&(,<>; ", t[i - 1])) || !iswalpha(t[i])) { hideAutocomplete(); return; }
    std::string prefix = utf8(t.substr(i, s - i));
    for (auto &ch : prefix) ch = (char)toupper((unsigned char)ch);
    static std::vector<std::string> names = functionNames();
    SendMessageW(acList, LB_RESETCONTENT, 0, 0);
    int n = 0;
    for (auto &nm : names)
        if (nm.rfind(prefix, 0) == 0) { SendMessageW(acList, LB_ADDSTRING, 0, (LPARAM)wide(nm).c_str()); n++; }
    if (!n) { hideAutocomplete(); return; }
    acStart = i;
    SendMessageW(acList, LB_SETCURSEL, 0, 0);
    RECT er;
    GetWindowRect(app.cellEdit, &er);
    MapWindowPoints(nullptr, app.grid, (POINT *)&er, 2);
    int itemH = (int)SendMessageW(acList, LB_GETITEMHEIGHT, 0, 0);
    SetWindowPos(acList, HWND_TOP, er.left, er.bottom + 2, dpiScale(200), itemH * std::min(n, 8) + 4, SWP_SHOWWINDOW | SWP_NOACTIVATE);
}

static void acceptAutocomplete() {
    int i = (int)SendMessageW(acList, LB_GETCURSEL, 0, 0);
    if (i < 0) return;
    wchar_t name[64];
    SendMessageW(acList, LB_GETTEXT, i, (LPARAM)name);
    DWORD s = 0, e = 0;
    SendMessageW(app.cellEdit, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    SendMessageW(app.cellEdit, EM_SETSEL, acStart, s);
    SendMessageW(app.cellEdit, EM_REPLACESEL, TRUE, (LPARAM)(std::wstring(name) + L"(").c_str());
    hideAutocomplete();
}

void gridSyncEdits(HWND from) {
    if (app.syncing) return;
    app.syncing = true;
    int len = GetWindowTextLengthW(from);
    std::wstring t(len + 1, 0);
    GetWindowTextW(from, &t[0], len + 1);
    t.resize(len);
    HWND to = from == app.cellEdit ? app.formulaEdit : app.cellEdit;
    if (to == app.formulaEdit) {   // the formula bar is single-line
        std::wstring flat = t;
        for (auto &ch : flat) if (ch == L'\r' || ch == L'\n') ch = L' ';
        SetWindowTextW(to, flat.c_str());
    } else {
        SetWindowTextW(to, t.c_str());
        SendMessageW(to, EM_SETSEL, len, len);
    }
    app.syncing = false;
    gridLayoutEdit();
    // reference highlights: same-sheet references outside string literals
    editRefs.clear();
    if (!t.empty() && t[0] == L'=') {
        std::string f = utf8(t.substr(1));
        int k = 0;
        bool q = false;
        for (size_t i = 0; i < f.size();) {
            if (f[i] == '"') { q = !q; i++; continue; }
            size_t j = i;
            while (!q && j < f.size() && (isalnum((unsigned char)f[j]) || f[j] == '$' || f[j] == ':')) j++;
            if (j == i) { i++; continue; }
            std::string clean;
            for (size_t x = i; x < j; x++) if (f[x] != '$') clean += f[x];
            Rect rg;
            bool otherSheet = i > 0 && f[i - 1] == '!', call = j < f.size() && f[j] == '(';
            if (!otherSheet && !call && isalpha((unsigned char)clean[0]) && parseRangeName(clean, rg)) editRefs.push_back({rg, k++ % 7});
            i = j;
        }
    }
    InvalidateRect(app.grid, nullptr, FALSE);
}

void gridStartEdit(const std::wstring &text, bool enterMode, bool fromFormulaBar) {
    if (app.editing) return;
    View &v = view();
    Rect area = cellArea(v.r, v.c);
    v.r = area.r1; v.c = area.c1;
    gridEnsureVisible(v.r, v.c);
    app.editing = true;
    app.enterMode = enterMode;
    pointMode = false;
    editOriginal = wide(editTextFor(v.r, v.c));
    app.syncing = true;
    SetWindowTextW(app.cellEdit, text.c_str());
    std::wstring flat = text;
    for (auto &ch : flat) if (ch == L'\r' || ch == L'\n') ch = L' ';
    SetWindowTextW(app.formulaEdit, flat.c_str());
    app.syncing = false;
    gridLayoutEdit();
    int len = (int)text.size();
    SendMessageW(app.cellEdit, EM_SETSEL, len, len);
    if (fromFormulaBar) SetFocus(app.formulaEdit);
    else SetFocus(app.cellEdit);
    gridSyncEdits(app.cellEdit);
    updateAutocomplete();
    frameRefresh();
}

static void endEdit() {
    app.editing = false;
    pointMode = false;
    editRefs.clear();
    hideAutocomplete();
    ShowWindow(app.cellEdit, SW_HIDE);
    SetFocus(app.grid);
}

void gridCancelEdit() {
    if (!app.editing) return;
    endEdit();
    refresh();
}

static void moveActive(int dr, int dc, bool withinSel);

// Tab across a row then Enter returns to the column where the row was started, like Excel.
enum { MOVE_OTHER, MOVE_TAB, MOVE_ENTER };
static int moveKind = MOVE_OTHER, tabAnchor = -1;

bool gridCommitEdit(int dr, int dc, bool allSelected) {
    if (!app.editing) return true;
    int len = GetWindowTextLengthW(app.cellEdit);
    std::wstring t(len + 1, 0);
    GetWindowTextW(app.cellEdit, &t[0], len + 1);
    t.resize(len);
    std::string text = utf8(t);
    if (text.size() > 1 && text[0] == '=') {
        std::string f = text.substr(1);
        if (!checkFormula(f)) {   // Excel closes missing parentheses for you
            int open = 0;
            bool q = false;
            for (char ch : f) { if (ch == '"') q = !q; else if (!q && ch == '(') open++; else if (!q && ch == ')') open--; }
            std::string fixed = f + std::string(std::max(open, 0), ')');
            if (open > 0 && checkFormula(fixed)) text = "=" + fixed;
            else {
                MessageBoxW(app.frame, L"There's a problem with this formula.\n\nCheck for missing quotes, parentheses or operators. To enter text that starts with \"=\", type an apostrophe first: '=",
                            L"Kalkylark", MB_ICONWARNING);
                SetFocus(app.cellEdit);
                return false;
            }
        }
        // uppercase cell references and function names outside strings, like Excel
        std::string up;
        bool q = false;
        for (char ch : text) { if (ch == '"') q = !q; up += q ? ch : (char)toupper((unsigned char)ch); }
        text = up;
    }
    endEdit();
    View &v = view();
    if (allSelected) setInputRange(v.sel, text);
    else if (wide(text) != editOriginal) setInput(v.r, v.c, text);
    moveActive(dr, dc, true);
    refresh();
    return true;
}

// ---------------- selection movement ----------------
static Rect normalized(int r1, int c1, int r2, int c2) {
    return {std::min(r1, r2), std::min(c1, c2), std::max(r1, r2), std::max(c1, c2)};
}

static void expandForMerges(Rect &rc) {
    Sheet &sh = sheet();
    for (bool grew = true; grew;) {
        grew = false;
        for (auto &m : sh.merges)
            if (!(m.r2 < rc.r1 || m.r1 > rc.r2 || m.c2 < rc.c1 || m.c1 > rc.c2) &&
                (m.r1 < rc.r1 || m.r2 > rc.r2 || m.c1 < rc.c1 || m.c2 > rc.c2)) {
                rc = {std::min(rc.r1, m.r1), std::min(rc.c1, m.c1), std::max(rc.r2, m.r2), std::max(rc.c2, m.c2)};
                grew = true;
            }
    }
}

static bool isEmptyCell(int r, int c) {
    const Cell *cl = sheet().get(r, c);
    return !cl || (cl->v.t == VT::Empty && cl->f.empty());
}

// Ctrl+arrow: jump to the edge of the current data block, like Excel.
static void edge(int &r, int &c, int dr, int dc) {
    auto inside = [&](int rr, int cc) { return rr >= 0 && cc >= 0 && rr < MAXROWS && cc < MAXCOLS; };
    Sheet &sh = sheet();
    int lim = dr > 0 ? std::max(sh.maxR, r) : dc > 0 ? std::max(sh.maxC, c) : 0;
    if (!inside(r + dr, c + dc)) return;
    if (!isEmptyCell(r, c) && !isEmptyCell(r + dr, c + dc)) {
        while (inside(r + dr, c + dc) && !isEmptyCell(r + dr, c + dc)) { r += dr; c += dc; }
        return;
    }
    r += dr; c += dc;
    while (isEmptyCell(r, c)) {
        if (!inside(r + dr, c + dc)) return;
        if ((dr > 0 && r > lim) || (dc > 0 && c > lim)) { r = dr > 0 ? MAXROWS - 1 : r; c = dc > 0 ? MAXCOLS - 1 : c; return; }
        r += dr; c += dc;
    }
}

static void moveActive(int dr, int dc, bool withinSel) {
    View &v = view();
    int kind = moveKind;
    moveKind = MOVE_OTHER;
    if (!dr && !dc) return;
    Rect s = v.sel;
    bool multi = withinSel && (s.r1 != s.r2 || s.c1 != s.c2);
    if (multi) {   // Enter / Tab cycle inside the selection
        int r = v.r + dr, c = v.c + dc;
        if (dr) { if (r > s.r2) { r = s.r1; c = c + 1 > s.c2 ? s.c1 : c + 1; } else if (r < s.r1) { r = s.r2; c = c - 1 < s.c1 ? s.c2 : c - 1; } }
        if (dc) { if (c > s.c2) { c = s.c1; r = r + 1 > s.r2 ? s.r1 : r + 1; } else if (c < s.c1) { c = s.c2; r = r - 1 < s.r1 ? s.r2 : r - 1; } }
        v.r = r; v.c = c;
    } else {
        int anchor = -1;
        if (kind == MOVE_TAB) { if (tabAnchor < 0) tabAnchor = v.c; }
        else if (kind == MOVE_ENTER && dr > 0 && tabAnchor >= 0) anchor = tabAnchor, tabAnchor = -1;
        else tabAnchor = -1;
        Rect m = cellArea(v.r, v.c);
        int r = dr > 0 ? m.r2 + dr : dr < 0 ? m.r1 + dr : v.r;
        int c = dc > 0 ? m.c2 + dc : dc < 0 ? m.c1 + dc : v.c;
        Sheet &sh = sheet();
        while (dr && r > 0 && r < MAXROWS - 1 && sh.rh(r) <= 0) r += dr > 0 ? 1 : -1;   // skip hidden
        while (dc && c > 0 && c < MAXCOLS - 1 && sh.cw(c) <= 0) c += dc > 0 ? 1 : -1;
        v.r = std::clamp(r, 0, MAXROWS - 1);
        v.c = std::clamp(c, 0, MAXCOLS - 1);
        if (anchor >= 0) v.c = anchor;
        v.sel = cellArea(v.r, v.c);
        v.r = v.sel.r1; v.c = v.sel.c1;
    }
    gridEnsureVisible(v.r, v.c);
}

// Scrolls the least amount that brings (r, c) fully into view.
void gridEnsureVisible(int r, int c) {
    Sheet &sh = sheet();
    View &v = view();
    computeGeo();
    if (r >= sh.freezeR) {
        int i = rowIndex(r);
        if (r < v.top) v.top = r;
        else if (i < 0 || g.rowY[i] + g.rowH[i] > g.H) {   // put r at the bottom edge
            int avail = g.H - g.frozenBottom, top = r, h = rpx(r);
            while (top - 1 >= sh.freezeR && h + rpx(top - 1) <= avail) h += rpx(--top);
            v.top = top;
        }
    }
    if (c >= sh.freezeC) {
        int i = colIndex(c);
        if (c < v.left) v.left = c;
        else if (i < 0 || g.colX[i] + g.colW[i] > g.W) {
            int avail = g.W - g.frozenRight, left = c, w = cpx(c);
            while (left - 1 >= sh.freezeC && w + cpx(left - 1) <= avail) w += cpx(--left);
            v.left = left;
        }
    }
    v.top = std::max(v.top, sh.freezeR);
    v.left = std::max(v.left, sh.freezeC);
    gridUpdateScroll();
    if (app.editing) gridLayoutEdit();
    InvalidateRect(app.grid, nullptr, FALSE);
}

void gridUpdateScroll() {
    if (!app.grid) return;
    computeGeo();
    Sheet &sh = sheet();
    View &v = view();
    int rowsVis = visibleRows(), colsVis = visibleCols();
    SCROLLINFO si{sizeof si, SIF_ALL | SIF_DISABLENOSCROLL};
    si.nMin = sh.freezeR;
    si.nMax = std::min(MAXROWS - 1, std::max({sh.maxR + rowsVis, v.top + rowsVis * 2, 100}));
    si.nPage = rowsVis;
    si.nPos = v.top;
    SetScrollInfo(app.grid, SB_VERT, &si, TRUE);
    si.nMin = sh.freezeC;
    si.nMax = std::min(MAXCOLS - 1, std::max({sh.maxC + colsVis, v.left + colsVis * 2, 26}));
    si.nPage = colsVis;
    si.nPos = v.left;
    SetScrollInfo(app.grid, SB_HORZ, &si, TRUE);
}

void gridZoom(int zoom) {
    app.zoom = std::clamp(zoom, 10, 400);
    gridUpdateScroll();
    if (app.editing) gridLayoutEdit();
    refresh();
}

// ---------------- painting ----------------
static COLORREF rgb(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
static COLORREF blend(COLORREF a, COLORREF b, double t) {
    return RGB((int)(GetRValue(a) * (1 - t) + GetRValue(b) * t), (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t),
               (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t));
}
static void fill(HDC dc, int x1, int y1, int x2, int y2, COLORREF c) {
    SetDCBrushColor(dc, c);
    RECT r{x1, y1, x2, y2};
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
static void line(HDC dc, int x1, int y1, int x2, int y2, COLORREF c) {
    SetDCPenColor(dc, c);
    SelectObject(dc, GetStockObject(DC_PEN));
    MoveToEx(dc, x1, y1, nullptr);
    LineTo(dc, x2, y2);
}
static void frame(HDC dc, RECT r, COLORREF c, int t) {
    fill(dc, r.left, r.top, r.right, r.top + t, c);
    fill(dc, r.left, r.bottom - t, r.right, r.bottom, c);
    fill(dc, r.left, r.top, r.left + t, r.bottom, c);
    fill(dc, r.right - t, r.top, r.right, r.bottom, c);
}

static bool inSel(int r, int c) { return view().sel.has(r, c); }

// Draws one cell's (or merge's) value inside box; clip extends for text overflow.
static void drawValue(HDC dc, int r, int c, RECT box, RECT clip) {
    const Cell *cl = sheet().get(r, c);
    if (!cl || cl->v.t == VT::Empty) return;
    const Style &st = app.wb.styles[cl->style];
    uint32_t fc = 0x1000000;
    int pad = (int)lround(2 * g.s) + 1;
    int width = box.right - box.left - pad * 2;
    SelectObject(dc, fontFor(st, g.s));
    std::string txt;
    bool isNum = cl->v.t == VT::Num;
    if (isNum && (st.fmt.empty() || st.fmt == "General")) {
        SIZE dz;
        GetTextExtentPoint32W(dc, L"0", 1, &dz);
        int maxChars = std::max(1, width / std::max(1, (int)dz.cx));
        txt = generalNumber(cl->v.n, std::min(maxChars, 11));
    } else txt = formatValue(cl->v, st.fmt, &fc);
    std::wstring w = wide(txt);
    SIZE sz{};
    GetTextExtentPoint32W(dc, w.c_str(), (int)w.size(), &sz);
    if (isNum && sz.cx > width && !st.wrap) {   // numbers never overflow: show ####
        SIZE hz;
        GetTextExtentPoint32W(dc, L"#", 1, &hz);
        w.assign(std::max(1, width / std::max(1, (int)hz.cx)), L'#');
        GetTextExtentPoint32W(dc, w.c_str(), (int)w.size(), &sz);
    }
    SetTextColor(dc, fc != 0x1000000 ? rgb(fc) : rgb(st.color));
    int align = st.halign;
    if (align == H_GENERAL) align = isNum ? H_RIGHT : (cl->v.t == VT::Bool || cl->v.t == VT::Err) ? H_CENTER : H_LEFT;
    HRGN rgn = CreateRectRgn(clip.left, clip.top, clip.right, clip.bottom);
    SelectClipRgn(dc, rgn);
    RECT tr{box.left + pad, box.top + 1, box.right - pad, box.bottom - 1};
    UINT flags = DT_NOPREFIX | (align == H_RIGHT ? DT_RIGHT : align == H_CENTER ? DT_CENTER : DT_LEFT);
    if (st.wrap) {
        RECT calc = tr;
        DrawTextW(dc, w.c_str(), (int)w.size(), &calc, flags | DT_WORDBREAK | DT_CALCRECT);
        int th = calc.bottom - calc.top, bh = tr.bottom - tr.top;
        if (st.valign == V_BOTTOM && th < bh) tr.top = tr.bottom - th;
        else if (st.valign == V_CENTER && th < bh) tr.top += (bh - th) / 2;
        DrawTextW(dc, w.c_str(), (int)w.size(), &tr, flags | DT_WORDBREAK);
    } else {
        if (align == H_LEFT && sz.cx > width) tr.right = clip.right - pad;
        if (align == H_RIGHT && sz.cx > width) tr.left = clip.left + pad;
        flags |= DT_SINGLELINE | (st.valign == V_TOP ? DT_TOP : st.valign == V_CENTER ? DT_VCENTER : DT_BOTTOM);
        if (w.find(L'\n') != std::wstring::npos) { for (auto &ch : w) if (ch == L'\n' || ch == L'\r') ch = L' '; }
        DrawTextW(dc, w.c_str(), (int)w.size(), &tr, flags);
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(rgn);
}

static void paintGrid(HDC out) {
    computeGeo();
    Sheet &sh = sheet();
    View &v = view();
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bm = CreateCompatibleBitmap(out, std::max(g.W, 1), std::max(g.H, 1));
    HGDIOBJ oldBm = SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT);
    fill(dc, 0, 0, g.W, g.H, RGB(255, 255, 255));
    int bottom = g.rows.empty() ? g.hdrH : g.rowY.back() + g.rowH.back();
    int right = g.cols.empty() ? g.hdrW : g.colX.back() + g.colW.back();
    bool editingHere = app.editing;

    // gridlines
    if (app.gridlines) {
        for (size_t i = 0; i < g.cols.size(); i++) line(dc, g.colX[i] + g.colW[i] - 1, g.hdrH, g.colX[i] + g.colW[i] - 1, bottom, C_GRIDLINE);
        for (size_t i = 0; i < g.rows.size(); i++) line(dc, g.hdrW, g.rowY[i] + g.rowH[i] - 1, right, g.rowY[i] + g.rowH[i] - 1, C_GRIDLINE);
    }
    // backgrounds: fills and selection tint
    COLORREF tint = RGB(198, 198, 198);
    for (size_t i = 0; i < g.rows.size(); i++)
        for (size_t k = 0; k < g.cols.size(); k++) {
            int r = g.rows[i], c = g.cols[k];
            const Cell *cl = sh.get(r, c);
            uint32_t f = cl ? app.wb.styles[cl->style].fill : 0;
            bool sel = inSel(r, c) && !(r == v.r && c == v.c) && !(v.sel.r1 == v.sel.r2 && v.sel.c1 == v.sel.c2);
            if (!f && !sel) continue;
            COLORREF base = f ? rgb(f) : RGB(255, 255, 255);
            int x1 = g.colX[k] - (f ? 1 : 0), y1 = g.rowY[i] - (f ? 1 : 0);
            fill(dc, std::max(x1, g.hdrW), std::max(y1, g.hdrH), g.colX[k] + g.colW[k] - (f ? 0 : 1), g.rowY[i] + g.rowH[i] - (f ? 0 : 1),
                 sel ? blend(base, tint, 0.35) : base);
        }
    // merged areas cover their inner gridlines
    for (auto &m : sh.merges) {
        RECT rc;
        if (!rangeRect(m, rc)) continue;
        const Cell *cl = sh.get(m.r1, m.c1);
        uint32_t f = cl ? app.wb.styles[cl->style].fill : 0;
        COLORREF base = f ? rgb(f) : RGB(255, 255, 255);
        bool sel = v.sel.r1 <= m.r1 && v.sel.r2 >= m.r2 && v.sel.c1 <= m.c1 && v.sel.c2 >= m.c2 && !(v.r == m.r1 && v.c == m.c1);
        fill(dc, rc.left, rc.top, rc.right - 1, rc.bottom - 1, sel ? blend(base, tint, 0.35) : base);
    }
    // values
    for (size_t i = 0; i < g.rows.size(); i++) {
        int r = g.rows[i];
        for (size_t k = 0; k < g.cols.size(); k++) {
            int c = g.cols[k];
            if (editingHere && r == v.r && c == v.c) continue;
            const Cell *cl = sh.get(r, c);
            if (!cl || cl->v.t == VT::Empty) continue;
            if (sh.mergeAt(r, c)) continue;
            RECT box{g.colX[k], g.rowY[i], g.colX[k] + g.colW[k] - 1, g.rowY[i] + g.rowH[i] - 1};
            RECT clip = box;
            const Style &st = app.wb.styles[cl->style];
            if (cl->v.t == VT::Str && !st.wrap && (st.halign == H_GENERAL || st.halign == H_LEFT || st.halign == H_RIGHT)) {
                SelectObject(dc, fontFor(st, g.s));
                std::wstring w = wide(cl->v.s);
                SIZE sz{};
                GetTextExtentPoint32W(dc, w.c_str(), (int)w.size(), &sz);
                int need = sz.cx + (int)lround(4 * g.s) + 2;
                if (st.halign != H_RIGHT) {   // overflow into empty cells to the right
                    size_t j = k;
                    while (clip.right - clip.left < need && j + 1 < g.cols.size() && isEmptyCell(r, g.cols[j + 1]) && !sh.mergeAt(r, g.cols[j + 1])) {
                        j++;
                        const Cell *n = sh.get(r, g.cols[j]);
                        if (!(n && app.wb.styles[n->style].fill) && !inSel(r, g.cols[j]))
                            fill(dc, clip.right - 1, box.top, g.colX[j] + g.colW[j] - 1, box.bottom, RGB(255, 255, 255));
                        clip.right = g.colX[j] + g.colW[j] - 1;
                    }
                } else {
                    int j = (int)k;
                    while (clip.right - clip.left < need && j - 1 >= 0 && isEmptyCell(r, g.cols[j - 1]) && !sh.mergeAt(r, g.cols[j - 1])) {
                        j--;
                        clip.left = g.colX[j];
                    }
                }
            }
            drawValue(dc, r, c, box, clip);
        }
    }
    for (auto &m : sh.merges) {
        RECT rc;
        if (!rangeRect(m, rc) || (editingHere && v.r == m.r1 && v.c == m.c1)) continue;
        rc.right--; rc.bottom--;
        drawValue(dc, m.r1, m.c1, rc, rc);
    }
    // borders
    for (size_t i = 0; i < g.rows.size(); i++)
        for (size_t k = 0; k < g.cols.size(); k++) {
            const Cell *cl = sh.get(g.rows[i], g.cols[k]);
            if (!cl) continue;
            uint8_t b = app.wb.styles[cl->style].border;
            if (!b) continue;
            int x1 = g.colX[k] - 1, y1 = g.rowY[i] - 1, x2 = g.colX[k] + g.colW[k] - 1, y2 = g.rowY[i] + g.rowH[i] - 1;
            if (b & B_LEFT) line(dc, x1, y1, x1, y2 + 1, RGB(0, 0, 0));
            if (b & B_RIGHT) line(dc, x2, y1, x2, y2 + 1, RGB(0, 0, 0));
            if (b & B_TOP) line(dc, x1, y1, x2 + 1, y1, RGB(0, 0, 0));
            if (b & B_BOTTOM) line(dc, x1, y2, x2 + 1, y2, RGB(0, 0, 0));
        }
    // frozen pane dividers
    if (sh.freezeR) line(dc, 0, g.frozenBottom - 1, g.W, g.frozenBottom - 1, RGB(160, 160, 160));
    if (sh.freezeC) line(dc, g.frozenRight - 1, 0, g.frozenRight - 1, g.H, RGB(160, 160, 160));

    // copy marquee
    if (app.clip.valid && app.clip.sheet == app.cur) {
        RECT rc;
        if (rangeRect(app.clip.src, rc)) {
            HPEN pen = CreatePen(PS_DASH, 1, C_ACCENT);
            HGDIOBJ op = SelectObject(dc, pen);
            SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, rc.left - 1, rc.top - 1, rc.right, rc.bottom);
            Rectangle(dc, rc.left, rc.top, rc.right - 1, rc.bottom - 1);
            SelectObject(dc, op);
            DeleteObject(pen);
        }
    }
    // formula reference highlights while editing
    for (auto &er : editRefs) {
        RECT rc;
        if (rangeRect(er.first, rc)) frame(dc, {rc.left - 1, rc.top - 1, rc.right, rc.bottom}, REF_COLORS[er.second], std::max(1, (int)lround(2 * g.s)));
    }
    // selection outline + fill handle
    {
        RECT rc;
        Rect s = v.sel;
        if (rangeRect(s, rc)) {
            int t = std::max(2, (int)lround(2 * g.s));
            frame(dc, {rc.left - 2, rc.top - 2, rc.right + 1, rc.bottom + 1}, C_ACCENT, t);
            if (!app.editing) {
                int hs = std::max(5, (int)lround(6 * g.s));
                int hx = rc.right - 1, hy = rc.bottom - 1;
                fill(dc, hx - hs / 2 - 1, hy - hs / 2 - 1, hx + hs / 2 + 2, hy + hs / 2 + 2, RGB(255, 255, 255));
                fill(dc, hx - hs / 2, hy - hs / 2, hx + hs / 2 + 1, hy + hs / 2 + 1, C_ACCENT);
            }
        }
        if (pointMode && app.editing) {
            RECT pr;
            if (rangeRect(normalized(pointR, pointC, pointR2, pointC2), pr)) {
                HPEN pen = CreatePen(PS_DASH, 1, REF_COLORS[0]);
                HGDIOBJ op = SelectObject(dc, pen);
                SelectObject(dc, GetStockObject(NULL_BRUSH));
                Rectangle(dc, pr.left - 1, pr.top - 1, pr.right, pr.bottom);
                SelectObject(dc, op);
                DeleteObject(pen);
            }
        }
    }

    // headers
    fill(dc, 0, 0, g.W, g.hdrH, C_HEADER);
    fill(dc, 0, 0, g.hdrW, g.H, C_HEADER);
    SelectObject(dc, uiFont(11 * g.s * 1.05));
    bool allCols = v.sel.r1 == 0 && v.sel.r2 == MAXROWS - 1, allRows = v.sel.c1 == 0 && v.sel.c2 == MAXCOLS - 1;
    for (size_t k = 0; k < g.cols.size(); k++) {
        int c = g.cols[k];
        bool s = c >= v.sel.c1 && c <= v.sel.c2;
        RECT hr{g.colX[k], 0, g.colX[k] + g.colW[k] - 1, g.hdrH - 1};
        if (s) fill(dc, hr.left, hr.top, hr.right, hr.bottom, allCols ? RGB(198, 224, 208) : C_HEADER_SEL);
        SetTextColor(dc, s ? C_ACCENT : C_HEADER_TEXT);
        std::wstring name = wide(colName(c));
        DrawTextW(dc, name.c_str(), -1, &hr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        line(dc, hr.right, 0, hr.right, g.hdrH, C_HEADER_LINE);
        if (s) fill(dc, hr.left - 1, g.hdrH - 3, hr.right + 1, g.hdrH, C_ACCENT);
    }
    for (size_t i = 0; i < g.rows.size(); i++) {
        int r = g.rows[i];
        bool s = r >= v.sel.r1 && r <= v.sel.r2;
        RECT hr{0, g.rowY[i], g.hdrW - 1, g.rowY[i] + g.rowH[i] - 1};
        if (s) fill(dc, hr.left, hr.top, hr.right, hr.bottom, allRows ? RGB(198, 224, 208) : C_HEADER_SEL);
        SetTextColor(dc, s ? C_ACCENT : C_HEADER_TEXT);
        std::wstring name = std::to_wstring(r + 1);
        RECT tr = hr;
        tr.right -= (int)lround(4 * g.s);
        DrawTextW(dc, name.c_str(), -1, &tr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        line(dc, 0, hr.bottom, g.hdrW, hr.bottom, C_HEADER_LINE);
        if (s) fill(dc, g.hdrW - 3, hr.top - 1, g.hdrW, hr.bottom + 1, C_ACCENT);
    }
    line(dc, 0, g.hdrH - 1, g.W, g.hdrH - 1, C_HEADER_LINE);
    line(dc, g.hdrW - 1, 0, g.hdrW - 1, g.H, C_HEADER_LINE);
    // corner triangle (select all)
    {
        int m = (int)lround(4 * g.s), sz = g.hdrH - 2 * m;
        POINT tri[3] = {{g.hdrW - m, g.hdrH - m - sz}, {g.hdrW - m, g.hdrH - m}, {g.hdrW - m - sz, g.hdrH - m}};
        SetDCBrushColor(dc, RGB(190, 190, 190));
        SetDCPenColor(dc, RGB(190, 190, 190));
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        Polygon(dc, tri, 3);
    }
    BitBlt(out, 0, 0, g.W, g.H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBm);
    DeleteObject(bm);
    DeleteDC(dc);
}

// ---------------- mouse ----------------
enum Drag { D_NONE, D_SEL, D_COLS, D_ROWS, D_RESIZE_COL, D_RESIZE_ROW, D_FILL, D_POINT };
static Drag drag = D_NONE;
static int dragIndex = 0, dragStart = 0, dragOrigSize = 0, anchorR = 0, anchorC = 0;
static Rect fillSrc, fillDst;
static POINT lastMouse;

static int nearColEdge(int x) {   // column whose right edge is under x in the header, or -1
    int tol = std::max(3, (int)lround(3 * g.s));
    for (size_t k = 0; k < g.cols.size(); k++)
        if (std::abs(x - (g.colX[k] + g.colW[k])) <= tol) return g.cols[k];
    return -1;
}
static int nearRowEdge(int y) {
    int tol = std::max(3, (int)lround(3 * g.s));
    for (size_t i = 0; i < g.rows.size(); i++)
        if (std::abs(y - (g.rowY[i] + g.rowH[i])) <= tol) return g.rows[i];
    return -1;
}
static bool onFillHandle(int x, int y) {
    RECT rc;
    if (app.editing || !rangeRect(view().sel, rc)) return false;
    int t = std::max(4, (int)lround(5 * g.s));
    return std::abs(x - (rc.right - 1)) <= t && std::abs(y - (rc.bottom - 1)) <= t;
}

static void dragTo(int x, int y) {
    View &v = view();
    int r = rowAt(std::max(y, g.hdrH)), c = colAt(std::max(x, g.hdrW));
    switch (drag) {
    case D_SEL: {
        Rect s = normalized(anchorR, anchorC, r, c);
        expandForMerges(s);
        v.sel = s;
        break;
    }
    case D_COLS: v.sel = {0, std::min(anchorC, c), MAXROWS - 1, std::max(anchorC, c)}; break;
    case D_ROWS: v.sel = {std::min(anchorR, r), 0, std::max(anchorR, r), MAXCOLS - 1}; break;
    case D_RESIZE_COL: {
        double w = std::max(0.0, (dragOrigSize + (x - dragStart)) / g.s);
        sheet().colW[dragIndex] = std::round(w);
        gridLayoutEdit();
        break;
    }
    case D_RESIZE_ROW: {
        double h = std::max(0.0, (dragOrigSize + (y - dragStart)) / g.s);
        sheet().rowH[dragIndex] = std::round(h);
        break;
    }
    case D_FILL: {   // extend in the dominant direction
        int dr = r > fillSrc.r2 ? r - fillSrc.r2 : r < fillSrc.r1 ? r - fillSrc.r1 : 0;
        int dc = c > fillSrc.c2 ? c - fillSrc.c2 : c < fillSrc.c1 ? c - fillSrc.c1 : 0;
        fillDst = fillSrc;
        if (std::abs(dr) >= std::abs(dc) && dr) { if (dr > 0) fillDst.r2 = r; else fillDst.r1 = r; }
        else if (dc) { if (dc > 0) fillDst.c2 = c; else fillDst.c1 = c; }
        v.sel = fillDst;
        break;
    }
    case D_POINT: setPointRef(anchorR, anchorC, r, c); break;
    default: break;
    }
    InvalidateRect(app.grid, nullptr, FALSE);
    frameRefresh();
}

static void autoScroll() {
    View &v = view();
    Sheet &sh = sheet();
    bool moved = false;
    if (drag != D_COLS) {
        if (lastMouse.y > g.H) { v.top = std::min(v.top + 1, MAXROWS - 1); moved = true; }
        else if (lastMouse.y < g.hdrH && v.top > sh.freezeR) { v.top--; moved = true; }
    }
    if (drag != D_ROWS) {
        if (lastMouse.x > g.W) { v.left = std::min(v.left + 1, MAXCOLS - 1); moved = true; }
        else if (lastMouse.x < g.hdrW && v.left > sh.freezeC) { v.left--; moved = true; }
    }
    if (moved) { gridUpdateScroll(); dragTo(lastMouse.x, lastMouse.y); }
}

static void contextMenu(int x, int y, bool colHdr, bool rowHdr) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_CUT, L"Cu&t\tCtrl+X");
    AppendMenuW(m, MF_STRING, CM_COPY, L"&Copy\tCtrl+C");
    AppendMenuW(m, MF_STRING, CM_PASTE, L"&Paste\tCtrl+V");
    AppendMenuW(m, MF_STRING, CM_PASTEVALUES, L"Paste &Values");
    AppendMenuW(m, MF_STRING, CM_PASTEFORMATS, L"Paste &Formatting");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    if (colHdr) {
        AppendMenuW(m, MF_STRING, CM_INSCOLS, L"&Insert Columns");
        AppendMenuW(m, MF_STRING, CM_DELCOLS, L"&Delete Columns");
    } else if (rowHdr) {
        AppendMenuW(m, MF_STRING, CM_INSROWS, L"&Insert Rows");
        AppendMenuW(m, MF_STRING, CM_DELROWS, L"&Delete Rows");
    } else {
        AppendMenuW(m, MF_STRING, CM_INSROWS, L"Insert &Rows");
        AppendMenuW(m, MF_STRING, CM_INSCOLS, L"Insert C&olumns");
        AppendMenuW(m, MF_STRING, CM_DELROWS, L"Delete Ro&ws");
        AppendMenuW(m, MF_STRING, CM_DELCOLS, L"Delete Colu&mns");
    }
    AppendMenuW(m, MF_STRING, CM_CLEARCONTENTS, L"Clear Co&ntents\tDel");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_SORTASC, L"Sort &A to Z");
    AppendMenuW(m, MF_STRING, CM_SORTDESC, L"Sort &Z to A");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_FORMATCELLS, L"F&ormat Cells...\tCtrl+1");
    if (colHdr) {
        AppendMenuW(m, MF_STRING, CM_COLWIDTH, L"Column &Width...");
        AppendMenuW(m, MF_STRING, CM_HIDECOLS, L"&Hide");
        AppendMenuW(m, MF_STRING, CM_UNHIDECOLS, L"&Unhide");
    } else if (rowHdr) {
        AppendMenuW(m, MF_STRING, CM_ROWHEIGHT, L"Row &Height...");
        AppendMenuW(m, MF_STRING, CM_HIDEROWS, L"&Hide");
        AppendMenuW(m, MF_STRING, CM_UNHIDEROWS, L"&Unhide");
    }
    POINT p{x, y};
    ClientToScreen(app.grid, &p);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, app.frame, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(app.frame, WM_COMMAND, cmd, 0);
}

// ---------------- keyboard ----------------
static bool ctrl() { return GetKeyState(VK_CONTROL) < 0; }
static bool shift() { return GetKeyState(VK_SHIFT) < 0; }

static void navigate(int dr, int dc, bool toEdge, bool extend) {
    View &v = view();
    if (extend) {   // move the far corner of the selection, active cell stays
        int er = v.sel.r1 == v.r ? v.sel.r2 : v.sel.r1, ec = v.sel.c1 == v.c ? v.sel.c2 : v.sel.c1;
        if (toEdge) edge(er, ec, dr, dc);
        else { er = std::clamp(er + dr, 0, MAXROWS - 1); ec = std::clamp(ec + dc, 0, MAXCOLS - 1); }
        Rect s = normalized(v.r, v.c, er, ec);
        expandForMerges(s);
        v.sel = s;
        gridEnsureVisible(er, ec);
    } else if (toEdge) {
        int r = v.r, c = v.c;
        edge(r, c, dr, dc);
        v.r = r; v.c = c;
        v.sel = cellArea(r, c);
        gridEnsureVisible(r, c);
    } else moveActive(dr, dc, false);
    refresh();
}

static bool gridKey(WPARAM vk) {
    View &v = view();
    Sheet &sh = sheet();
    bool c = ctrl(), s = shift();
    switch (vk) {
    case VK_UP: navigate(-1, 0, c, s); return true;
    case VK_DOWN: navigate(1, 0, c, s); return true;
    case VK_LEFT: navigate(0, -1, c, s); return true;
    case VK_RIGHT: navigate(0, 1, c, s); return true;
    case VK_HOME:
        if (c) { v.r = 0; v.c = 0; v.sel = cellArea(0, 0); v.top = sh.freezeR; v.left = sh.freezeC; }
        else { v.c = 0; v.sel = s ? normalized(v.r, 0, v.sel.r1 == v.r ? v.sel.r2 : v.sel.r1, v.c) : cellArea(v.r, 0); v.left = sh.freezeC; }
        gridEnsureVisible(v.r, v.c);
        refresh();
        return true;
    case VK_END:
        if (c) {
            sh.usedRange();
            int r = std::max(sh.maxR, 0), cc = std::max(sh.maxC, 0);
            if (s) v.sel = normalized(v.r, v.c, r, cc);
            else { v.r = r; v.c = cc; v.sel = cellArea(r, cc); }
            gridEnsureVisible(r, cc);
            refresh();
            return true;
        }
        return false;
    case VK_PRIOR: case VK_NEXT: {
        if (c) { SendMessageW(app.frame, WM_COMMAND, vk == VK_PRIOR ? CM_PREVSHEET : CM_NEXTSHEET, 0); return true; }
        computeGeo();
        int n = visibleRows(), d = vk == VK_PRIOR ? -n : n;
        if (GetKeyState(VK_MENU) < 0) {
            int nc = visibleCols();
            v.left = std::clamp(v.left + (vk == VK_PRIOR ? -nc : nc), sh.freezeC, MAXCOLS - 1);
            v.c = std::clamp(v.c + (vk == VK_PRIOR ? -nc : nc), 0, MAXCOLS - 1);
        } else {
            v.top = std::clamp(v.top + d, sh.freezeR, MAXROWS - 1);
            v.r = std::clamp(v.r + d, 0, MAXROWS - 1);
        }
        v.sel = cellArea(v.r, v.c);
        gridUpdateScroll();
        refresh();
        return true;
    }
    case VK_TAB: moveKind = MOVE_TAB; moveActive(0, s ? -1 : 1, true); refresh(); return true;
    case VK_RETURN: moveKind = MOVE_ENTER; moveActive(s ? -1 : 1, 0, true); refresh(); return true;
    case VK_F2: gridStartEdit(wide(editTextFor(v.r, v.c)), false); return true;
    case VK_DELETE: clearSelection(0); return true;
    case VK_BACK: gridStartEdit(L"", true); return true;
    case VK_ESCAPE:
        if (app.clip.valid) { app.clip.valid = false; refresh(); }
        return true;
    case VK_SPACE:
        if (c && s) { v.sel = {0, 0, MAXROWS - 1, MAXCOLS - 1}; refresh(); return true; }
        if (c) { v.sel = {0, v.sel.c1, MAXROWS - 1, v.sel.c2}; refresh(); return true; }
        if (s) { v.sel = {v.sel.r1, 0, v.sel.r2, MAXCOLS - 1}; refresh(); return true; }
        return false;
    }
    return false;
}

// ---------------- edit control subclass ----------------
static bool canonicalRefAt(std::wstring &t, int caret, int &b, int &e) {   // span of a reference around the caret
    b = e = caret;
    while (b > 0 && (iswalnum(t[b - 1]) || t[b - 1] == L'$')) b--;
    while (e < (int)t.size() && (iswalnum(t[e]) || t[e] == L'$')) e++;
    if (b == e) return false;
    std::string clean;
    for (int i = b; i < e; i++) if (t[i] != L'$') clean += (char)t[i];
    int r, c;
    return parseCellName(clean, r, c);
}

static void toggleAbsolute(HWND ed) {   // F4: A1 -> $A$1 -> A$1 -> $A1 -> A1
    DWORD s = 0, e = 0;
    SendMessageW(ed, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
    int len = GetWindowTextLengthW(ed);
    std::wstring t(len + 1, 0);
    GetWindowTextW(ed, &t[0], len + 1);
    t.resize(len);
    int b, en;
    if (!canonicalRefAt(t, (int)s, b, en)) return;
    std::wstring ref = t.substr(b, en - b), letters, digits;
    bool absC = ref[0] == L'$', absR = false;
    for (size_t i = 0; i < ref.size(); i++) {
        if (ref[i] == L'$') { if (i > 0) absR = true; continue; }
        (iswalpha(ref[i]) ? letters : digits) += ref[i];
    }
    int state = absC && absR ? 1 : !absC && absR ? 2 : absC && !absR ? 3 : 0;
    state = (state + 1) % 4;
    std::wstring out = (state == 1 || state == 3 ? L"$" : L"") + letters + (state == 1 || state == 2 ? L"$" : L"") + digits;
    SendMessageW(ed, EM_SETSEL, b, en);
    SendMessageW(ed, EM_REPLACESEL, TRUE, (LPARAM)out.c_str());
    SendMessageW(ed, EM_SETSEL, b + out.size(), b + out.size());
}

static LRESULT CALLBACK editProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    bool acVisible = acList && IsWindowVisible(acList);
    switch (msg) {
    case WM_KEYDOWN: {
        bool c = ctrl(), s = shift();
        if (acVisible && (wp == VK_DOWN || wp == VK_UP)) {
            int i = (int)SendMessageW(acList, LB_GETCURSEL, 0, 0), n = (int)SendMessageW(acList, LB_GETCOUNT, 0, 0);
            SendMessageW(acList, LB_SETCURSEL, std::clamp(i + (wp == VK_DOWN ? 1 : -1), 0, n - 1), 0);
            return 0;
        }
        if (acVisible && wp == VK_TAB) { acceptAutocomplete(); return 0; }
        switch (wp) {
        case VK_RETURN:
            if (c) { gridCommitEdit(0, 0, true); return 0; }
            moveKind = MOVE_ENTER;
            gridCommitEdit(s ? -1 : 1, 0);
            return 0;
        case VK_TAB: moveKind = MOVE_TAB; gridCommitEdit(0, s ? -1 : 1); return 0;
        case VK_ESCAPE: if (acVisible) { hideAutocomplete(); return 0; } gridCancelEdit(); return 0;
        case VK_F4: toggleAbsolute(h); return 0;
        case VK_F2: app.enterMode = !app.enterMode; frameRefresh(); return 0;
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
            if (h == app.cellEdit && app.enterMode) {
                int dr = wp == VK_UP ? -1 : wp == VK_DOWN ? 1 : 0, dc = wp == VK_LEFT ? -1 : wp == VK_RIGHT ? 1 : 0;
                if (canPoint()) {   // point mode: arrows pick a reference
                    View &v = view();
                    if (!pointMode) { pointR = pointR2 = v.r; pointC = pointC2 = v.c; }
                    if (s) { pointR2 = std::clamp(pointR2 + dr, 0, MAXROWS - 1); pointC2 = std::clamp(pointC2 + dc, 0, MAXCOLS - 1); setPointRef(pointR, pointC, pointR2, pointC2); }
                    else {
                        int r = std::clamp((pointMode ? pointR : v.r) + dr, 0, MAXROWS - 1), cc = std::clamp((pointMode ? pointC : v.c) + dc, 0, MAXCOLS - 1);
                        setPointRef(r, cc, r, cc);
                    }
                    gridEnsureVisible(pointR2, pointC2);
                    return 0;
                }
                gridCommitEdit(dr, dc);
                return 0;
            }
            break;
        }
        break;
    }
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN && h == app.cellEdit) {   // Alt+Enter: line break in the cell
            SendMessageW(h, EM_REPLACESEL, TRUE, (LPARAM)L"\r\n");
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == '\r' || wp == '\t' || wp == 27 || wp == '\n') return 0;
        if (pointMode) pointMode = false;
        break;
    case WM_SETFOCUS:
        if (h == app.formulaEdit && !app.editing) {
            View &v = view();
            gridStartEdit(wide(editTextFor(v.r, v.c)), false, true);
        }
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// ---------------- window procedure ----------------
static LRESULT CALLBACK gridProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        app.grid = h;
        app.cellEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_AUTOHSCROLL | ES_AUTOVSCROLL, 0, 0, 0, 0, h, (HMENU)1, app.inst, nullptr);
        SetWindowSubclass(app.cellEdit, editProc, 1, 0);
        acList = CreateWindowExW(WS_EX_TOOLWINDOW, L"LISTBOX", L"", WS_CHILD | WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 0, 0, 0, 0, h, (HMENU)2, app.inst, nullptr);
        SendMessageW(acList, WM_SETFONT, (WPARAM)uiFont(dpiScale(13)), FALSE);
        return 0;
    case WM_SIZE:
        gridUpdateScroll();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintGrid(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if ((HWND)lp == app.cellEdit && HIWORD(wp) == EN_CHANGE) {
            gridSyncEdits(app.cellEdit);
            updateAutocomplete();
        } else if ((HWND)lp == acList && HIWORD(wp) == LBN_DBLCLK) {
            acceptAutocomplete();
            SetFocus(app.cellEdit);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && drag == D_NONE) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            computeGeo();
            LPCWSTR cur = IDC_ARROW;
            if (p.y < g.hdrH && p.x > g.hdrW && nearColEdge(p.x) >= 0) cur = IDC_SIZEWE;
            else if (p.x < g.hdrW && p.y > g.hdrH && nearRowEdge(p.y) >= 0) cur = IDC_SIZENS;
            else if (onFillHandle(p.x, p.y)) cur = IDC_CROSS;
            SetCursor(LoadCursorW(nullptr, cur));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        computeGeo();
        View &v = view();
        Sheet &sh = sheet();
        if (app.editing) {
            if (canPoint() && x > g.hdrW && y > g.hdrH) {   // click picks a reference for the formula
                int r = rowAt(y), c = colAt(x);
                anchorR = r; anchorC = c;
                setPointRef(r, c, r, c);
                drag = D_POINT;
                SetCapture(h);
                SetFocus(app.cellEdit);
                return 0;
            }
            if (!gridCommitEdit(0, 0)) return 0;
        }
        SetFocus(h);
        SetCapture(h);
        if (x < g.hdrW && y < g.hdrH) { v.sel = {0, 0, MAXROWS - 1, MAXCOLS - 1}; drag = D_NONE; ReleaseCapture(); refresh(); return 0; }
        if (y < g.hdrH) {
            int ec = nearColEdge(x);
            if (ec >= 0) {
                beginUndo(1);
                drag = D_RESIZE_COL; dragIndex = ec; dragStart = x; dragOrigSize = cpx(ec);
                return 0;
            }
            int c = colAt(x);
            if (wp & MK_SHIFT) anchorC = v.c; else { anchorC = c; v.c = c; v.r = v.top; }
            drag = D_COLS;
            dragTo(x, y);
            return 0;
        }
        if (x < g.hdrW) {
            int er = nearRowEdge(y);
            if (er >= 0) {
                beginUndo(1);
                drag = D_RESIZE_ROW; dragIndex = er; dragStart = y; dragOrigSize = rpx(er);
                return 0;
            }
            int r = rowAt(y);
            if (wp & MK_SHIFT) anchorR = v.r; else { anchorR = r; v.r = r; v.c = v.left > sh.freezeC ? v.left : 0; }
            drag = D_ROWS;
            dragTo(x, y);
            return 0;
        }
        tabAnchor = -1;
        if (onFillHandle(x, y)) { drag = D_FILL; fillSrc = fillDst = v.sel; return 0; }
        int r = rowAt(y), c = colAt(x);
        if (wp & MK_SHIFT) { anchorR = v.r; anchorC = v.c; }
        else {
            Rect a = cellArea(r, c);
            v.r = a.r1; v.c = a.c1;
            anchorR = a.r1; anchorC = a.c1;
        }
        drag = D_SEL;
        dragTo(x, y);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (drag != D_NONE) {
            lastMouse = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            dragTo(lastMouse.x, lastMouse.y);
            bool outside = lastMouse.x < g.hdrW || lastMouse.y < g.hdrH || lastMouse.x > g.W || lastMouse.y > g.H;
            if (outside && drag != D_RESIZE_COL && drag != D_RESIZE_ROW) SetTimer(h, 1, 50, nullptr);
            else KillTimer(h, 1);
        }
        return 0;
    case WM_TIMER:
        if (drag != D_NONE) autoScroll();
        else KillTimer(h, 1);
        return 0;
    case WM_LBUTTONUP:
        KillTimer(h, 1);
        if (drag == D_FILL && !(fillDst == fillSrc)) autoFill(fillSrc, fillDst);
        if (drag == D_RESIZE_COL || drag == D_RESIZE_ROW) {
            gridUpdateScroll();
            changed();
        }
        if (drag == D_POINT) SetFocus(app.cellEdit);
        drag = D_NONE;
        ReleaseCapture();
        refresh();
        return 0;
    case WM_CAPTURECHANGED:
        if (drag != D_NONE && (HWND)lp != h) { drag = D_NONE; KillTimer(h, 1); }
        return 0;
    case WM_LBUTTONDBLCLK: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        computeGeo();
        if (y < g.hdrH && x > g.hdrW) {
            int ec = nearColEdge(x);
            if (ec >= 0) {
                View &v = view();
                Rect keep = v.sel;
                if (!(ec >= v.sel.c1 && ec <= v.sel.c2)) v.sel = {0, ec, MAXROWS - 1, ec};
                setColWidth(0, true);
                v.sel = keep;
            }
            return 0;
        }
        if (x < g.hdrW && y > g.hdrH) {
            int er = nearRowEdge(y);
            if (er >= 0) {
                View &v = view();
                Rect keep = v.sel;
                if (!(er >= v.sel.r1 && er <= v.sel.r2)) v.sel = {er, 0, er, MAXCOLS - 1};
                setRowHeight(0, true);
                v.sel = keep;
            }
            return 0;
        }
        if (x > g.hdrW && y > g.hdrH && !app.editing) {
            View &v = view();
            gridStartEdit(wide(editTextFor(v.r, v.c)), false);
        }
        return 0;
    }
    case WM_RBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (app.editing) gridCommitEdit(0, 0);
        computeGeo();
        View &v = view();
        SetFocus(h);
        bool colHdr = y < g.hdrH && x > g.hdrW, rowHdr = x < g.hdrW && y > g.hdrH;
        int r = rowAt(std::max(y, g.hdrH)), c = colAt(std::max(x, g.hdrW));
        if (colHdr && !(c >= v.sel.c1 && c <= v.sel.c2 && v.sel.r1 == 0 && v.sel.r2 == MAXROWS - 1)) { v.sel = {0, c, MAXROWS - 1, c}; v.c = c; v.r = v.top; }
        else if (rowHdr && !(r >= v.sel.r1 && r <= v.sel.r2 && v.sel.c1 == 0 && v.sel.c2 == MAXCOLS - 1)) { v.sel = {r, 0, r, MAXCOLS - 1}; v.r = r; }
        else if (!colHdr && !rowHdr && !v.sel.has(r, c)) { v.sel = cellArea(r, c); v.r = v.sel.r1; v.c = v.sel.c1; }
        refresh();
        contextMenu(x, y, colHdr, rowHdr);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) { gridZoom(app.zoom + (delta > 0 ? 10 : -10)); return 0; }
        View &v = view();
        static int acc = 0;
        acc += delta;
        int lines = acc / WHEEL_DELTA * 3;
        acc %= WHEEL_DELTA;
        if (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) v.left = std::clamp(v.left - lines, sheet().freezeC, MAXCOLS - 1);
        else v.top = std::clamp(v.top - lines, sheet().freezeR, MAXROWS - 1);
        gridUpdateScroll();
        if (app.editing) gridLayoutEdit();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEHWHEEL: {
        View &v = view();
        v.left = std::clamp(v.left + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 2 : -2), sheet().freezeC, MAXCOLS - 1);
        gridUpdateScroll();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_VSCROLL: case WM_HSCROLL: {
        bool vert = msg == WM_VSCROLL;
        View &v = view();
        Sheet &sh = sheet();
        int &pos = vert ? v.top : v.left;
        int lo = vert ? sh.freezeR : sh.freezeC, page = vert ? visibleRows() : visibleCols();
        SCROLLINFO si{sizeof si, SIF_ALL};
        GetScrollInfo(h, vert ? SB_VERT : SB_HORZ, &si);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos--; break;
        case SB_LINEDOWN: pos++; break;
        case SB_PAGEUP: pos -= page; break;
        case SB_PAGEDOWN: pos += page; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        case SB_TOP: pos = lo; break;
        }
        pos = std::clamp(pos, lo, vert ? MAXROWS - 1 : MAXCOLS - 1);
        if (LOWORD(wp) != SB_THUMBTRACK) gridUpdateScroll();
        else { si.fMask = SIF_POS; si.nPos = pos; SetScrollInfo(h, vert ? SB_VERT : SB_HORZ, &si, TRUE); }
        if (app.editing) gridLayoutEdit();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (gridKey(wp)) return 0;
        break;
    case WM_CHAR:
        if (wp >= 32 && !ctrl()) {
            wchar_t ch[2] = {(wchar_t)wp, 0};
            gridStartEdit(ch, true);
            return 0;
        }
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void gridSubclassEdit(HWND edit) { SetWindowSubclass(edit, editProc, 1, 0); }

void registerGrid() {
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = gridProc;
    wc.hInstance = app.inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"KalkylarkGrid";
    RegisterClassW(&wc);
}
