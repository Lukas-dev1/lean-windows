// test.cpp - self-test for the model, text editing and .pptx round trips, plus a few file tools:
//   test.exe                       run the tests
//   test.exe --dump in.pptx        list slides, shapes and text
//   test.exe --png in.pptx dir     render every slide to dir\slideN.png
//   test.exe --resave in out       load and save again
//   test.exe --sample out.pptx     write the sample deck used by the tests (--blank: a new presentation)
#include "model.h"
#include "render.h"
#include <cstdio>
#include <windows.h>

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static Para para(const std::wstring &t, int sz = 0) {
    Para p;
    Run r;
    r.text = t;
    r.rp.sz = sz;
    if (!t.empty()) p.runs.push_back(r);
    return p;
}

static void textTests() {
    TextBody t;
    t.paras.push_back(para(L"Hello world"));
    TextPos p = insertText(t, {0, 5}, L",", nullptr);
    CHECK(t.paras[0].text() == L"Hello, world" && p.off == 6);
    CHECK(t.paras[0].runs.size() == 1);   // typed text joins the run it continues
    p = insertText(t, {0, 12}, L"\nSecond", nullptr);
    CHECK(t.paras.size() == 2 && t.paras[1].text() == L"Second" && p == (TextPos{1, 6}));
    // formatting a range splits runs; un-formatting merges them back
    editRunProps(t, {0, 0}, {0, 5}, [](RunProps &r) { r.b = 1; });
    CHECK(t.paras[0].runs.size() == 2 && t.paras[0].runs[0].rp.b == 1 && t.paras[0].runs[0].text == L"Hello");
    editRunProps(t, {0, 0}, {0, 5}, [](RunProps &r) { r.b = -1; });
    CHECK(t.paras[0].runs.size() == 1);
    // erase across paragraphs joins them
    TextPos e = eraseText(t, {0, 5}, {1, 3});
    CHECK(t.paras.size() == 1 && t.paras[0].text() == L"Helloond" && e == (TextPos{0, 5}));
    CHECK(textRange(t, {0, 1}, {0, 4}) == L"ell");
    // props of the character before the caret are used for typing
    editRunProps(t, {0, 0}, {0, 2}, [](RunProps &r) { r.sz = 4000; });
    CHECK(propsAt(t, {0, 2}).sz == 4000 && propsAt(t, {0, 3}).sz == 0 && propsAt(t, {0, 0}).sz == 4000);
    // line breaks become their own runs
    TextBody b;
    b.paras.push_back(Para());
    insertText(b, {0, 0}, L"a\x2028" L"b", nullptr);
    CHECK(b.paras[0].runs.size() == 3 && b.paras[0].runs[1].kind == Run::Break);
    CHECK(b.paras[0].text().size() == 3);
    eraseText(b, {0, 1}, {0, 2});
    CHECK(b.paras[0].text() == L"ab" && b.paras[0].runs.size() == 1);
    // erasing everything keeps the formatting for the next character
    TextBody c;
    c.paras.push_back(para(L"xyz", 3200));
    eraseText(c, {0, 0}, {0, 3});
    CHECK(c.paras[0].runs.empty() && c.paras[0].endRp.sz == 3200);
    insertText(c, {0, 0}, L"q", nullptr);
    CHECK(c.paras[0].runs.size() == 1 && c.paras[0].runs[0].rp.sz == 3200);
    CHECK(wordBoundary(L"one two  three", 0, 1) == 4 && wordBoundary(L"one two  three", 9, -1) == 4 && wordBoundary(L"one two", 7, -1) == 4);
    setPlainText(c, L"a\nb");
    CHECK(c.paras.size() == 2 && c.plain() == L"a\nb");
}

static void pathTests() {
    CHECK(resolveTarget("ppt/slides/slide1.xml", "../slideLayouts/slideLayout2.xml") == "ppt/slideLayouts/slideLayout2.xml");
    CHECK(resolveTarget("ppt/presentation.xml", "/ppt/slides/slide3.xml") == "ppt/slides/slide3.xml");
    CHECK(resolveTarget("", "ppt/presentation.xml") == "ppt/presentation.xml");
    CHECK(relativeTarget("ppt/slides/slide1.xml", "ppt/media/image1.png") == "../media/image1.png");
    CHECK(relativeTarget("ppt/presentation.xml", "ppt/slides/slide1.xml") == "slides/slide1.xml");
    CHECK(relativeTarget("ppt/slides/slide1.xml", "ppt/slides/slide2.xml") == "slide2.xml");
    CHECK(relativeTarget("", "ppt/presentation.xml") == "ppt/presentation.xml");
}

static const Shape *findShape(const Slide &s, const std::string &name) {
    for (auto &sh : s.shapes) if (sh.name == name) return &sh;
    return nullptr;
}

// A deck exercising every kind of edit the app makes.
static void buildSample(Deck &d) {
    newDeck(d);
    Slide &s1 = *d.slides[0];
    for (auto &sh : s1.shapes) {
        if (sh.phType == "ctrTitle") setPlainText(sh.text, L"Bildspel test & <deck>");
        if (sh.phType == "subTitle") setPlainText(sh.text, L"Subtitle \x00e5\x00e4\x00f6 \x2014 \x4e2d\x6587");
    }
    s1.notes = L"First line of notes\r\nSecond line";
    std::string obj = d.masters.begin()->second->layouts[1];
    auto s2 = slideFromLayout(d, obj);
    for (auto &sh : s2->shapes) {
        if (sh.phType == "title") setPlainText(sh.text, L"Agenda");
        if (sh.phIdx == 1) {
            setPlainText(sh.text, L"Point one\nPoint two\nSub point");
            sh.text.paras[2].pp.lvl = 1;
            editRunProps(sh.text, {0, 0}, {0, 5}, [](RunProps &r) { r.b = 1; r.color = ColorSpec::fromRgb(0xC00000); });
        }
    }
    Shape box = makeShape("roundRect", 914400, 914400, 2743200, 914400, s2->nextId());
    box.fill.kind = Fill::Solid;
    box.fill.color = ColorSpec::fromScheme("accent2");
    box.xf.rot = 15 * 60000;
    insertText(box.text, {0, 0}, L"Rounded", nullptr);
    s2->shapes.push_back(box);
    Shape arrow = makeShape("straightConnector1", 914400, 3000000, 3000000, 0, s2->nextId());
    s2->shapes.push_back(arrow);
    Shape tb = makeTextBox(5000000, 5000000, 2000000, 400000, s2->nextId(), false);
    insertText(tb.text, {0, 0}, L"Text box", nullptr);
    s2->shapes.push_back(tb);
    d.slides.push_back(s2);
    // a picture: 2x2 PNG
    static const uint8_t png[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
                                  0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xFD, 0xD4, 0x9A, 0x73, 0x00, 0x00, 0x00, 0x16, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF,
                                  0xC0, 0xC0, 0xF0, 0x9F, 0x81, 0x81, 0xE1, 0xFF, 0x7F, 0x06, 0x06, 0x06, 0x00, 0x2A, 0xF0, 0x05, 0xFB, 0xC1, 0xA3, 0x2C, 0xF1, 0x00, 0x00,
                                  0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
    std::string media = d.addMedia(std::vector<uint8_t>(png, png + sizeof png), "png");
    auto s3 = slideFromLayout(d, d.masters.begin()->second->layouts.back());
    s3->shapes.push_back(makePicture(media, 1000000, 1000000, 2000000, 2000000, s3->nextId(), L"Dot"));
    s3->hasBg = s3->bgChanged = true;
    s3->bg.kind = Fill::Solid;
    s3->bg.color = ColorSpec::fromRgb(0x203040);
    s3->hidden = true;
    d.slides.push_back(s3);
}

static void roundTripTests() {
    Deck d;
    buildSample(d);
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(savePptxBytes(d, bytes, err));
    Deck e;
    CHECK(loadPptxBytes(bytes, e, err));
    if (!err.empty()) printf("  %s\n", err.c_str());
    CHECK(e.slides.size() == 3);
    if (e.slides.size() != 3) return;
    CHECK(e.cx == 12192000 && e.cy == 6858000);
    CHECK(e.layouts.size() == 6 && e.masters.size() == 1);
    const Slide &a = *e.slides[0], &b = *e.slides[1], &c = *e.slides[2];
    CHECK(layoutName(e, a.layout) == "Title Slide" && layoutName(e, b.layout) == "Title and Content");
    bool title = false, sub = false;
    for (auto &sh : a.shapes) {
        if (sh.phType == "ctrTitle") title = sh.text.plain() == L"Bildspel test & <deck>";
        if (sh.phType == "subTitle") sub = sh.text.plain() == L"Subtitle \x00e5\x00e4\x00f6 \x2014 \x4e2d\x6587";
    }
    CHECK(title && sub);
    CHECK(a.notes == L"First line of notes\r\nSecond line");
    const Shape *body = nullptr;
    for (auto &sh : b.shapes) if (sh.phIdx == 1) body = &sh;
    CHECK(body && body->text.paras.size() == 3 && body->text.paras[2].pp.lvl == 1);
    if (body) {
        CHECK(body->text.paras[0].runs.size() == 2 && body->text.paras[0].runs[0].rp.b == 1);
        CHECK(body->text.paras[0].runs[0].rp.color.rgb == 0xC00000);
        CHECK(!body->xf.set);   // inherits its position from the layout
        Xfrm x = effXfrm(e, b, *body);
        CHECK(x.set && x.x == 838200 && x.cy == 4351338);
    }
    const Shape *box = findShape(b, "Rectangle: Rounded Corners 3");
    CHECK(box && box->geom == "roundRect" && box->xf.rot == 15 * 60000 && box->fill.kind == Fill::Solid && box->fill.color.scheme == "accent2");
    CHECK(box && box->text.plain() == L"Rounded" && box->fillRef == 1 && box->fontRefClr.scheme == "lt1");
    const Shape *arrow = findShape(b, "Straight Arrow Connector 4");
    CHECK(arrow && arrow->kind == Shape::Cxn && arrow->line.tail == "triangle");
    const Shape *tb = findShape(b, "TextBox 5");
    CHECK(tb && tb->txBox && tb->text.bp.wrap == "none" && tb->text.bp.fit == BodyProps::FitShape);
    CHECK(c.hidden && c.hasBg && c.bg.kind == Fill::Solid && c.bg.color.rgb == 0x203040);
    CHECK(c.shapes.size() == 1 && c.shapes[0].kind == Shape::Pic);
    if (c.shapes.size() == 1) {
        auto it = c.shapes[0].rels.find(c.shapes[0].imgRel);
        CHECK(it != c.shapes[0].rels.end() && e.parts.count(it->second.target) && e.parts.at(it->second.target).size() > 60);
    }

    // second generation: delete a slide, reorder, duplicate, edit notes; then everything must still load
    e.slides.erase(e.slides.begin());
    std::swap(e.slides[0], e.slides[1]);
    auto dup = std::make_shared<Slide>(*e.slides[1]);
    dup->part.clear();
    dup->sldId = 0;
    dup->notes = L"dup notes";
    e.slides.push_back(dup);
    std::vector<uint8_t> bytes2;
    CHECK(savePptxBytes(e, bytes2, err));
    Deck f;
    CHECK(loadPptxBytes(bytes2, f, err));
    CHECK(f.slides.size() == 3);
    if (f.slides.size() == 3) {
        CHECK(f.slides[0]->hidden && f.slides[0]->shapes.size() == 1);
        CHECK(layoutName(f, f.slides[1]->layout) == "Title and Content" && layoutName(f, f.slides[2]->layout) == "Title and Content");
        CHECK(f.slides[1]->part != f.slides[2]->part && f.slides[2]->notes == L"dup notes" && f.slides[1]->notes.empty());
        CHECK(f.slides[1]->sldId != f.slides[2]->sldId);
    }
    // the deleted slide and its notes are gone from the package
    int slideParts = 0, notesParts = 0;
    for (auto &kv : f.parts) {
        if (kv.first.rfind("ppt/slides/slide", 0) == 0) slideParts++;
        if (kv.first.rfind("ppt/notesSlides/notesSlide", 0) == 0) notesParts++;
    }
    CHECK(slideParts == 3 && notesParts == 1);
    // saving an unchanged deck again is stable
    std::vector<uint8_t> bytes3;
    CHECK(savePptxBytes(f, bytes3, err));
    Deck g;
    CHECK(loadPptxBytes(bytes3, g, err) && g.slides.size() == 3);
    if (g.slides.size() == 3) CHECK(g.slides[2]->notes == L"dup notes");

    // applying a different layout keeps the content and adds missing placeholders
    Slide s = *g.slides[1];
    std::string two;
    for (auto &kv : g.layouts) if (kv.second->name == "Two Content") two = kv.first;
    applyLayout(g, s, two);
    int bodies = 0;
    for (auto &sh : s.shapes) if (sh.ph && sh.phIdx >= 1) bodies++;
    CHECK(s.layout == two && bodies == 2);
}

static void renderTests() {
    CHECK(renderInit());
    Deck d;
    buildSample(d);
    LaidText lt;
    const Shape *body = nullptr;
    for (auto &sh : d.slides[1]->shapes) if (sh.phIdx == 1) body = &sh;
    CHECK(body && layoutShapeText(d, *d.slides[1], *body, lt));
    CHECK(lt.paras.size() == 3);
    if (lt.paras.size() == 3) {
        CHECK(lt.paras[2].x > lt.paras[0].x);          // second level is indented
        CHECK(lt.paras[0].bullet && lt.paras[1].y > lt.paras[0].y);
    }
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring png = std::wstring(tmp) + L"bildspel_selftest.png";
    CHECK(renderSlidePng(d, 1, png, 640));
    std::vector<uint8_t> dummy;
    HANDLE f = CreateFileW(png.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE && GetFileSize(f, nullptr) > 1000);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    DeleteFileW(png.c_str());
}

static void dump(const Deck &d) {
    printf("slide size %lld x %lld EMU, %zu masters, %zu layouts\n", d.cx, d.cy, d.masters.size(), d.layouts.size());
    std::function<void(const Shape &, int)> show = [&](const Shape &sh, int depth) {
        static const char *kinds[] = {"sp", "pic", "cxn", "grp", "frame", "alt"};
        printf("%*s[%s] #%d \"%s\" %s geom=%s ph=%s idx=%d xf=%s(%lld,%lld %lldx%lld rot %d)\n", depth * 2 + 2, "", kinds[sh.kind], sh.id, sh.name.c_str(), sh.frameKind.c_str(),
               sh.geom.c_str(), sh.ph ? (sh.phType.empty() ? "obj" : sh.phType.c_str()) : "-", sh.phIdx, sh.xf.set ? "" : "inherit", sh.xf.x, sh.xf.y, sh.xf.cx, sh.xf.cy, sh.xf.rot);
        if (sh.hasText)
            for (auto &p : sh.text.paras) printf("%*s| %s\n", depth * 2 + 4, "", utf8(p.text()).c_str());
        for (auto &k : sh.kids) show(k, depth + 1);
    };
    for (size_t i = 0; i < d.slides.size(); i++) {
        const Slide &s = *d.slides[i];
        printf("slide %zu  %s  layout \"%s\"%s\n", i + 1, s.part.c_str(), layoutName(d, s.layout).c_str(), s.hidden ? " (hidden)" : "");
        for (auto &sh : s.shapes) show(sh, 0);
        if (!s.notes.empty()) printf("  notes: %s\n", utf8(s.notes).c_str());
    }
}

int wmain(int argc, wchar_t **argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::string err;
    if (argc >= 3 && !wcscmp(argv[1], L"--dump")) {
        Deck d;
        if (!loadPptx(argv[2], d, err)) { printf("error: %s\n", err.c_str()); return 1; }
        dump(d);
        return 0;
    }
    if (argc >= 4 && !wcscmp(argv[1], L"--png")) {
        Deck d;
        if (!loadPptx(argv[2], d, err)) { printf("error: %s\n", err.c_str()); return 1; }
        renderInit();
        for (size_t i = 0; i < d.slides.size(); i++) renderSlidePng(d, (int)i, std::wstring(argv[3]) + L"\\slide" + std::to_wstring(i + 1) + L".png", argc >= 5 ? _wtoi(argv[4]) : 1280);
        printf("rendered %zu slides\n", d.slides.size());
        return 0;
    }
    if (argc >= 4 && !wcscmp(argv[1], L"--resave")) {
        Deck d;
        if (!loadPptx(argv[2], d, err) || !savePptx(argv[3], d, err)) { printf("error: %s\n", err.c_str()); return 1; }
        printf("saved\n");
        return 0;
    }
    if (argc >= 3 && (!wcscmp(argv[1], L"--sample") || !wcscmp(argv[1], L"--blank"))) {
        Deck d;
        if (!wcscmp(argv[1], L"--blank")) newDeck(d);
        else buildSample(d);
        if (!savePptx(argv[2], d, err)) { printf("error: %s\n", err.c_str()); return 1; }
        printf("saved\n");
        return 0;
    }
    textTests();
    pathTests();
    roundTripTests();
    renderTests();
    if (failures) { printf("%d of %d checks failed\n", failures, checks); return 1; }
    printf("all %d checks passed\n", checks);
    return 0;
}
