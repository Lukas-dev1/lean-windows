// Self-test for the document core: matrices, artwork, writing items, incremental saves, xref validity.
#include "app.h"
#include <objbase.h>
#include <cmath>
#include <cstdio>

static int g_fail = 0, g_count = 0;
#define CHECK(c) do { g_count++; if (!(c)) { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
static bool approx(double a, double b, double eps = 1e-3) { return std::fabs(a - b) < eps; }

static std::wstring tempDir() {
    wchar_t buf[MAX_PATH];
    GetTempPathW(MAX_PATH, buf);
    std::wstring d = std::wstring(buf) + L"dokvy-test-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static std::wstring pageText(FPDF_DOCUMENT doc, int i) {
    FPDF_PAGE p = FPDF_LoadPage(doc, i);
    FPDF_TEXTPAGE t = FPDFText_LoadPage(p);
    int n = FPDFText_CountChars(t);
    std::vector<unsigned short> buf(n + 1);
    FPDFText_GetText(t, 0, n, buf.data());
    FPDFText_ClosePage(t);
    FPDF_ClosePage(p);
    return fromUtf16(buf.data(), n);
}

static FPDF_DOCUMENT makeDoc() {
    FPDF_DOCUMENT d = FPDF_CreateNewDocument();
    FPDF_FONT f = FPDFText_LoadStandardFont(d, "Helvetica");
    for (int i = 0; i < 3; i++) {
        FPDF_PAGE p = FPDFPage_New(d, i, 612, 792);
        FPDF_PAGEOBJECT t = FPDFPageObj_CreateTextObj(d, f, 14);
        std::wstring s = L"Page " + std::to_wstring(i + 1) + L" hello world";
        FPDFText_SetText(t, reinterpret_cast<FPDF_WIDESTRING>(s.c_str()));
        FPDFPageObj_Transform(t, 1, 0, 0, 1, 72, 700);
        FPDFPage_InsertObject(p, t);
        FPDFPage_GenerateContent(p);
        FPDF_ClosePage(p);
    }
    FPDFFont_Close(f);
    return d;
}

static void writeBmp(const std::wstring& path, int w, int h) {
    int row = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + row * h), 0, 0,
                        sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    BITMAPINFOHEADER ih{sizeof ih, w, h, 1, 24, BI_RGB};
    std::vector<BYTE> px((size_t)row * h, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) px[(size_t)y * row + x * 3 + 2] = (BYTE)(x * 255 / w);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n;
    WriteFile(f, &fh, sizeof fh, &n, nullptr);
    WriteFile(f, &ih, sizeof ih, &n, nullptr);
    WriteFile(f, px.data(), (DWORD)px.size(), &n, nullptr);
    CloseHandle(f);
}

static std::vector<char> readAll(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    std::vector<char> v(GetFileSize(f, nullptr));
    DWORD n;
    ReadFile(f, v.data(), (DWORD)v.size(), &n, nullptr);
    CloseHandle(f);
    return v;
}
static void writeAll(const std::wstring& path, const std::vector<char>& v) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n;
    WriteFile(f, v.data(), (DWORD)v.size(), &n, nullptr);
    CloseHandle(f);
}

static std::vector<Item> sampleItems() {
    std::vector<Item> items;
    Item sig;
    sig.kind = IK_ART;
    sig.page = 0;
    sig.art = artFromStrokes({{{0, 0}, {10, 5}, {20, 0}, {30, 8}}, {{5, 10}}}, 1.0f, 2.0f, RGB(0, 0, 160));
    sig.w = sig.art->w, sig.h = sig.art->h;
    sig.color = RGB(0, 0, 160);
    sig.m = matMul(matTranslate(100, 200), {1, 0, 0, -1, 0, 792});  // visual (100,200) on a 792 pt page
    items.push_back(sig);

    auto img = std::make_shared<Art>();
    img->iw = 4, img->ih = 2, img->w = 40, img->h = 20;
    img->bgra.assign(4 * 2 * 4, 0);
    for (size_t i = 0; i < img->bgra.size(); i += 4) img->bgra[i] = 200, img->bgra[i + 3] = (BYTE)(i < 16 ? 255 : 0);
    Item im = sig;
    im.art = img, im.w = 40, im.h = 20;
    items.push_back(im);

    Item t;
    t.kind = IK_TEXT;
    t.page = 0;
    t.text = L"Signed åäö\nline two";
    t.size = 12;
    textMeasure(t);
    t.m = matMul(matTranslate(72, 300), {1, 0, 0, -1, 0, 792});
    items.push_back(t);

    Item g = t;
    g.text = L"Ωμέγα";  // Greek, needs an embedded font
    textMeasure(g);
    g.m = matMul(matTranslate(72, 360), {1, 0, 0, -1, 0, 792});
    items.push_back(g);

    Item ink;
    ink.kind = IK_INK;
    ink.page = 1;
    ink.strokes = {{{0, 0}, {50, 20}, {100, 0}}};
    ink.width = 2;
    ink.color = RGB(200, 0, 0);
    ink.m = matMul(matTranslate(100, 100), {1, 0, 0, -1, 0, 792});
    items.push_back(ink);

    Item hl;
    hl.kind = IK_HIGHLIGHT;
    hl.page = 0;
    hl.rects = {{72, 715, 200, 698}};
    hl.color = RGB(255, 230, 0);
    items.push_back(hl);
    return items;
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    FPDF_LIBRARY_CONFIG cfg{2, nullptr, nullptr, 0};
    FPDF_InitLibraryWithConfig(&cfg);

    // matrices
    Mat m{2, 1, -1, 3, 5, 7};
    Mat r = matMul(m, matInv(m));
    CHECK(approx(r.a, 1) && approx(r.b, 0) && approx(r.c, 0) && approx(r.d, 1) && approx(r.e, 0) && approx(r.f, 0));
    double x, y;
    matApply(matMul(matTranslate(1, 2), matScale(3, 4)), 1, 1, x, y);
    CHECK(approx(x, 6) && approx(y, 12));

    // artwork
    auto st = artFromStrokes({{{0, 0}, {10, 10}, {20, 0}, {30, 10}, {40, 0}}}, 0.5f, 2, RGB(0, 0, 255));
    CHECK(st && st->shapes.size() == 1 && st->shapes[0].segs.size() >= 3);
    CHECK(st && approx(st->w, (40 + 4) * 0.5) && approx(st->h, (10 + 4) * 0.5));
    bool inside = true;
    for (auto& g : st->shapes[0].segs)
        for (int i = 0; i < (g.op == 'C' ? 3 : 1); i++) inside &= g.x[i] >= 0 && g.x[i] <= st->w && g.y[i] >= 0 && g.y[i] <= st->h;
    CHECK(inside);
    CHECK(!artFromStrokes({}, 1, 1, 0));
    auto ty = artFromText(L"Anna Svensson", L"Segoe Script", 0);
    CHECK(ty && ty->shapes.size() == 1 && ty->shapes[0].fill && ty->w > ty->h && ty->shapes[0].segs.size() > 20);
    auto back = artParse(artSerialize(*st));
    CHECK(back && back->shapes.size() == 1 && back->shapes[0].segs.size() == st->shapes[0].segs.size() && back->color == st->color);
    CHECK(back && approx(back->w, st->w, 0.01) && approx(back->shapes[0].segs.back().x[2], st->shapes[0].segs.back().x[2], 0.01));
    Art img;
    img.iw = 3, img.ih = 2, img.w = 30, img.h = 20;
    for (int i = 0; i < 24; i++) img.bgra.push_back((BYTE)(i * 10));
    auto ib = artParse(artSerialize(img));
    CHECK(ib && ib->isImage() && ib->bgra == img.bgra && ib->iw == 3);
    CHECK(!artParse("garbage") && !artParse("DOKVYART 1\nsize 0 0\n"));
    CHECK(artCheck()->shapes.size() == 1 && artCross()->shapes[0].segs.size() == 4);

    Item t1, t2;
    t1.text = L"A", t2.text = L"AAAA\nB";
    textMeasure(t1), textMeasure(t2);
    CHECK(t2.w > 3 * t1.w * 0.9 && approx(t2.h, 2 * kLineGap * 12));

    std::wstring dir = tempDir();

    // full save of a fresh document is structurally valid
    FPDF_DOCUMENT d0 = makeDoc();
    std::vector<char> base = docToMem(d0, FPDF_NO_INCREMENTAL);
    FPDF_CloseDocument(d0);
    std::string why;
    CHECK(!base.empty() && checkXref(base, why));
    std::vector<char> broken = base;
    {
        std::string s(broken.begin(), broken.end());
        size_t p = s.find(" 00000 n");  // first in-use entry: shift its offset
        if (p != std::string::npos) broken[p - 1] = broken[p - 1] == '9' ? '8' : (char)(broken[p - 1] + 1);
        CHECK(!checkXref(broken, why));
    }

    // visual <-> user space, including a rotated page
    {
        auto mem = std::make_shared<std::vector<char>>(base);
        Doc d;
        CHECK(docOpenMem(d, mem, "") == FPDF_ERR_SUCCESS);
        FPDF_PAGE p = FPDF_LoadPage(d.doc, 0);
        Mat v = pageVisualToUser(p);
        matApply(v, 0, 0, x, y);
        CHECK(approx(x, 0, 0.01) && approx(y, 792, 0.01));
        FPDFPage_SetRotation(p, 1);
        FPDF_ClosePage(p);
        p = FPDF_LoadPage(d.doc, 0);
        CHECK(approx(FPDF_GetPageWidthF(p), 792) && approx(FPDF_GetPageHeightF(p), 612));
        v = pageVisualToUser(p);
        matApply(v, 0, 0, x, y);
        CHECK(approx(x, 0, 0.01) && approx(y, 0, 0.01));
        matApply(v, 792, 0, x, y);
        CHECK(approx(x, 0, 0.01) && approx(y, 792, 0.01));
        FPDF_ClosePage(p);
        docClose(d);
    }

    // items written as an incremental update into a file that is open while it is replaced
    std::wstring path = dir + L"\\doc.pdf";
    writeAll(path, base);
    {
        Doc d;
        CHECK(docOpenFile(d, path, "") == FPDF_ERR_SUCCESS && d.canIncremental);
        auto items = sampleItems();
        CHECK(applyItems(d.doc, items));
        std::wstring err;
        CHECK(docWriteFile(d.doc, FPDF_INCREMENTAL, path, err));
        docClose(d);
        std::vector<char> out = readAll(path);
        CHECK(out.size() > base.size() && memcmp(out.data(), base.data(), base.size()) == 0);
        why.clear();
        CHECK(checkXref(out, why));
        if (!why.empty()) printf("  xref: %s\n", why.c_str());
        Doc e;
        CHECK(docOpenFile(e, path, "") == FPDF_ERR_SUCCESS);
        CHECK(FPDF_GetPageCount(e.doc) == 3);
        std::wstring t = pageText(e.doc, 0);
        CHECK(t.find(L"Signed åäö") != std::wstring::npos && t.find(L"line two") != std::wstring::npos);
        CHECK(t.find(L"Ωμέγα") != std::wstring::npos);
        FPDF_PAGE p0 = FPDF_LoadPage(e.doc, 0), p1 = FPDF_LoadPage(e.doc, 1);
        CHECK(FPDFPage_CountObjects(p0) >= 1 + 1 + 1 + 3);  // original text, image, signature path, three text lines
        CHECK(FPDFPage_GetAnnotCount(p0) == 1 && FPDFPage_GetAnnotCount(p1) == 1);
        FPDF_ANNOTATION a = FPDFPage_GetAnnot(p1, 0);
        CHECK(FPDFAnnot_GetSubtype(a) == FPDF_ANNOT_INK && FPDFAnnot_GetInkListCount(a) == 1);
        CHECK(FPDFAnnot_GetObjectCount(a) == 1);  // has an appearance
        FPDFPage_CloseAnnot(a);
        a = FPDFPage_GetAnnot(p0, 0);
        CHECK(FPDFAnnot_GetSubtype(a) == FPDF_ANNOT_HIGHLIGHT && FPDFAnnot_CountAttachmentPoints(a) == 1);
        FPDFPage_CloseAnnot(a);
        // the signature lands where it was placed: visual (100,200) -> user (100, 592) and below/right of it
        bool found = false;
        for (int i = 0; i < FPDFPage_CountObjects(p0); i++) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p0, i);
            float l, b, rr, tt;
            if (FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_PATH && FPDFPageObj_GetBounds(o, &l, &b, &rr, &tt))
                found |= l >= 99 && tt <= 593 && rr < 140 && b > 560;
        }
        CHECK(found);
        FPDF_ClosePage(p0), FPDF_ClosePage(p1);

        // a second incremental save stacks on top of the first
        std::vector<char> first = readAll(path);
        FPDF_PAGE p2 = FPDF_LoadPage(e.doc, 2);
        FPDFPage_SetRotation(p2, 2);
        FPDF_ClosePage(p2);
        CHECK(docWriteFile(e.doc, FPDF_INCREMENTAL, path, err));
        docClose(e);
        std::vector<char> second = readAll(path);
        CHECK(second.size() > first.size() && memcmp(second.data(), first.data(), first.size()) == 0 && checkXref(second, why));
        Doc g;
        CHECK(docOpenFile(g, path, "") == FPDF_ERR_SUCCESS);
        FPDF_PAGE q = FPDF_LoadPage(g.doc, 2);
        CHECK(FPDFPage_GetRotation(q) == 2);
        FPDF_ClosePage(q);
        docClose(g);
    }

    // page tools: move, delete, import
    {
        auto mem = std::make_shared<std::vector<char>>(base);
        Doc d;
        docOpenMem(d, mem, "");
        int order[] = {2};
        CHECK(FPDF_MovePages(d.doc, order, 1, 0));
        CHECK(pageText(d.doc, 0).find(L"Page 3") == 0);
        FPDFPage_Delete(d.doc, 1);
        CHECK(FPDF_GetPageCount(d.doc) == 2 && pageText(d.doc, 1).find(L"Page 2") == 0);
        FPDF_DOCUMENT other = FPDF_LoadMemDocument64(base.data(), base.size(), nullptr);
        CHECK(FPDF_ImportPages(d.doc, other, "1-2", 1));
        CHECK(FPDF_GetPageCount(d.doc) == 4 && pageText(d.doc, 2).find(L"Page 2") == 0);
        FPDF_CloseDocument(other);
        std::vector<char> out = docToMem(d.doc, FPDF_INCREMENTAL);
        CHECK(checkXref(out, why) && memcmp(out.data(), base.data(), base.size()) == 0);
        docClose(d);
        FPDF_DOCUMENT re = FPDF_LoadMemDocument64(out.data(), out.size(), nullptr);
        CHECK(re && FPDF_GetPageCount(re) == 4 && pageText(re, 0).find(L"Page 3") == 0);
        if (re) FPDF_CloseDocument(re);
    }

    // pictures -> PDF
    {
        std::wstring bmp = dir + L"\\pic.bmp";
        writeBmp(bmp, 40, 20);
        CHECK(isImageFile(bmp) && !isImageFile(dir + L"\\x.pdf"));
        std::wstring err;
        FPDF_DOCUMENT d = imagesToPdf({bmp, bmp}, err);
        CHECK(d && FPDF_GetPageCount(d) == 2);
        if (d) {
            FPDF_PAGE p = FPDF_LoadPage(d, 0);
            CHECK(approx(FPDF_GetPageWidthF(p), 841.89, 0.01));  // landscape picture -> landscape A4
            CHECK(FPDFPage_CountObjects(p) == 1 && FPDFPageObj_GetType(FPDFPage_GetObject(p, 0)) == FPDF_PAGEOBJ_IMAGE);
            FPDF_ClosePage(p);
            std::vector<char> out = docToMem(d, FPDF_NO_INCREMENTAL);
            CHECK(checkXref(out, why));
            FPDF_CloseDocument(d);
        }
        CHECK(!imagesToPdf({dir + L"\\missing.png"}, err) && !err.empty());
        // a photo of a signature: dark ink on light paper -> transparent paper, cropped to the ink
        std::wstring scan = dir + L"\\scan.bmp";
        {
            int w = 60, h = 30, row = (w * 3 + 3) & ~3;
            BITMAPFILEHEADER fh{0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + row * h), 0, 0,
                                sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
            BITMAPINFOHEADER ih{sizeof ih, w, h, 1, 24, BI_RGB};
            std::vector<BYTE> px((size_t)row * h, 240);
            for (int px0 = 20; px0 < 40; px0++)
                for (int py0 = 10; py0 < 14; py0++) px[(size_t)py0 * row + px0 * 3] = px[(size_t)py0 * row + px0 * 3 + 1] = px[(size_t)py0 * row + px0 * 3 + 2] = 20;
            HANDLE f = CreateFileW(scan.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD n;
            WriteFile(f, &fh, sizeof fh, &n, nullptr);
            WriteFile(f, &ih, sizeof ih, &n, nullptr);
            WriteFile(f, px.data(), (DWORD)px.size(), &n, nullptr);
            CloseHandle(f);
        }
        auto sig = artFromImage(scan, true);
        CHECK(sig && sig->iw == 20 + 4 && sig->ih == 4 + 4);  // the ink plus a 2 px margin
        CHECK(sig && sig->bgra[3] == 0 && sig->bgra[((size_t)3 * sig->iw + 5) * 4 + 3] == 255);
        auto whole = artFromImage(scan, false);
        CHECK(whole && whole->iw == 60 && whole->ih == 30);
        CHECK(!artFromImage(dir + L"\\missing.png", true));
        DeleteFileW(scan.c_str());
        DeleteFileW(bmp.c_str());
    }

    DeleteFileW(path.c_str());
    RemoveDirectoryW(dir.c_str());
    FPDF_DestroyLibrary();
    if (g_fail) {
        printf("%d of %d checks failed\n", g_fail, g_count);
        return 1;
    }
    printf("all %d checks passed\n", g_count);
    return 0;
}
