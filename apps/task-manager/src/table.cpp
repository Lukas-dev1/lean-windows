// Table: a virtual (owner-data), owner-drawn ListView over a Row tree, with a custom-painted header.
#include "app.h"
#include <commctrl.h>
#include <windowsx.h>

#pragma comment(lib, "comctl32")

static const wchar_t kChevronRight = 0xE76C, kChevronDown = 0xE70D, kSortUp = 0xE70E, kSortDown = 0xE70D;

static bool twoLineHeader(const Table& t) {
    for (auto& s : t.headTop) if (!s.empty()) return true;
    return t.page == P_PROC || t.page == P_USERS;
}

static int headerHeight(const Table& t) { return twoLineHeader(t) ? S(46) : S(32); }

// ---- header ------------------------------------------------------------------

static LRESULT CALLBACK headerProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    Table& t = *(Table*)ref;
    switch (m) {
    case HDM_LAYOUT: {
        LRESULT r = DefSubclassProc(h, m, w, l);
        auto* hl = (HDLAYOUT*)l;
        hl->pwpos->cy = headerHeight(t);
        hl->prc->top = hl->pwpos->y + hl->pwpos->cy;
        return r;
    }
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
        bool two = twoLineHeader(t);
        int n = Header_GetItemCount(h);
        for (int i = 0; i < n && i < (int)t.vis.size(); i++) {
            RECT r;
            Header_GetItemRect(h, i, &r);
            int col = t.vis[i];
            const ColDef& c = t.cols[col];
            UINT al = c.right ? DT_RIGHT : DT_LEFT;
            RECT tr = { r.left + S(8), r.top, r.right - S(8), r.bottom - S(4) };
            if (two) {
                RECT top = { tr.left, r.top + S(4), tr.right, r.top + S(26) };
                if (!t.headTop[col].empty()) drawText(mem, t.headTop[col], top, T.text, g_fontTitle, al | DT_BOTTOM);
                RECT bot = { tr.left, r.top + S(24), tr.right, r.bottom - S(2) };
                drawText(mem, c.name, bot, T.sub, g_font, al | DT_VCENTER);
            } else {
                drawText(mem, c.name, tr, T.sub, g_font, al | DT_VCENTER);
            }
            if (col == t.sortCol) {
                RECT ar = { r.left, r.top, r.right, r.top + S(12) };
                drawText(mem, std::wstring(1, t.sortDesc ? kSortDown : kSortUp), ar, T.sub, g_fontSmall, DT_CENTER | DT_TOP);
            }
            RECT sep = { r.right - 1, r.top + S(6), r.right, r.bottom - S(6) };
            fillRect(mem, sep, T.line);
        }
        RECT bl = { cr.left, cr.bottom - 1, cr.right, cr.bottom };
        fillRect(mem, bl, T.line);
        BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CONTEXTMENU: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        t.headerMenu(pt);
        return 0;
    }
    }
    return DefSubclassProc(h, m, w, l);
}

// ---- list --------------------------------------------------------------------

static int indentOf(int depth) { return S(6) + depth * S(22); }

static LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    Table& t = *(Table*)ref;
    auto hit = [&](LPARAM lp) {
        LVHITTESTINFO hi{};
        hi.pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        return ListView_HitTest(h, &hi);
    };
    auto redraw = [&](int i) {
        if (i < 0) return;
        RECT r;
        if (ListView_GetItemRect(h, i, &r, LVIR_BOUNDS)) InvalidateRect(h, &r, FALSE);
    };
    switch (m) {
    case WM_MOUSEMOVE: {
        int i = hit(l);
        if (i >= 0 && i < (int)t.flat.size() && t.flat[i]->kind == 0) i = -1;  // section titles do not highlight
        if (i != t.hover) { redraw(t.hover); t.hover = i; redraw(i); }
        TRACKMOUSEEVENT tm{ sizeof tm, TME_LEAVE, h, 0 };
        TrackMouseEvent(&tm);
        break;
    }
    case WM_MOUSELEAVE:
        redraw(t.hover);
        t.hover = -1;
        break;
    case WM_LBUTTONDOWN: {
        int i = hit(l);
        if (i >= 0 && i < (int)t.flat.size() && t.flat[i]->kind == 1) {
            RECT r;
            ListView_GetItemRect(h, i, &r, LVIR_BOUNDS);
            int x = GET_X_LPARAM(l) - r.left, ind = indentOf(t.depth[i]);
            if (x >= ind - S(2) && x < ind + S(20)) { t.toggle(i); return 0; }
        }
        break;
    }
    case WM_LBUTTONDBLCLK: {
        int i = hit(l);
        if (i >= 0 && i < (int)t.flat.size() && t.flat[i]->kind == 1) { t.toggle(i); return 0; }
        break;
    }
    case WM_KEYDOWN: {
        int i = ListView_GetNextItem(h, -1, LVNI_SELECTED);
        if (i < 0 || i >= (int)t.flat.size()) break;
        const Row* r = t.flat[i];
        bool open = r->kind == 1 && (t.expanded.count(r->key) && t.expanded[r->key]);
        if (w == VK_RIGHT && r->kind == 1 && !open) { t.toggle(i); return 0; }
        if (w == VK_LEFT && r->kind == 1 && open) { t.toggle(i); return 0; }
        if (w == VK_LEFT && t.parentOf[i] && t.parentOf[i]->kind == 1) { t.select(t.parentOf[i]->key); return 0; }
        if (w == VK_RETURN && r->kind == 1) { t.toggle(i); return 0; }
        break;
    }
    case WM_ERASEBKGND: {
        // Only the area below the last row needs erasing; rows paint themselves.
        RECT cr;
        GetClientRect(h, &cr);
        int n = (int)t.flat.size();
        if (n) {
            RECT last;
            ListView_GetItemRect(h, n - 1, &last, LVIR_BOUNDS);
            if (last.bottom > cr.top) cr.top = last.bottom;
        }
        if (cr.bottom > cr.top) fillRect((HDC)w, cr, T.bg);
        return 1;
    }
    }
    return DefSubclassProc(h, m, w, l);
}

void Table::create(HWND parent, int pg, int id) {
    page = pg;
    cols = pageColumns(pg);
    loadTableSettings(*this);
    lv = CreateWindowExW(0, WC_LISTVIEWW, L"",
                         WS_CHILD | WS_CLIPSIBLINGS | LVS_REPORT | LVS_OWNERDATA | LVS_OWNERDRAWFIXED | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                         0, 0, 0, 0, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
    hdr = ListView_GetHeader(lv);
    SetWindowSubclass(lv, listProc, 1, (DWORD_PTR)this);
    SetWindowSubclass(hdr, headerProc, 1, (DWORD_PTR)this);
    headTop.assign(cols.size(), L"");
    headHeat.assign(cols.size(), -1.f);
    columnsChanged();
}

void Table::columnsChanged() {
    SendMessageW(lv, WM_SETFONT, (WPARAM)g_font, FALSE);
    // Row height comes from the small image list; a 1-pixel-wide list sets it without icons.
    HIMAGELIST old = ListView_GetImageList(lv, LVSIL_SMALL);
    ListView_SetImageList(lv, ImageList_Create(1, S(28), ILC_COLOR32, 0, 1), LVSIL_SMALL);
    if (old) ImageList_Destroy(old);
    while (ListView_DeleteColumn(lv, 0)) {}
    vis.clear();
    for (int i = 0; i < (int)cols.size(); i++) {
        if (!cols[i].visible) continue;
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        c.fmt = cols[i].right ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.cx = S(cols[i].width);
        c.pszText = (wchar_t*)cols[i].name;
        if ((int)vis.size() == 0) c.fmt = LVCFMT_LEFT;  // the first column cannot be right aligned
        ListView_InsertColumn(lv, (int)vis.size(), &c);
        vis.push_back(i);
    }
    // Make the header re-run HDM_LAYOUT at the new height.
    RECT r;
    GetWindowRect(lv, &r);
    SetWindowPos(lv, nullptr, 0, 0, r.right - r.left, r.bottom - r.top + 1, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(lv, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(lv, nullptr, TRUE);
}

void Table::syncWidths() {
    for (int i = 0; i < (int)vis.size(); i++) {
        int w = ListView_GetColumnWidth(lv, i);
        if (w > 0) cols[vis[i]].width = MulDiv(w, 96, (int)g_dpi);
    }
}

void Table::applyTheme() {
    ListView_SetBkColor(lv, T.bg);
    InvalidateRect(lv, nullptr, TRUE);
    InvalidateRect(hdr, nullptr, TRUE);
}

void Table::refresh() {
    std::vector<Row> fresh;
    buildRows(page, cols, fresh, headTop, headHeat);
    filterRows(fresh, filter);
    rows.swap(fresh);
    sortRows(rows, sortCol < 0 ? 0 : sortCol, sortCol < 0 ? false : sortDesc);
    reflatten();
    InvalidateRect(hdr, nullptr, FALSE);
}

void Table::resort() {
    sortRows(rows, sortCol < 0 ? 0 : sortCol, sortCol < 0 ? false : sortDesc);
    reflatten();
    InvalidateRect(hdr, nullptr, FALSE);
}

void Table::reflatten() {
    flat.clear();
    depth.clear();
    parentOf.clear();
    std::function<void(const std::vector<Row>&, int, const Row*)> walk = [&](const std::vector<Row>& rs, int d, const Row* parent) {
        for (auto& r : rs) {
            flat.push_back(&r);
            depth.push_back(d);
            parentOf.push_back(parent);
            if (r.kind == 0) walk(r.kids, d, &r);
            else if (r.kind == 1 && (!filter.empty() || (expanded.count(r.key) && expanded.at(r.key)))) walk(r.kids, d + 1, &r);
        }
    };
    walk(rows, 0, nullptr);
    restoring = true;
    ListView_SetItemCountEx(lv, (int)flat.size(), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
    int want = -1;
    for (int i = 0; i < (int)flat.size(); i++) if (flat[i]->key == selKey) { want = i; break; }
    int cur = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    if (cur != want) {
        ListView_SetItemState(lv, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        if (want >= 0) ListView_SetItemState(lv, want, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    restoring = false;
    if (hover >= (int)flat.size()) hover = -1;
    InvalidateRect(lv, nullptr, FALSE);
}

void Table::onSelChanged() {
    if (restoring) return;
    int i = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    selKey = i >= 0 && i < (int)flat.size() ? flat[i]->key : L"";
}

const Row* Table::sel() const {
    int i = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    return i >= 0 && i < (int)flat.size() ? flat[i] : nullptr;
}

std::vector<DWORD> Table::selPids() const {
    std::vector<DWORD> out;
    const Row* r = sel();
    if (!r) return out;
    if (r->kind == 1) { for (auto& k : r->kids) if (k.pid) out.push_back(k.pid); }
    else if (r->pid || (r->kind == 2 && r->key == L"p0")) out.push_back(r->pid);
    return out;
}

void Table::select(const std::wstring& key) {
    selKey = key;
    for (int i = 0; i < (int)flat.size(); i++) {
        if (flat[i]->key != key) continue;
        ListView_SetItemState(lv, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemState(lv, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(lv, i, FALSE);
        return;
    }
}

void Table::selectPid(DWORD pid) {
    // A process inside a collapsed group: open the group first.
    std::function<bool(const std::vector<Row>&)> find = [&](const std::vector<Row>& rs) {
        for (auto& r : rs) {
            if (r.kind == 2 && r.pid == pid) return true;
            if (find(r.kids)) { if (r.kind == 1) expanded[r.key] = true; return true; }
        }
        return false;
    };
    find(rows);
    reflatten();
    for (auto* r : flat) if (r->kind == 2 && r->pid == pid) { select(r->key); return; }
}

void Table::toggle(int i) {
    const Row* r = flat[i];
    bool& e = expanded[r->key];
    e = !e;
    selKey = r->key;
    reflatten();
}

void Table::onColumnClick(int sub) {
    if (sub < 0 || sub >= (int)vis.size()) return;
    int col = vis[sub];
    if (sortCol == col) sortDesc = !sortDesc;
    else { sortCol = col; sortDesc = cols[col].right; }  // numbers start with the largest
    resort();
}

void Table::copySelection(HWND owner) const {
    const Row* r = sel();
    if (!r) return;
    std::wstring s;
    for (int c : vis) { if (!s.empty()) s += L'\t'; s += r->text[c]; }
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (g) {
        memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        SetClipboardData(CF_UNICODETEXT, g);
    }
    CloseClipboard();
}

void Table::headerMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    for (int i = 1; i < (int)cols.size(); i++)  // the name column always stays
        AppendMenuW(m, MF_STRING | (cols[i].visible ? MF_CHECKED : 0), 1000 + i, cols[i].name);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, lv, nullptr);
    DestroyMenu(m);
    if (cmd < 1000) return;
    syncWidths();
    cols[cmd - 1000].visible = !cols[cmd - 1000].visible;
    columnsChanged();
    saveTableSettings(*this);
    refresh();
}

// ---- painting ----------------------------------------------------------------

static COLORREF heatColor(float f) {
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    return blend(T.heatLo, T.heatHi, sqrtf(f));  // small loads still show a visible tint
}

void Table::draw(const DRAWITEMSTRUCT* d) {
    int i = (int)d->itemID;
    if (i < 0 || i >= (int)flat.size()) return;
    const Row& r = *flat[i];
    HDC dc = d->hDC;
    RECT rc = d->rcItem;
    bool selected = ListView_GetItemState(lv, i, LVIS_SELECTED) != 0;
    COLORREF bg = selected ? T.sel : i == hover ? T.hover : T.bg;
    fillRect(dc, rc, bg);
    COLORREF fg = r.dim ? T.sub : T.text;
    if (r.kind == 0) {
        RECT tr = { rc.left + S(10), rc.top, rc.right, rc.bottom };
        drawText(dc, r.text[0], tr, T.text, g_fontBold, DT_LEFT | DT_BOTTOM);
        return;
    }
    int x = rc.left;
    for (int v = 0; v < (int)vis.size(); v++) {
        int col = vis[v];
        int w = ListView_GetColumnWidth(lv, v);
        RECT cr = { x, rc.top, x + w, rc.bottom };
        x += w;
        if (cr.right < d->rcItem.left || cr.left > rc.right) continue;
        if (!selected && col < (int)r.heat.size() && r.heat[col] >= 0) {
            RECT hr = { cr.left, cr.top, cr.right - 1, cr.bottom };
            fillRect(dc, hr, i == hover ? blend(heatColor(r.heat[col]), T.hover, 0.35f) : heatColor(r.heat[col]));
        }
        RECT tr = { cr.left + S(8), cr.top, cr.right - S(8), cr.bottom };
        if (v == 0) {
            int ind = indentOf(depth[i]);
            tr.left = cr.left + ind;
            if (r.kind == 1) {
                bool open = !filter.empty() || (expanded.count(r.key) && expanded.at(r.key));
                RECT ar = { tr.left, cr.top, tr.left + S(20), cr.bottom };
                drawText(dc, std::wstring(1, open ? kChevronDown : kChevronRight), ar, T.sub, g_fontSmall, DT_CENTER | DT_VCENTER);
            }
            tr.left += S(22);
            int isz = S(16);
            if (r.glyph) {
                RECT gr = { tr.left, cr.top, tr.left + isz, cr.bottom };
                drawText(dc, std::wstring(1, r.glyph), gr, T.sub, g_fontIcon, DT_CENTER | DT_VCENTER);
            } else if (!r.iconPath.empty() || r.pid || r.key == L"p0") {  // processes without a path get the generic icon
                int idx = iconFor(r.iconPath);
                int sx = 16, sy = 16;
                ImageList_GetIconSize(g_icons, &sx, &sy);
                ImageList_Draw(g_icons, idx, dc, tr.left + (isz - sx) / 2, (cr.top + cr.bottom - sy) / 2, ILD_TRANSPARENT);
            }
            tr.left += isz + S(8);
        }
        drawText(dc, r.text[col], tr, fg, g_font, (cols[col].right && v ? DT_RIGHT : DT_LEFT) | DT_VCENTER);
    }
}

// ---- settings ------------------------------------------------------------------

void loadTableSettings(Table& t) {
    wchar_t name[32];
    swprintf(name, 32, L"Columns%d", t.page);
    std::vector<int> w(t.cols.size());
    if (regBin(name, w.data(), (DWORD)(w.size() * sizeof(int)))) {
        for (size_t i = 0; i < w.size(); i++) {
            int width = w[i] & 0xFFFF;
            if (width >= 20 && width < 3000) t.cols[i].width = width;
            t.cols[i].visible = i == 0 || !(w[i] & 0x10000);
        }
    }
    swprintf(name, 32, L"Sort%d", t.page);
    DWORD s = regInt(name, 0);
    t.sortCol = (int)(s & 0xFFFF) - 1;
    t.sortDesc = (s >> 16) != 0;
    if (t.sortCol >= (int)t.cols.size()) t.sortCol = -1;
}

void saveTableSettings(const Table& t) {
    wchar_t name[32];
    swprintf(name, 32, L"Columns%d", t.page);
    std::vector<int> w;
    for (auto& c : t.cols) w.push_back((c.width & 0xFFFF) | (c.visible ? 0 : 0x10000));
    regSetBin(name, w.data(), (DWORD)(w.size() * sizeof(int)));
    swprintf(name, 32, L"Sort%d", t.page);
    regSetInt(name, (DWORD)(t.sortCol + 1) | (t.sortDesc ? 0x10000u : 0));
}
