// app.cpp - document commands: files, undo, clipboard, fill, structure edits, sort, find.
#include "app.h"
#include <commdlg.h>
#include <algorithm>
#include <cmath>
#include <set>

App app;

std::wstring wide(const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::string utf8(const std::wstring &w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
int dpiScale(int v) { return MulDiv(v, app.frame ? GetDpiForWindow(app.frame) : GetDpiForSystem(), 96); }
double cellScale() { return (app.frame ? GetDpiForWindow(app.frame) : GetDpiForSystem()) / 96.0 * app.zoom / 100.0; }

const Style &styleAt(int r, int c) {
    const Cell *cl = sheet().get(r, c);
    return app.wb.styles[cl ? cl->style : 0];
}

static int box(const wchar_t *text, UINT flags) { return MessageBoxW(app.frame, text, L"Kalkylark", flags); }

// Visits keys of existing cells inside rc (cheapest strategy for the rect size).
static void keysIn(const Sheet &sh, const Rect &rc, const std::function<void(uint64_t)> &fn) {
    double area = double(rc.r2 - rc.r1 + 1) * (rc.c2 - rc.c1 + 1);
    if (area <= 2.0 * sh.cells.size() + 64) {
        for (int r = rc.r1; r <= rc.r2; r++)
            for (int c = rc.c1; c <= rc.c2; c++)
                if (sh.cells.count(ckey(r, c))) fn(ckey(r, c));
    } else {
        std::vector<uint64_t> ks;
        for (auto &kv : sh.cells)
            if (rc.has(krow(kv.first), kcol(kv.first))) ks.push_back(kv.first);
        std::sort(ks.begin(), ks.end());
        for (auto k : ks) fn(k);
    }
}

// Selection clamped to the used range (plus the active cell), so whole-column selections stay cheap.
// ponytail: whole-column formatting only touches existing rows; per-column styles would lift that
static Rect clampedSel() {
    Sheet &sh = sheet();
    Rect r = view().sel;
    r.r2 = std::min(r.r2, std::max({sh.maxR, view().r, r.r1}));
    r.c2 = std::min(r.c2, std::max({sh.maxC, view().c, r.c1}));
    return r;
}

// ======================= files =======================
void updateTitle() {
    std::wstring name = app.path.empty() ? L"Book1" : app.path.substr(app.path.find_last_of(L"\\/") + 1);
    SetWindowTextW(app.frame, ((app.dirty ? L"*" : L"") + name + L" - Kalkylark").c_str());
}

static void resetDoc() {
    app.views.assign(app.wb.sheets.size(), View{});
    for (size_t i = 0; i < app.wb.sheets.size(); i++) {
        auto &s = app.wb.sheets[i];
        app.views[i].top = s.freezeR;
        app.views[i].left = s.freezeC;
        app.views[i].r = s.freezeR; app.views[i].c = s.freezeC;
        app.views[i].sel = {s.freezeR, s.freezeC, s.freezeR, s.freezeC};
    }
    app.cur = 0;
    app.undo.clear();
    app.redo.clear();
    app.clip.valid = false;
    app.dirty = false;
    updateTitle();
    gridUpdateScroll();
    refresh();
}

void newWorkbook() {
    app.wb = Workbook();
    app.wb.sheets.resize(1);
    app.wb.sheets[0].name = "Sheet1";
    app.path.clear();
    app.isCsv = false;
    resetDoc();
}

static std::wstring extOf(const std::wstring &p) {
    size_t d = p.rfind(L'.');
    std::wstring e = d == std::wstring::npos ? L"" : p.substr(d);
    for (auto &ch : e) ch = (wchar_t)towlower(ch);
    return e;
}

bool openFile(const std::wstring &path) {
    Workbook w;
    std::string err;
    std::wstring e = extOf(path);
    bool csv = e == L".csv" || e == L".txt" || e == L".tsv";
    char delim = ',';
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok = csv ? loadCsv(path, w, err, &delim) : loadXlsx(path, w, err);
    SetCursor(old);
    if (!ok) {
        box((L"Kalkylark can't open \"" + path.substr(path.find_last_of(L"\\/") + 1) + L"\".\n\n" + wide(err)).c_str(), MB_ICONERROR);
        return false;
    }
    app.wb = std::move(w);
    app.wb.recalc();
    app.path = path;
    app.isCsv = csv;
    app.delim = delim;
    resetDoc();
    showLostFeatures();
    return true;
}

void showLostFeatures() {
    if (app.wb.lostFeatures.empty()) return;
    std::string list;
    for (auto &f : app.wb.lostFeatures) list += "\n  \xE2\x80\xA2 " + f;
    box((L"This workbook contains features Kalkylark can't show or keep yet:" + wide(list) +
         L"\n\nYour data and formulas are intact, but saving will drop these features. Use Save As to keep the original file unchanged.").c_str(),
        MB_ICONINFORMATION);
}

static char listSeparator() {
    wchar_t b[8];
    return GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SLIST, b, 8) && (b[0] == L';' || b[0] == L'\t') ? (char)b[0] : ',';
}

bool saveFile() {
    if (app.path.empty()) return saveAs();
    if (app.editing && !gridCommitEdit(0, 0)) return false;
    std::string err;
    bool ok;
    if (app.isCsv) {
        if (app.wb.sheets.size() > 1 &&
            box(L"A CSV file can only hold one sheet. Only the active sheet will be saved.\n\nTo keep every sheet, save as an Excel Workbook (.xlsx).",
                MB_OKCANCEL | MB_ICONWARNING) != IDOK)
            return false;
        ok = saveCsv(app.path, app.wb, app.cur, app.delim, err);
    } else {
        ok = saveXlsx(app.path, app.wb, err);
    }
    if (!ok) { box(wide("Could not save the file.\n\n" + err).c_str(), MB_ICONERROR); return false; }
    app.dirty = false;
    app.wb.lostFeatures.clear();
    updateTitle();
    return true;
}

bool saveAs() {
    wchar_t file[MAX_PATH] = L"";
    std::wstring base = app.path.empty() ? L"Book1" : app.path.substr(app.path.find_last_of(L"\\/") + 1);
    base = base.substr(0, base.rfind(L'.'));
    wcsncpy(file, base.c_str(), MAX_PATH - 1);
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"Excel Workbook (*.xlsx)\0*.xlsx\0CSV UTF-8 (*.csv)\0*.csv\0";
    of.nFilterIndex = app.isCsv ? 2 : 1;
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrDefExt = L"xlsx";
    of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&of)) return false;
    std::wstring p = file, e = extOf(p);
    if (of.nFilterIndex == 2 && e != L".csv") p += L".csv", e = L".csv";
    bool csv = e == L".csv" || e == L".txt";
    if (csv && !app.isCsv) app.delim = listSeparator();
    std::wstring oldPath = app.path;
    bool oldCsv = app.isCsv;
    app.path = p;
    app.isCsv = csv;
    if (!saveFile()) { app.path = oldPath; app.isCsv = oldCsv; updateTitle(); return false; }
    return true;
}

bool confirmClose() {
    if (app.editing) gridCommitEdit(0, 0);
    if (!app.dirty) return true;
    std::wstring name = app.path.empty() ? L"Book1" : app.path.substr(app.path.find_last_of(L"\\/") + 1);
    int r = box((L"Do you want to save the changes you made to " + name + L"?").c_str(), MB_YESNOCANCEL | MB_ICONWARNING);
    if (r == IDCANCEL) return false;
    if (r == IDYES) return saveFile();
    return true;
}

// ======================= undo =======================
static Sheet layoutOf(const Sheet &sh) {
    Sheet l;
    l.name = sh.name;
    l.colW = sh.colW; l.rowH = sh.rowH;
    l.defColW = sh.defColW; l.defRowH = sh.defRowH;
    l.merges = sh.merges;
    l.freezeR = sh.freezeR; l.freezeC = sh.freezeC;
    return l;
}

static UndoRec capture(int kind, const std::vector<Rect> &rects) {
    UndoRec u;
    u.kind = kind;
    u.sheet = u.active = app.cur;
    u.view = view();
    if (kind == 2) { u.all = app.wb.sheets; return u; }
    Sheet &sh = sheet();
    if (kind == 1) u.layout = layoutOf(sh);
    u.rects = rects;
    std::set<uint64_t> seen;
    for (auto &rc : rects)
        keysIn(sh, rc, [&](uint64_t k) { if (seen.insert(k).second) u.cells.push_back({k, sh.cells.at(k)}); });
    return u;
}

static void restore(UndoRec &u) {
    if (u.kind == 2) {
        app.wb.sheets = u.all;
        app.views.resize(app.wb.sheets.size());
        app.cur = std::min(u.active, (int)app.wb.sheets.size() - 1);
        app.wb.invalidate();
    } else {
        app.cur = u.sheet;
        Sheet &sh = sheet();
        for (auto &rc : u.rects) {
            std::vector<uint64_t> ks;
            keysIn(sh, rc, [&](uint64_t k) { ks.push_back(k); });
            for (auto k : ks) sh.cells.erase(k);
        }
        for (auto &kv : u.cells) sh.cells[kv.first] = kv.second;
        if (u.kind == 1) {
            auto cells = std::move(sh.cells);
            sh = u.layout;
            sh.cells = std::move(cells);
        }
    }
    for (auto &s : app.wb.sheets) s.usedRange();
    view() = u.view;
}

void beginUndo(int kind, const std::vector<Rect> &rects) {
    app.undo.push_back(capture(kind, rects));
    if (app.undo.size() > 100) app.undo.erase(app.undo.begin());
    app.redo.clear();
}

static void undoRedo(std::vector<UndoRec> &from, std::vector<UndoRec> &to) {
    if (app.editing) gridCancelEdit();
    if (from.empty()) return;
    UndoRec u = std::move(from.back());
    from.pop_back();
    app.cur = std::min(u.sheet, (int)app.wb.sheets.size() - 1);
    UndoRec inv = capture(u.kind, u.rects);
    inv.sheet = u.sheet;
    restore(u);
    inv.view = u.view;
    to.push_back(std::move(inv));
    gridUpdateScroll();
    changed();
}
void doUndo() { undoRedo(app.undo, app.redo); }
void doRedo() { undoRedo(app.redo, app.undo); }

void changed() {
    app.wb.recalc();
    app.dirty = true;
    updateTitle();
    refresh();
}

void refresh() {
    InvalidateRect(app.grid, nullptr, FALSE);
    frameRefresh();
}

// ======================= cell edits =======================
static void topLeftOfMerge(int &r, int &c) {
    if (const Rect *m = sheet().mergeAt(r, c)) { r = m->r1; c = m->c1; }
}

void setInput(int r, int c, const std::string &text) {
    topLeftOfMerge(r, c);
    beginUndo(0, {{r, c, r, c}});
    setCellInput(app.wb, app.cur, r, c, text);
    changed();
}

void setInputRange(const Rect &rc, const std::string &text) {
    beginUndo(0, {rc});
    int ar = view().r, ac = view().c;
    for (int r = rc.r1; r <= rc.r2; r++)
        for (int c = rc.c1; c <= rc.c2; c++) {
            std::string t = text;
            if (t.size() > 1 && t[0] == '=') t = "=" + shiftFormula(t.substr(1), r - ar, c - ac);
            setCellInput(app.wb, app.cur, r, c, t);
        }
    changed();
}

void applyStyle(const std::function<void(Style &)> &fn) {
    Rect rc = clampedSel();
    beginUndo(0, {rc});
    Sheet &sh = sheet();
    std::map<int, int> memo;
    auto restyle = [&](Cell &cl) {
        auto it = memo.find(cl.style);
        if (it != memo.end()) { cl.style = it->second; return; }
        Style s = app.wb.styles[cl.style];
        fn(s);
        int id = app.wb.styleId(s);
        memo[cl.style] = id;
        cl.style = id;
    };
    for (int r = rc.r1; r <= rc.r2; r++)
        for (int c = rc.c1; c <= rc.c2; c++) {
            Cell &cl = sh.at(r, c);
            restyle(cl);
            if (cl.style == 0 && cl.v.t == VT::Empty && cl.f.empty()) sh.cells.erase(ckey(r, c));
        }
    changed();
}

void applyStyleAt(const std::function<void(Style &, int, int)> &fn) {
    Rect rc = clampedSel();
    beginUndo(0, {rc});
    Sheet &sh = sheet();
    for (int r = rc.r1; r <= rc.r2; r++)
        for (int c = rc.c1; c <= rc.c2; c++) {
            Cell &cl = sh.at(r, c);
            Style s = app.wb.styles[cl.style];
            fn(s, r, c);
            cl.style = app.wb.styleId(s);
            if (cl.style == 0 && cl.v.t == VT::Empty && cl.f.empty()) sh.cells.erase(ckey(r, c));
        }
    changed();
}

void clearSelection(int what) {
    Rect rc = view().sel;
    beginUndo(what == 0 ? 0 : 1, {rc});
    Sheet &sh = sheet();
    std::vector<uint64_t> ks;
    keysIn(sh, rc, [&](uint64_t k) { ks.push_back(k); });
    for (auto k : ks) {
        Cell &cl = sh.cells[k];
        if (what == 2 || (what == 0 && cl.style == 0) || (what == 1 && cl.v.t == VT::Empty && cl.f.empty())) { sh.cells.erase(k); continue; }
        if (what == 0) { cl.v = {}; cl.f.clear(); cl.ast.reset(); }
        else cl.style = 0;
    }
    if (what != 0)
        sh.merges.erase(std::remove_if(sh.merges.begin(), sh.merges.end(), [&](const Rect &m) {
            return m.r1 >= rc.r1 && m.r2 <= rc.r2 && m.c1 >= rc.c1 && m.c2 <= rc.c2;
        }), sh.merges.end());
    changed();
}

// ======================= clipboard =======================
static std::string tsvField(const std::string &s) {
    if (s.find_first_of("\t\r\n\"") == std::string::npos) return s;
    std::string q = "\"";
    for (char ch : s) { if (ch == '"') q += '"'; q += ch; }
    return q + "\"";
}

void copySelection(bool cut) {
    Sheet &sh = sheet();
    Rect rc = view().sel;
    if (double(rc.r2 - rc.r1 + 1) * (rc.c2 - rc.c1 + 1) > 5e6) rc = clampedSel();
    app.clip = Clip{};
    app.clip.valid = true;
    app.clip.cut = cut;
    app.clip.sheet = app.cur;
    app.clip.src = rc;
    keysIn(sh, rc, [&](uint64_t k) {
        app.clip.cells.push_back({ckey(krow(k) - rc.r1, kcol(k) - rc.c1), sh.cells.at(k)});
    });
    std::string text;
    Rect tr = rc;
    tr.r2 = std::min(tr.r2, std::max(sh.maxR, tr.r1));
    tr.c2 = std::min(tr.c2, std::max(sh.maxC, tr.c1));
    for (int r = tr.r1; r <= tr.r2; r++) {
        if (sh.rh(r) <= 0 && tr.r2 > tr.r1) continue;   // hidden rows are skipped, like Excel
        for (int c = tr.c1; c <= tr.c2; c++) {
            if (c > tr.c1) text += '\t';
            text += tsvField(displayText(r, c, 255));
        }
        text += "\r\n";
    }
    std::wstring w = wide(text);
    if (OpenClipboard(app.frame)) {
        EmptyClipboard();
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        if (g) {
            memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(g);
            if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
        }
        CloseClipboard();
    }
    app.clip.seq = GetClipboardSequenceNumber();
    refresh();
}

static std::vector<std::vector<std::string>> parseTsv(const std::string &s) {
    std::vector<std::vector<std::string>> rows(1);
    std::string f;
    bool q = false, started = false;
    for (size_t i = 0; i < s.size(); i++) {
        char ch = s[i];
        if (q) {
            if (ch == '"') { if (i + 1 < s.size() && s[i + 1] == '"') { f += '"'; i++; } else q = false; }
            else f += ch;
            continue;
        }
        if (ch == '"' && f.empty() && !started) { q = true; started = true; continue; }
        if (ch == '\t') { rows.back().push_back(f); f.clear(); started = false; continue; }
        if (ch == '\r' || ch == '\n') {
            if (ch == '\r' && i + 1 < s.size() && s[i + 1] == '\n') i++;
            rows.back().push_back(f); f.clear(); started = false;
            rows.emplace_back();
            continue;
        }
        f += ch;
        started = true;
    }
    if (!f.empty() || !rows.back().empty()) rows.back().push_back(f);
    while (!rows.empty() && rows.back().empty()) rows.pop_back();
    return rows;
}

void pasteClipboard(int mode) {
    Sheet &sh = sheet();
    View &v = view();
    if (app.clip.valid && GetClipboardSequenceNumber() == app.clip.seq && app.clip.sheet < (int)app.wb.sheets.size()) {
        Clip &cp = app.clip;
        int h = cp.src.r2 - cp.src.r1 + 1, w = cp.src.c2 - cp.src.c1 + 1;
        int selH = v.sel.r2 - v.sel.r1 + 1, selW = v.sel.c2 - v.sel.c1 + 1;
        int tilesR = (selH % h == 0 && !cp.cut) ? selH / h : 1, tilesC = (selW % w == 0 && !cp.cut) ? selW / w : 1;
        Rect dst{v.sel.r1, v.sel.c1, v.sel.r1 + h * tilesR - 1, v.sel.c1 + w * tilesC - 1};
        if (dst.r2 >= MAXROWS || dst.c2 >= MAXCOLS) { box(L"The paste area extends past the edge of the sheet.", MB_ICONWARNING); return; }
        if (cp.cut) beginUndo(2);
        else beginUndo(0, {dst});
        if (cp.cut) {   // move: clear the source first
            Sheet &src = app.wb.sheets[cp.sheet];
            std::vector<uint64_t> ks;
            keysIn(src, cp.src, [&](uint64_t k) { ks.push_back(k); });
            for (auto k : ks) src.cells.erase(k);
        }
        if (mode == 0) {
            std::vector<uint64_t> ks;
            keysIn(sh, dst, [&](uint64_t k) { ks.push_back(k); });
            for (auto k : ks) sh.cells.erase(k);
        }
        for (int tr = 0; tr < tilesR; tr++)
            for (int tc = 0; tc < tilesC; tc++)
                for (auto &kv : cp.cells) {
                    int r = dst.r1 + tr * h + krow(kv.first), c = dst.c1 + tc * w + kcol(kv.first);
                    const Cell &s = kv.second;
                    Cell &d = sh.at(r, c);
                    if (mode == 0) {
                        d = s;
                        d.ast.reset();
                        if (!s.f.empty() && !cp.cut) d.f = shiftFormula(s.f, r - (cp.src.r1 + krow(kv.first)), c - (cp.src.c1 + kcol(kv.first)));
                        if (!d.f.empty()) d.calc = 2;
                    } else if (mode == 1) {
                        d.v = s.v; d.f.clear(); d.ast.reset();
                    } else {
                        d.style = s.style;
                    }
                }
        if (cp.cut) cp.valid = false;
        v.sel = dst;
        v.r = dst.r1; v.c = dst.c1;
        changed();
        return;
    }
    if (!OpenClipboard(app.frame)) return;
    std::wstring text;
    if (HANDLE g = GetClipboardData(CF_UNICODETEXT)) {
        if (auto *p = (const wchar_t *)GlobalLock(g)) text = p;
        GlobalUnlock(g);
    }
    CloseClipboard();
    if (text.empty()) return;
    auto rows = parseTsv(utf8(text));
    if (rows.empty()) return;
    size_t w = 0;
    for (auto &r : rows) w = std::max(w, r.size());
    Rect dst{v.r, v.c, v.r + (int)rows.size() - 1, v.c + (int)w - 1};
    if (dst.r2 >= MAXROWS || dst.c2 >= MAXCOLS) { box(L"The paste area extends past the edge of the sheet.", MB_ICONWARNING); return; }
    beginUndo(0, {dst});
    for (size_t i = 0; i < rows.size(); i++)
        for (size_t k = 0; k < w; k++) {
            std::string f = k < rows[i].size() ? rows[i][k] : "";
            if (mode == 2) continue;
            setCellInput(app.wb, app.cur, dst.r1 + (int)i, dst.c1 + (int)k, f);
        }
    v.sel = dst;
    changed();
}

// ======================= fill =======================
static const std::vector<std::vector<std::string>> &lists() {
    static const std::vector<std::vector<std::string>> l = {
        {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"},
        {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"},
        {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"},
        {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"},
        {"Q1", "Q2", "Q3", "Q4"}};
    return l;
}
static bool inList(const std::string &s, int &list, int &idx) {
    for (size_t i = 0; i < lists().size(); i++)
        for (size_t k = 0; k < lists()[i].size(); k++)
            if (_stricmp(lists()[i][k].c_str(), s.c_str()) == 0) { list = (int)i; idx = (int)k; return true; }
    return false;
}
static bool splitTrailingNumber(const std::string &s, std::string &prefix, long long &n, int &width) {
    size_t e = s.size(), b = e;
    while (b > 0 && isdigit((unsigned char)s[b - 1])) b--;
    if (b == e || b == 0 || e - b > 15) return false;
    prefix = s.substr(0, b);
    n = atoll(s.c_str() + b);
    width = (int)(e - b);
    return true;
}

// Excel-style autofill along one dimension: series for numbers/dates/lists/"Item 1", shifted formulas, else copies.
void autoFill(const Rect &src, const Rect &dst) {
    Sheet &sh = sheet();
    bool vertical = dst.r1 != src.r1 || dst.r2 != src.r2;
    beginUndo(0, {dst});
    int n = vertical ? src.r2 - src.r1 + 1 : src.c2 - src.c1 + 1;
    int lines = vertical ? src.c2 - src.c1 + 1 : src.r2 - src.r1 + 1;
    int from = vertical ? dst.r1 - src.r1 : dst.c1 - src.c1;
    int to = vertical ? dst.r2 - src.r1 : dst.c2 - src.c1;
    for (int line = 0; line < lines; line++) {
        auto pos = [&](int t, int &r, int &c) {
            r = vertical ? src.r1 + t : src.r1 + line;
            c = vertical ? src.c1 + line : src.c1 + t;
        };
        std::vector<Cell> cells(n);
        for (int t = 0; t < n; t++) {
            int r, c;
            pos(t, r, c);
            if (const Cell *cl = sh.get(r, c)) cells[t] = *cl;
        }
        // series detection
        bool allNum = true;
        for (auto &cl : cells) allNum = allNum && cl.f.empty() && cl.v.t == VT::Num;
        double slope = 0, icpt = 0;
        bool series = false;
        if (allNum && n >= 2) {
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (int t = 0; t < n; t++) { sx += t; sy += cells[t].v.n; sxx += t * t; sxy += t * cells[t].v.n; }
            slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
            icpt = (sy - slope * sx) / n;
            series = true;
        } else if (allNum && n == 1 && isDateFormat(app.wb.styles[cells[0].style].fmt)) {
            slope = 1; icpt = cells[0].v.n; series = true;
        }
        int list = -1, listIdx = 0, listStep = 1;
        std::string prefix;
        long long base = 0, numStep = 1;
        int width = 0;
        bool textNum = false;
        if (!series && n >= 1 && cells[0].f.empty() && cells[0].v.t == VT::Str) {
            int l2, i2;
            if (inList(cells[0].v.s, list, listIdx)) {
                if (n >= 2 && cells[1].v.t == VT::Str && inList(cells[1].v.s, l2, i2) && l2 == list) listStep = i2 - listIdx;
            } else if (splitTrailingNumber(cells[0].v.s, prefix, base, width)) {
                textNum = true;
                std::string p2; long long b2; int w2;
                if (n >= 2 && cells[1].v.t == VT::Str && splitTrailingNumber(cells[1].v.s, p2, b2, w2) && p2 == prefix) numStep = b2 - base;
            }
        }
        for (int t = from; t <= to; t++) {
            if (t >= 0 && t < n) continue;
            int r, c;
            pos(t, r, c);
            int k = ((t % n) + n) % n;
            Cell out = cells[k];
            out.ast.reset();
            if (!out.f.empty()) {
                int sr, sc;
                pos(k, sr, sc);
                out.f = shiftFormula(out.f, r - sr, c - sc);
                out.calc = 2;
            } else if (series) {
                out.v = Value::num(icpt + slope * t);
            } else if (list >= 0) {
                auto &L = lists()[list];
                int m = (int)L.size(), idx = (int)((((long long)listIdx + (long long)listStep * t) % m + m) % m);
                std::string s = L[idx];
                const std::string &orig = cells[0].v.s;
                if (!orig.empty() && isupper((unsigned char)orig[0]) && orig.size() > 1 && isupper((unsigned char)orig[1]))
                    for (auto &ch : s) ch = (char)toupper((unsigned char)ch);
                out.v = Value::str(s);
            } else if (textNum) {
                long long v2 = base + numStep * t;
                std::string num = std::to_string(std::llabs(v2));
                while ((int)num.size() < width) num = "0" + num;
                out.v = Value::str(prefix + (v2 < 0 ? "-" : "") + num);
            }
            if (out.v.t == VT::Empty && out.f.empty() && out.style == 0) sh.cells.erase(ckey(r, c));
            else sh.at(r, c) = out;
        }
    }
    View &v = view();
    v.sel = {std::min(src.r1, dst.r1), std::min(src.c1, dst.c1), std::max(src.r2, dst.r2), std::max(src.c2, dst.c2)};
    changed();
}

void fillSelection(bool down) {
    View &v = view();
    Rect s = v.sel;
    if (down) {
        if (s.r1 == s.r2) { if (s.r1 == 0) return; s.r1--; }
        Rect src{s.r1, s.c1, s.r1, s.c2};
        Rect dst = s;
        // plain copy (no series), like Excel's Ctrl+D
        beginUndo(0, {dst});
        for (int c = s.c1; c <= s.c2; c++) {
            const Cell *top = sheet().get(s.r1, c);
            Cell base = top ? *top : Cell{};
            for (int r = s.r1 + 1; r <= s.r2; r++) {
                Cell o = base;
                o.ast.reset();
                if (!o.f.empty()) { o.f = shiftFormula(base.f, r - s.r1, 0); o.calc = 2; }
                if (o.v.t == VT::Empty && o.f.empty() && o.style == 0) sheet().cells.erase(ckey(r, c));
                else sheet().at(r, c) = o;
            }
        }
        (void)src;
    } else {
        if (s.c1 == s.c2) { if (s.c1 == 0) return; s.c1--; }
        beginUndo(0, {s});
        for (int r = s.r1; r <= s.r2; r++) {
            const Cell *left = sheet().get(r, s.c1);
            Cell base = left ? *left : Cell{};
            for (int c = s.c1 + 1; c <= s.c2; c++) {
                Cell o = base;
                o.ast.reset();
                if (!o.f.empty()) { o.f = shiftFormula(base.f, 0, c - s.c1); o.calc = 2; }
                if (o.v.t == VT::Empty && o.f.empty() && o.style == 0) sheet().cells.erase(ckey(r, c));
                else sheet().at(r, c) = o;
            }
        }
    }
    changed();
}

// ======================= structure =======================
void insertDelete(bool rows, bool insert) {
    View &v = view();
    int at = rows ? v.sel.r1 : v.sel.c1;
    int n = rows ? v.sel.r2 - v.sel.r1 + 1 : v.sel.c2 - v.sel.c1 + 1;
    if ((rows && v.sel.c1 == 0 && v.sel.c2 == MAXCOLS - 1 && !insert && n == MAXROWS) || n <= 0) return;
    if (insert) {
        Sheet &sh = sheet();
        int lim = rows ? MAXROWS : MAXCOLS;
        for (auto &kv : sh.cells)
            if ((rows ? krow(kv.first) : kcol(kv.first)) + n >= lim) {
                box(L"Kalkylark can't insert here: cells with data would be pushed off the end of the sheet.", MB_ICONWARNING);
                return;
            }
    }
    beginUndo(2);
    std::string name = sheet().name;
    int delta = insert ? n : -n;
    for (auto &s : app.wb.sheets)
        for (auto &kv : s.cells)
            if (!kv.second.f.empty()) kv.second.f = adjustFormula(kv.second.f, s.name, name, rows, at, delta);
    Sheet &sh = sheet();
    std::unordered_map<uint64_t, Cell> moved;
    moved.reserve(sh.cells.size());
    for (auto &kv : sh.cells) {
        int r = krow(kv.first), c = kcol(kv.first);
        int &p = rows ? r : c;
        if (insert) { if (p >= at) p += n; }
        else {
            if (p >= at && p < at + n) continue;
            if (p >= at + n) p -= n;
        }
        moved[ckey(r, c)] = std::move(kv.second);
    }
    sh.cells = std::move(moved);
    auto shiftMap = [&](std::map<int, double> &m) {
        std::map<int, double> o;
        for (auto &kv : m) {
            int p = kv.first;
            if (insert) { if (p >= at) p += n; }
            else { if (p >= at && p < at + n) continue; if (p >= at + n) p -= n; }
            o[p] = kv.second;
        }
        m = std::move(o);
    };
    shiftMap(rows ? sh.rowH : sh.colW);
    std::vector<Rect> merges;
    for (Rect m : sh.merges) {
        int &a = rows ? m.r1 : m.c1, &b = rows ? m.r2 : m.c2;
        if (insert) { if (a >= at) a += n; if (b >= at) b += n; }
        else {
            if (a >= at && b < at + n) continue;
            if (a >= at + n) a -= n; else if (a >= at) a = at;
            if (b >= at + n) b -= n; else if (b >= at) b = at - 1;
        }
        if (m.r1 != m.r2 || m.c1 != m.c2) merges.push_back(m);
    }
    sh.merges = merges;
    sh.usedRange();
    app.wb.invalidate();
    changed();
}

static bool cellEmpty(const Sheet &sh, int r, int c) {
    const Cell *cl = sh.get(r, c);
    return !cl || (cl->v.t == VT::Empty && cl->f.empty());
}

// Contiguous non-empty block around (r, c), like Excel's current region.
static Rect currentRegion(int r, int c) {
    Sheet &sh = sheet();
    Rect rc{r, c, r, c};
    for (bool grew = true; grew;) {
        grew = false;
        auto rowHas = [&](int rr, int c1, int c2) { for (int k = std::max(c1, 0); k <= std::min(c2, MAXCOLS - 1); k++) if (!cellEmpty(sh, rr, k)) return true; return false; };
        auto colHas = [&](int cc, int r1, int r2) { for (int k = std::max(r1, 0); k <= std::min(r2, MAXROWS - 1); k++) if (!cellEmpty(sh, k, cc)) return true; return false; };
        if (rc.r1 > 0 && rowHas(rc.r1 - 1, rc.c1 - 1, rc.c2 + 1)) { rc.r1--; grew = true; }
        if (rc.r2 < sh.maxR && rowHas(rc.r2 + 1, rc.c1 - 1, rc.c2 + 1)) { rc.r2++; grew = true; }
        if (rc.c1 > 0 && colHas(rc.c1 - 1, rc.r1 - 1, rc.r2 + 1)) { rc.c1--; grew = true; }
        if (rc.c2 < sh.maxC && colHas(rc.c2 + 1, rc.r1 - 1, rc.r2 + 1)) { rc.c2++; grew = true; }
    }
    return rc;
}

static int cmpForSort(const Value &a, const Value &b) {
    bool ea = a.t == VT::Empty, eb = b.t == VT::Empty;
    if (ea || eb) return ea == eb ? 0 : ea ? 1 : -1;   // blanks always last
    auto rank = [](const Value &v) { return v.t == VT::Num ? 0 : v.t == VT::Str ? 1 : v.t == VT::Bool ? 2 : 3; };
    if (rank(a) != rank(b)) return rank(a) < rank(b) ? -1 : 1;
    if (a.t == VT::Str) { int r = _stricmp(a.s.c_str(), b.s.c_str()); return r < 0 ? -1 : r > 0; }
    if (a.t == VT::Err) return 0;
    return a.n < b.n ? -1 : a.n > b.n;
}

void sortSelection(bool asc) {
    View &v = view();
    Rect rc = v.sel;
    bool header = false;
    if (rc.r1 == rc.r2 && rc.c1 == rc.c2) {
        rc = currentRegion(v.r, v.c);
        if (rc.r2 > rc.r1) {   // header row: all text while the data below the sort key isn't
            bool allText = true;
            for (int c = rc.c1; c <= rc.c2; c++) {
                const Cell *cl = sheet().get(rc.r1, c);
                allText = allText && cl && cl->v.t == VT::Str;
            }
            const Cell *below = sheet().get(rc.r1 + 1, v.c);
            header = allText && below && below->v.t != VT::Str;
        }
    } else rc = clampedSel();
    if (header) rc.r1++;
    if (rc.r2 <= rc.r1) return;
    Sheet &sh = sheet();
    for (auto &m : sh.merges)
        if (!(m.r2 < rc.r1 || m.r1 > rc.r2 || m.c2 < rc.c1 || m.c1 > rc.c2)) {
            box(L"To sort, all merged cells in the range need to be unmerged.", MB_ICONWARNING);
            return;
        }
    beginUndo(0, {rc});
    int key = std::clamp(v.c, rc.c1, rc.c2);
    std::vector<int> order;
    for (int r = rc.r1; r <= rc.r2; r++) order.push_back(r);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        Value va = sh.get(a, key) ? sh.get(a, key)->v : Value(), vb = sh.get(b, key) ? sh.get(b, key)->v : Value();
        int c = cmpForSort(va, vb);
        if (va.t == VT::Empty || vb.t == VT::Empty) return c < 0;
        return asc ? c < 0 : c > 0;
    });
    std::vector<std::vector<std::optional<Cell>>> rowsData;
    for (int r : order) {
        std::vector<std::optional<Cell>> row;
        for (int c = rc.c1; c <= rc.c2; c++) {
            const Cell *cl = sh.get(r, c);
            if (cl) { Cell x = *cl; if (!x.f.empty()) { x.ast.reset(); x.calc = 2; } row.push_back(x); }
            else row.push_back(std::nullopt);
        }
        rowsData.push_back(std::move(row));
    }
    for (size_t i = 0; i < rowsData.size(); i++) {
        int r = rc.r1 + (int)i, from = order[i];
        for (int c = rc.c1; c <= rc.c2; c++) {
            auto &x = rowsData[i][c - rc.c1];
            if (!x) { sh.cells.erase(ckey(r, c)); continue; }
            if (!x->f.empty()) x->f = shiftFormula(x->f, r - from, 0);
            sh.at(r, c) = *x;
        }
    }
    v.sel = header ? Rect{rc.r1 - 1, rc.c1, rc.r2, rc.c2} : rc;
    changed();
}

void toggleMerge() {
    View &v = view();
    Sheet &sh = sheet();
    Rect s = v.sel;
    bool any = false;
    for (auto &m : sh.merges) any = any || !(m.r2 < s.r1 || m.r1 > s.r2 || m.c2 < s.c1 || m.c1 > s.c2);
    if (!any && s.r1 == s.r2 && s.c1 == s.c2) return;
    if (!any) {
        int filled = 0;
        keysIn(sh, s, [&](uint64_t k) { const Cell &c = sh.cells.at(k); if (c.v.t != VT::Empty || !c.f.empty()) filled++; });
        if (filled > 1 && box(L"Merging cells only keeps the upper-left value and discards other values.", MB_OKCANCEL | MB_ICONWARNING) != IDOK) return;
    }
    beginUndo(1, {s});
    if (any) {
        sh.merges.erase(std::remove_if(sh.merges.begin(), sh.merges.end(), [&](const Rect &m) {
            return !(m.r2 < s.r1 || m.r1 > s.r2 || m.c2 < s.c1 || m.c1 > s.c2);
        }), sh.merges.end());
    } else {
        std::vector<uint64_t> ks;
        keysIn(sh, s, [&](uint64_t k) { if (k != ckey(s.r1, s.c1)) ks.push_back(k); });
        for (auto k : ks) { Cell &c = sh.cells[k]; c.v = {}; c.f.clear(); }
        sh.merges.push_back(s);
        Cell &tl = sh.at(s.r1, s.c1);
        Style st = app.wb.styles[tl.style];
        st.halign = H_CENTER;
        tl.style = app.wb.styleId(st);
        v.r = s.r1; v.c = s.c1;
    }
    changed();
}

// Freezes the rows above and the columns left of the active cell (top row when at A1).
// ponytail: frozen panes always start at row 1 / column A; Excel can freeze a scrolled view
void toggleFreeze() {
    Sheet &sh = sheet();
    View &v = view();
    beginUndo(1);
    if (sh.freezeR || sh.freezeC) sh.freezeR = sh.freezeC = 0;
    else {
        sh.freezeR = v.r;
        sh.freezeC = v.c;
        if (!v.r && !v.c) sh.freezeR = 1;
    }
    v.top = sh.freezeR;
    v.left = sh.freezeC;
    gridUpdateScroll();
    changed();
}

void autoSum() {
    View &v = view();
    Sheet &sh = sheet();
    auto isNum = [&](int r, int c) { const Cell *cl = sh.get(r, c); return cl && cl->v.t == VT::Num; };
    if (v.sel.r1 == v.sel.r2 && v.sel.c1 == v.sel.c2) {
        int r = v.r, c = v.c;
        std::string f = "=SUM()";
        int k = r - 1;
        while (k >= 0 && cellEmpty(sh, k, c) && k > r - 2) k--;
        if (k >= 0 && isNum(k, c)) {
            int e = k;
            while (k - 1 >= 0 && isNum(k - 1, c)) k--;
            f = "=SUM(" + cellName(k, c) + ":" + cellName(e, c) + ")";
        } else if (c > 0 && isNum(r, c - 1)) {
            int e = c - 1, b = e;
            while (b - 1 >= 0 && isNum(r, b - 1)) b--;
            f = "=SUM(" + cellName(r, b) + ":" + cellName(r, e) + ")";
        }
        gridStartEdit(wide(f), false);
        return;
    }
    Rect s = clampedSel();
    if (s.r2 + 1 >= MAXROWS) return;
    beginUndo(0, {{s.r2 + 1, s.c1, s.r2 + 1, s.c2}});
    for (int c = s.c1; c <= s.c2; c++)
        setCellInput(app.wb, app.cur, s.r2 + 1, c, "=SUM(" + cellName(s.r1, c) + ":" + cellName(s.r2, c) + ")");
    changed();
}

void hideSelection(bool rows, bool hide) {
    View &v = view();
    Sheet &sh = sheet();
    beginUndo(1);
    int a = rows ? v.sel.r1 : v.sel.c1, b = rows ? v.sel.r2 : v.sel.c2;
    auto &m = rows ? sh.rowH : sh.colW;
    if (hide) {
        if (b - a > 100000) b = a + 100000;
        for (int i = a; i <= b; i++) m[i] = 0;
    } else {
        for (auto it = m.lower_bound(a); it != m.end() && it->first <= b;) it = it->second <= 0 ? m.erase(it) : std::next(it);
    }
    gridUpdateScroll();
    changed();
}

void setColWidth(double px, bool autofit) {
    Sheet &sh = sheet();
    View &v = view();
    beginUndo(1);
    int c2 = std::min(v.sel.c2, std::max(v.sel.c1 + 1000, sh.maxC));
    for (int c = v.sel.c1; c <= c2; c++) {
        double w = px;
        if (autofit) {
            w = 0;
            for (int r = 0; r <= sh.maxR; r++) {
                const Cell *cl = sh.get(r, c);
                if (!cl || sh.mergeAt(r, c)) continue;
                const Style &st = app.wb.styles[cl->style];
                if (st.wrap) continue;
                w = std::max(w, (double)measureText(st, displayText(r, c, 255)) + 7);
            }
            if (w == 0) w = sh.defColW;
        }
        sh.colW[c] = std::clamp(w, 0.0, 255.0 * 7);
    }
    changed();
}

void setRowHeight(double px, bool autofit) {
    Sheet &sh = sheet();
    View &v = view();
    beginUndo(1);
    int r2 = std::min(v.sel.r2, std::max(v.sel.r1 + 10000, sh.maxR));
    for (int r = v.sel.r1; r <= r2; r++) {
        if (autofit) {
            double h = 0;
            for (int c = 0; c <= sh.maxC; c++) {
                const Cell *cl = sh.get(r, c);
                if (!cl) continue;
                const Style &st = app.wb.styles[cl->style];
                double lineH = st.size * 96 / 72 * 1.33;
                int lines = 1;
                if (st.wrap) {
                    int tw = measureText(st, displayText(r, c, 255));
                    lines = std::max(1, (int)std::ceil(tw / std::max(1.0, sh.cw(c) - 6)));
                }
                h = std::max(h, lineH * lines + 3);
            }
            if (h <= sh.defRowH + 0.5) sh.rowH.erase(r);
            else sh.rowH[r] = std::round(h);
        } else sh.rowH[r] = std::clamp(px, 0.0, 409.0 * 4 / 3);
    }
    changed();
}

// ======================= sheets =======================
void addSheet() {
    if (app.editing) gridCommitEdit(0, 0);
    beginUndo(2);
    int n = (int)app.wb.sheets.size() + 1;
    std::string name;
    do name = "Sheet" + std::to_string(n++); while (app.wb.sheetIndex(name) >= 0);
    Sheet s;
    s.name = name;
    app.wb.sheets.insert(app.wb.sheets.begin() + app.cur + 1, s);
    app.views.insert(app.views.begin() + app.cur + 1, View{});
    app.wb.invalidate();
    app.cur++;
    gridUpdateScroll();
    changed();
}

void deleteSheet(int i) {
    if (app.wb.sheets.size() <= 1) { box(L"A workbook must contain at least one visible worksheet.", MB_ICONWARNING); return; }
    if (!app.wb.sheets[i].cells.empty() &&
        box((L"Delete the sheet \"" + wide(app.wb.sheets[i].name) + L"\"? You can undo this with Ctrl+Z.").c_str(), MB_OKCANCEL | MB_ICONWARNING) != IDOK)
        return;
    if (app.editing) gridCancelEdit();
    beginUndo(2);
    app.wb.sheets.erase(app.wb.sheets.begin() + i);
    app.views.erase(app.views.begin() + i);
    app.cur = std::min(app.cur, (int)app.wb.sheets.size() - 1);
    app.wb.invalidate();
    gridUpdateScroll();
    changed();
}

bool renameSheet(int i, const std::string &name) {
    if (name == app.wb.sheets[i].name) return true;
    const wchar_t *bad = nullptr;
    if (name.empty() || name.size() > 31) bad = L"A sheet name must be 1 to 31 characters long.";
    else if (name.find_first_of("[]:*?/\\") != std::string::npos) bad = L"A sheet name can't contain any of these characters: [ ] : * ? / \\";
    else if (name.front() == '\'' || name.back() == '\'') bad = L"A sheet name can't begin or end with an apostrophe.";
    else {
        int j = app.wb.sheetIndex(name);
        if (j >= 0 && j != i) bad = L"That name is already taken. Try a different one.";
    }
    if (bad) { box(bad, MB_ICONWARNING); return false; }
    beginUndo(2);
    std::string old = app.wb.sheets[i].name;
    for (auto &s : app.wb.sheets)
        for (auto &kv : s.cells)
            if (!kv.second.f.empty()) kv.second.f = renameInFormula(kv.second.f, old, name);
    app.wb.sheets[i].name = name;
    app.wb.invalidate();
    changed();
    return true;
}

void activateSheet(int i) {
    if (i < 0 || i >= (int)app.wb.sheets.size() || i == app.cur) return;
    if (app.editing && !gridCommitEdit(0, 0)) return;
    app.cur = i;
    gridUpdateScroll();
    refresh();
}

// "B7", "A1:D20", "Sheet2!C3" or "'My Sheet'!A:A"
bool goToReference(std::string s) {
    size_t bang = s.rfind('!');
    int target = app.cur;
    if (bang != std::string::npos) {
        std::string sh = s.substr(0, bang);
        if (sh.size() > 1 && sh.front() == '\'' && sh.back() == '\'') sh = sh.substr(1, sh.size() - 2);
        target = app.wb.sheetIndex(sh);
        if (target < 0) return false;
        s = s.substr(bang + 1);
    }
    std::string up;
    for (char ch : s) if (ch != '$' && ch != ' ') up += (char)toupper((unsigned char)ch);
    Rect rg;
    if (!parseRangeName(up, rg)) return false;
    activateSheet(target);
    selectRange(rg, rg.r1, rg.c1);
    return true;
}

void selectRange(const Rect &r, int ar, int ac) {
    View &v = view();
    v.sel = r;
    v.r = ar; v.c = ac;
    gridEnsureVisible(ar, ac);
    refresh();
}

// ======================= text =======================
std::string displayText(int r, int c, int maxChars) {
    const Cell *cl = sheet().get(r, c);
    if (!cl) return "";
    const Style &st = app.wb.styles[cl->style];
    if (cl->v.t == VT::Num && (st.fmt.empty() || st.fmt == "General")) return generalNumber(cl->v.n, maxChars);
    return formatValue(cl->v, st.fmt);
}

std::string editTextFor(int r, int c) {
    topLeftOfMerge(r, c);
    const Cell *cl = sheet().get(r, c);
    if (!cl) return "";
    if (!cl->f.empty()) return "=" + cl->f;
    const Value &v = cl->v;
    const std::string &fmt = app.wb.styles[cl->style].fmt;
    switch (v.t) {
    case VT::Num:
        if (isDateFormat(fmt) && v.n >= 0) {
            bool hasDate = v.n >= 1, hasTime = v.n != floor(v.n);
            if (!hasDate) return formatValue(v, "h:mm:ss");
            return formatValue(v, hasTime ? "yyyy-mm-dd h:mm:ss" : "yyyy-mm-dd");
        }
        if (fmt.find('%') != std::string::npos) return numberToText(v.n * 100) + "%";
        return numberToText(v.n);
    case VT::Bool: return v.n ? "TRUE" : "FALSE";
    case VT::Err: return v.s;
    case VT::Str: {
        Value tmp; std::string hint;
        if ((!v.s.empty() && v.s[0] == '=') || parseInput(v.s, tmp, hint)) return "'" + v.s;
        return v.s;
    }
    default: return "";
    }
}

// ======================= find / replace =======================
static std::string lowerAscii(std::string s) { for (auto &ch : s) ch = (char)tolower((unsigned char)ch); return s; }

static bool cellMatches(int r, int c, const std::string &what, bool matchCase, bool whole, bool inFormulas) {
    const Cell *cl = sheet().get(r, c);
    if (!cl) return false;
    std::string t = inFormulas ? editTextFor(r, c) : displayText(r, c, 255);
    std::string a = matchCase ? t : lowerAscii(t), b = matchCase ? what : lowerAscii(what);
    return whole ? a == b : a.find(b) != std::string::npos;
}

bool findNext(const std::string &what, bool matchCase, bool whole, bool inFormulas, bool backwards) {
    if (what.empty()) return false;
    Sheet &sh = sheet();
    std::vector<uint64_t> ks;
    for (auto &kv : sh.cells) ks.push_back(kv.first);
    std::sort(ks.begin(), ks.end());
    if (ks.empty()) return false;
    uint64_t curK = ckey(view().r, view().c);
    size_t start = std::upper_bound(ks.begin(), ks.end(), curK) - ks.begin();
    for (size_t i = 0; i < ks.size(); i++) {
        size_t idx = backwards ? (start + ks.size() * 2 - 2 - i) % ks.size() : (start + i) % ks.size();
        int r = krow(ks[idx]), c = kcol(ks[idx]);
        if (cellMatches(r, c, what, matchCase, whole, inFormulas)) {
            selectRange({r, c, r, c}, r, c);
            return true;
        }
    }
    return false;
}

static std::string replaceIn(const std::string &s, const std::string &what, const std::string &with, bool matchCase, bool whole) {
    if (whole) return with;
    std::string out, hay = matchCase ? s : lowerAscii(s), nd = matchCase ? what : lowerAscii(what);
    size_t i = 0, p;
    while ((p = hay.find(nd, i)) != std::string::npos) { out += s.substr(i, p - i) + with; i = p + what.size(); }
    return out + s.substr(i);
}

bool replaceOne(const std::string &what, const std::string &with, bool matchCase, bool whole) {
    int r = view().r, c = view().c;
    if (cellMatches(r, c, what, matchCase, whole, true)) setInput(r, c, replaceIn(editTextFor(r, c), what, with, matchCase, whole));
    return findNext(what, matchCase, whole, true);
}

int replaceAll(const std::string &what, const std::string &with, bool matchCase, bool whole) {
    if (what.empty()) return 0;
    Sheet &sh = sheet();
    std::vector<uint64_t> ks;
    for (auto &kv : sh.cells)
        if (cellMatches(krow(kv.first), kcol(kv.first), what, matchCase, whole, true)) ks.push_back(kv.first);
    if (ks.empty()) return 0;
    Rect all{MAXROWS, MAXCOLS, 0, 0};
    for (auto k : ks) {
        all.r1 = std::min(all.r1, krow(k)); all.r2 = std::max(all.r2, krow(k));
        all.c1 = std::min(all.c1, kcol(k)); all.c2 = std::max(all.c2, kcol(k));
    }
    beginUndo(0, {all});
    for (auto k : ks) {
        int r = krow(k), c = kcol(k);
        setCellInput(app.wb, app.cur, r, c, replaceIn(editTextFor(r, c), what, with, matchCase, whole));
    }
    changed();
    return (int)ks.size();
}
