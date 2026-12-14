// logic.h - pure helpers for Klipp (geometry, DPI, pixel operations, file naming).
// Nothing here touches windows or the screen, so test.cpp can check it all.
#pragma once
#include <windows.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct Pt { int x = 0, y = 0; };

// Half-open pixel rectangle [l, r) x [t, b).
struct Rc {
    int l = 0, t = 0, r = 0, b = 0;
    int w() const { return r - l; }
    int h() const { return b - t; }
    bool empty() const { return r <= l || b <= t; }
    bool contains(int x, int y) const { return x >= l && x < r && y >= t && y < b; }
    bool operator==(const Rc &o) const { return l == o.l && t == o.t && r == o.r && b == o.b; }
};

Rc dragRect(Pt a, Pt b);                 // rectangle spanned by a mouse drag, either direction
Rc intersect(const Rc &a, const Rc &b);  // empty {0,0,0,0} when they don't overlap
Rc unite(const Rc &a, const Rc &b);      // bounding box; an empty side is ignored
Rc offsetRc(const Rc &r, int dx, int dy);
Rc inflateRc(const Rc &r, int d);
Rc squareFrom(Pt a, Pt b);               // Shift-drag: square anchored at a, toward b

int dpiScale(int v, int dpi);            // v at 96 dpi -> v at dpi, rounded half away from zero
int monitorFor(const std::vector<Rc> &mons, const Rc &r);  // most overlap, else nearest; -1 if none
int windowAt(const std::vector<Rc> &wins, Pt p);           // first (topmost) containing p, -1 if none

double fitScale(int iw, int ih, int aw, int ah);  // largest scale <= 1 that fits the image in the area
double nextZoom(double z, int dir);               // next step up (dir > 0) or down, 0.1 .. 8

// Snap the end of a line to the nearest 45 degree direction (Shift while drawing an arrow).
void snap45(double x1, double y1, double &x2, double &y2);

// Arrow geometry: head = {tipX, tipY, leftX, leftY, rightX, rightY}; the shaft should end at
// (shaftX, shaftY) so a thick line doesn't poke through the tip.
void arrowGeometry(double x1, double y1, double x2, double y2, double width, double head[6],
                   double &shaftX, double &shaftY);

// 32-bit premultiplied BGRA pixels, top-down rows.
struct ImgView {
    uint32_t *px = nullptr;
    int w = 0, h = 0;
};
struct Picture {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    Picture() = default;
    Picture(int W, int H, uint32_t fill = 0) : w(W), h(H), px((size_t)W * H, fill) {}
    bool empty() const { return w <= 0 || h <= 0; }
    uint32_t &at(int x, int y) { return px[(size_t)y * w + x]; }
    uint32_t at(int x, int y) const { return px[(size_t)y * w + x]; }
    ImgView view() { return {px.data(), w, h}; }
};

Picture cropView(const uint32_t *px, int w, int h, Rc r);  // copy of r clipped to the image
void pixelate(ImgView img, Rc r, int block);           // average each block-sized cell of r
uint32_t dimPixel(uint32_t c);                         // darkened copy for the capture overlay
uint32_t flattenOnWhite(uint32_t premul);              // opaque colour as seen over white
uint32_t unpremultiply(uint32_t premul);               // straight-alpha BGRA for encoders

bool insidePolygon(double x, double y, const std::vector<Pt> &poly);
Rc polygonBounds(const std::vector<Pt> &poly);  // pixel bounds, half-open
// Freeform capture: crop to the polygon's bounds and clear everything outside it.
Picture freeformCut(const uint32_t *px, int w, int h, const std::vector<Pt> &poly);

// CF_DIB clipboard data: BITMAPINFOHEADER + bottom-up 24-bit rows, flattened on white.
std::vector<uint8_t> packedDib24(const Picture &img);

// "Klipp 2026-12-14 153012.png", then " (2)", " (3)"... while exists() says the name is taken.
std::wstring captureName(const SYSTEMTIME &t, const std::wstring &ext,
                         const std::function<bool(const std::wstring &)> &exists);
