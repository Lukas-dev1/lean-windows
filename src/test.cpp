// Self-test for the pure logic; build.bat runs it before building the app.
#include "logic.h"

#include <cmath>
#include <cstdio>

static int g_fail = 0, g_count = 0;
#define CHECK(x) \
    do { \
        g_count++; \
        if (!(x)) { \
            g_fail++; \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); \
        } \
    } while (0)
static bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) < eps; }

static void testOrientation() {
    for (int o = 1; o <= 8; o++) {
        CHECK(orientToExif(orientFromExif(o)) == o);
        Orient t = orientFromExif(o);
        CHECK(orientThen(t, orientInverse(t)) == Orient{});
        CHECK(orientThen(orientInverse(t), t) == Orient{});
    }
    Orient cw = { 0, 1 }, ccw = { 0, 3 }, flipH = { 1, 0 };
    CHECK(orientThen(cw, cw) == orientFromExif(3));
    CHECK(orientThen(cw, ccw) == Orient{});
    CHECK(orientThen(orientFromExif(6), cw) == orientFromExif(3));  // 90 then 90 = 180
    CHECK(orientThen(orientFromExif(8), cw) == orientFromExif(1));
    CHECK(orientThen(orientFromExif(1), flipH) == orientFromExif(2));
    CHECK(orientThen(orientFromExif(3), flipH) == orientFromExif(4));  // 180 then mirror = vertical mirror
    // EXIF 5 is transpose, 7 is transverse.
    double x, y;
    affineApply(orientAffine(orientFromExif(5), 40, 30), 10, 3, x, y);
    CHECK(near(x, 3) && near(y, 10));
    affineApply(orientAffine(orientFromExif(7), 40, 30), 0, 0, x, y);
    CHECK(near(x, 30) && near(y, 40));
    // Every orientation maps the source rect exactly onto the oriented rect.
    for (int o = 1; o <= 8; o++) {
        Orient t = orientFromExif(o);
        Affine m = orientAffine(t, 40, 30);
        double W = orientSwaps(t) ? 30 : 40, H = orientSwaps(t) ? 40 : 30, minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
        for (int c = 0; c < 4; c++) {
            affineApply(m, c & 1 ? 40 : 0, c & 2 ? 30 : 0, x, y);
            minx = std::fmin(minx, x), maxx = std::fmax(maxx, x), miny = std::fmin(miny, y), maxy = std::fmax(maxy, y);
        }
        CHECK(near(minx, 0) && near(miny, 0) && near(maxx, W) && near(maxy, H));
        Affine inv = affineInverse(m);
        double bx, by;
        affineApply(m, 7, 11, x, y);
        affineApply(inv, x, y, bx, by);
        CHECK(near(bx, 7) && near(by, 11));
    }
    // Rotate clockwise: the top-left source corner ends up top-right.
    affineApply(orientAffine(cw, 40, 30), 0, 0, x, y);
    CHECK(near(x, 30) && near(y, 0));
}

static void testZoom() {
    CHECK(near(fitZoom(4000, 3000, 800, 600, false), 0.2));
    CHECK(near(fitZoom(100, 50, 800, 600, false), 1));
    CHECK(near(fitZoom(100, 50, 800, 600, true), 8));
    double z = 1, ox = 0, oy = 0;
    zoomAround(z, ox, oy, 2, 100, 50);  // the point under the cursor stays put
    CHECK(near(z, 2) && near(ox, -100) && near(oy, -50));
    double ux = (100 - ox) / z, uy = (50 - oy) / z;
    CHECK(near(ux, 100) && near(uy, 50));
    ox = 500, oy = -9999;
    clampPan(1, 200, 2000, 800, 600, ox, oy);
    CHECK(near(ox, 300) && near(oy, 600 - 2000));
    ox = 10, oy = 10;
    clampPan(1, 1000, 1000, 800, 600, ox, oy);
    CHECK(near(ox, 0) && near(oy, 0));
}

static void testCrop() {
    RectD r = cropDrag({ 10, 10, 50, 50 }, 0, 1000, -1000, 0, 100, 80, 1);
    CHECK(near(r.l, 60) && near(r.t, 0) && near(r.r, 100) && near(r.b, 40));
    r = cropDrag({ 10, 10, 50, 50 }, 5, 20, 5, 0, 100, 80, 1);  // bottom-right, free
    CHECK(near(r.r, 70) && near(r.b, 55) && near(r.l, 10));
    r = cropDrag({ 10, 10, 50, 50 }, 1, 100, 100, 0, 100, 80, 4);  // cannot invert past the min size
    CHECK(near(r.l, 46) && near(r.t, 46));
    r = cropDrag({ 0, 0, 40, 20 }, 5, 40, 0, 2, 100, 80, 1);  // corner keeps 2:1 within bounds
    CHECK(near((r.r - r.l) / (r.b - r.t), 2) && r.r <= 100 && r.b <= 80);
    r = cropDrag({ 20, 20, 60, 40 }, 5, 1000, 1000, 2, 100, 80, 1);
    CHECK(near(r.r, 100) && near(r.b, 60) && near(r.l, 20) && near(r.t, 20));
    r = cropDrag({ 20, 20, 60, 40 }, 6, 0, 10, 2, 100, 80, 1);  // bottom edge grows width around the centre
    CHECK(near(r.b - r.t, 30) && near(r.r - r.l, 60) && near((r.l + r.r) / 2, 40));
    r = cropFitAspect(400, 300, 1);
    CHECK(near(r.l, 50) && near(r.r, 350) && near(r.t, 0) && near(r.b, 300));
    r = cropFitAspect(400, 300, 0);
    CHECK(near(r.r, 400) && near(r.b, 300));
}

static void testSort() {
    std::vector<FileEntry> f = { { L"img10.jpg", 3, 10 }, { L"img2.jpg", 1, 30 }, { L"Img1.jpg", 2, 20 }, { L"b.png", 2, 5 } };
    sortFiles(f, SORT_NAME);
    CHECK(f[0].name == L"b.png" && f[1].name == L"Img1.jpg" && f[2].name == L"img2.jpg" && f[3].name == L"img10.jpg");
    sortFiles(f, SORT_DATE);
    CHECK(f[0].name == L"img10.jpg" && f[1].name == L"b.png" && f[2].name == L"Img1.jpg" && f[3].name == L"img2.jpg");
    sortFiles(f, SORT_SIZE);
    CHECK(f[0].name == L"img2.jpg" && f[3].name == L"b.png");
    std::vector<std::wstring> ex = { L".jpg", L".png" };
    CHECK(hasExtension(L"A.JPG", ex) && hasExtension(L"x.y.png", ex) && !hasExtension(L"jpg", ex) && !hasExtension(L"a.jpeg", ex));
}

static void testColour() {
    float m[5][4];
    adjustMatrix(0, 0, 0, m);
    uint8_t px[8] = { 10, 128, 250, 255, 0, 0, 0, 0 };
    applyMatrixBGRA(px, 2, m);
    CHECK(px[0] == 10 && px[1] == 128 && px[2] == 250 && px[3] == 255 && px[7] == 0);
    adjustMatrix(0, 0, -100, m);  // grey
    uint8_t g[4] = { 0, 0, 255, 255 };
    applyMatrixBGRA(g, 1, m);
    CHECK(g[0] == g[1] && g[1] == g[2] && g[2] == 54);
    adjustMatrix(100, 0, 0, m);
    uint8_t b[4] = { 100, 100, 100, 77 };
    applyMatrixBGRA(b, 1, m);
    CHECK(b[0] == 202 && b[3] == 77);
    adjustMatrix(0, 100, 0, m);
    uint8_t c[4] = { 128, 64, 200, 255 };
    applyMatrixBGRA(c, 1, m);
    CHECK(c[0] == 129 && c[1] == 0 && c[2] == 255);  // pushed away from mid grey
}

static void testGif() {
    GifCanvas c;
    gifReset(c, 4, 2);
    uint32_t red[4] = { 0xFFFF0000, 0xFFFF0000, 0xFFFF0000, 0xFFFF0000 };
    uint32_t hole[2] = { 0x00000000, 0xFF00FF00 };
    gifDraw(c, red, 0, 0, 2, 2, 1);
    CHECK(c.px[0] == 0xFFFF0000 && c.px[5] == 0xFFFF0000 && c.px[2] == 0);
    gifDraw(c, hole, 0, 0, 2, 1, 2);  // transparent pixel keeps what was there
    CHECK(c.px[0] == 0xFFFF0000 && c.px[1] == 0xFF00FF00);
    gifDraw(c, hole, 2, 1, 2, 1, 3);  // previous disposal 2 clears its rect first
    CHECK(c.px[0] == 0 && c.px[1] == 0 && c.px[4] == 0xFFFF0000 && c.px[7] == 0xFF00FF00);
    gifDraw(c, red, 0, 0, 1, 1, 1);  // previous disposal 3 restores the canvas from before it
    CHECK(c.px[7] == 0 && c.px[0] == 0xFFFF0000 && c.px[4] == 0xFFFF0000);
    gifDraw(c, red, -1, -1, 2, 2, 1);  // clipped at the canvas edge
    CHECK(c.px[0] == 0xFFFF0000);
    CHECK(gifDelayMs(0) == 100 && gifDelayMs(1) == 100 && gifDelayMs(4) == 40);
}

static std::vector<uint8_t> jpegWith(const std::vector<uint8_t>& middle) {
    std::vector<uint8_t> f = { 0xFF, 0xD8 };
    f.insert(f.end(), middle.begin(), middle.end());
    const uint8_t sos[] = { 0xFF, 0xDA, 0x00, 0x02, 0x11, 0x22, 0xFF, 0xD9 };
    f.insert(f.end(), sos, sos + sizeof sos);
    return f;
}

static void testJpeg() {
    std::vector<uint8_t> app0 = { 0xFF, 0xE0, 0x00, 0x07, 'J', 'F', 'I', 'F', 0 };
    auto f = jpegWith(app0);
    CHECK(jpegOrientation(f.data(), f.size()) == 0);
    CHECK(jpegSetOrientation(f, 6));
    CHECK(jpegOrientation(f.data(), f.size()) == 6);
    CHECK(f[2] == 0xFF && f[3] == 0xE0 && f[11] == 0xFF && f[12] == 0xE1);  // inserted after JFIF
    CHECK(jpegSetOrientation(f, 3) && jpegOrientation(f.data(), f.size()) == 3);
    CHECK(f.size() == app0.size() + 10 + 36);

    // Little-endian Exif with two IFD entries, orientation second.
    std::vector<uint8_t> le = { 0xFF, 0xE1, 0x00, 0x32, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 0x2A, 0, 8, 0, 0, 0, 2, 0,
                                0x0F, 0x01, 2, 0, 4, 0, 0, 0, 'A', 'B', 'C', 0,
                                0x12, 0x01, 3, 0, 1, 0, 0, 0, 8, 0, 0, 0,
                                0, 0, 0, 0, 0, 0, 0, 0 };
    f = jpegWith(le);
    CHECK(jpegOrientation(f.data(), f.size()) == 8);
    size_t before = f.size();
    CHECK(jpegSetOrientation(f, 1) && f.size() == before && jpegOrientation(f.data(), f.size()) == 1);

    // Exif without an orientation tag cannot be edited in place.
    std::vector<uint8_t> none = { 0xFF, 0xE1, 0x00, 0x1E, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 0x2A, 0, 0, 0, 8, 0, 1,
                                  0x01, 0x0F, 0, 2, 0, 0, 0, 4, 'A', 'B', 'C', 0 };
    f = jpegWith(none);
    CHECK(jpegOrientation(f.data(), f.size()) == 0);
    CHECK(!jpegSetOrientation(f, 6));
    std::vector<uint8_t> png = { 0x89, 'P', 'N', 'G' };
    CHECK(!jpegSetOrientation(png, 6) && jpegOrientation(png.data(), png.size()) == 0);
    std::vector<uint8_t> truncated = { 0xFF, 0xD8, 0xFF, 0xE1, 0x40, 0x00, 'E' };
    CHECK(jpegOrientation(truncated.data(), truncated.size()) == 0);
}

static void testText() {
    CHECK(near(dmsToDecimal(59, 19, 45.48, L'N'), 59.3293, 1e-6));
    CHECK(near(dmsToDecimal(18, 4, 7.2, L'W'), -18.0686666667, 1e-6));
    CHECK(formatCoordinate(59.3293, true) == L"59\x00B0" L"19\x2032" L"45.5\x2033 N");
    CHECK(formatCoordinate(-18.0686666667, false) == L"18\x00B0" L"4\x2032" L"7.2\x2033 W");
    CHECK(formatCoordinate(10.999999999, true) == L"11\x00B0" L"0\x2032" L"0.0\x2033 N");  // rounding carries
    CHECK(formatBytes(512, L',') == L"512 byte");
    CHECK(formatBytes(2048, L',') == L"2 KB");
    CHECK(formatBytes(2516582, L',') == L"2,4 MB");
    CHECK(formatBytes(150ull << 20, L',') == L"150 MB");
    CHECK(formatBytes(3ull << 30, L'.') == L"3.0 GB");
}

int main() {
    testOrientation();
    testZoom();
    testCrop();
    testSort();
    testColour();
    testGif();
    testJpeg();
    testText();
    if (g_fail) {
        std::printf("%d of %d checks failed\n", g_fail, g_count);
        return 1;
    }
    std::printf("all %d checks passed\n", g_count);
    return 0;
}
