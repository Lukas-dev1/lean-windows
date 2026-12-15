#include "logic.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

// ---- orientation -------------------------------------------------------------------
// Each element is the 2x2 integer matrix R^rot * M^flip acting on column vectors in
// y-down screen coordinates; R = quarter turn clockwise, M = horizontal mirror.
struct Mat2 {
    int a, b, c, d;  // [a b; c d]
    bool operator==(const Mat2&) const = default;
};
static Mat2 mul(Mat2 x, Mat2 y) {
    return { x.a * y.a + x.b * y.c, x.a * y.b + x.b * y.d, x.c * y.a + x.d * y.c, x.c * y.b + x.d * y.d };
}
static Mat2 toMat(Orient t) {
    Mat2 m = t.flip ? Mat2{ -1, 0, 0, 1 } : Mat2{ 1, 0, 0, 1 };
    for (int i = 0; i < (t.rot & 3); i++) m = mul(Mat2{ 0, -1, 1, 0 }, m);
    return m;
}
static Orient fromMat(Mat2 m) {
    for (int f = 0; f < 2; f++)
        for (int r = 0; r < 4; r++)
            if (toMat({ f, r }) == m) return { f, r };
    return {};
}

static const Orient kExif[9] = { {}, { 0, 0 }, { 1, 0 }, { 0, 2 }, { 1, 2 }, { 1, 3 }, { 0, 1 }, { 1, 1 }, { 0, 3 } };

Orient orientFromExif(int o) { return o >= 1 && o <= 8 ? kExif[o] : Orient{}; }
int orientToExif(Orient t) {
    t.rot &= 3;
    for (int i = 1; i <= 8; i++)
        if (kExif[i] == t) return i;
    return 1;
}
Orient orientThen(Orient first, Orient then) { return fromMat(mul(toMat(then), toMat(first))); }
Orient orientInverse(Orient t) {
    Mat2 m = toMat(t);
    return fromMat({ m.a, m.c, m.b, m.d });  // orthogonal: inverse = transpose
}

Affine orientAffine(Orient t, double w, double h) {
    Affine m;
    if (t.flip) m = { -1, 0, 0, 1, w, 0 };
    double cw = w, ch = h;
    for (int i = 0; i < (t.rot & 3); i++) {  // (x, y) -> (ch - y, x), size becomes (ch, cw)
        m = { -m.b, m.a, -m.d, m.c, ch - m.f, m.e };
        std::swap(cw, ch);
    }
    return m;
}
Affine affineInverse(const Affine& m) {
    double det = m.a * m.d - m.b * m.c;
    if (det == 0) return {};
    Affine r{ m.d / det, -m.b / det, -m.c / det, m.a / det, 0, 0 };
    r.e = -(r.a * m.e + r.c * m.f);
    r.f = -(r.b * m.e + r.d * m.f);
    return r;
}
void affineApply(const Affine& m, double x, double y, double& ox, double& oy) {
    ox = m.a * x + m.c * y + m.e;
    oy = m.b * x + m.d * y + m.f;
}

// ---- zoom and pan ----------------------------------------------------------------------
double fitZoom(double iw, double ih, double vw, double vh, bool upscale) {
    if (iw <= 0 || ih <= 0 || vw <= 0 || vh <= 0) return 1;
    double z = std::min(vw / iw, vh / ih);
    return upscale ? z : std::min(z, 1.0);
}
void zoomAround(double& zoom, double& ox, double& oy, double newZoom, double px, double py) {
    double ux = (px - ox) / zoom, uy = (py - oy) / zoom;
    zoom = newZoom;
    ox = px - ux * newZoom;
    oy = py - uy * newZoom;
}
static void clampAxis(double size, double view, double& o) {
    if (size <= view) o = (view - size) / 2;
    else o = std::clamp(o, view - size, 0.0);
}
void clampPan(double zoom, double iw, double ih, double vw, double vh, double& ox, double& oy) {
    clampAxis(iw * zoom, vw, ox);
    clampAxis(ih * zoom, vh, oy);
}

// ---- crop ---------------------------------------------------------------------------
RectD cropFitAspect(double maxW, double maxH, double aspect) {
    if (aspect <= 0) return { 0, 0, maxW, maxH };
    double w = maxW, h = w / aspect;
    if (h > maxH) h = maxH, w = h * aspect;
    return { (maxW - w) / 2, (maxH - h) / 2, (maxW + w) / 2, (maxH + h) / 2 };
}

RectD cropDrag(RectD s, int handle, double dx, double dy, double aspect, double maxW, double maxH, double minSize) {
    RectD r = s;
    if (handle == 0) {
        double w = s.r - s.l, h = s.b - s.t;
        r.l = std::clamp(s.l + dx, 0.0, maxW - w);
        r.t = std::clamp(s.t + dy, 0.0, maxH - h);
        r.r = r.l + w;
        r.b = r.t + h;
        return r;
    }
    bool L = handle == 1 || handle == 7 || handle == 8, R = handle >= 3 && handle <= 5;
    bool T = handle >= 1 && handle <= 3, B = handle >= 5 && handle <= 7;
    if (L) r.l = std::clamp(s.l + dx, 0.0, s.r - minSize);
    if (R) r.r = std::clamp(s.r + dx, s.l + minSize, maxW);
    if (T) r.t = std::clamp(s.t + dy, 0.0, s.b - minSize);
    if (B) r.b = std::clamp(s.b + dy, s.t + minSize, maxH);
    if (aspect <= 0) return r;

    double w = r.r - r.l, h = r.b - r.t;
    if ((L || R) && (T || B)) {
        if (w / h > aspect) w = h * aspect;
        else h = w / aspect;
    } else if (L || R) h = w / aspect;
    else w = h * aspect;
    double cx = (s.l + s.r) / 2, cy = (s.t + s.b) / 2;
    double maxw = L ? s.r : R ? maxW - s.l : 2 * std::min(cx, maxW - cx);
    double maxh = T ? s.b : B ? maxH - s.t : 2 * std::min(cy, maxH - cy);
    if (w > maxw) w = maxw, h = w / aspect;
    if (h > maxh) h = maxh, w = h * aspect;
    if (L) r.l = s.r - w, r.r = s.r;
    else if (R) r.l = s.l, r.r = s.l + w;
    else r.l = cx - w / 2, r.r = cx + w / 2;
    if (T) r.t = s.b - h, r.b = s.b;
    else if (B) r.t = s.t, r.b = s.t + h;
    else r.t = cy - h / 2, r.b = cy + h / 2;
    return r;
}

// ---- folder order ---------------------------------------------------------------------
void sortFiles(std::vector<FileEntry>& files, int mode) {
    auto byName = [](const FileEntry& a, const FileEntry& b) { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0; };
    std::stable_sort(files.begin(), files.end(), [&](const FileEntry& a, const FileEntry& b) {
        if (mode == SORT_DATE && a.mtime != b.mtime) return a.mtime > b.mtime;
        if (mode == SORT_SIZE && a.size != b.size) return a.size > b.size;
        return byName(a, b);
    });
}
bool hasExtension(const std::wstring& name, const std::vector<std::wstring>& exts) {
    size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring e = name.substr(dot);
    for (auto& ch : e) ch = (wchar_t)std::towlower(ch);
    return std::find(exts.begin(), exts.end(), e) != exts.end();
}

// ---- colour adjustment -------------------------------------------------------------------
void adjustMatrix(int brightness, int contrast, int saturation, float m[5][4]) {
    const double lw[3] = { 0.2126, 0.7152, 0.0722 };
    double s = 1 + saturation / 100.0, k = std::pow(3.0, contrast / 100.0), off = brightness / 100.0 * 0.4;
    std::memset(m, 0, sizeof(float) * 20);
    for (int i = 0; i < 3; i++)
        for (int c = 0; c < 3; c++) m[i][c] = (float)((lw[i] * (1 - s) + (i == c ? s : 0)) * k);
    m[3][3] = 1;
    for (int c = 0; c < 3; c++) m[4][c] = (float)(0.5 * (1 - k) + off);
}
void applyMatrixBGRA(uint8_t* px, size_t pixels, const float m[5][4]) {
    for (size_t i = 0; i < pixels; i++, px += 4) {
        float in[4] = { px[2] / 255.f, px[1] / 255.f, px[0] / 255.f, px[3] / 255.f };
        float out[4];
        for (int c = 0; c < 4; c++)
            out[c] = in[0] * m[0][c] + in[1] * m[1][c] + in[2] * m[2][c] + in[3] * m[3][c] + m[4][c];
        auto to8 = [](float v) { return (uint8_t)std::lround(std::clamp(v, 0.f, 1.f) * 255); };
        px[2] = to8(out[0]), px[1] = to8(out[1]), px[0] = to8(out[2]), px[3] = to8(out[3]);
    }
}

// ---- GIF ----------------------------------------------------------------------------------
void gifReset(GifCanvas& c, int w, int h) {
    c = GifCanvas{};
    c.w = w, c.h = h;
    c.px.assign((size_t)w * h, 0);
}
void gifDraw(GifCanvas& c, const uint32_t* src, int x, int y, int fw, int fh, int disposal) {
    if (c.prevDisposal == 2) {
        for (int j = c.py0; j < c.py0 + c.ph; j++)
            std::fill_n(&c.px[(size_t)j * c.w + c.px0], c.pw, 0u);
    } else if (c.prevDisposal == 3 && c.saved.size() == c.px.size()) {
        c.px = c.saved;
    }
    if (disposal == 3) c.saved = c.px;
    int x0 = std::max(x, 0), y0 = std::max(y, 0), x1 = std::min(x + fw, c.w), y1 = std::min(y + fh, c.h);
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) {
            uint32_t v = src[(size_t)(j - y) * fw + (i - x)];
            if (v >> 24) c.px[(size_t)j * c.w + i] = v;
        }
    c.prevDisposal = disposal;
    c.px0 = x0, c.py0 = y0, c.pw = std::max(0, x1 - x0), c.ph = std::max(0, y1 - y0);
}
int gifDelayMs(int cs) { return cs <= 1 ? 100 : cs * 10; }

// ---- JPEG orientation ------------------------------------------------------------------------
static unsigned rd16(const uint8_t* p, bool le) { return le ? p[0] | p[1] << 8 : p[0] << 8 | p[1]; }
static unsigned rd32(const uint8_t* p, bool le) {
    return le ? p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24 : (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

// Finds the Exif TIFF block; returns 1 = found with tag (entry offset set), 0 = no Exif, -1 = Exif without tag.
static int findExif(const uint8_t* p, size_t n, size_t& entry, bool& le) {
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return 0;
    size_t pos = 2;
    while (pos + 4 <= n) {
        if (p[pos] != 0xFF) return 0;
        unsigned mk = p[pos + 1];
        if (mk == 0xFF) { pos++; continue; }
        if (mk == 0x01 || (mk >= 0xD0 && mk <= 0xD8)) { pos += 2; continue; }
        if (mk == 0xDA || mk == 0xD9) return 0;
        size_t len = rd16(p + pos + 2, false);
        if (len < 2 || pos + 2 + len > n) return 0;
        const uint8_t* d = p + pos + 4;
        size_t dl = len - 2;
        if (mk == 0xE1 && dl >= 14 && std::memcmp(d, "Exif\0\0", 6) == 0) {
            const uint8_t* t = d + 6;
            size_t tl = dl - 6;
            if (t[0] == 'I' && t[1] == 'I') le = true;
            else if (t[0] == 'M' && t[1] == 'M') le = false;
            else return -1;
            size_t ifd = rd32(t + 4, le);
            if (ifd + 2 > tl) return -1;
            unsigned cnt = rd16(t + ifd, le);
            for (unsigned i = 0; i < cnt; i++) {
                size_t e = ifd + 2 + 12 * (size_t)i;
                if (e + 12 > tl) return -1;
                if (rd16(t + e, le) == 0x0112) {
                    entry = (size_t)(t - p) + e;
                    return 1;
                }
            }
            return -1;
        }
        pos += 2 + len;
    }
    return 0;
}

int jpegOrientation(const uint8_t* p, size_t n) {
    size_t e;
    bool le;
    if (findExif(p, n, e, le) != 1) return 0;
    unsigned type = rd16(p + e + 2, le);
    unsigned v = type == 4 ? rd32(p + e + 8, le) : rd16(p + e + 8, le);
    return v >= 1 && v <= 8 ? (int)v : 0;
}

bool jpegSetOrientation(std::vector<uint8_t>& f, int o) {
    size_t e;
    bool le;
    int r = findExif(f.data(), f.size(), e, le);
    if (r == -1) return false;
    if (r == 1) {
        uint8_t* v = f.data() + e + 8;
        unsigned type = rd16(f.data() + e + 2, le);
        uint8_t b[4] = {};
        if (type == 4) {
            if (le) b[0] = (uint8_t)o; else b[3] = (uint8_t)o;
        } else {
            if (le) b[0] = (uint8_t)o; else b[1] = (uint8_t)o;
        }
        std::memcpy(v, b, 4);
        return true;
    }
    if (f.size() < 4 || f[0] != 0xFF || f[1] != 0xD8) return false;
    size_t at = 2;  // after SOI, but keep a JFIF APP0 first
    if (f.size() >= 6 && f[2] == 0xFF && f[3] == 0xE0) at = 4 + rd16(&f[4], false);
    if (at > f.size()) return false;
    const uint8_t seg[36] = { 0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0x00, 0x2A, 0, 0, 0, 8,
                              0x00, 0x01, 0x01, 0x12, 0x00, 0x03, 0, 0, 0, 1, 0x00, (uint8_t)o, 0, 0, 0, 0, 0, 0 };
    f.insert(f.begin() + at, seg, seg + sizeof seg);
    return true;
}

// ---- text -----------------------------------------------------------------------------------
double dmsToDecimal(double deg, double min, double sec, wchar_t ref) {
    double v = deg + min / 60 + sec / 3600;
    return ref == L'S' || ref == L'W' || ref == L's' || ref == L'w' ? -v : v;
}
std::wstring formatCoordinate(double value, bool latitude) {
    wchar_t hemi = latitude ? (value < 0 ? L'S' : L'N') : (value < 0 ? L'W' : L'E');
    double v = std::fabs(value);
    long tenths = std::lround(v * 36000);  // tenths of an arc second, so rounding carries cleanly
    long deg = tenths / 36000, min = tenths / 600 % 60, sec10 = tenths % 600;
    wchar_t buf[64];
    swprintf(buf, 64, L"%ld\x00B0%ld\x2032%ld.%ld\x2033 %c", deg, min, sec10 / 10, sec10 % 10, hemi);
    return buf;
}
std::wstring formatBytes(uint64_t n, wchar_t dec) {
    static const wchar_t* units[] = { L"KB", L"MB", L"GB", L"TB" };
    wchar_t buf[64];
    if (n < 1024) {
        swprintf(buf, 64, L"%llu byte", (unsigned long long)n);
        return buf;
    }
    double v = (double)n;
    int u = -1;
    while (v >= 1024 && u < 3) v /= 1024, u++;
    if (v >= 100 || u == 0) swprintf(buf, 64, L"%.0f %s", v, units[u]);
    else swprintf(buf, 64, L"%.1f %s", v, units[u]);
    std::wstring s = buf;
    for (auto& ch : s)
        if (ch == L'.') ch = dec;
    return s;
}
