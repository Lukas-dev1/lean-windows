// Pure logic shared by the viewer and the self-test: orientation math, zoom/pan,
// sorting, colour adjustment, GIF frame composition, JPEG orientation edits and GPS text.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// ---- orientation (the dihedral group of the square) ----------------------------
// Mirror horizontally first if flip, then rotate rot quarter turns clockwise.
struct Orient {
    int flip = 0;
    int rot = 0;
    bool operator==(const Orient&) const = default;
};
Orient orientFromExif(int o);  // EXIF tag 274 value 1..8; anything else is identity
int orientToExif(Orient t);
Orient orientThen(Orient first, Orient then);
Orient orientInverse(Orient t);
inline bool orientSwaps(Orient t) { return t.rot & 1; }

// Affine map in Direct2D's Matrix3x2F layout: x' = a*x + c*y + e, y' = b*x + d*y + f.
struct Affine {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};
Affine orientAffine(Orient t, double w, double h);  // maps [0,w]x[0,h] onto the oriented rect
Affine affineInverse(const Affine& m);
void affineApply(const Affine& m, double x, double y, double& ox, double& oy);

// ---- zoom and pan -----------------------------------------------------------------
// zoom = view pixels per image pixel; (ox, oy) = image top-left in view coordinates.
double fitZoom(double iw, double ih, double vw, double vh, bool upscale);
void zoomAround(double& zoom, double& ox, double& oy, double newZoom, double px, double py);
void clampPan(double zoom, double iw, double ih, double vw, double vh, double& ox, double& oy);

// ---- crop rectangle editing ---------------------------------------------------------
struct RectD {
    double l = 0, t = 0, r = 0, b = 0;
};
// handle: 0 = move, 1..8 = TL, T, TR, R, BR, B, BL, L. aspect = width / height, 0 = free.
RectD cropDrag(RectD start, int handle, double dx, double dy, double aspect, double maxW, double maxH, double minSize);
RectD cropFitAspect(double maxW, double maxH, double aspect);  // largest centred rect

// ---- folder order -------------------------------------------------------------------
struct FileEntry {
    std::wstring name;
    uint64_t mtime = 0, size = 0;
};
enum { SORT_NAME, SORT_DATE, SORT_SIZE };
void sortFiles(std::vector<FileEntry>& files, int mode);  // name = Explorer's logical order
bool hasExtension(const std::wstring& name, const std::vector<std::wstring>& exts);  // exts like L".jpg"

// ---- colour adjustment (Direct2D 5x4 colour matrix layout: rows r,g,b,a,offset) ----------
void adjustMatrix(int brightness, int contrast, int saturation, float m[5][4]);
void applyMatrixBGRA(uint8_t* px, size_t pixels, const float m[5][4]);  // straight alpha

// ---- GIF animation ---------------------------------------------------------------------
struct GifCanvas {
    int w = 0, h = 0;
    std::vector<uint32_t> px, saved;  // premultiplied BGRA
    int prevDisposal = 0, px0 = 0, py0 = 0, pw = 0, ph = 0;
};
void gifReset(GifCanvas& c, int w, int h);
void gifDraw(GifCanvas& c, const uint32_t* src, int x, int y, int fw, int fh, int disposal);
int gifDelayMs(int centiseconds);

// ---- JPEG EXIF orientation (lossless rotate) ----------------------------------------------
int jpegOrientation(const uint8_t* p, size_t n);  // 0 if absent
// Rewrites tag 274 in place, or inserts a minimal Exif block when the file has none.
// Returns false if the file is not a JPEG or has Exif without an orientation tag.
bool jpegSetOrientation(std::vector<uint8_t>& file, int o);

// ---- text ---------------------------------------------------------------------------------
double dmsToDecimal(double deg, double min, double sec, wchar_t ref);
std::wstring formatCoordinate(double value, bool latitude);  // 59°19′45.5″ N
std::wstring formatBytes(uint64_t bytes, wchar_t decimal);   // "2,4 MB"
