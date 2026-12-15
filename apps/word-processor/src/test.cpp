// test.cpp - self-test: .docx and RTF round trips, including through a real RichEdit control.
//   test.exe                 run all checks
//   test.exe --save f.docx   also write the sample document
//   test.exe --dump f.docx   print the model of a document
//   test.exe --validate f.docx   check a package the way Word would
#include "doc.h"
#include "editor.h"
#include <richedit.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

static int failures = 0;
static void check(bool ok, const char *what) {
    if (!ok) { printf("FAIL: %s\n", what); failures++; }
}

static std::string show(const std::wstring &w) {
    std::string s;
    for (wchar_t c : w) {
        if (c == L'\t') s += "\\t";
        else if (c == L'\v') s += "\\v";
        else if (c == L'\f') s += "\\f";
        else if (c < 0x80) s += (char)c;
        else { char b[12]; snprintf(b, sizeof b, "\\u%04X", c); s += b; }
    }
    return s;
}
static std::string showFmt(const CharFmt &f) {
    char b[256];
    snprintf(b, sizeof b, "%s %d%s%s u%d%s%s%s%s%s c%06X h%06X va%d sp%d", utf8(f.font).c_str(), f.hps, f.b ? " b" : "", f.i ? " i" : "", f.u,
             f.strike ? " s" : "", f.dstrike ? " ds" : "", f.caps ? " caps" : "", f.smallCaps ? " sc" : "", f.hidden ? " hid" : "",
             f.color & 0xFFFFFF, f.highlight & 0xFFFFFF, f.va, f.spacing);
    return b;
}
static std::string showPara(const ParaFmt &p) {
    char b[256];
    snprintf(b, sizeof b, "al%d l%d r%d f%d b%d a%d line%d/%d kn%d kl%d pb%d tabs%d list%d/%d/%d/%d style%d", p.align, p.left, p.right, p.first,
             p.before, p.after, p.line, p.lineRule, p.keepNext, p.keepLines, p.pageBreakBefore, (int)p.tabs.size(), p.list, p.listLevel,
             p.listNum, p.listSuffix, p.style);
    return b;
}

static void dump(const Doc &d);
static bool samePara(const Para &a, const Para &b, const std::string &where, bool styles) {
    ParaFmt pa = a.p, pb = b.p;
    if (!styles) pa.style = pb.style = 0;
    if (!(pa == pb)) { printf("  %s para: %s\n  vs        %s\n", where.c_str(), showPara(pa).c_str(), showPara(pb).c_str()); return false; }
    if (a.runs.size() != b.runs.size()) {
        printf("  %s runs %zu vs %zu\n", where.c_str(), a.runs.size(), b.runs.size());
        for (auto &r : a.runs) printf("    A [%s] %s img%d\n", show(r.text).c_str(), showFmt(r.f).c_str(), r.image);
        for (auto &r : b.runs) printf("    B [%s] %s img%d\n", show(r.text).c_str(), showFmt(r.f).c_str(), r.image);
        return false;
    }
    for (size_t i = 0; i < a.runs.size(); i++) {
        const Run &x = a.runs[i], &y = b.runs[i];
        if (x.text != y.text || !(x.f == y.f) || (x.image >= 0) != (y.image >= 0) || x.link != y.link) {
            printf("  %s run %zu: [%s] %s %s\n  vs [%s] %s %s\n", where.c_str(), i, show(x.text).c_str(), showFmt(x.f).c_str(), utf8(x.link).c_str(),
                   show(y.text).c_str(), showFmt(y.f).c_str(), utf8(y.link).c_str());
            return false;
        }
    }
    return true;
}

static bool sameDoc(const Doc &a, const Doc &b, bool styles = true) {
    if (a.blocks.size() != b.blocks.size()) {
        printf("  blocks %zu vs %zu\n", a.blocks.size(), b.blocks.size());
        dump(a);
        printf("---- vs\n");
        dump(b);
        return false;
    }
    for (size_t i = 0; i < a.blocks.size(); i++) {
        const Block &x = a.blocks[i], &y = b.blocks[i];
        std::string w = "block " + std::to_string(i);
        if (x.isTable != y.isTable) { printf("  %s table mismatch\n", w.c_str()); return false; }
        if (!x.isTable) { if (!samePara(x.para, y.para, w, styles)) return false; continue; }
        if (x.rows.size() != y.rows.size()) { printf("  %s rows %zu vs %zu\n", w.c_str(), x.rows.size(), y.rows.size()); return false; }
        for (size_t r = 0; r < x.rows.size(); r++) {
            const Row &p = x.rows[r], &q = y.rows[r];
            if (p.left != q.left || p.gap != q.gap || p.height != q.height || p.align != q.align || p.header != q.header || p.cells.size() != q.cells.size()) {
                printf("  %s row %zu: left %d/%d gap %d/%d h %d/%d al %d/%d hdr %d/%d cells %zu/%zu\n", w.c_str(), r, p.left, q.left, p.gap, q.gap,
                       p.height, q.height, p.align, q.align, p.header, q.header, p.cells.size(), q.cells.size());
                return false;
            }
            for (size_t c = 0; c < p.cells.size(); c++) {
                const Cell &m = p.cells[c], &n = q.cells[c];
                bool bord = true;
                for (int k = 0; k < 4; k++) bord = bord && m.border[k] == n.border[k];
                if (m.right != n.right || m.vmerge != n.vmerge || m.valign != n.valign || m.shade != n.shade || !bord || m.paras.size() != n.paras.size()) {
                    printf("  %s cell %zu,%zu: right %d/%d vm %d/%d va %d/%d shade %06X/%06X borders %d paras %zu/%zu\n", w.c_str(), r, c, m.right,
                           n.right, m.vmerge, n.vmerge, m.valign, n.valign, m.shade, n.shade, bord, m.paras.size(), n.paras.size());
                    for (int k = 0; k < 4; k++) printf("    border %d: %d %06X / %d %06X\n", k, m.border[k].sz, m.border[k].color, n.border[k].sz, n.border[k].color);
                    return false;
                }
                for (size_t k = 0; k < m.paras.size(); k++)
                    if (!samePara(m.paras[k], n.paras[k], w + " cell", false)) return false;
            }
        }
    }
    if (a.images.size() != b.images.size()) { printf("  images %zu vs %zu\n", a.images.size(), b.images.size()); return false; }
    for (size_t i = 0; i < a.images.size(); i++)
        if (a.images[i].cx != b.images[i].cx || a.images[i].cy != b.images[i].cy || a.images[i].ext != b.images[i].ext) {
            printf("  image %zu: %dx%d %s vs %dx%d %s\n", i, a.images[i].cx, a.images[i].cy, a.images[i].ext.c_str(), b.images[i].cx, b.images[i].cy, b.images[i].ext.c_str());
            return false;
        }
    return true;
}


// ---------- package checks: what Word insists on ----------
#include "../vendor/miniz.h"
#include "../vendor/pugixml.hpp"
static bool validPackage(const std::string &zip) {
    mz_zip_archive z{};
    if (!mz_zip_reader_init_mem(&z, zip.data(), zip.size(), 0)) { printf("  not a zip\n"); return false; }
    std::map<std::string, std::string> parts;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&z); i++) {
        mz_zip_archive_file_stat st;
        mz_zip_reader_file_stat(&z, i, &st);
        size_t n;
        void *p = mz_zip_reader_extract_to_heap(&z, i, &n, 0);
        parts[st.m_filename].assign((const char *)p, n);
        mz_free(p);
    }
    mz_zip_reader_end(&z);
    bool ok = true;
    pugi::xml_document ct;
    ct.load_string(parts["[Content_Types].xml"].c_str());
    std::set<std::string> exts, overrides;
    for (auto d : ct.document_element().children("Default")) exts.insert(d.attribute("Extension").value());
    for (auto o : ct.document_element().children("Override")) overrides.insert(std::string(o.attribute("PartName").value()).substr(1));
    for (auto &kv : parts) {
        const std::string &name = kv.first;
        std::string ext = name.substr(name.rfind('.') + 1);
        if (name != "[Content_Types].xml" && !overrides.count(name) && !exts.count(ext)) { printf("  no content type: %s\n", name.c_str()); ok = false; }
        bool isXml = ext == "xml" || ext == "rels";
        pugi::xml_document x;
        if (isXml && !x.load_buffer(kv.second.data(), kv.second.size())) { printf("  malformed XML: %s\n", name.c_str()); ok = false; }
        // a main part with only the generic xml content type is not recognised by Word
        if (name.rfind("word/", 0) == 0 && ext == "xml" && name.find("/_rels/") == std::string::npos && !overrides.count(name) &&
            name.find("customXml") == std::string::npos) { printf("  word part without override: %s\n", name.c_str()); ok = false; }
        if (ext == "rels") {
            std::string dir = name.substr(0, name.find("_rels/"));
            for (auto r : x.document_element().children("Relationship")) {
                if (!strcmp(r.attribute("TargetMode").value(), "External")) continue;
                std::string t = r.attribute("Target").value();
                std::string full = t[0] == '/' ? t.substr(1) : dir + t;
                if (!parts.count(full)) { printf("  %s points at missing %s\n", name.c_str(), full.c_str()); ok = false; }
            }
        }
    }
    for (auto &o : overrides)
        if (!parts.count(o)) { printf("  override for missing part %s\n", o.c_str()); ok = false; }
    return ok;
}
// ---------- sample document ----------
static const char RED_PNG[] =
    "89504e470d0a1a0a0000000d49484452000000040000000301030000008e3a3c85000000017352474200aece1ce90000000467414d410000b18f0bfc6105"
    "00000006504c5445ff0000ffffff411d3411000000097048597300000ec300000ec301c76fa8640000000b4944415418d3636000010000060001c1e9addd"
    "0000000049454e44ae426082";

static Para P(const Doc &d, int style, std::initializer_list<Run> runs) {
    Para p;
    p.p = d.styles[style].p;
    p.p.style = style;
    p.mark = d.styles[style].c;
    for (auto r : runs) {
        if (r.f.font.empty()) r.f = d.styles[style].c;
        p.runs.push_back(r);
    }
    return p;
}
static Run R(const std::wstring &t, CharFmt f) {
    Run r;
    r.text = t;
    r.f = f;
    return r;
}

static Doc sample() {
    Doc d;
    d.styles = builtinStyles();
    int H1 = styleIndex(d, "heading 1"), H2 = styleIndex(d, "heading 2"), TITLE = styleIndex(d, "Title"), QUOTE = styleIndex(d, "Quote");
    CharFmt n = d.styles[0].c;
    auto with = [&](auto fn) { CharFmt f = n; fn(f); return f; };
    auto add = [&](Para p) { Block b; b.para = std::move(p); d.blocks.push_back(std::move(b)); };
    add(P(d, TITLE, {R(L"Skrivark sample", d.styles[TITLE].c)}));
    add(P(d, H1, {R(L"Heading one", d.styles[H1].c)}));
    add(P(d, 0, {R(L"Plain, ", n), R(L"bold", with([](CharFmt &f) { f.b = true; })), R(L" ", n),
                 R(L"italic", with([](CharFmt &f) { f.i = true; })), R(L" ", n),
                 R(L"double", with([](CharFmt &f) { f.u = U_DOUBLE; })), R(L" ", n),
                 R(L"struck", with([](CharFmt &f) { f.strike = true; })), R(L" ", n),
                 R(L"red", with([](CharFmt &f) { f.color = 0xC00000; })), R(L" ", n),
                 R(L"marked", with([](CharFmt &f) { f.highlight = 0xFFFF00; })), R(L" ", n),
                 R(L"shaded", with([](CharFmt &f) { f.highlight = 0xDDEEFF; })), R(L" E=mc", n),
                 R(L"2", with([](CharFmt &f) { f.va = 1; })), R(L" H", n), R(L"2", with([](CharFmt &f) { f.va = 2; })), R(L"O ", n),
                 R(L"Caps", with([](CharFmt &f) { f.caps = true; })), R(L" ", n),
                 R(L"Small", with([](CharFmt &f) { f.smallCaps = true; })), R(L" ", n),
                 R(L"Georgia 14", with([](CharFmt &f) { f.font = L"Georgia"; f.hps = 28; })), R(L" ", n),
                 R(L"wide", with([](CharFmt &f) { f.spacing = 40; })),
                 R(L" \x00E5\x00E4\x00F6 \x20AC \x03A9 \x4E2D\x6587 tab\there", n)}));
    Para tabs = P(d, 0, {R(L"Name\tPrice\tTotal", n)});
    tabs.p.tabs = {{2880, 1, 0}, {5760, 2, 1}};
    tabs.p.align = 3;
    tabs.p.left = 360;
    tabs.p.right = 720;
    tabs.p.first = 360;
    tabs.p.line = 360;
    tabs.p.before = 120;
    add(tabs);
    Para exact = P(d, 0, {R(L"Exactly 18 pt line spacing, centered, keep with next.", n)});
    exact.p.line = 360;
    exact.p.lineRule = 1;
    exact.p.align = 1;
    exact.p.keepNext = true;
    add(exact);
    auto item = [&](int kind, int level, int num, const wchar_t *t, int suffix = LS_PERIOD) {
        Para p = P(d, 0, {R(t, n)});
        p.p.list = kind;
        p.p.listLevel = level;
        p.p.listNum = num;
        p.p.listSuffix = suffix;
        p.p.left = 720 * (level + 1);
        p.p.first = -360;
        p.p.after = 0;
        add(p);
    };
    item(L_BULLET, 0, 1, L"First bullet");
    item(L_BULLET, 0, 1, L"Second bullet");
    item(L_DECIMAL, 0, 1, L"Step one");
    item(L_DECIMAL, 0, 2, L"Step two");
    item(L_LOWERLETTER, 1, 1, L"Detail a", LS_PAREN);
    item(L_LOWERLETTER, 1, 2, L"Detail b", LS_PAREN);
    item(L_DECIMAL, 0, 3, L"Step three");
    add(P(d, 0, {R(L"Text between lists.", n)}));
    item(L_UPPERROMAN, 0, 1, L"Roman one");
    item(L_UPPERROMAN, 0, 2, L"Roman two");
    add(P(d, QUOTE, {R(L"A quotation.", d.styles[QUOTE].c)}));
    // hyperlink and picture
    Image im;
    for (size_t i = 0; RED_PNG[i] && RED_PNG[i + 1]; i += 2) {
        auto hv = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        im.data += (char)(hv(RED_PNG[i]) * 16 + hv(RED_PNG[i + 1]));
    }
    im.ext = "png";
    im.cx = 600;
    im.cy = 450;
    d.images.push_back(im);
    Run link = R(L"a link", with([](CharFmt &f) { f.color = 0x467886; f.u = U_SINGLE; }));
    link.link = L"https://example.com/a?b=1&c=2";
    Run pic;
    pic.image = 0;
    pic.f = n;
    add(P(d, 0, {R(L"See ", n), link, R(L" and a picture ", n), pic, R(L" inline.", n)}));
    // table
    Block t;
    t.isTable = true;
    for (int r = 0; r < 3; r++) {
        Row row;
        row.left = 0;
        row.gap = 108;
        row.header = false;   // RichEdit has no repeating header rows
        int x = 0;
        for (int c = 0; c < 3; c++) {
            Cell cell;
            x += c == 0 ? 2000 : 2500;
            cell.right = x;
            for (int k = 0; k < 4; k++) cell.border[k] = Border{4, AUTO};
            if (r == 0) cell.shade = 0xD9E2F3;
            if (c == 2 && r == 1) cell.vmerge = 1;
            if (c == 2 && r == 2) cell.vmerge = 2;
            bool merged = c == 2 && r == 2;
            if (c == 1) cell.valign = 1;
            Para p = merged ? P(d, 0, {}) : P(d, 0, {R(L"R" + std::to_wstring(r) + L"C" + std::to_wstring(c), r == 0 ? with([](CharFmt &f) { f.b = true; }) : n)});
            p.p.after = 0;
            p.p.line = 240;
            cell.paras.push_back(p);
            if (r == 1 && c == 0) {
                Para q = P(d, 0, {R(L"second paragraph", n)});
                q.p.after = 0;
                q.p.line = 240;
                cell.paras.push_back(q);
            }
            row.cells.push_back(cell);
        }
        t.rows.push_back(row);
    }
    d.blocks.push_back(t);
    Para br = P(d, 0, {R(L"Before a page break\fafter it\vand a line break.", n)});
    add(br);
    Para pb = P(d, H2, {R(L"Starts a new page", d.styles[H2].c)});
    pb.p.pageBreakBefore = true;
    add(pb);
    Para empty = P(d, 0, {});
    add(empty);
    d.sect.w = 12240;
    d.sect.h = 15840;
    d.sect.left = d.sect.right = 1800;
    return d;
}

static void dump(const Doc &d) {
    for (auto &b : d.blocks) {
        if (b.isTable) {
            printf("TABLE %zu rows\n", b.rows.size());
            for (auto &r : b.rows) {
                printf("  row left %d gap %d:", r.left, r.gap);
                for (auto &c : r.cells) printf(" [%d vm%d %06X]", c.right, c.vmerge, c.shade);
                printf("\n");
                for (auto &c : r.cells)
                    for (auto &p : c.paras) {
                        printf("    | ");
                        for (auto &x : p.runs) printf("%s", show(x.text).c_str());
                        printf("\n");
                    }
            }
            continue;
        }
        printf("P %s (%s)\n", showPara(b.para.p).c_str(), b.para.p.style < (int)d.styles.size() ? d.styles[b.para.p.style].name.c_str() : "?");
        for (auto &r : b.para.runs) printf("   [%s] %s%s%s\n", r.image >= 0 ? "<image>" : show(r.text).c_str(), showFmt(r.f).c_str(), r.link.empty() ? "" : " link=", utf8(r.link).c_str());
    }
    for (auto &s : d.styles) printf("style %s \"%s\" next %d: %s | %s\n", s.id.c_str(), s.name.c_str(), s.next, showPara(s.p).c_str(), showFmt(s.c).c_str());
    printf("section %dx%d margins %d %d %d %d\n", d.sect.w, d.sect.h, d.sect.top, d.sect.right, d.sect.bottom, d.sect.left);
    for (auto &l : d.lost) printf("lost: %s\n", utf8(l).c_str());
    for (auto &k : d.kept) printf("kept: %s\n", utf8(k).c_str());
}

int wmain(int argc, wchar_t **argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (argc == 3 && !wcscmp(argv[1], L"--dump")) {
        Doc d;
        std::wstring err;
        if (!loadDocx(argv[2], d, err)) { printf("error: %s\n", utf8(err).c_str()); return 1; }
        dump(d);
        return 0;
    }
    if (argc == 3 && !wcscmp(argv[1], L"--validate")) {
        std::string bytes;
        if (!readFile(argv[2], bytes)) return 1;
        bool ok = validPackage(bytes);
        printf(ok ? "package ok\n" : "package has problems\n");
        return ok ? 0 : 1;
    }
    Doc a = sample();

    // 1. docx round trip
    std::string zip;
    std::wstring err;
    check(writeDocxBytes(a, zip, err), "write docx");
    Doc b;
    check(readDocxBytes(zip, b, err), "read docx");
    check(sameDoc(a, b), "docx round trip");
    check(b.sect.w == 12240 && b.sect.left == 1800, "section round trip");
    check(b.images.size() == 1 && b.images[0].data == a.images[0].data, "image bytes round trip");

    // 2. docx -> docx keeps everything (second generation is byte-identical in content)
    std::string zip2;
    check(writeDocxBytes(b, zip2, err), "rewrite docx");
    Doc c;
    check(readDocxBytes(zip2, c, err), "reread docx");
    check(sameDoc(b, c), "second docx round trip");
    check(validPackage(zip), "new document package is valid");
    check(validPackage(zip2), "re-saved package (kept parts) is valid");

    // 3. RTF round trip (headings survive RTF; other styles travel in the control)
    Doc r;
    r.styles = a.styles;
    rtfToDoc(docToRtf(a), r);
    check(sameDoc(a, r, false), "rtf round trip");

    // 4. through a real RichEdit control
    HWND re = editorCreate(nullptr, 0, WS_POPUP);
    check(re != nullptr, "create RichEdit");
    if (re) {
        editorSetDoc(re, a);
        Doc e;
        e.styles = a.styles;
        editorGetDoc(re, e);
        check(sameDoc(a, e), "RichEdit round trip");
        check(e.images.size() == 1 && e.images[0].data == a.images[0].data, "pictures keep their original bytes through the editor");
        // and again, from what RichEdit gave back
        editorSetDoc(re, e);
        Doc e2;
        e2.styles = a.styles;
        editorGetDoc(re, e2);
        check(sameDoc(e, e2), "RichEdit second round trip");
        // a transparent picture is shown flattened but must come back with its transparency
        {
            static const char ALPHA_PNG[] = "89504e470d0a1a0a0000000d49484452000000030000000208060000009d74661a000000134944415408d763fccfc0d0c000054c0c48000024350183294f25020000000049454e44ae426082";
            Doc t;
            t.styles = a.styles;
            Image im;
            for (size_t i = 0; ALPHA_PNG[i] && ALPHA_PNG[i + 1]; i += 2) {
                auto hv = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
                im.data += (char)(hv(ALPHA_PNG[i]) * 16 + hv(ALPHA_PNG[i + 1]));
            }
            im.ext = "png";
            im.cx = 45;
            im.cy = 30;
            t.images.push_back(im);
            Run pic;
            pic.image = 0;
            pic.f = t.styles[0].c;
            Block blk;
            blk.para.p = t.styles[0].p;
            blk.para.mark = t.styles[0].c;
            blk.para.runs.push_back(pic);
            t.blocks.push_back(blk);
            std::string flat;
            check(flattenAlpha(im.data, flat), "transparent PNG is flattened for display");
            editorSetDoc(re, t);
            Doc back;
            back.styles = t.styles;
            editorGetDoc(re, back);
            check(back.images.size() == 1 && back.images[0].data == im.data, "transparent picture keeps its original bytes");
        }
        // localized style ids (Swedish Word calls Heading 1 "Rubrik1") must work the same
        Doc sv = a;
        for (auto &s : sv.styles)
            if (int hl = headingLevel(s)) s.id = "Rubrik" + std::to_string(hl);
        editorSetDoc(re, sv);
        Doc e3;
        e3.styles = sv.styles;
        editorGetDoc(re, e3);
        check(sameDoc(sv, e3), "RichEdit round trip with localized style ids");
        DestroyWindow(re);
    }

    if (argc == 2 && !wcscmp(argv[1], L"--rtf")) {
        HWND h = editorCreate(nullptr, 0, WS_POPUP);
        editorSetDoc(h, a);
        printf("%s\n", editorStreamOut(h, SF_RTF).c_str());
    }
    if (argc == 3 && !wcscmp(argv[1], L"--save")) check(saveDocx(argv[2], a, err), "save sample");
    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("all tests passed\n");
    return 0;
}
