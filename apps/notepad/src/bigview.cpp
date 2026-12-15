// Large-file text view. The top of the window is a document position, never a line number, so
// scrolling, jumping to the end and editing need no line index and no full pass over the file.
// Each paint lays out only the rows on screen with Uniscribe (font fallback, tabs, complex scripts).
#include "bigview.h"
#include <windowsx.h>
#include <imm.h>
#include <usp10.h>
#include <uxtheme.h>
#include <algorithm>
#include <memory>
#include <unordered_map>
#include <vector>
#include "resource.h"

#pragma comment(lib, "usp10")
#pragma comment(lib, "imm32")
#pragma comment(lib, "uxtheme")

namespace {

// Rows never span more than kSeg units, so a line of any length lays out in bounded time.
// Lines longer than that are cut at fixed document offsets (aligned to characters).
const Pos kSeg = 10000;

struct Row { Pos a, b; bool last; };       // [a, b) on screen; last: a line break or the end follows b
struct Seg { Pos s, e; bool endsLine; };   // a line, or one kSeg piece of a very long line
struct RowRef { Pos seg; size_t i; };
using Rows = std::shared_ptr<const std::vector<Row>>;

HWND g_wnd;
int g_id;
Doc* g_doc;
ViewLook g_look;
UINT g_dpi = 96;
HFONT g_font;
HDC g_measure;
int g_lineH = 16, g_aveW = 8, g_tab = 64;
Pos g_top, g_caret, g_anchor;
bool g_up;            // caret sits at the end of a wrapped row rather than the start of the next
int g_wantX = -1;     // column the caret aims for when moving up and down
int g_xoff, g_maxW;
std::wstring g_eol = L"\r\n";
int g_wheel;
wchar_t g_high;       // first half of a surrogate pair typed as two WM_CHARs
bool g_drag;
std::unordered_map<Pos, Rows> g_rows;
struct { Pos ls = -1, upTo = -1; } g_memo;  // [ls, upTo] is known to hold no line break
Pos g_maxTop = -1;

int S(int px) { return MulDiv(px, static_cast<int>(g_dpi), 96); }
int margin() { return S(6); }
RECT clientRect() { RECT r; GetClientRect(g_wnd, &r); return r; }
int visibleRows() { return std::max(1, static_cast<int>(clientRect().bottom) / g_lineH); }
int wrapWidth() { return std::max(S(40), static_cast<int>(clientRect().right) - 2 * margin()); }

void notify(int code) { SendMessageW(GetParent(g_wnd), WM_COMMAND, MAKEWPARAM(g_id, code), reinterpret_cast<LPARAM>(g_wnd)); }

void invalidateLayout() {
    g_rows.clear();
    g_memo = {};
    g_maxTop = -1;
}

// ---------------------------------------------------------------------------------------------
// layout

std::wstring display(std::wstring t) {
    for (wchar_t& c : t)
        if (c < 0x20 && c != L'\t') c = L' ';  // NUL and other controls show as spaces, as in Notepad
    return t;
}

SCRIPT_STRING_ANALYSIS analyse(HDC dc, const std::wstring& t, int tab) {
    if (t.empty()) return nullptr;
    SCRIPT_TABDEF td{1, 4, &tab, 0};
    SCRIPT_STRING_ANALYSIS ssa = nullptr;
    if (FAILED(ScriptStringAnalyse(dc, t.data(), static_cast<int>(t.size()), static_cast<int>(t.size() * 3 / 2 + 16), -1,
                                   SSA_GLYPHS | SSA_FALLBACK | SSA_LINK | SSA_TAB, 0, nullptr, nullptr, nullptr, &td, nullptr,
                                   &ssa)))
        return nullptr;
    return ssa;
}

struct Analysis {
    std::wstring text;
    std::vector<Pos> map;
    SCRIPT_STRING_ANALYSIS ssa = nullptr;
    Analysis(HDC dc, Pos a, Pos b, int tab) {
        text = display(g_doc->text(a, b, &map));
        ssa = analyse(dc, text, tab);
    }
    ~Analysis() { if (ssa) ScriptStringFree(&ssa); }
    Analysis(const Analysis&) = delete;
    Analysis& operator=(const Analysis&) = delete;
    size_t index(Pos p) const { return static_cast<size_t>(std::lower_bound(map.begin(), map.end(), p) - map.begin()); }
    int width() const {
        const SIZE* s = ssa ? ScriptString_pSize(ssa) : nullptr;
        return s ? s->cx : 0;
    }
    int x(Pos p) const {  // pixel offset of the caret at p from the row start
        size_t i = index(p);
        if (!ssa || i == 0) return 0;
        int x = 0;
        if (i >= text.size()) ScriptStringCPtoX(ssa, static_cast<int>(text.size()) - 1, TRUE, &x);
        else ScriptStringCPtoX(ssa, static_cast<int>(i), FALSE, &x);
        return x;
    }
};

// greedy word wrap of [s, e) into rows of at most width pixels, breaking after spaces when possible
void wrapInto(HDC dc, int width, int tab, Pos s, Pos e, std::vector<Row>& rows) {
    Analysis an(dc, s, e, tab);
    const std::wstring& t = an.text;
    if (t.empty()) { rows.push_back({s, e, false}); return; }
    std::vector<int> w(t.size(), g_aveW);
    if (an.ssa) ScriptStringGetLogicalWidths(an.ssa, w.data());
    size_t start = 0, lastBreak = 0;
    int x = 0;
    for (size_t i = 0; i < t.size(); i++) {
        bool space = t[i] == L' ' || t[i] == L'\t';
        if (!space && x + w[i] > width && i > start) {
            size_t cut = lastBreak > start ? lastBreak : i;
            if (IS_LOW_SURROGATE(t[cut]) && cut > start + 1) cut--;
            rows.push_back({an.map[start], an.map[cut], false});
            start = lastBreak = cut;
            x = 0;
            for (size_t k = start; k < i; k++) x += w[k];
        }
        x += w[i];
        if (space) lastBreak = i + 1;
    }
    rows.push_back({an.map[start], e, false});
}

Pos lineStartOf(Pos p) {
    if (g_memo.ls >= 0 && g_memo.ls <= p && p <= g_memo.upTo) return g_memo.ls;
    Pos ls = g_doc->lineStart(p);
    g_memo = {ls, p};
    return ls;
}

bool isLineStart(Pos p) {
    if (p <= 0) return true;
    uint16_t u = g_doc->unit(p - 1);
    return u == '\n' || (u == '\r' && g_doc->unit(p) != '\n');
}

// the segment holding p; at an inner segment boundary p belongs to the later one
Seg segAt(Pos p) {
    Pos ls = lineStartOf(p);
    Pos le = g_doc->lineEnd(ls, ls + kSeg + 1);
    if (le <= ls + kSeg) return {ls, le, true};
    // a very long line: cut at multiples of kSeg
    Pos k = p / kSeg, s = std::max(ls, g_doc->alignBack(k * kSeg));
    if (g_doc->alignBack((k + 1) * kSeg) <= p) s = std::max(ls, g_doc->alignBack(++k * kSeg));
    Pos cut = g_doc->alignBack((k + 1) * kSeg);
    if (cut <= s) cut = g_doc->nextChar(s);
    Pos e = g_doc->lineEnd(s, cut + 1);  // a break right at the cut still ends this segment
    bool ends = e <= cut;
    if (!ends) e = cut;
    if (g_memo.ls == ls) g_memo.upTo = std::max(g_memo.upTo, e);
    return {s, e, ends};
}

Rows rowsOf(const Seg& sg) {
    auto it = g_rows.find(sg.s);
    if (it != g_rows.end()) return it->second;
    if (g_rows.size() > 4096) g_rows.clear();
    auto rows = std::make_shared<std::vector<Row>>();
    if (g_look.wrap) wrapInto(g_measure, wrapWidth(), g_tab, sg.s, sg.e, *rows);
    else rows->push_back({sg.s, sg.e, false});
    rows->back().last = sg.endsLine;
    g_rows[sg.s] = rows;
    return rows;
}

RowRef rowAt(Pos p, bool up) {
    Seg sg = segAt(p);
    if (up && p == sg.s && p > 0 && !isLineStart(p)) sg = segAt(g_doc->prevChar(p));
    Rows rows = rowsOf(sg);
    for (size_t i = 0; i < rows->size(); i++) {
        const Row& r = (*rows)[i];
        if (p < r.a) break;
        if (p <= r.b) {
            if (p == r.b && !r.last && !up && i + 1 < rows->size()) continue;
            return {sg.s, i};
        }
    }
    return {sg.s, rows->size() - 1};
}

Row rowOf(const RowRef& r) {
    Seg sg = segAt(r.seg);
    return (*rowsOf(sg))[std::min(r.i, rowsOf(sg)->size() - 1)];
}

bool nextRow(RowRef& r) {
    Seg sg = segAt(r.seg);
    Rows rows = rowsOf(sg);
    if (r.i + 1 < rows->size()) { r.i++; return true; }
    if (sg.endsLine) {
        int bl = g_doc->breakLen(sg.e);
        if (!bl) return false;
        r = {sg.e + bl, 0};
    } else r = {sg.e, 0};
    return true;
}

bool prevRow(RowRef& r) {
    if (r.i > 0) { r.i--; return true; }
    if (r.seg <= 0) return false;
    Pos p = r.seg;
    if (isLineStart(p)) {
        p--;
        if (p > 0 && g_doc->unit(p) == '\n' && g_doc->unit(p - 1) == '\r') p--;
    } else p = g_doc->prevChar(p);
    Seg sg = segAt(p);
    r = {sg.s, rowsOf(sg)->size() - 1};
    return true;
}

bool sameRow(const RowRef& x, const RowRef& y) { return x.seg == y.seg && x.i == y.i; }

// the highest top position that still fills the window
Pos maxTop() {
    if (g_maxTop < 0) {
        RowRef r = rowAt(g_doc->length(), false);
        for (int k = 1; k < visibleRows() && prevRow(r);) k++;
        g_maxTop = rowOf(r).a;
    }
    return g_maxTop;
}

void snapTop() {
    Pos t = std::min(g_top, g_doc ? g_doc->length() : 0);
    if (!g_doc) { g_top = 0; return; }
    g_top = rowOf(rowAt(g_doc->alignBack(t), false)).a;
    if (g_top > maxTop()) g_top = maxTop();
}

// ---------------------------------------------------------------------------------------------
// scroll bars and caret

const int kRange = 1 << 20;

void updateScroll() {
    SCROLLINFO si{sizeof si};
    si.fMask = SIF_ALL;
    Pos mt = g_doc ? maxTop() : 0;
    if (mt <= 0) {
        si.nMax = 0;
        si.nPage = 1;
    } else {
        Pos len = g_doc->length();
        RowRef r = rowAt(g_top, false);
        for (int k = 0; k < visibleRows() && nextRow(r); k++) {}
        Pos shown = std::max<Pos>(1, rowOf(r).a - g_top);
        UINT page = static_cast<UINT>(std::clamp<Pos>(shown * kRange / std::max<Pos>(1, len), 1, kRange / 2));
        si.nMax = kRange + static_cast<int>(page) - 1;
        si.nPage = page;
        si.nPos = static_cast<int>(std::min<Pos>(kRange, g_top * kRange / mt));
    }
    SetScrollInfo(g_wnd, SB_VERT, &si, TRUE);
    SCROLLINFO sh{sizeof sh};
    sh.fMask = SIF_ALL;
    int w = clientRect().right;
    if (!g_look.wrap && g_maxW + 2 * margin() > w) {
        sh.nMax = std::max(g_maxW + 2 * margin(), g_xoff + w);
        sh.nPage = static_cast<UINT>(w);
        sh.nPos = g_xoff;
    } else {
        sh.nMax = 0;
        sh.nPage = 1;
        g_xoff = 0;
    }
    SetScrollInfo(g_wnd, SB_HORZ, &sh, TRUE);
}

int caretX(const Row& row, Pos p) {
    Analysis an(g_measure, row.a, row.b, g_tab);
    return an.x(p);
}

void updateCaret() {
    if (GetFocus() != g_wnd || !g_doc) return;
    RowRef c = rowAt(g_caret, g_up), r = rowAt(g_top, false);
    for (int k = 0; k <= visibleRows(); k++) {
        if (sameRow(r, c)) {
            SetCaretPos(margin() - g_xoff + caretX(rowOf(c), g_caret), k * g_lineH);
            return;
        }
        if (!nextRow(r)) break;
    }
    SetCaretPos(-1000, -1000);
}

void ensureVisible() {
    RowRef c = rowAt(g_caret, g_up);
    Row cr = rowOf(c);
    if (cr.a < g_top) g_top = cr.a;
    else {
        RowRef r = rowAt(g_top, false);
        bool seen = false;
        for (int k = 0; k < visibleRows(); k++) {
            if (sameRow(r, c)) { seen = true; break; }
            if (!nextRow(r)) break;
        }
        if (!seen) {
            r = c;
            for (int k = 1; k < visibleRows() && prevRow(r); k++) {}
            g_top = rowOf(r).a;
        }
    }
    if (!g_look.wrap) {
        int x = caretX(cr, g_caret), w = clientRect().right - 2 * margin();
        if (x < g_xoff) g_xoff = std::max(0, x - w / 4);
        else if (x > g_xoff + w - S(4)) g_xoff = x - w * 3 / 4;
    }
}

void changedView(bool scrollToCaret) {
    if (scrollToCaret) ensureVisible();
    updateScroll();
    InvalidateRect(g_wnd, nullptr, FALSE);
    updateCaret();
}

void scrollRows(int n) {
    if (!g_doc) return;
    RowRef r = rowAt(g_top, false);
    for (; n > 0 && nextRow(r); n--) {}
    for (; n < 0 && prevRow(r); n++) {}
    g_top = std::min(rowOf(r).a, maxTop());
    changedView(false);
}

// ---------------------------------------------------------------------------------------------
// caret movement and editing

void moved(bool extend) {
    if (!extend) g_anchor = g_caret;
    g_doc->breakMerge();
    changedView(true);
    notify(VN_SELCHANGE);
}

void edited(Pos a, Pos b) {  // the document changed; select [a, b)
    invalidateLayout();
    g_anchor = a;
    g_caret = b;
    g_up = false;
    g_wantX = -1;
    snapTop();
    changedView(true);
    notify(EN_CHANGE);
    notify(VN_SELCHANGE);
}

void insert(const std::wstring& s, bool merge) {
    Pos a = std::min(g_caret, g_anchor), b = std::max(g_caret, g_anchor);
    if (a != b) merge = false;
    Pos n = g_doc->replace(a, b, s, merge);
    edited(a + n, a + n);
}

void erase(Pos a, Pos b, bool merge) {
    if (a == b) return;
    g_doc->replace(std::min(a, b), std::max(a, b), L"", merge);
    Pos p = std::min(a, b);
    edited(p, p);
}

int charClass(wchar_t c) {
    if (c == L' ' || c == L'\t') return 0;
    if (c == L'_' || IsCharAlphaNumericW(c)) return 1;
    return 2;
}

Pos wordLeft(Pos p) {
    if (p <= 0) return 0;
    Pos ls = lineStartOf(p);
    if (p == ls) return g_doc->prevChar(p);
    std::vector<Pos> map;
    std::wstring t = g_doc->text(std::max(ls, g_doc->alignBack(p - 2048)), p, &map);
    size_t i = t.size();
    while (i > 0 && charClass(t[i - 1]) == 0) i--;
    if (i > 0) {
        int c = charClass(t[i - 1]);
        while (i > 0 && charClass(t[i - 1]) == c) i--;
    }
    return map[i];
}

Pos wordRight(Pos p) {
    Pos len = g_doc->length();
    if (p >= len) return len;
    if (int bl = g_doc->breakLen(p)) return p + bl;
    std::vector<Pos> map;
    std::wstring t = g_doc->text(p, g_doc->lineEnd(p, p + 2048), &map);
    size_t i = 0;
    int c = charClass(t[0]);
    if (c) while (i < t.size() && charClass(t[i]) == c) i++;
    while (i < t.size() && charClass(t[i]) == 0) i++;
    return map[i];
}

void selectWordAt(Pos p) {
    Pos ls = lineStartOf(p), le = g_doc->lineEnd(p, p + 2048);
    Pos from = std::max(ls, g_doc->alignBack(p - 2048));
    std::vector<Pos> map;
    std::wstring t = g_doc->text(from, le, &map);
    if (t.empty()) { g_anchor = g_caret = p; return; }
    size_t i = std::min(t.size() - 1, static_cast<size_t>(std::lower_bound(map.begin(), map.end(), p) - map.begin()));
    int c = charClass(t[i]);
    size_t a = i, b = i;
    while (a > 0 && charClass(t[a - 1]) == c) a--;
    while (b < t.size() && charClass(t[b]) == c) b++;
    g_anchor = map[a];
    g_caret = map[b];
    g_up = false;
}

void moveVert(int rows, bool extend) {
    RowRef r = rowAt(g_caret, g_up);
    Row cur = rowOf(r);
    if (g_wantX < 0) g_wantX = caretX(cur, g_caret);
    bool ok = true;
    for (; rows > 0 && (ok = nextRow(r)); rows--) {}
    for (; rows < 0 && (ok = prevRow(r)); rows++) {}
    Row row = rowOf(r);
    Analysis an(g_measure, row.a, row.b, g_tab);
    Pos p = row.a;
    if (!ok && rows > 0) p = row.b;  // past the last row: go to its end
    else if (!ok && rows < 0) p = row.a;
    else if (an.ssa) {
        int cp = 0, trailing = 0;
        ScriptStringXtoCP(an.ssa, g_wantX, &cp, &trailing);
        size_t i = std::min(an.text.size(), static_cast<size_t>(cp + trailing));
        p = i >= an.text.size() ? row.b : an.map[i];
    }
    g_caret = p;
    g_up = p == row.b && !row.last;
    moved(extend);
}

Pos hitTest(int x, int y, bool& up) {
    RowRef r = rowAt(g_top, false);
    int n = y < 0 ? (y - g_lineH + 1) / g_lineH : y / g_lineH;
    for (; n > 0 && nextRow(r); n--) {}
    for (; n < 0 && prevRow(r); n++) {}
    Row row = rowOf(r);
    up = false;
    Analysis an(g_measure, row.a, row.b, g_tab);
    if (!an.ssa) return row.a;
    int cp = 0, trailing = 0;
    ScriptStringXtoCP(an.ssa, x - margin() + g_xoff, &cp, &trailing);
    if (cp < 0) return row.a;
    size_t i = std::min(an.text.size(), static_cast<size_t>(cp + trailing));
    if (i >= an.text.size()) {
        up = !row.last;
        return row.b;
    }
    return an.map[i];
}

std::wstring withBreaks(const std::wstring& s, const std::wstring& eol) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == L'\r' || s[i] == L'\n') {
            if (s[i] == L'\r' && i + 1 < s.size() && s[i + 1] == L'\n') i++;
            out += eol;
        } else out += s[i];
    }
    return out;
}

void keyDown(WPARAM vk) {
    bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    Pos len = g_doc->length(), selA = std::min(g_caret, g_anchor), selB = std::max(g_caret, g_anchor);
    if (vk != VK_UP && vk != VK_DOWN && vk != VK_PRIOR && vk != VK_NEXT) g_wantX = -1;
    switch (vk) {
    case VK_LEFT:
        if (selA != selB && !shift) g_caret = selA;
        else g_caret = ctrl ? wordLeft(g_caret) : g_doc->prevChar(g_caret);
        g_up = false;
        moved(shift);
        break;
    case VK_RIGHT:
        if (selA != selB && !shift) g_caret = selB;
        else g_caret = ctrl ? wordRight(g_caret) : g_doc->nextChar(g_caret);
        g_up = false;
        moved(shift);
        break;
    case VK_UP:
        if (ctrl) scrollRows(-1);
        else moveVert(-1, shift);
        break;
    case VK_DOWN:
        if (ctrl) scrollRows(1);
        else moveVert(1, shift);
        break;
    case VK_PRIOR:
    case VK_NEXT: {
        int n = std::max(1, visibleRows() - 1) * (vk == VK_PRIOR ? -1 : 1);
        RowRef t = rowAt(g_top, false);
        for (int k = n; k > 0 && nextRow(t); k--) {}
        for (int k = n; k < 0 && prevRow(t); k++) {}
        g_top = std::min(rowOf(t).a, maxTop());
        moveVert(n, shift);
        break;
    }
    case VK_HOME:
        if (ctrl) g_caret = 0;
        else g_caret = rowOf(rowAt(g_caret, g_up)).a;
        g_up = false;
        moved(shift);
        break;
    case VK_END:
        if (ctrl) {
            g_caret = len;
            g_up = false;
        } else {
            Row r = rowOf(rowAt(g_caret, g_up));
            g_caret = r.b;
            g_up = !r.last;
        }
        moved(shift);
        break;
    case VK_BACK:
        if (selA != selB) erase(selA, selB, false);
        else if (ctrl) erase(wordLeft(g_caret), g_caret, false);
        else erase(g_doc->prevChar(g_caret), g_caret, true);
        break;
    case VK_DELETE:
        if (shift && !ctrl) { bigview::cut(); break; }
        if (selA != selB) erase(selA, selB, false);
        else if (ctrl) erase(g_caret, wordRight(g_caret), false);
        else erase(g_caret, g_doc->nextChar(g_caret), true);
        break;
    case VK_INSERT:
        if (ctrl && !shift) bigview::copy();
        else if (shift && !ctrl) bigview::paste();
        break;
    case VK_RETURN:
        if (!ctrl) insert(g_eol, true);
        break;
    case 'A': if (ctrl) bigview::selectAll(); break;
    case 'C': if (ctrl) bigview::copy(); break;
    case 'X': if (ctrl) bigview::cut(); break;
    case 'V': if (ctrl) bigview::paste(); break;
    case 'Z': if (ctrl) { if (shift) bigview::redo(); else bigview::undo(); } break;
    case 'Y': if (ctrl) bigview::redo(); break;
    }
}

void paint(HDC target) {
    RECT rc = clientRect();
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, std::max(1, static_cast<int>(rc.right)), std::max(1, static_cast<int>(rc.bottom)));
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    COLORREF bg = g_look.dark ? RGB(32, 32, 32) : GetSysColor(COLOR_WINDOW);
    COLORREF fg = g_look.dark ? RGB(230, 230, 230) : GetSysColor(COLOR_WINDOWTEXT);
    HBRUSH b = CreateSolidBrush(bg);
    FillRect(dc, &rc, b);
    DeleteObject(b);
    if (g_doc) {
        HGDIOBJ oldFont = SelectObject(dc, g_font);
        SetTextColor(dc, fg);
        SetBkMode(dc, TRANSPARENT);
        Pos selA = std::min(g_caret, g_anchor), selB = std::max(g_caret, g_anchor);
        RowRef r = rowAt(g_top, false);
        int x0 = margin() - g_xoff;
        HBRUSH hl = GetSysColorBrush(COLOR_HIGHLIGHT);
        for (int y = 0; y < rc.bottom; y += g_lineH) {
            Row row = rowOf(r);
            Analysis an(dc, row.a, row.b, g_tab);
            int w = an.width();
            g_maxW = std::max(g_maxW, w);
            if (an.ssa) {
                int iMin = 0, iMax = 0;
                Pos a = std::max(selA, row.a), e = std::min(selB, row.b);
                if (a < e) {
                    iMin = static_cast<int>(an.index(a));
                    iMax = static_cast<int>(an.index(e));
                }
                ScriptStringOut(an.ssa, x0, y, 0, nullptr, iMin, iMax, FALSE);
            }
            if (row.last && selA <= row.b && selB > row.b) {  // the line break itself is selected
                RECT br = {x0 + w, y, x0 + w + g_aveW, y + g_lineH};
                FillRect(dc, &br, hl);
            }
            if (!nextRow(r)) break;
        }
        SelectObject(dc, oldFont);
    }
    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

void contextMenu(int x, int y) {
    HMENU m = CreatePopupMenu();
    bool sel = g_caret != g_anchor;
    auto add = [&](UINT id, const wchar_t* text, bool on) { AppendMenuW(m, MF_STRING | (on ? 0 : MF_GRAYED), id, text); };
    add(CM_UNDO, L"&Undo", g_doc->canUndo());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    add(CM_CUT, L"Cu&t", sel);
    add(CM_COPY, L"&Copy", sel);
    add(CM_PASTE, L"&Paste", IsClipboardFormatAvailable(CF_UNICODETEXT) != 0);
    add(CM_DELETE, L"&Delete", sel);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    add(CM_SELECTALL, L"Select &All", true);
    if (x == -1 && y == -1) {
        POINT pt;
        GetCaretPos(&pt);
        ClientToScreen(g_wnd, &pt);
        x = pt.x;
        y = pt.y + g_lineH;
    }
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(GetParent(g_wnd), WM_COMMAND, static_cast<WPARAM>(cmd), 0);
}

LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (g_doc) {
            if (g_look.wrap) invalidateLayout();
            g_maxTop = -1;
            snapTop();
            changedView(false);
        }
        return 0;
    case WM_SETFOCUS:
        CreateCaret(h, nullptr, S(2), g_lineH);
        ShowCaret(h);
        updateCaret();
        return 0;
    case WM_KILLFOCUS:
        DestroyCaret();
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_WANTTAB;
    case WM_KEYDOWN:
        if (g_doc) keyDown(wp);
        return 0;
    case WM_CHAR: {
        if (!g_doc) return 0;
        wchar_t c = static_cast<wchar_t>(wp);
        if (IS_HIGH_SURROGATE(c)) { g_high = c; return 0; }
        if (c < 0x20 && c != L'\t') return 0;  // Enter, Backspace and control keys are handled on WM_KEYDOWN
        if (c == 0x7F) return 0;
        std::wstring s;
        if (IS_LOW_SURROGATE(c) && g_high) s += g_high;
        g_high = 0;
        s += c;
        insert(s, true);
        return 0;
    }
    case WM_IME_STARTCOMPOSITION: {
        HIMC imc = ImmGetContext(h);
        if (imc) {
            POINT pt;
            GetCaretPos(&pt);
            COMPOSITIONFORM cf{CFS_POINT, pt, {}};
            ImmSetCompositionWindow(imc, &cf);
            LOGFONTW lf;
            GetObjectW(g_font, sizeof lf, &lf);
            ImmSetCompositionFontW(imc, &lf);
            ImmReleaseContext(h, imc);
        }
        break;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        if (!g_doc) return 0;
        SetFocus(h);
        bool up;
        Pos p = hitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), up);
        g_wantX = -1;
        if (msg == WM_LBUTTONDBLCLK) {
            selectWordAt(p);
            moved(true);
            return 0;
        }
        g_caret = p;
        g_up = up;
        moved((wp & MK_SHIFT) != 0);
        SetCapture(h);
        g_drag = true;
        SetTimer(h, 1, 50, nullptr);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_drag) {
            bool up;
            g_caret = hitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), up);
            g_up = up;
            moved(true);
        }
        return 0;
    case WM_TIMER:
        if (g_drag) {  // keep scrolling while the mouse is above or below the window
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            RECT rc = clientRect();
            if (pt.y < 0) scrollRows(-1);
            else if (pt.y >= rc.bottom) scrollRows(1);
            else return 0;
            bool up;
            g_caret = hitTest(pt.x, std::clamp(static_cast<int>(pt.y), 0, static_cast<int>(rc.bottom) - 1), up);
            g_up = up;
            moved(true);
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (g_drag) {
            g_drag = false;
            KillTimer(h, 1);
            if (msg == WM_LBUTTONUP) ReleaseCapture();
        }
        return 0;
    case WM_CONTEXTMENU:
        if (g_doc) contextMenu(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
            g_wheel += GET_WHEEL_DELTA_WPARAM(wp);
            for (; g_wheel >= WHEEL_DELTA; g_wheel -= WHEEL_DELTA) SendMessageW(GetParent(h), WM_COMMAND, CM_ZOOMIN, 0);
            for (; g_wheel <= -WHEEL_DELTA; g_wheel += WHEEL_DELTA) SendMessageW(GetParent(h), WM_COMMAND, CM_ZOOMOUT, 0);
        } else if (g_doc) {
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            g_wheel += GET_WHEEL_DELTA_WPARAM(wp);
            int notches = g_wheel / WHEEL_DELTA;
            g_wheel -= notches * WHEEL_DELTA;
            if (notches) scrollRows(-notches * static_cast<int>(lines == WHEEL_PAGESCROLL ? visibleRows() : lines));
        }
        return 0;
    case WM_VSCROLL: {
        if (!g_doc) return 0;
        switch (LOWORD(wp)) {
        case SB_LINEUP: scrollRows(-1); break;
        case SB_LINEDOWN: scrollRows(1); break;
        case SB_PAGEUP: scrollRows(-std::max(1, visibleRows() - 1)); break;
        case SB_PAGEDOWN: scrollRows(std::max(1, visibleRows() - 1)); break;
        case SB_TOP: g_top = 0; changedView(false); break;
        case SB_BOTTOM: g_top = maxTop(); changedView(false); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: {
            SCROLLINFO si{sizeof si, SIF_TRACKPOS};
            GetScrollInfo(h, SB_VERT, &si);
            g_top = static_cast<Pos>(static_cast<double>(si.nTrackPos) / kRange * static_cast<double>(maxTop()));
            snapTop();
            changedView(false);
            break;
        }
        }
        return 0;
    }
    case WM_HSCROLL: {
        int w = clientRect().right, old = g_xoff;
        switch (LOWORD(wp)) {
        case SB_LINELEFT: g_xoff -= g_aveW * 4; break;
        case SB_LINERIGHT: g_xoff += g_aveW * 4; break;
        case SB_PAGELEFT: g_xoff -= w; break;
        case SB_PAGERIGHT: g_xoff += w; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: {
            SCROLLINFO si{sizeof si, SIF_TRACKPOS};
            GetScrollInfo(h, SB_HORZ, &si);
            g_xoff = si.nTrackPos;
            break;
        }
        }
        g_xoff = std::max(0, g_xoff);
        if (g_xoff != old) changedView(false);
        return 0;
    }
    case WM_DROPFILES:
        return SendMessageW(GetParent(h), msg, wp, lp);
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

// ---------------------------------------------------------------------------------------------

namespace bigview {

HWND create(HWND parent, int id) {
    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_IBEAM);
    wc.lpszClassName = L"AntecknaBigView";
    RegisterClassExW(&wc);
    g_id = id;
    g_measure = CreateCompatibleDC(nullptr);
    g_wnd = CreateWindowExW(0, wc.lpszClassName, nullptr, WS_CHILD | WS_VSCROLL | WS_HSCROLL, 0, 0, 0, 0, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), wc.hInstance, nullptr);
    DragAcceptFiles(g_wnd, TRUE);
    return g_wnd;
}

void setDoc(Doc* d) {
    g_doc = d;
    g_top = g_caret = g_anchor = 0;
    g_up = false;
    g_xoff = g_maxW = 0;
    g_wantX = -1;
    invalidateLayout();
    if (d) changedView(false);
    else InvalidateRect(g_wnd, nullptr, FALSE);
}

void setLook(const ViewLook& look, UINT dpi) {
    g_look = look;
    g_dpi = dpi;
    if (g_font) DeleteObject(g_font);
    int height = -MulDiv(look.size10 * look.zoom / 100, static_cast<int>(dpi), 720);
    g_font = CreateFontW(height, 0, 0, 0, look.weight, look.italic, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, look.face.c_str());
    SelectObject(g_measure, g_font);
    TEXTMETRICW tm;
    GetTextMetricsW(g_measure, &tm);
    g_lineH = std::max(1, static_cast<int>(tm.tmHeight));
    g_aveW = std::max(1, static_cast<int>(tm.tmAveCharWidth));
    g_tab = 8 * g_aveW;
    g_maxW = 0;
    SetWindowTheme(g_wnd, look.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    invalidateLayout();
    if (GetFocus() == g_wnd) {
        DestroyCaret();
        CreateCaret(g_wnd, nullptr, S(2), g_lineH);
        ShowCaret(g_wnd);
    }
    if (g_doc) {
        snapTop();
        changedView(true);
    } else InvalidateRect(g_wnd, nullptr, FALSE);
}

void setEol(const wchar_t* eol) { g_eol = eol; }

void refresh() {
    if (!g_doc) return;
    invalidateLayout();
    Pos len = g_doc->length();
    g_caret = g_doc->alignBack(std::min(g_caret, len));
    g_anchor = g_doc->alignBack(std::min(g_anchor, len));
    snapTop();
    changedView(false);
    notify(VN_SELCHANGE);
}

Pos caret() { return g_caret; }
Pos anchor() { return g_anchor; }

void select(Pos anchor, Pos caret) {
    g_anchor = anchor;
    g_caret = caret;
    g_up = false;
    g_wantX = -1;
    moved(true);
}

void replaceSelection(const std::wstring& s) { insert(s, false); }

void undo() {
    Pos a, b;
    if (g_doc && g_doc->undo(a, b)) edited(a, b);
}

void redo() {
    Pos a, b;
    if (g_doc && g_doc->redo(a, b)) edited(a, b);
}

void copy() {
    Pos a = std::min(g_caret, g_anchor), b = std::max(g_caret, g_anchor);
    if (a == b) return;
    if (b - a > (Pos(1) << 28)) {
        MessageBoxW(GetParent(g_wnd), L"The selection is too large to copy to the clipboard.", L"Anteckna", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring t = withBreaks(g_doc->text(a, b), L"\r\n");
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (t.size() + 1) * sizeof(wchar_t));
    if (!mem) return;
    memcpy(GlobalLock(mem), t.c_str(), (t.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    if (OpenClipboard(g_wnd)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        CloseClipboard();
    } else GlobalFree(mem);
}

void cut() {
    if (g_caret == g_anchor) return;
    copy();
    erase(g_caret, g_anchor, false);
}

void paste() {
    if (!g_doc || !OpenClipboard(g_wnd)) return;
    std::wstring s;
    if (HANDLE hmem = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(hmem))) {
            s.assign(p, wcsnlen(p, GlobalSize(hmem) / sizeof(wchar_t)));
            GlobalUnlock(hmem);
        }
    }
    CloseClipboard();
    if (!s.empty()) insert(withBreaks(s, g_eol), false);
}

void clear() { erase(g_caret, g_anchor, false); }

void selectAll() {
    if (!g_doc) return;
    g_anchor = 0;
    g_caret = g_doc->length();
    g_up = false;
    moved(true);
}

bool print(HDC dc, const RECT& m, Pos a, Pos b) {
    int dpx = GetDeviceCaps(dc, LOGPIXELSX), dpy = GetDeviceCaps(dc, LOGPIXELSY);
    int offX = GetDeviceCaps(dc, PHYSICALOFFSETX), offY = GetDeviceCaps(dc, PHYSICALOFFSETY);
    int pageW = GetDeviceCaps(dc, PHYSICALWIDTH), pageH = GetDeviceCaps(dc, PHYSICALHEIGHT);
    RECT area = {MulDiv(m.left, dpx, 1440) - offX, MulDiv(m.top, dpy, 1440) - offY,
                 pageW - MulDiv(m.right, dpx, 1440) - offX, pageH - MulDiv(m.bottom, dpy, 1440) - offY};
    HFONT f = CreateFontW(-MulDiv(g_look.size10, dpy, 720), 0, 0, 0, g_look.weight, g_look.italic, 0, 0, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, g_look.face.c_str());
    HGDIOBJ old = SelectObject(dc, f);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    int lineH = std::max(1, static_cast<int>(tm.tmHeight)), tab = 8 * static_cast<int>(tm.tmAveCharWidth);
    SetTextColor(dc, RGB(0, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    bool ok = true, open = false;
    int y = area.top;
    auto row = [&](Pos ra, Pos rb) {
        if (!open) {
            if (StartPage(dc) <= 0) { ok = false; return; }
            SelectObject(dc, f);
            SetTextColor(dc, RGB(0, 0, 0));
            SetBkMode(dc, TRANSPARENT);
            open = true;
            y = area.top;
        }
        Analysis an(dc, ra, rb, tab);
        if (an.ssa) ScriptStringOut(an.ssa, area.left, y, 0, nullptr, 0, 0, FALSE);
        y += lineH;
        if (y + lineH > area.bottom) {
            if (EndPage(dc) <= 0) ok = false;
            open = false;
        }
    };
    Pos p = a;
    do {
        Pos e = std::min(b, g_doc->lineEnd(p, p + kSeg));
        if (e == p + kSeg && e < b) e = std::max(g_doc->nextChar(p), g_doc->alignBack(e));
        std::vector<Row> rows;
        wrapInto(dc, area.right - area.left, tab, p, e, rows);
        for (const Row& r : rows) {
            row(r.a, r.b);
            if (!ok) break;
        }
        p = e;
        if (p < b) p += g_doc->breakLen(p);
    } while (ok && p < b);
    if (open && EndPage(dc) <= 0) ok = false;
    SelectObject(dc, old);
    DeleteObject(f);
    return ok;
}

}  // namespace bigview
