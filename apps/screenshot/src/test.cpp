// test.cpp - self-test for logic.cpp, run by build.bat.
#include "logic.h"
#include <cmath>
#include <cstdio>
#include <set>

static int fails = 0, checks = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(c)) fails++, printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
    } while (0)

static bool approx(double a, double b, double eps = 1e-6) { return std::fabs(a - b) < eps; }

int main() {
    // geometry
    CHECK((dragRect({10, 20}, {4, 2}) == Rc{4, 2, 10, 20}));
    CHECK((dragRect({4, 2}, {10, 20}) == Rc{4, 2, 10, 20}));
    CHECK(dragRect({5, 5}, {5, 9}).empty());
    CHECK((intersect({0, 0, 10, 10}, {5, 5, 20, 20}) == Rc{5, 5, 10, 10}));
    CHECK((intersect({0, 0, 10, 10}, {10, 0, 20, 10}) == Rc{}));
    CHECK((unite({}, {1, 2, 3, 4}) == Rc{1, 2, 3, 4}));
    CHECK((unite({0, 0, 2, 2}, {5, 5, 6, 7}) == Rc{0, 0, 6, 7}));
    CHECK((offsetRc({1, 2, 3, 4}, -1, 10) == Rc{0, 12, 2, 14}));
    CHECK((squareFrom({10, 10}, {14, 30}) == Rc{10, 10, 30, 30}));
    CHECK((squareFrom({10, 10}, {0, 12}) == Rc{0, 10, 10, 20}));
    CHECK(Rc({0, 0, 4, 4}).contains(3, 3) && !Rc({0, 0, 4, 4}).contains(4, 0));

    // DPI
    CHECK(dpiScale(10, 96) == 10);
    CHECK(dpiScale(10, 144) == 15);
    CHECK(dpiScale(-10, 144) == -15);
    CHECK(dpiScale(1, 120) == 1);
    CHECK(dpiScale(44, 192) == 88);
    CHECK(dpiScale(7, 168) == 12);  // 12.25 -> 12

    // monitors: a 1920x1080 primary at 100 % and a 2560x1440 one to its left, at negative coordinates
    std::vector<Rc> mons = {{0, 0, 1920, 1080}, {-2560, -200, 0, 1240}};
    CHECK(monitorFor(mons, {100, 100, 500, 500}) == 0);
    CHECK(monitorFor(mons, {-300, 0, 100, 100}) == 1);    // mostly on the left monitor
    CHECK(monitorFor(mons, {5000, 5000, 5100, 5100}) == 0);  // off all: nearest
    CHECK(monitorFor(mons, {-9000, 0, -8000, 10}) == 1);
    CHECK(monitorFor({}, {0, 0, 1, 1}) == -1);

    // window hit test is top-first
    std::vector<Rc> wins = {{100, 100, 200, 200}, {0, 0, 500, 500}};
    CHECK(windowAt(wins, {150, 150}) == 0);
    CHECK(windowAt(wins, {50, 50}) == 1);
    CHECK(windowAt(wins, {600, 50}) == -1);

    // zoom
    CHECK(approx(fitScale(1000, 500, 500, 500), 0.5));
    CHECK(approx(fitScale(100, 100, 500, 500), 1.0));
    CHECK(approx(fitScale(400, 1000, 800, 500), 0.5));
    CHECK(approx(nextZoom(1.0, 1), 1.25) && approx(nextZoom(1.0, -1), 0.75));
    CHECK(approx(nextZoom(0.9, 1), 1.0) && approx(nextZoom(0.9, -1), 0.75));
    CHECK(approx(nextZoom(8.0, 1), 8.0) && approx(nextZoom(0.1, -1), 0.1));

    // snapping and arrows
    double x = 10, y = 1;
    snap45(0, 0, x, y);
    CHECK(approx(y, 0) && approx(x, std::hypot(10, 1)));
    x = 10, y = 9;
    snap45(0, 0, x, y);
    CHECK(approx(x, y));
    double head[6], sx, sy;
    arrowGeometry(0, 0, 100, 0, 4, head, sx, sy);
    CHECK(approx(head[0], 100) && approx(head[1], 0));
    CHECK(approx(head[2], head[4]) && approx(head[3], -head[5]) && head[3] > 0);  // symmetric wings
    CHECK(sx < 100 && sx > head[2] && approx(sy, 0));                          // shaft ends inside the head
    arrowGeometry(5, 5, 5, 5, 4, head, sx, sy);  // zero length must not produce NaN
    CHECK(!std::isnan(head[2]) && !std::isnan(sx));

    // crop
    Picture img(4, 3);
    for (int i = 0; i < 12; i++) img.px[i] = 0xFF000000u | i;
    Picture c = cropView(img.px.data(), 4, 3, {1, 1, 10, 10});
    CHECK(c.w == 3 && c.h == 2 && c.at(0, 0) == (0xFF000000u | 5) && c.at(2, 1) == (0xFF000000u | 11));
    CHECK(cropView(img.px.data(), 4, 3, {5, 5, 6, 6}).empty());

    // pixelate: 2x2 blocks average, pixels outside the rectangle are untouched
    Picture p(5, 4, 0xFF000000u);
    p.at(0, 0) = 0xFF0000FFu;  // blue 255 in the first block
    p.at(4, 3) = 0xFFFFFFFFu;  // outside the rectangle below
    pixelate(p.view(), {0, 0, 4, 4}, 2);
    CHECK(p.at(0, 0) == 0xFF000040u && p.at(1, 1) == 0xFF000040u);  // 255/4 = 63.75 -> 64
    CHECK(p.at(2, 0) == 0xFF000000u);
    CHECK(p.at(4, 3) == 0xFFFFFFFFu);
    Picture q(7, 7);
    for (int i = 0; i < 49; i++) q.px[i] = 0xFF000000u | (uint32_t)(i * 5);
    pixelate(q.view(), {0, 0, 7, 7}, 3);  // partial cells at the edges
    std::set<uint32_t> cell;
    for (int yy = 0; yy < 3; yy++)
        for (int xx = 0; xx < 3; xx++) cell.insert(q.at(xx, yy));
    CHECK(cell.size() == 1);
    CHECK(q.at(6, 6) == (0xFF000000u | 240));  // 1x1 corner cell keeps its value
    CHECK(q.at(6, 0) == q.at(6, 2) && q.at(6, 0) != q.at(5, 0));
    pixelate(q.view(), {-5, -5, 0, 0}, 3);  // nothing to do, must not crash
    pixelate(q.view(), {0, 0, 7, 7}, 0);

    // colour helpers
    CHECK(dimPixel(0xFFFFFFFFu) == 0xFF8C8C8Cu);
    CHECK(flattenOnWhite(0) == 0xFFFFFFFFu);
    CHECK(flattenOnWhite(0xFF123456u) == 0xFF123456u);
    CHECK(flattenOnWhite(0x80800000u) == 0xFFFF7F7Fu);  // half-transparent red over white
    CHECK(unpremultiply(0x80400000u) == 0x80800000u);  // 64 / 128 * 255 = 127.5 -> 128
    CHECK(unpremultiply(0) == 0 && unpremultiply(0xFF010203u) == 0xFF010203u);

    // polygons and freeform
    std::vector<Pt> tri = {{0, 0}, {10, 0}, {0, 10}};
    CHECK(insidePolygon(2, 2, tri) && !insidePolygon(8, 8, tri));
    CHECK((polygonBounds(tri) == Rc{0, 0, 11, 11}));
    Picture f(20, 20, 0xFF00FF00u);
    Picture cut = freeformCut(f.px.data(), 20, 20, {{2, 2}, {12, 2}, {12, 12}, {2, 12}});
    CHECK(cut.w == 11 && cut.h == 11);
    CHECK(cut.at(5, 5) == 0xFF00FF00u && cut.at(0, 0) == 0xFF00FF00u);  // inside, incl. top-left edge
    CHECK(cut.at(10, 10) == 0);                                          // far edge is outside
    Picture tcut = freeformCut(f.px.data(), 20, 20, {{0, 0}, {10, 0}, {0, 10}});
    CHECK(tcut.at(1, 1) == 0xFF00FF00u && tcut.at(9, 9) == 0 && tcut.at(10, 0) == 0);
    int insideCount = 0;
    for (uint32_t v : tcut.px) insideCount += v != 0;
    CHECK(insideCount > 40 && insideCount < 60);  // about half of 10x10
    Picture edge = freeformCut(f.px.data(), 20, 20, {{-5, -5}, {30, -5}, {30, 30}});  // clipped to image
    CHECK(edge.w == 20 && edge.h == 20 && edge.at(19, 0) != 0 && edge.at(0, 19) == 0);

    // clipboard DIB
    Picture d(3, 2, 0xFF0000FFu);
    d.at(0, 0) = 0;  // transparent -> white
    auto dib = packedDib24(d);
    BITMAPINFOHEADER bh;
    memcpy(&bh, dib.data(), sizeof bh);
    CHECK(bh.biWidth == 3 && bh.biHeight == 2 && bh.biBitCount == 24 && bh.biSizeImage == 24);
    CHECK(dib.size() == sizeof bh + 24);
    const uint8_t *top = dib.data() + sizeof bh + 12;  // bottom-up: image row 0 is stored last
    CHECK(top[0] == 255 && top[1] == 255 && top[2] == 255);
    CHECK(top[3] == 255 && top[4] == 0 && top[5] == 0);  // blue, BGR order
    CHECK(top[9] == 0 && top[10] == 0 && top[11] == 0);  // row padding

    // file names
    SYSTEMTIME t{};
    t.wYear = 2026, t.wMonth = 3, t.wDay = 4, t.wHour = 5, t.wMinute = 6, t.wSecond = 7;
    CHECK(captureName(t, L".png", nullptr) == L"Klipp 2026-03-04 050607.png");
    std::set<std::wstring> taken = {L"Klipp 2026-03-04 050607.png", L"Klipp 2026-03-04 050607 (2).png"};
    CHECK(captureName(t, L".png", [&](const std::wstring &n) { return taken.count(n) > 0; }) ==
          L"Klipp 2026-03-04 050607 (3).png");
    CHECK(captureName(t, L".jpg", [&](const std::wstring &n) { return taken.count(n) > 0; }) ==
          L"Klipp 2026-03-04 050607.jpg");

    if (fails) {
        printf("%d of %d checks failed\n", fails, checks);
        return 1;
    }
    printf("all %d checks passed\n", checks);
    return 0;
}
