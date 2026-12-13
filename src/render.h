// render.h - drawing slides with Direct2D / DirectWrite. Slide units are points (1/72 inch).
#pragma once
#include "model.h"
#include <d2d1_1.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

extern ComPtr<ID2D1Factory1> g_d2d;
extern ComPtr<IDWriteFactory> g_dw;
extern ComPtr<IWICImagingFactory> g_wic;
bool renderInit();
void clearImageCache();                                 // call when a different presentation is loaded

inline float pt(EMU e) { return (float)e / EMU_PT; }

// One per render target: device-dependent resources live here.
struct Renderer {
    ID2D1RenderTarget *rt = nullptr;
    bool editView = false;                              // placeholder prompts and outlines
    const Shape *editing = nullptr;                     // no prompt for the placeholder being typed in
    unsigned gen = 0;                                   // image cache generation the bitmaps belong to
    UINT maxImage = 0;                                  // pictures are scaled down to this many pixels (0 = full size)
    std::map<std::string, ComPtr<ID2D1Bitmap>> bitmaps;
    std::map<uint64_t, ComPtr<ID2D1SolidColorBrush>> brushes;
    void reset(ID2D1RenderTarget *t) { rt = t; bitmaps.clear(); brushes.clear(); }
    ID2D1SolidColorBrush *brush(uint32_t rgb, float alpha = 1);
};

// Draws the slide; `base` maps slide points to target pixels.
void drawSlide(Renderer &r, const Deck &d, const Slide &s, int slideNo, const D2D1_MATRIX_3X2_F &base);

// Shape geometry in slide points, including rotation and flips; text uses textMatrix (no mirroring).
D2D1_MATRIX_3X2_F shapeMatrix(const Xfrm &x);
D2D1_MATRIX_3X2_F textMatrix(const Xfrm &x);

// Laid-out text of a shape, in points relative to the shape's unrotated top-left corner.
struct LaidPara {
    ComPtr<IDWriteTextLayout> lay, bullet;
    float x = 0, y = 0, bx = 0, by = 0;
    int len = 0;
};
struct LaidText {
    std::vector<LaidPara> paras;
    float contentW = 0, contentH = 0;                   // text extent incl. insets (for autofit)
    float areaL = 0, areaT = 0, areaW = 0, areaH = 0;
};
bool layoutShapeText(const Deck &d, const Slide &s, const Shape &sh, LaidText &out, int slideNo = 1);
BodyProps effectiveBody(const Deck &d, const Slide &s, const Shape &sh);   // inherited body properties, defaults filled in
RunProps effectiveRun(const Deck &d, const Slide &s, const Shape &sh, int lvl, const RunProps &own);
ParaProps effectivePara(const Deck &d, const Slide &s, const Shape &sh, const ParaProps &own);
uint32_t resolveColor(const Deck &d, const Slide &s, const ColorSpec &c);
std::wstring resolvedFontName(const Deck &d, const Slide &s, const std::string &latin);

bool renderSlidePng(const Deck &d, int index, const std::wstring &path, int width);
bool imageSize(const std::vector<uint8_t> &bytes, int &w, int &h);
