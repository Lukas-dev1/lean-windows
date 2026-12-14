// logic.cpp - see logic.h.
#include "logic.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

Rc dragRect(Pt a, Pt b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
}

Rc intersect(const Rc &a, const Rc &b) {
    Rc r{std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
    return r.empty() ? Rc{} : r;
}

Rc unite(const Rc &a, const Rc &b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return {std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b)};
}

Rc offsetRc(const Rc &r, int dx, int dy) { return {r.l + dx, r.t + dy, r.r + dx, r.b + dy}; }
Rc inflateRc(const Rc &r, int d) { return {r.l - d, r.t - d, r.r + d, r.b + d}; }

Rc squareFrom(Pt a, Pt b) {
    int dx = b.x - a.x, dy = b.y - a.y;
    int s = std::max(std::abs(dx), std::abs(dy));
    Pt e{a.x + (dx < 0 ? -s : s), a.y + (dy < 0 ? -s : s)};
    return dragRect(a, e);
}

int dpiScale(int v, int dpi) {
    long long n = (long long)v * dpi;
    return (int)(n >= 0 ? (n + 48) / 96 : -((-n + 48) / 96));
}

int monitorFor(const std::vector<Rc> &mons, const Rc &r) {
    int best = -1;
    long long bestArea = 0;
    for (size_t i = 0; i < mons.size(); i++) {
        Rc x = intersect(mons[i], r);
        long long a = (long long)x.w() * x.h();
        if (a > bestArea) bestArea = a, best = (int)i;
    }
    if (best >= 0 || mons.empty()) return best;
    double cx = (r.l + r.r) / 2.0, cy = (r.t + r.b) / 2.0, bestD = 1e300;
    for (size_t i = 0; i < mons.size(); i++) {
        double dx = std::max({mons[i].l - cx, 0.0, cx - mons[i].r});
        double dy = std::max({mons[i].t - cy, 0.0, cy - mons[i].b});
        double d = dx * dx + dy * dy;
        if (d < bestD) bestD = d, best = (int)i;
    }
    return best;
}

int windowAt(const std::vector<Rc> &wins, Pt p) {
    for (size_t i = 0; i < wins.size(); i++)
        if (wins[i].contains(p.x, p.y)) return (int)i;
    return -1;
}

double fitScale(int iw, int ih, int aw, int ah) {
    if (iw <= 0 || ih <= 0 || aw <= 0 || ah <= 0) return 1.0;
    return std::min({1.0, (double)aw / iw, (double)ah / ih});
}

static const double ZOOMS[] = {0.1, 0.125, 0.167, 0.25, 0.333, 0.5, 0.667, 0.75, 1.0,
                               1.25, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0};

double nextZoom(double z, int dir) {
    const int n = (int)(sizeof ZOOMS / sizeof ZOOMS[0]);
    if (dir > 0) {
        for (int i = 0; i < n; i++)
            if (ZOOMS[i] > z * 1.001) return ZOOMS[i];
        return ZOOMS[n - 1];
    }
    for (int i = n - 1; i >= 0; i--)
        if (ZOOMS[i] < z * 0.999) return ZOOMS[i];
    return ZOOMS[0];
}

void snap45(double x1, double y1, double &x2, double &y2) {
    double dx = x2 - x1, dy = y2 - y1, len = std::hypot(dx, dy);
    if (len == 0) return;
    const double step = 3.14159265358979323846 / 4;
    double a = std::round(std::atan2(dy, dx) / step) * step;
    x2 = x1 + std::cos(a) * len;
    y2 = y1 + std::sin(a) * len;
    if (std::fabs(x2 - x1) < 1e-9) x2 = x1;
    if (std::fabs(y2 - y1) < 1e-9) y2 = y1;
}

void arrowGeometry(double x1, double y1, double x2, double y2, double width, double head[6],
                   double &shaftX, double &shaftY) {
    double dx = x2 - x1, dy = y2 - y1, len = std::hypot(dx, dy);
    double ux = len > 0 ? dx / len : 1, uy = len > 0 ? dy / len : 0;
    double hl = std::min(std::max(width * 3.2, 10.0), std::max(len * 0.6, 1.0));  // head length
    double hw = hl * 0.62;                                                      // half the head width
    double bx = x2 - ux * hl, by = y2 - uy * hl;
    head[0] = x2, head[1] = y2;
    head[2] = bx - uy * hw, head[3] = by + ux * hw;
    head[4] = bx + uy * hw, head[5] = by - ux * hw;
    shaftX = x2 - ux * hl * 0.6, shaftY = y2 - uy * hl * 0.6;
}

Picture cropView(const uint32_t *px, int w, int h, Rc r) {
    r = intersect(r, {0, 0, w, h});
    Picture out(r.w(), r.h());
    for (int y = 0; y < out.h; y++)
        std::copy(px + (size_t)(r.t + y) * w + r.l, px + (size_t)(r.t + y) * w + r.r,
                  out.px.begin() + (size_t)y * out.w);
    return out;
}

void pixelate(ImgView img, Rc r, int block) {
    r = intersect(r, {0, 0, img.w, img.h});
    if (r.empty() || block < 1) return;
    for (int by = r.t; by < r.b; by += block)
        for (int bx = r.l; bx < r.r; bx += block) {
            int ex = std::min(bx + block, r.r), ey = std::min(by + block, r.b);
            unsigned long long s[4] = {0, 0, 0, 0}, n = (unsigned long long)(ex - bx) * (ey - by);
            for (int y = by; y < ey; y++)
                for (int x = bx; x < ex; x++) {
                    uint32_t c = img.px[(size_t)y * img.w + x];
                    for (int k = 0; k < 4; k++) s[k] += (c >> (8 * k)) & 0xFF;
                }
            uint32_t avg = 0;
            for (int k = 0; k < 4; k++) avg |= (uint32_t)((s[k] + n / 2) / n) << (8 * k);
            for (int y = by; y < ey; y++)
                std::fill(img.px + (size_t)y * img.w + bx, img.px + (size_t)y * img.w + ex, avg);
        }
}

uint32_t dimPixel(uint32_t c) {
    uint32_t b = c & 0xFF, g = (c >> 8) & 0xFF, r = (c >> 16) & 0xFF;
    return 0xFF000000u | ((r * 140 / 255) << 16) | ((g * 140 / 255) << 8) | (b * 140 / 255);
}

uint32_t flattenOnWhite(uint32_t c) {
    uint32_t a = c >> 24, inv = 255 - a, out = 0xFF000000u;
    for (int k = 0; k < 3; k++) {
        uint32_t v = ((c >> (8 * k)) & 0xFF) + inv;  // premultiplied colour + white * (1 - alpha)
        out |= std::min(v, 255u) << (8 * k);
    }
    return out;
}

uint32_t unpremultiply(uint32_t c) {
    uint32_t a = c >> 24;
    if (a == 255) return c;
    if (a == 0) return 0;
    uint32_t out = a << 24;
    for (int k = 0; k < 3; k++) {
        uint32_t v = (((c >> (8 * k)) & 0xFF) * 255 + a / 2) / a;
        out |= std::min(v, 255u) << (8 * k);
    }
    return out;
}

bool insidePolygon(double x, double y, const std::vector<Pt> &poly) {
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        double xi = poly[i].x, yi = poly[i].y, xj = poly[j].x, yj = poly[j].y;
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) in = !in;
    }
    return in;
}

Rc polygonBounds(const std::vector<Pt> &poly) {
    if (poly.empty()) return {};
    Rc r{poly[0].x, poly[0].y, poly[0].x + 1, poly[0].y + 1};
    for (const Pt &p : poly) r = unite(r, {p.x, p.y, p.x + 1, p.y + 1});
    return r;
}

Picture freeformCut(const uint32_t *px, int w, int h, const std::vector<Pt> &poly) {
    Rc b = intersect(polygonBounds(poly), {0, 0, w, h});
    Picture out = cropView(px, w, h, b);
    // Scanline fill: collect crossings once per row instead of testing every pixel.
    std::vector<double> xs;
    for (int y = 0; y < out.h; y++) {
        double sy = b.t + y;
        xs.clear();
        for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
            double yi = poly[i].y, yj = poly[j].y;
            if ((yi > sy) != (yj > sy))
                xs.push_back((poly[j].x - poly[i].x) * (sy - yi) / (yj - yi) + poly[i].x);
        }
        std::sort(xs.begin(), xs.end());
        uint32_t *row = out.px.data() + (size_t)y * out.w;
        int x = 0;
        for (size_t k = 0; k + 1 < xs.size(); k += 2) {
            int from = (int)std::ceil(xs[k]) - b.l, to = (int)std::ceil(xs[k + 1]) - b.l;  // [from, to)
            from = std::clamp(from, 0, out.w), to = std::clamp(to, 0, out.w);
            std::fill(row + x, row + std::max(x, from), 0u);
            x = std::max(x, to);
        }
        std::fill(row + x, row + out.w, 0u);
    }
    return out;
}

std::vector<uint8_t> packedDib24(const Picture &img) {
    int stride = (img.w * 3 + 3) & ~3;
    std::vector<uint8_t> out(sizeof(BITMAPINFOHEADER) + (size_t)stride * img.h);
    BITMAPINFOHEADER bh{};
    bh.biSize = sizeof bh;
    bh.biWidth = img.w;
    bh.biHeight = img.h;  // bottom-up
    bh.biPlanes = 1;
    bh.biBitCount = 24;
    bh.biCompression = BI_RGB;
    bh.biSizeImage = (DWORD)(stride * img.h);
    memcpy(out.data(), &bh, sizeof bh);
    for (int y = 0; y < img.h; y++) {
        uint8_t *row = out.data() + sizeof bh + (size_t)(img.h - 1 - y) * stride;
        for (int x = 0; x < img.w; x++) {
            uint32_t c = flattenOnWhite(img.at(x, y));
            row[x * 3] = (uint8_t)c, row[x * 3 + 1] = (uint8_t)(c >> 8), row[x * 3 + 2] = (uint8_t)(c >> 16);
        }
    }
    return out;
}

std::wstring captureName(const SYSTEMTIME &t, const std::wstring &ext,
                         const std::function<bool(const std::wstring &)> &exists) {
    wchar_t base[64];
    swprintf(base, 64, L"Klipp %04u-%02u-%02u %02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour,
             t.wMinute, t.wSecond);
    std::wstring name = base + ext;
    for (int n = 2; exists && exists(name) && n < 10000; n++)
        name = std::wstring(base) + L" (" + std::to_wstring(n) + L")" + ext;
    return name;
}
