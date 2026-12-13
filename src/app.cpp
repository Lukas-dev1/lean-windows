// app.cpp - document commands: files, undo, slides, shapes, clipboard and text formatting.
#include "app.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <fstream>

App app;
static uint64_t g_version = 1;
static uint64_t g_deckSerial = 1;   // changes whenever another presentation is loaded (clipboard pictures)

int dpiScale(int v) { return MulDiv(v, app.frame ? GetDpiForWindow(app.frame) : GetDpiForSystem(), 96); }

Slide &slide() { return *app.deck.slides[app.cur]; }

// Copy-on-write: undo snapshots share slide objects, so a slide is cloned before its first change.
static Slide &mutSlideAt(int i) {
    auto &p = app.deck.slides[i];
    if (p.use_count() > 1) p = std::make_shared<Slide>(*p);
    p->version = ++g_version;
    setDirty();
    return *p;
}
Slide &mutSlide() { return mutSlideAt(app.cur); }

void setDirty() {
    if (!app.dirty) {
        app.dirty = true;
        frameRefresh();
    }
}

void pushUndo(int kind) {
    if (kind != UNDO_PLAIN && kind == app.lastUndoKind && !app.undo.empty()) return;
    app.undo.push_back({app.deck.slides, app.cur, app.sel});
    if (app.undo.size() > 200) app.undo.erase(app.undo.begin());
    app.redo.clear();
    app.lastUndoKind = kind;
}

static void restore(std::vector<Snapshot> &from, std::vector<Snapshot> &to) {
    canvasCancelDrag();
    app.edit = -1;
    app.hasPending = false;
    if (from.empty()) return;
    to.push_back({app.deck.slides, app.cur, app.sel});
    Snapshot s = from.back();
    from.pop_back();
    app.deck.slides = s.slides;
    app.cur = std::clamp(s.cur, 0, (int)app.deck.slides.size() - 1);
    app.sel = s.sel;
    app.sel.erase(std::remove_if(app.sel.begin(), app.sel.end(), [](int i) { return i >= (int)slide().shapes.size(); }), app.sel.end());
    app.lastUndoKind = 0;
    app.notesUndoPushed = false;
    app.dirty = true;
    refresh();
    thumbsInvalidate(true);
}
void doUndo() { restore(app.undo, app.redo); }
void doRedo() { restore(app.redo, app.undo); }

void refresh(bool thumbsToo) {
    if (app.canvas) InvalidateRect(app.canvas, nullptr, FALSE);
    if (thumbsToo) thumbsInvalidate(false);
    frameRefresh();
}

void selectSlide(int i) {
    exitTextEdit();
    canvasCancelDrag();
    app.cur = std::clamp(i, 0, (int)app.deck.slides.size() - 1);
    app.sel.clear();
    app.notesUndoPushed = false;
    app.lastUndoKind = 0;
    refresh(false);
    thumbsInvalidate(true);
}

void exitTextEdit() {
    if (app.edit < 0) return;
    int e = app.edit;
    app.edit = -1;
    app.hasPending = false;
    app.lastUndoKind = 0;
    // an emptied text box disappears, as in PowerPoint
    if (e < (int)slide().shapes.size()) {
        const Shape &sh = slide().shapes[e];
        if (sh.txBox && sh.text.empty() && sh.fill.kind != Fill::Solid) {
            mutSlide().shapes.erase(mutSlide().shapes.begin() + e);
            app.sel.clear();
        }
    }
    refresh();
}

void enterTextEdit(int i, bool selectAll) {
    if (i < 0 || i >= (int)slide().shapes.size()) return;
    const Shape &sh = slide().shapes[i];
    if (sh.kind != Shape::Sp) return;
    if (app.edit != i) exitTextEdit();
    app.edit = i;
    app.sel = {i};
    TextPos end = sh.hasText ? textEnd(sh.text) : TextPos{};
    app.anchor = selectAll ? TextPos{} : end;
    app.caret = end;
    app.caretX = -1;
    app.hasPending = false;
    app.lastUndoKind = 0;
    canvasEnsureCaret();
    refresh(false);
}

// ---------------- files ----------------
static void resetDocState() {
    g_deckSerial++;
    app.path.clear();
    app.dirty = false;
    app.undo.clear();
    app.redo.clear();
    app.cur = 0;
    app.sel.clear();
    app.edit = -1;
    app.hasPending = false;
    app.lastUndoKind = 0;
    clearImageCache();
}

void newPresentation() {
    resetDocState();
    newDeck(app.deck);
    if (app.notes) SetWindowTextW(app.notes, L"");
    canvasZoom(0);
    refresh();
    thumbsInvalidate(true);
}

bool openFile(const std::wstring &path) {
    Deck d;
    std::string err;
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok = loadPptx(path, d, err);
    SetCursor(old);
    if (!ok) {
        MessageBoxW(app.frame, (L"Bildspel could not open this file.\n\n" + wide(err)).c_str(), L"Bildspel", MB_ICONWARNING);
        return false;
    }
    resetDocState();
    app.deck = std::move(d);
    if (app.deck.slides.empty()) {   // keep at least one slide to edit
        auto &m = *app.deck.masters.at(app.deck.masterOrder[0]);
        if (!m.layouts.empty()) app.deck.slides.push_back(slideFromLayout(app.deck, m.layouts[0]));
    }
    app.path = path;
    SHAddToRecentDocs(SHARD_PATHW, path.c_str());
    canvasZoom(0);
    refresh();
    thumbsInvalidate(true);
    return true;
}

static std::wstring extOf(const std::wstring &p) {
    size_t d = p.find_last_of(L'.'), s = p.find_last_of(L"\\/");
    if (d == std::wstring::npos || (s != std::wstring::npos && d < s)) return L"";
    std::wstring e = p.substr(d + 1);
    for (auto &c : e) c = (wchar_t)towlower(c);
    return e;
}

static bool saveTo(const std::wstring &path) {
    exitTextEdit();
    std::string err;
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok = savePptx(path, app.deck, err);
    SetCursor(old);
    if (!ok) {
        MessageBoxW(app.frame, (L"The presentation was not saved.\n\n" + wide(err)).c_str(), L"Bildspel", MB_ICONWARNING);
        return false;
    }
    app.path = path;
    app.dirty = false;
    SHAddToRecentDocs(SHARD_PATHW, path.c_str());
    frameRefresh();
    return true;
}

bool saveAs() {
    wchar_t file[MAX_PATH] = L"Presentation.pptx";
    if (!app.path.empty()) {
        std::wstring p = app.path;
        if (extOf(p) != L"pptx") p = p.substr(0, p.find_last_of(L'.')) + L".pptx";
        wcsncpy_s(file, p.c_str(), _TRUNCATE);
    }
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"PowerPoint Presentation (*.pptx)\0*.pptx\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrDefExt = L"pptx";
    of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&of)) return false;
    return saveTo(file);
}

bool saveFile() {
    // .ppsx / .potx / .pptm are opened but always saved as a plain .pptx
    if (app.path.empty() || extOf(app.path) != L"pptx") return saveAs();
    return saveTo(app.path);
}

bool confirmClose() {
    if (!app.dirty) return true;
    std::wstring name = app.path.empty() ? L"Presentation" : app.path.substr(app.path.find_last_of(L"\\/") + 1);
    int r = MessageBoxW(app.frame, (L"Do you want to save the changes to " + name + L"?").c_str(), L"Bildspel", MB_YESNOCANCEL | MB_ICONQUESTION);
    if (r == IDCANCEL) return false;
    if (r == IDYES) return saveFile();
    return true;
}

void exportPng(bool all) {
    exitTextEdit();
    wchar_t file[MAX_PATH] = L"Slide.png";
    if (!app.path.empty()) {
        std::wstring p = app.path.substr(0, app.path.find_last_of(L'.')) + (all ? L".png" : L"_" + std::to_wstring(app.cur + 1) + L".png");
        wcsncpy_s(file, p.c_str(), _TRUNCATE);
    }
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"PNG Image (*.png)\0*.png\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrDefExt = L"png";
    of.lpstrTitle = all ? L"Export all slides (one PNG per slide)" : L"Export slide as PNG";
    of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&of)) return;
    std::wstring base = file;
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok = true;
    if (!all) ok = renderSlidePng(app.deck, app.cur, base, 1920);
    else {
        std::wstring stem = base.substr(0, base.size() - 4);
        for (int i = 0; i < (int)app.deck.slides.size() && ok; i++) ok = renderSlidePng(app.deck, i, stem + L"_" + std::to_wstring(i + 1) + L".png", 1920);
    }
    SetCursor(old);
    if (!ok) MessageBoxW(app.frame, L"The image could not be written.", L"Bildspel", MB_ICONWARNING);
}

// ---------------- slides ----------------
std::vector<std::string> layoutList() {
    const Master *m = app.deck.masterOf(app.deck.layoutOf(slide()));
    return m ? m->layouts : std::vector<std::string>{};
}

void newSlide(const std::string &layout) {
    exitTextEdit();
    std::string l = layout;
    if (l.empty()) {
        l = slide().layout;
        const Master *lay = app.deck.layoutOf(slide());
        if (lay && lay->type == "title")   // after a title slide comes "Title and Content"
            for (auto &p : layoutList())
                if (app.deck.layouts.count(p) && app.deck.layouts.at(p)->type == "obj") { l = p; break; }
    }
    pushUndo();
    auto s = slideFromLayout(app.deck, l);
    s->version = ++g_version;
    app.deck.slides.insert(app.deck.slides.begin() + app.cur + 1, s);
    setDirty();
    selectSlide(app.cur + 1);
}

void duplicateSlide() {
    exitTextEdit();
    pushUndo();
    auto s = std::make_shared<Slide>(slide());
    s->part.clear();
    s->sldId = 0;
    s->notesPart.clear();
    s->version = ++g_version;
    app.deck.slides.insert(app.deck.slides.begin() + app.cur + 1, s);
    setDirty();
    selectSlide(app.cur + 1);
}

void deleteSlide() {
    exitTextEdit();
    if (app.deck.slides.size() <= 1) { MessageBeep(MB_ICONWARNING); return; }
    pushUndo();
    app.deck.slides.erase(app.deck.slides.begin() + app.cur);
    setDirty();
    selectSlide(std::min(app.cur, (int)app.deck.slides.size() - 1));
}

void moveSlide(int from, int to) {
    int n = (int)app.deck.slides.size();
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return;
    exitTextEdit();
    pushUndo();
    auto s = app.deck.slides[from];
    app.deck.slides.erase(app.deck.slides.begin() + from);
    app.deck.slides.insert(app.deck.slides.begin() + to, s);
    setDirty();
    selectSlide(to);
}

void toggleHideSlide() {
    pushUndo();
    Slide &s = mutSlide();
    s.hidden = !s.hidden;
    refresh();
}

void setLayout(const std::string &layout) {
    exitTextEdit();
    pushUndo();
    applyLayout(app.deck, mutSlide(), layout);
    app.sel.clear();
    refresh();
}

void setBackground(const ColorSpec &c, bool all) {
    exitTextEdit();
    pushUndo();
    for (int i = 0; i < (int)app.deck.slides.size(); i++) {
        if (!all && i != app.cur) continue;
        Slide &s = mutSlideAt(i);
        s.hasBg = s.bgChanged = true;
        s.bg = Fill{};
        s.bg.kind = Fill::Solid;
        s.bg.color = c;
        s.bgRef = -1;
    }
    refresh();
}

// ---------------- shapes ----------------
static void renumber(Shape &s, int &next) {
    s.id = next++;
    size_t e = s.name.find_last_not_of("0123456789");
    if (e != std::string::npos && e + 1 < s.name.size() && s.name[e] == ' ') s.name = s.name.substr(0, e + 1) + std::to_string(s.id - 1);
    for (auto &k : s.kids) renumber(k, next);
}

static void addShape(Shape sh, bool select = true) {
    pushUndo();
    Slide &s = mutSlide();
    s.shapes.push_back(std::move(sh));
    if (select) app.sel = {(int)s.shapes.size() - 1};
    refresh();
}

void insertShape(const std::string &geom, EMU x, EMU y, EMU cx, EMU cy) {
    exitTextEdit();
    addShape(makeShape(geom, x, y, cx, cy, slide().nextId()));
}

void insertTextBox(EMU x, EMU y, EMU cx, EMU cy, bool wrap) {
    exitTextEdit();
    Shape tb = makeTextBox(x, y, cx, cy, slide().nextId(), wrap);
    addShape(tb);
    autoFit(mutSlide(), mutSlide().shapes.back());
    enterTextEdit((int)slide().shapes.size() - 1, false);
}

// PNG, JPEG and GIF go in as they are; anything else WIC can read is converted to PNG.
static bool toPng(const std::vector<uint8_t> &in, std::vector<uint8_t> &out) {
    ComPtr<IWICStream> st, os;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(g_wic->CreateStream(&st)) || FAILED(st->InitializeFromMemory((BYTE *)in.data(), (DWORD)in.size())) ||
        FAILED(g_wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) || FAILED(dec->GetFrame(0, &fr)))
        return false;
    ComPtr<IStream> mem;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &mem))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fe;
    if (FAILED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(mem.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&fe, nullptr)) || FAILED(fe->Initialize(nullptr)) || FAILED(fe->WriteSource(fr.Get(), nullptr)) || FAILED(fe->Commit()) || FAILED(enc->Commit()))
        return false;
    STATSTG stat;
    mem->Stat(&stat, STATFLAG_NONAME);
    out.resize((size_t)stat.cbSize.QuadPart);
    LARGE_INTEGER zero{};
    mem->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG got = 0;
    mem->Read(out.data(), (ULONG)out.size(), &got);
    return got == out.size();
}

bool insertPictureBytes(const std::vector<uint8_t> &bytes, const std::string &extIn, const std::wstring &name) {
    int w = 0, h = 0;
    if (!imageSize(bytes, w, h) || w <= 0 || h <= 0) {
        MessageBoxW(app.frame, L"This picture format is not supported.", L"Bildspel", MB_ICONWARNING);
        return false;
    }
    std::string ext = extIn;
    for (auto &c : ext) c = (char)tolower((unsigned char)c);
    if (ext == "jpeg") ext = "jpg";
    std::vector<uint8_t> data = bytes;
    if (ext != "png" && ext != "jpg" && ext != "gif" && ext != "emf" && ext != "wmf") {
        if (!toPng(bytes, data)) return false;
        ext = "png";
    }
    exitTextEdit();
    double cx = w * 9525.0, cy = h * 9525.0;   // 96 dpi
    double fit = std::min({1.0, app.deck.cx * 0.8 / cx, app.deck.cy * 0.8 / cy});
    cx *= fit;
    cy *= fit;
    std::string part = app.deck.addMedia(data, ext);
    Shape p = makePicture(part, (EMU)((app.deck.cx - cx) / 2), (EMU)((app.deck.cy - cy) / 2), (EMU)cx, (EMU)cy, slide().nextId(), name);
    addShape(p);
    return true;
}

void insertPictureFile() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"Pictures (*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.tif;*.tiff;*.emf;*.wmf;*.ico)\0*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.tif;*.tiff;*.emf;*.wmf;*.ico\0All Files (*.*)\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&of)) return;
    std::ifstream f(file, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::wstring name = file;
    name = name.substr(name.find_last_of(L"\\/") + 1);
    insertPictureBytes(bytes, utf8(extOf(file)), name.substr(0, name.find_last_of(L'.')));
}

void deleteSelection() {
    if (app.sel.empty()) return;
    exitTextEdit();
    pushUndo();
    Slide &s = mutSlide();
    std::vector<int> v = app.sel;
    std::sort(v.rbegin(), v.rend());
    for (int i : v) if (i < (int)s.shapes.size()) s.shapes.erase(s.shapes.begin() + i);
    app.sel.clear();
    refresh();
}

static void offsetShape(Shape &sh, EMU d) {
    if (!sh.xf.set) sh.xf = effXfrm(app.deck, slide(), sh);
    sh.xf.x += d;
    sh.xf.y += d;
}

void duplicateSelection() {
    if (app.sel.empty()) return;
    exitTextEdit();
    pushUndo();
    Slide &s = mutSlide();
    int next = s.nextId();
    std::vector<int> fresh;
    std::vector<int> order = app.sel;
    std::sort(order.begin(), order.end());
    for (int i : order) {
        Shape c = s.shapes[i];
        renumber(c, next);
        offsetShape(c, 152400);
        s.shapes.push_back(c);
        fresh.push_back((int)s.shapes.size() - 1);
    }
    app.sel = fresh;
    refresh();
}

// ---------------- clipboard ----------------
struct Clip {
    std::vector<Shape> shapes;
    std::map<std::string, std::vector<uint8_t>> media;   // part -> bytes, for pasting into another presentation
    uint64_t deck = 0;                                   // which open presentation it came from
    int slide = -1;
    DWORD seq = 0;
    int pastes = 0;
};
static Clip g_clip;
static UINT clipFormat() {
    static UINT f = RegisterClipboardFormatW(L"Bildspel.Shapes");
    return f;
}
static void putText(const std::wstring &t) {
    std::wstring s;
    for (wchar_t c : t) {
        if (c == L'\n') s += L"\r\n";
        else if (c == L'\x2028') s += L'\v';
        else s += c;
    }
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (!g) return;
    memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(g);
    SetClipboardData(CF_UNICODETEXT, g);
}
static std::wstring getText() {
    std::wstring s;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t *p = (const wchar_t *)GlobalLock(h)) { s = p; GlobalUnlock(h); }
    }
    std::wstring out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == L'\r') { if (i + 1 < s.size() && s[i + 1] == L'\n') i++; out += L'\n'; }
        else if (s[i] == L'\v') out += L'\x2028';
        else out += s[i];
    }
    return out;
}

static void collectMedia(const Shape &s, std::map<std::string, std::vector<uint8_t>> &m) {
    for (auto &kv : s.rels)
        if (!kv.second.external && app.deck.parts.count(kv.second.target) && kv.second.target.rfind("ppt/media/", 0) == 0) m[kv.second.target] = app.deck.parts.at(kv.second.target);
    for (auto &k : s.kids) collectMedia(k, m);
}

void copySelection(bool cut) {
    if (app.edit >= 0) {
        TextPos a = std::min(app.caret, app.anchor), b = std::max(app.caret, app.anchor);
        if (a == b) return;
        const Shape &sh = slide().shapes[app.edit];
        if (!OpenClipboard(app.frame)) return;
        EmptyClipboard();
        putText(textRange(sh.text, a, b));
        CloseClipboard();
        if (cut) {
            pushUndo(UNDO_DELETE);
            Slide &s = mutSlide();
            app.caret = app.anchor = eraseText(s.shapes[app.edit].text, a, b);
            autoFit(s, s.shapes[app.edit]);
            refresh();
        }
        return;
    }
    if (app.sel.empty()) return;
    std::vector<int> order = app.sel;
    std::sort(order.begin(), order.end());
    g_clip = Clip();
    std::wstring text;
    for (int i : order) {
        Shape c = slide().shapes[i];
        if (!c.xf.set) c.xf = effXfrm(app.deck, slide(), c);
        collectMedia(c, g_clip.media);
        if (c.hasText) text += (text.empty() ? L"" : L"\n") + c.text.plain();
        g_clip.shapes.push_back(c);
    }
    g_clip.deck = g_deckSerial;
    g_clip.slide = app.cur;
    if (!OpenClipboard(app.frame)) return;
    EmptyClipboard();
    if (!text.empty()) putText(text);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (g) {
        *(DWORD *)GlobalLock(g) = 1;
        GlobalUnlock(g);
        SetClipboardData(clipFormat(), g);
    }
    CloseClipboard();
    g_clip.seq = GetClipboardSequenceNumber();
    if (cut) deleteSelection();
}

static bool pasteImage() {
    static UINT png = RegisterClipboardFormatW(L"PNG");
    if (HANDLE h = GetClipboardData(png)) {
        const uint8_t *p = (const uint8_t *)GlobalLock(h);
        std::vector<uint8_t> b(p, p + GlobalSize(h));
        GlobalUnlock(h);
        CloseClipboard();
        return insertPictureBytes(b, "png", L"Picture");
    }
    if (HBITMAP bm = (HBITMAP)GetClipboardData(CF_BITMAP)) {
        ComPtr<IWICBitmap> wb;
        HRESULT hr = g_wic->CreateBitmapFromHBITMAP(bm, (HPALETTE)GetClipboardData(CF_PALETTE), WICBitmapIgnoreAlpha, &wb);
        CloseClipboard();
        if (FAILED(hr)) return false;
        ComPtr<IStream> mem;
        ComPtr<IWICBitmapEncoder> enc;
        ComPtr<IWICBitmapFrameEncode> fe;
        CreateStreamOnHGlobal(nullptr, TRUE, &mem);
        if (FAILED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(mem.Get(), WICBitmapEncoderNoCache)) ||
            FAILED(enc->CreateNewFrame(&fe, nullptr)) || FAILED(fe->Initialize(nullptr)) || FAILED(fe->WriteSource(wb.Get(), nullptr)) || FAILED(fe->Commit()) || FAILED(enc->Commit()))
            return false;
        STATSTG st;
        mem->Stat(&st, STATFLAG_NONAME);
        std::vector<uint8_t> b((size_t)st.cbSize.QuadPart);
        LARGE_INTEGER z{};
        mem->Seek(z, STREAM_SEEK_SET, nullptr);
        ULONG got;
        mem->Read(b.data(), (ULONG)b.size(), &got);
        return insertPictureBytes(b, "png", L"Picture");
    }
    return false;
}

void paste() {
    if (!OpenClipboard(app.frame)) return;
    if (app.edit >= 0) {
        std::wstring t = getText();
        CloseClipboard();
        if (!t.empty()) {
            app.lastUndoKind = 0;
            insertTyped(t);
            app.lastUndoKind = 0;
        }
        return;
    }
    if (IsClipboardFormatAvailable(clipFormat()) && GetClipboardSequenceNumber() == g_clip.seq && !g_clip.shapes.empty()) {
        CloseClipboard();
        pushUndo();
        Slide &s = mutSlide();
        int next = s.nextId();
        bool sameDeck = g_clip.deck == g_deckSerial, sameSlide = sameDeck && g_clip.slide == app.cur;
        g_clip.pastes++;
        app.sel.clear();
        for (Shape c : g_clip.shapes) {
            // pictures travel with the shape; other linked parts (charts) only exist in their own file
            bool ok = true;
            std::function<void(Shape &)> fix = [&](Shape &x) {
                for (auto &kv : x.rels) {
                    if (kv.second.external || (sameDeck && app.deck.parts.count(kv.second.target))) continue;
                    auto m = g_clip.media.find(kv.second.target);
                    if (m != g_clip.media.end()) kv.second.target = app.deck.addMedia(m->second, kv.second.target.substr(kv.second.target.rfind('.') + 1));
                    else ok = false;
                }
                for (auto &k : x.kids) fix(k);
            };
            fix(c);
            if (!ok) continue;
            renumber(c, next);
            if (sameSlide) { c.xf.x += 152400LL * g_clip.pastes; c.xf.y += 152400LL * g_clip.pastes; }
            s.shapes.push_back(c);
            app.sel.push_back((int)s.shapes.size() - 1);
        }
        refresh();
        return;
    }
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        HDROP drop = (HDROP)GetClipboardData(CF_HDROP);
        wchar_t file[MAX_PATH];
        std::vector<std::wstring> files;
        for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; i++)
            if (DragQueryFileW(drop, i, file, MAX_PATH)) files.push_back(file);
        CloseClipboard();
        for (auto &f : files) {
            std::ifstream in(f, std::ios::binary);
            std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            int w, h;
            if (imageSize(b, w, h)) insertPictureBytes(b, utf8(extOf(f)), f.substr(f.find_last_of(L"\\/") + 1));
        }
        return;
    }
    if (IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG")) || IsClipboardFormatAvailable(CF_BITMAP)) {
        if (!pasteImage()) CloseClipboard();
        return;
    }
    std::wstring t = getText();
    CloseClipboard();
    if (t.empty()) return;
    // plain text becomes a text box
    Shape tb = makeTextBox(app.deck.cx / 4, app.deck.cy / 3, app.deck.cx / 2, 600000, slide().nextId(), true);
    setPlainText(tb.text, t);
    addShape(tb);
    autoFit(mutSlide(), mutSlide().shapes.back());
    refresh();
}

void arrange(int cmd) {
    if (app.sel.empty()) return;
    exitTextEdit();
    pushUndo();
    Slide &s = mutSlide();
    int n = (int)s.shapes.size();
    std::vector<char> on(n, 0);
    for (int i : app.sel) if (i < n) on[i] = 1;
    std::vector<int> idx(n);
    for (int i = 0; i < n; i++) idx[i] = i;
    if (cmd == CM_TOFRONT) std::stable_partition(idx.begin(), idx.end(), [&](int i) { return !on[i]; });
    else if (cmd == CM_TOBACK) std::stable_partition(idx.begin(), idx.end(), [&](int i) { return on[i]; });
    else if (cmd == CM_FORWARD) {
        for (int i = n - 2; i >= 0; i--) if (on[idx[i]] && !on[idx[i + 1]]) std::swap(idx[i], idx[i + 1]);
    } else if (cmd == CM_BACKWARD) {
        for (int i = 1; i < n; i++) if (on[idx[i]] && !on[idx[i - 1]]) std::swap(idx[i], idx[i - 1]);
    }
    std::vector<Shape> v;
    app.sel.clear();
    for (int i = 0; i < n; i++) {
        v.push_back(s.shapes[idx[i]]);
        if (on[idx[i]]) app.sel.push_back(i);
    }
    s.shapes = std::move(v);
    refresh();
}

void rotateFlip(int cmd) {
    if (app.sel.empty()) return;
    exitTextEdit();
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (!sh.xf.set) sh.xf = effXfrm(app.deck, s, sh);
        if (cmd == CM_ROTATE_R) sh.xf.rot = (sh.xf.rot + 90 * 60000) % 21600000;
        if (cmd == CM_ROTATE_L) sh.xf.rot = (sh.xf.rot + 270 * 60000) % 21600000;
        if (cmd == CM_FLIPH) sh.xf.flipH = !sh.xf.flipH;
        if (cmd == CM_FLIPV) sh.xf.flipV = !sh.xf.flipV;
    }
    refresh();
}

void alignShapes(int cmd) {
    if (app.sel.empty()) return;
    exitTextEdit();
    std::vector<Xfrm> xs;
    for (int i : app.sel) xs.push_back(effXfrm(app.deck, slide(), slide().shapes[i]));
    EMU l = 0, t = 0, r = app.deck.cx, b = app.deck.cy;
    if (app.sel.size() > 1) {
        l = t = INT64_MAX;
        r = b = INT64_MIN;
        for (auto &x : xs) { l = std::min(l, x.x); t = std::min(t, x.y); r = std::max(r, x.x + x.cx); b = std::max(b, x.y + x.cy); }
    }
    if ((cmd == CM_DIST_H || cmd == CM_DIST_V) && app.sel.size() < 3) return;
    pushUndo();
    Slide &s = mutSlide();
    std::vector<size_t> order(xs.size());
    for (size_t k = 0; k < order.size(); k++) order[k] = k;
    if (cmd == CM_DIST_H || cmd == CM_DIST_V) {
        bool h = cmd == CM_DIST_H;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t c) { return h ? xs[a].x < xs[c].x : xs[a].y < xs[c].y; });
        EMU total = 0;
        for (auto &x : xs) total += h ? x.cx : x.cy;
        EMU gap = ((h ? r - l : b - t) - total) / (EMU)(xs.size() - 1), pos = h ? l : t;
        for (size_t k : order) {
            if (h) xs[k].x = pos; else xs[k].y = pos;
            pos += (h ? xs[k].cx : xs[k].cy) + gap;
        }
    } else
        for (auto &x : xs) {
            if (cmd == CM_OBJ_LEFT) x.x = l;
            if (cmd == CM_OBJ_CENTER) x.x = (l + r - x.cx) / 2;
            if (cmd == CM_OBJ_RIGHT) x.x = r - x.cx;
            if (cmd == CM_OBJ_TOP) x.y = t;
            if (cmd == CM_OBJ_MIDDLE) x.y = (t + b - x.cy) / 2;
            if (cmd == CM_OBJ_BOTTOM) x.y = b - x.cy;
        }
    for (size_t k = 0; k < xs.size(); k++) {
        xs[k].set = true;
        s.shapes[app.sel[k]].xf = xs[k];
    }
    refresh();
}

static bool fillable(const Shape &sh) { return sh.kind == Shape::Sp || sh.kind == Shape::Pic; }

void setFill(const ColorSpec *c) {
    if (c) app.fillColor = *c;
    if (app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (!fillable(sh) || sh.isLine()) continue;
        sh.fill = Fill{};
        sh.fill.kind = c ? Fill::Solid : Fill::None;
        if (c) sh.fill.color = *c;
    }
    refresh();
}

void setLine(const ColorSpec *c) {
    if (c) app.lineColor = *c;
    if (app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (sh.kind == Shape::Group || sh.kind == Shape::Frame || sh.kind == Shape::Alt) continue;
        sh.line.present = true;
        sh.line.fill = Fill{};
        sh.line.fill.kind = c ? Fill::Solid : Fill::None;
        if (c) sh.line.fill.color = *c;
    }
    refresh();
}

void setLineWidth(int emu) {
    if (app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (sh.kind == Shape::Group || sh.kind == Shape::Frame || sh.kind == Shape::Alt) continue;
        sh.line.present = true;
        sh.line.w = emu;
        if (sh.line.fill.kind == Fill::None) { sh.line.fill.kind = Fill::Solid; sh.line.fill.color = app.lineColor; }
    }
    refresh();
}

void setLineStyle(const char *dash, const char *head, const char *tail) {
    if (app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (sh.kind == Shape::Group || sh.kind == Shape::Frame || sh.kind == Shape::Alt) continue;
        sh.line.present = true;
        if (dash) sh.line.dash = dash;
        if (head && sh.isLine()) sh.line.head = head;
        if (tail && sh.isLine()) sh.line.tail = tail;
    }
    refresh();
}

// Grows text boxes to fit their text and shrinks text that overflows an auto-fitting placeholder.
void autoFit(Slide &s, Shape &sh) {
    if (!sh.hasText || sh.kind != Shape::Sp) return;
    BodyProps bp = effectiveBody(app.deck, s, sh);
    if (bp.fit == BodyProps::FitShape) {
        LaidText lt;
        if (!layoutShapeText(app.deck, s, sh, lt)) return;
        if (!sh.xf.set) sh.xf = effXfrm(app.deck, s, sh);
        if (bp.wrap == "none") sh.xf.cx = std::max<EMU>((EMU)(lt.contentW * EMU_PT), 12700 * 10);
        sh.xf.cy = std::max<EMU>((EMU)(lt.contentH * EMU_PT), 12700 * 8);
    } else if (bp.fit == BodyProps::FitNorm) {
        Xfrm x = effXfrm(app.deck, s, sh);
        float boxH = pt(x.cy);
        static const int scales[] = {100000, 92500, 85000, 77500, 70000, 62500, 55000, 47500, 40000, 32500, 25000};
        Shape tmp = sh;
        int best = 25000, red = 20000;
        for (int sc : scales) {
            tmp.text.bp.fit = BodyProps::FitNorm;
            tmp.text.bp.fontScale = sc;
            tmp.text.bp.lnReduce = sc == 100000 ? 0 : sc >= 85000 ? 10000 : 20000;
            LaidText lt;
            layoutShapeText(app.deck, s, tmp, lt);
            if (lt.contentH <= boxH + 0.5f) { best = sc; red = tmp.text.bp.lnReduce; break; }
        }
        if (sh.text.bp.fit == BodyProps::FitNorm || best != 100000) {
            sh.text.bp.fit = BodyProps::FitNorm;
            sh.text.bp.fontScale = best;
            sh.text.bp.lnReduce = red;
        }
    }
}

// ---------------- text formatting ----------------
static TextPos lo() { return std::min(app.caret, app.anchor); }
static TextPos hi() { return std::max(app.caret, app.anchor); }

bool insertTyped(const std::wstring &text) {
    if (app.edit < 0 || app.edit >= (int)slide().shapes.size()) return false;
    pushUndo(UNDO_TYPING);
    Slide &s = mutSlide();
    Shape &sh = s.shapes[app.edit];
    if (!sh.hasText) {
        sh.hasText = true;
        sh.text = TextBody();
        sh.text.paras.emplace_back();
    }
    TextPos p = eraseText(sh.text, lo(), hi());
    p = insertText(sh.text, p, text, app.hasPending ? &app.pending : nullptr);
    app.caret = app.anchor = p;
    app.hasPending = false;
    app.caretX = -1;
    autoFit(s, sh);
    canvasEnsureCaret();
    refresh(false);
    return true;
}

void formatRuns(const std::function<void(RunProps &)> &fn) {
    if (app.edit >= 0) {
        if (lo() == hi()) {   // nothing selected: the next typed text gets the format
            if (!app.hasPending) app.pending = propsAt(slide().shapes[app.edit].text, app.caret);
            fn(app.pending);
            app.hasPending = true;
            frameRefresh();
            return;
        }
        pushUndo();
        Slide &s = mutSlide();
        Shape &sh = s.shapes[app.edit];
        editRunProps(sh.text, lo(), hi(), fn);
        autoFit(s, sh);
        refresh();
        return;
    }
    if (app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (!sh.hasText) continue;
        editRunProps(sh.text, {0, 0}, textEnd(sh.text), fn);
        autoFit(s, sh);
    }
    refresh();
}

void formatParas(const std::function<void(ParaProps &)> &fn) {
    if (app.edit >= 0) {
        pushUndo();
        Slide &s = mutSlide();
        Shape &sh = s.shapes[app.edit];
        if (!sh.hasText) { sh.hasText = true; sh.text.paras.emplace_back(); }
        for (int i = lo().para; i <= hi().para && i < (int)sh.text.paras.size(); i++) fn(sh.text.paras[i].pp);
        autoFit(s, sh);
        refresh();
        return;
    }
    if (app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (!sh.hasText) continue;
        for (auto &p : sh.text.paras) fn(p.pp);
        autoFit(s, sh);
    }
    refresh();
}

void setAnchor(const char *a) {
    int target = app.edit >= 0 ? app.edit : -1;
    if (target < 0 && app.sel.empty()) return;
    pushUndo();
    Slide &s = mutSlide();
    std::vector<int> v = target >= 0 ? std::vector<int>{target} : app.sel;
    for (int i : v) {
        Shape &sh = s.shapes[i];
        if (sh.kind != Shape::Sp) continue;
        if (!sh.hasText) { sh.hasText = true; sh.text.paras.emplace_back(); }
        sh.text.bp.anchor = a;
    }
    refresh();
}

static const Shape *focusShape(TextPos &pos) {
    if (app.edit >= 0 && app.edit < (int)slide().shapes.size()) { pos = app.caret; return &slide().shapes[app.edit]; }
    for (int i : app.sel)
        if (i < (int)slide().shapes.size() && slide().shapes[i].hasText) { pos = {0, 0}; return &slide().shapes[i]; }
    return nullptr;
}

RunProps currentRunProps() {
    TextPos p;
    const Shape *sh = focusShape(p);
    if (!sh) return RunProps{};
    RunProps own = app.edit >= 0 && app.hasPending ? app.pending : propsAt(sh->text, p);
    int lvl = p.para < (int)sh->text.paras.size() ? sh->text.paras[p.para].pp.lvl : 0;
    return effectiveRun(app.deck, slide(), *sh, lvl, own);
}

ParaProps currentParaProps() {
    TextPos p;
    const Shape *sh = focusShape(p);
    if (!sh || sh->text.paras.empty()) return ParaProps{};
    return effectivePara(app.deck, slide(), *sh, sh->text.paras[std::clamp(p.para, 0, (int)sh->text.paras.size() - 1)].pp);
}
