// canvas.cpp - the slide editing view: selection, handles, smart guides, drawing tools and text editing.
#define _USE_MATH_DEFINES
#include "app.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

static ComPtr<ID2D1HwndRenderTarget> rt;
static Renderer rend;
static float scale = 1, originX = 0, originY = 0;
static int scrollX = 0, scrollY = 0, contentW = 0, contentH = 0;
static bool caretOn = true;
static const UINT_PTR TIMER_CARET = 1;

enum Mode { D_NONE, D_PRESS, D_MOVE, D_MARQUEE, D_RESIZE, D_ROTATE, D_CREATE, D_LINEEND, D_TEXT };
static struct {
    Mode mode = D_NONE;
    POINT down{};
    D2D1_POINT_2F p0{}, p1{};          // slide points: press and current
    int handle = 0;
    std::vector<Xfrm> start;
    std::vector<int> baseSel;
    std::vector<float> guideX, guideY;  // smart guides to draw (slide points)
    bool pushed = false;
    int pressShape = -1;
    bool clickToEdit = false;           // released without moving: put the caret there
} drag;

static inline D2D1_POINT_2F P(float x, float y) { return D2D1::Point2F(x, y); }
static D2D1_POINT_2F toSlide(POINT p) { return P((p.x - originX) / scale, (p.y - originY) / scale); }
static D2D1_POINT_2F toPx(D2D1_POINT_2F p) { return P(p.x * scale + originX, p.y * scale + originY); }
static D2D1_POINT_2F xform(const D2D1_MATRIX_3X2_F &m, D2D1_POINT_2F p) { return P(p.x * m._11 + p.y * m._21 + m._31, p.x * m._12 + p.y * m._22 + m._32); }
static D2D1_MATRIX_3X2_F inverse(D2D1_MATRIX_3X2_F m) {
    D2D1::Matrix3x2F &f = *D2D1::Matrix3x2F::ReinterpretBaseType(&m);
    if (f.IsInvertible()) f.Invert();
    return m;
}
// rotation about the centre without flips: the frame the handles live in
static D2D1_MATRIX_3X2_F frameMatrix(const Xfrm &x) {
    float w = pt(x.cx), h = pt(x.cy);
    return D2D1::Matrix3x2F::Rotation(x.rot / 60000.f, P(w / 2, h / 2)) * D2D1::Matrix3x2F::Translation(pt(x.x), pt(x.y));
}
static Xfrm xfOf(int i) { return effXfrm(app.deck, slide(), slide().shapes[i]); }
static float dpiF() { return (float)GetDpiForWindow(app.canvas); }

float canvasScale() { return scale; }

// ---------------- view geometry ----------------
static void computeView() {
    RECT rc;
    GetClientRect(app.canvas, &rc);
    float sw = pt(app.deck.cx), sh = pt(app.deck.cy);
    float m = (float)dpiScale(28);
    if (app.zoom <= 0) {
        scale = std::max(0.05f, std::min((rc.right - 2 * m) / sw, (rc.bottom - 2 * m) / sh));
        contentW = rc.right;
        contentH = rc.bottom;
    } else {
        scale = app.zoom / 100.f * dpiF() / 72.f;
        contentW = (int)(sw * scale + 2 * m);
        contentH = (int)(sh * scale + 2 * m);
    }
    scrollX = std::clamp(scrollX, 0, std::max(0, contentW - (int)rc.right));
    scrollY = std::clamp(scrollY, 0, std::max(0, contentH - (int)rc.bottom));
    originX = contentW <= rc.right ? (rc.right - sw * scale) / 2 : m - scrollX;
    originY = contentH <= rc.bottom ? (rc.bottom - sh * scale) / 2 : m - scrollY;
    SCROLLINFO si{sizeof si, SIF_ALL | SIF_DISABLENOSCROLL};
    si.nMax = std::max(contentW - 1, 0);
    si.nPage = rc.right;
    si.nPos = scrollX;
    SetScrollInfo(app.canvas, SB_HORZ, &si, TRUE);
    si.nMax = std::max(contentH - 1, 0);
    si.nPage = rc.bottom;
    si.nPos = scrollY;
    SetScrollInfo(app.canvas, SB_VERT, &si, TRUE);
    ShowScrollBar(app.canvas, SB_HORZ, app.zoom > 0 && contentW > rc.right);
    ShowScrollBar(app.canvas, SB_VERT, app.zoom > 0 && contentH > rc.bottom);
}

void canvasZoom(float z) {
    if (z > 0) z = std::clamp(z, 10.f, 400.f);
    if (z > 0 && app.zoom <= 0) { scrollX = scrollY = 0; }
    app.zoom = z;
    if (!app.canvas) return;
    computeView();
    InvalidateRect(app.canvas, nullptr, FALSE);
    frameRefresh();
}

// ---------------- hit testing ----------------
static bool hitShapeAt(int i, D2D1_POINT_2F p, float tolPx) {
    const Shape &sh = slide().shapes[i];
    Xfrm x = xfOf(i);
    float w = pt(x.cx), h = pt(x.cy), tol = tolPx / scale;
    D2D1_POINT_2F l = xform(inverse(shapeMatrix(x)), p);
    if (sh.isLine()) {
        float dx = w, dy = h, len2 = dx * dx + dy * dy;
        float t = len2 > 0 ? std::clamp((l.x * dx + l.y * dy) / len2, 0.f, 1.f) : 0;
        float ex = l.x - t * dx, ey = l.y - t * dy;
        return ex * ex + ey * ey <= tol * tol * 4;
    }
    return l.x >= -tol && l.y >= -tol && l.x <= w + tol && l.y <= h + tol;
}
static int hitShape(D2D1_POINT_2F p) {
    for (int i = (int)slide().shapes.size() - 1; i >= 0; i--)
        if (hitShapeAt(i, p, 3)) return i;
    return -1;
}
// handles of the single selected shape: 0..7 resize (tl t tr r br b bl l), 8 rotate; lines: 0 start, 1 end
static int handleCount(int i) { return slide().shapes[i].isLine() ? 2 : slide().shapes[i].kind == Shape::Alt ? 0 : 9; }
static D2D1_POINT_2F handlePos(int i, int k) {
    Xfrm x = xfOf(i);
    float w = pt(x.cx), h = pt(x.cy);
    if (slide().shapes[i].isLine()) return toPx(xform(shapeMatrix(x), k ? P(w, h) : P(0, 0)));
    static const float fx[8] = {0, .5f, 1, 1, 1, .5f, 0, 0}, fy[8] = {0, 0, 0, .5f, 1, 1, 1, .5f};
    D2D1_POINT_2F l = k < 8 ? P(fx[k] * w, fy[k] * h) : P(w / 2, -dpiScale(22) / scale);
    return toPx(xform(frameMatrix(x), l));
}
static int hitHandle(POINT px) {
    if (app.sel.size() != 1) return -1;
    int i = app.sel[0];
    float r = (float)dpiScale(7);
    for (int k = handleCount(i) - 1; k >= 0; k--) {
        D2D1_POINT_2F h = handlePos(i, k);
        if (fabsf(h.x - px.x) <= r && fabsf(h.y - px.y) <= r) return k;
    }
    return -1;
}

// ---------------- text geometry ----------------
static bool laidOut(int i, LaidText &lt, D2D1_MATRIX_3X2_F &toLocal) {
    const Shape &sh = slide().shapes[i];
    if (!sh.hasText) {
        Shape tmp = sh;
        tmp.hasText = true;
        tmp.text.paras.emplace_back();
        layoutShapeText(app.deck, slide(), tmp, lt, app.cur + 1);
    } else layoutShapeText(app.deck, slide(), sh, lt, app.cur + 1);
    toLocal = inverse(textMatrix(xfOf(i)));
    return !lt.paras.empty();
}
static int paraLen(const Shape &sh, int p) { return sh.hasText && p < (int)sh.text.paras.size() ? (int)sh.text.paras[p].text().size() : 0; }
static TextPos hitLocal(int i, const LaidText &lt, D2D1_POINT_2F l) {
    if (lt.paras.empty()) return {};
    int pi = (int)lt.paras.size() - 1;
    for (int k = 0; k < (int)lt.paras.size(); k++) {
        DWRITE_TEXT_METRICS m;
        lt.paras[k].lay->GetMetrics(&m);
        if (l.y < lt.paras[k].y + m.height) { pi = k; break; }
    }
    const LaidPara &p = lt.paras[pi];
    BOOL trailing, inside;
    DWRITE_HIT_TEST_METRICS hm;
    p.lay->HitTestPoint(l.x - p.x, l.y - p.y, &trailing, &inside, &hm);
    int off = (int)hm.textPosition + (trailing ? (int)hm.length : 0);
    return {pi, std::clamp(off, 0, paraLen(slide().shapes[i], pi))};
}
static TextPos hitText(int i, D2D1_POINT_2F slidePt) {
    LaidText lt;
    D2D1_MATRIX_3X2_F toLocal;
    if (!laidOut(i, lt, toLocal)) return {};
    return hitLocal(i, lt, xform(toLocal, slidePt));
}
static bool caretRect(int i, const LaidText &lt, TextPos p, float &x, float &y, float &h) {
    if (p.para >= (int)lt.paras.size()) return false;
    const LaidPara &lp = lt.paras[p.para];
    DWRITE_HIT_TEST_METRICS m;
    float cx, cy;
    lp.lay->HitTestTextPosition((UINT32)std::min(p.off, lp.len), FALSE, &cx, &cy, &m);
    x = lp.x + cx;
    y = lp.y + cy;
    h = m.height;
    (void)i;
    return true;
}

void canvasEnsureCaret() {
    caretOn = true;
    if (app.canvas) {
        SetTimer(app.canvas, TIMER_CARET, GetCaretBlinkTime(), nullptr);
        InvalidateRect(app.canvas, nullptr, FALSE);
    }
}

// ---------------- painting ----------------
static void createTarget() {
    if (rt) return;
    RECT rc;
    GetClientRect(app.canvas, &rc);
    D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(), 96, 96);
    g_d2d->CreateHwndRenderTarget(p, D2D1::HwndRenderTargetProperties(app.canvas, D2D1::SizeU(rc.right, rc.bottom)), &rt);
    rend.reset(rt.Get());
}

static void drawHandle(D2D1_POINT_2F c, bool round) {
    float r = (float)dpiScale(5);
    if (round) {
        rt->FillEllipse(D2D1::Ellipse(c, r, r), rend.brush(0xFFFFFF));
        rt->DrawEllipse(D2D1::Ellipse(c, r, r), rend.brush(0x7F7F7F), 1);
    } else {
        D2D1_RECT_F q = D2D1::RectF(c.x - r, c.y - r, c.x + r, c.y + r);
        rt->FillRectangle(q, rend.brush(0xFFFFFF));
        rt->DrawRectangle(q, rend.brush(0x7F7F7F), 1);
    }
}

static void paint() {
    createTarget();
    if (!rt) return;
    computeView();
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    rt->Clear(D2D1::ColorF(0xE6E6E6));
    float sw = pt(app.deck.cx) * scale, sh = pt(app.deck.cy) * scale;
    float sh1 = (float)dpiScale(2);
    rt->FillRectangle(D2D1::RectF(originX + sh1, originY + sh1, originX + sw + sh1, originY + sh + sh1), rend.brush(0, 0.18f));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    D2D1_MATRIX_3X2_F base = D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(originX, originY);
    rt->PushAxisAlignedClip(D2D1::RectF(originX, originY, originX + sw, originY + sh), D2D1_ANTIALIAS_MODE_ALIASED);
    rend.editView = true;
    rend.editing = app.edit >= 0 && app.edit < (int)slide().shapes.size() ? &slide().shapes[app.edit] : nullptr;
    drawSlide(rend, app.deck, slide(), app.cur + 1, base);
    rt->PopAxisAlignedClip();
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    ID2D1SolidColorBrush *accent = rend.brush(0x9C4A1F), *frame = rend.brush(0x8A8A8A);
    // text selection and caret
    if (app.edit >= 0 && app.edit < (int)slide().shapes.size()) {
        LaidText lt;
        D2D1_MATRIX_3X2_F toLocal;
        laidOut(app.edit, lt, toLocal);
        D2D1_MATRIX_3X2_F m = textMatrix(xfOf(app.edit)) * base;
        rt->SetTransform(m);
        TextPos a = std::min(app.caret, app.anchor), b = std::max(app.caret, app.anchor);
        for (int p = a.para; a != b && p <= b.para && p < (int)lt.paras.size(); p++) {
            const LaidPara &lp = lt.paras[p];
            int from = p == a.para ? a.off : 0, to = p == b.para ? b.off : lp.len + 1;
            to = std::min(to, lp.len);
            UINT32 n = 0;
            std::vector<DWRITE_HIT_TEST_METRICS> hm(8);
            if (from < to && lp.lay->HitTestTextRange(from, to - from, lp.x, lp.y, hm.data(), (UINT32)hm.size(), &n) == E_NOT_SUFFICIENT_BUFFER) {
                hm.resize(n);
                lp.lay->HitTestTextRange(from, to - from, lp.x, lp.y, hm.data(), (UINT32)hm.size(), &n);
            }
            for (UINT32 k = 0; k < n && k < hm.size(); k++)
                rt->FillRectangle(D2D1::RectF(hm[k].left, hm[k].top, hm[k].left + hm[k].width, hm[k].top + hm[k].height), rend.brush(0x3A7BD5, 0.3f));
            if (p != b.para) {   // the paragraph mark of a selected line
                DWRITE_TEXT_METRICS tm;
                lp.lay->GetMetrics(&tm);
                float x, y, h;
                caretRect(app.edit, lt, {p, lp.len}, x, y, h);
                rt->FillRectangle(D2D1::RectF(x, y, x + 4, y + h), rend.brush(0x3A7BD5, 0.3f));
            }
        }
        float x, y, h;
        if (caretOn && a == b && caretRect(app.edit, lt, app.caret, x, y, h)) {
            float wpx = 1.5f / std::max(0.01f, scale);
            rt->FillRectangle(D2D1::RectF(x - wpx / 2, y, x + wpx / 2, y + h), rend.brush(0));
        }
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    // selection outlines and handles
    for (int i : app.sel) {
        if (i >= (int)slide().shapes.size()) continue;
        Xfrm x = xfOf(i);
        float w = pt(x.cx), h = pt(x.cy);
        if (slide().shapes[i].isLine()) continue;
        D2D1_MATRIX_3X2_F m = frameMatrix(x) * base;
        D2D1_POINT_2F c[4] = {xform(m, P(0, 0)), xform(m, P(w, 0)), xform(m, P(w, h)), xform(m, P(0, h))};
        for (int k = 0; k < 4; k++) rt->DrawLine(c[k], c[(k + 1) % 4], app.edit == i ? accent : frame, app.edit == i ? 1.5f : 1.f);
    }
    if (app.sel.size() == 1 && app.sel[0] < (int)slide().shapes.size() && drag.mode != D_MOVE) {
        int i = app.sel[0];
        int n = handleCount(i);
        if (n == 9) {
            D2D1_POINT_2F top = handlePos(i, 1), rot = handlePos(i, 8);
            rt->DrawLine(top, rot, frame, 1);
            float r = (float)dpiScale(6);
            rt->FillEllipse(D2D1::Ellipse(rot, r, r), rend.brush(0xFFFFFF));
            rt->DrawEllipse(D2D1::Ellipse(rot, r, r), rend.brush(0x5B5B5B), 1.5f);
        }
        for (int k = 0; k < std::min(n, 8); k++) drawHandle(handlePos(i, k), true);
    }
    // smart guides, marquee, shape being drawn
    ID2D1SolidColorBrush *guide = rend.brush(0x3C3CE0);
    for (float gx : drag.guideX) rt->DrawLine(toPx(P(gx, 0)), toPx(P(gx, pt(app.deck.cy))), guide, 1);
    for (float gy : drag.guideY) rt->DrawLine(toPx(P(0, gy)), toPx(P(pt(app.deck.cx), gy)), guide, 1);
    if (drag.mode == D_MARQUEE || drag.mode == D_CREATE) {
        D2D1_POINT_2F a = toPx(drag.p0), b = toPx(drag.p1);
        D2D1_RECT_F r = D2D1::RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
        if (drag.mode == D_MARQUEE) {
            rt->FillRectangle(r, rend.brush(0x3A7BD5, 0.12f));
            rt->DrawRectangle(r, rend.brush(0x3A7BD5), 1);
        } else if (app.tool == Tool::Shape && (app.toolGeom == "line" || app.toolGeom == "straightConnector1")) rt->DrawLine(a, b, accent, 1.5f);
        else if (app.tool == Tool::Shape && app.toolGeom == "ellipse") rt->DrawEllipse(D2D1::Ellipse(P((r.left + r.right) / 2, (r.top + r.bottom) / 2), (r.right - r.left) / 2, (r.bottom - r.top) / 2), accent, 1.5f);
        else rt->DrawRectangle(r, accent, 1.5f);
    }
    if (rt->EndDraw() == D2DERR_RECREATE_TARGET) { rt.Reset(); rend.reset(nullptr); }
}

// ---------------- dragging ----------------
static void beginEdit() {
    if (drag.pushed) return;
    pushUndo();
    drag.pushed = true;
}

static void snapMove(float &dx, float &dy) {
    drag.guideX.clear();
    drag.guideY.clear();
    if (GetKeyState(VK_MENU) < 0) return;
    // the moving selection's bounding box
    float l = 1e9f, t = 1e9f, r = -1e9f, b = -1e9f;
    for (size_t k = 0; k < app.sel.size(); k++) {
        const Xfrm &x = drag.start[k];
        l = std::min(l, pt(x.x)); t = std::min(t, pt(x.y));
        r = std::max(r, pt(x.x + x.cx)); b = std::max(b, pt(x.y + x.cy));
    }
    std::vector<float> xs{0, pt(app.deck.cx) / 2, pt(app.deck.cx)}, ys{0, pt(app.deck.cy) / 2, pt(app.deck.cy)};
    for (int i = 0; i < (int)slide().shapes.size(); i++) {
        if (std::find(app.sel.begin(), app.sel.end(), i) != app.sel.end()) continue;
        Xfrm x = xfOf(i);
        xs.insert(xs.end(), {pt(x.x), pt(x.x + x.cx / 2), pt(x.x + x.cx)});
        ys.insert(ys.end(), {pt(x.y), pt(x.y + x.cy / 2), pt(x.y + x.cy)});
    }
    float tol = dpiScale(6) / scale;
    auto snap = [&](float a0, float a1, float &d, const std::vector<float> &cands, std::vector<float> &out) {
        float mine[3] = {a0 + d, (a0 + a1) / 2 + d, a1 + d};
        float best = tol, adj = 0;
        bool found = false;
        for (float c : cands)
            for (float m : mine)
                if (fabsf(c - m) < best) { best = fabsf(c - m); adj = c - m; found = true; }
        if (!found) return;
        d += adj;
        float now[3] = {a0 + d, (a0 + a1) / 2 + d, a1 + d};
        for (float c : cands)
            for (float m : now)
                if (fabsf(c - m) < 0.01f) out.push_back(c);
    };
    snap(l, r, dx, xs, drag.guideX);
    snap(t, b, dy, ys, drag.guideY);
}

static void doMove(D2D1_POINT_2F p) {
    float dx = p.x - drag.p0.x, dy = p.y - drag.p0.y;
    if (GetKeyState(VK_SHIFT) < 0) { if (fabsf(dx) > fabsf(dy)) dy = 0; else dx = 0; }
    snapMove(dx, dy);
    beginEdit();
    Slide &s = mutSlide();
    for (size_t k = 0; k < app.sel.size(); k++) {
        Shape &sh = s.shapes[app.sel[k]];
        sh.xf = drag.start[k];
        sh.xf.set = true;
        sh.xf.x += (EMU)llround(dx * EMU_PT);
        sh.xf.y += (EMU)llround(dy * EMU_PT);
    }
}

static void doResize(D2D1_POINT_2F p) {
    int i = app.sel[0];
    const Xfrm &x0 = drag.start[0];
    float w = pt(x0.cx), h = pt(x0.cy);
    D2D1_MATRIX_3X2_F f = frameMatrix(x0);
    D2D1_POINT_2F l = xform(inverse(f), p);
    float L = 0, T = 0, R = w, B = h;
    int k = drag.handle;
    bool left = k == 0 || k == 6 || k == 7, right = k == 2 || k == 3 || k == 4, top = k == 0 || k == 1 || k == 2, bottom = k == 4 || k == 5 || k == 6;
    bool center = GetKeyState(VK_CONTROL) < 0;
    if (left) { L = l.x; if (center) R = w - l.x; }
    if (right) { R = l.x; if (center) L = w - l.x; }
    if (top) { T = l.y; if (center) B = h - l.y; }
    if (bottom) { B = l.y; if (center) T = h - l.y; }
    // corners keep the aspect ratio of pictures always, of other shapes with Shift
    bool keepAspect = k % 2 == 0 && (slide().shapes[i].kind == Shape::Pic || GetKeyState(VK_SHIFT) < 0);
    if (keepAspect && w > 0 && h > 0) {
        float sx = (R - L) / w, sy = (B - T) / h, s = fabsf(sx) > fabsf(sy) ? sx : sy;
        float nw = w * fabsf(s) * (sx < 0 ? -1 : 1), nh = h * fabsf(s) * (sy < 0 ? -1 : 1);
        if (left) L = R - nw; else R = L + nw;
        if (top) T = B - nh; else B = T + nh;
    }
    bool flipH = R < L, flipV = B < T;
    if (flipH) std::swap(L, R);
    if (flipV) std::swap(T, B);
    float minSz = 1;
    R = std::max(R, L + minSz);
    B = std::max(B, T + minSz);
    D2D1_POINT_2F c = xform(f, P((L + R) / 2, (T + B) / 2));
    beginEdit();
    Shape &sh = mutSlide().shapes[i];
    sh.xf = x0;
    sh.xf.set = true;
    sh.xf.cx = (EMU)llround((R - L) * EMU_PT);
    sh.xf.cy = (EMU)llround((B - T) * EMU_PT);
    sh.xf.x = (EMU)llround((c.x - (R - L) / 2) * EMU_PT);
    sh.xf.y = (EMU)llround((c.y - (B - T) / 2) * EMU_PT);
    if (flipH) sh.xf.flipH = !x0.flipH;
    if (flipV) sh.xf.flipV = !x0.flipV;
    // a text box that grows with its text keeps the height it needs
    if (sh.hasText && effectiveBody(app.deck, slide(), sh).fit == BodyProps::FitShape) {
        if (k != 1 && k != 5) sh.text.bp.wrap = "square";   // a width set by hand turns on wrapping
        autoFit(mutSlide(), sh);
    }
}

static void setLineEnds(Shape &sh, D2D1_POINT_2F a, D2D1_POINT_2F b) {
    sh.xf.set = true;
    sh.xf.rot = 0;
    sh.xf.x = (EMU)llround(std::min(a.x, b.x) * EMU_PT);
    sh.xf.y = (EMU)llround(std::min(a.y, b.y) * EMU_PT);
    sh.xf.cx = (EMU)llround(fabsf(b.x - a.x) * EMU_PT);
    sh.xf.cy = (EMU)llround(fabsf(b.y - a.y) * EMU_PT);
    sh.xf.flipH = b.x < a.x;
    sh.xf.flipV = b.y < a.y;
}
static D2D1_POINT_2F constrainLine(D2D1_POINT_2F a, D2D1_POINT_2F b) {
    if (GetKeyState(VK_SHIFT) >= 0) return b;
    float dx = b.x - a.x, dy = b.y - a.y, len = sqrtf(dx * dx + dy * dy);
    float ang = roundf(atan2f(dy, dx) / (float)(M_PI / 4)) * (float)(M_PI / 4);
    return P(a.x + len * cosf(ang), a.y + len * sinf(ang));
}

static void doLineEnd(D2D1_POINT_2F p) {
    int i = app.sel[0];
    const Xfrm &x0 = drag.start[0];
    D2D1_MATRIX_3X2_F m = shapeMatrix(x0);
    D2D1_POINT_2F a = xform(m, P(0, 0)), b = xform(m, P(pt(x0.cx), pt(x0.cy)));
    if (drag.handle == 0) a = constrainLine(b, p);
    else b = constrainLine(a, p);
    beginEdit();
    setLineEnds(mutSlide().shapes[i], a, b);
}

static void doRotate(D2D1_POINT_2F p) {
    int i = app.sel[0];
    const Xfrm &x0 = drag.start[0];
    float cx = pt(x0.x + x0.cx / 2), cy = pt(x0.y + x0.cy / 2);
    double deg = atan2(p.y - cy, p.x - cx) * 180 / M_PI + 90;
    if (GetKeyState(VK_SHIFT) < 0) deg = round(deg / 15) * 15;
    int rot = (int)llround(fmod(deg + 360, 360) * 60000) % 21600000;
    beginEdit();
    Shape &sh = mutSlide().shapes[i];
    sh.xf = x0;
    sh.xf.set = true;
    sh.xf.rot = rot;
}

static void finishCreate() {
    D2D1_POINT_2F a = drag.p0, b = drag.p1;
    bool clicked = fabsf(b.x - a.x) * scale < 4 && fabsf(b.y - a.y) * scale < 4;
    Tool tool = app.tool;
    std::string geom = app.toolGeom;
    app.tool = Tool::Select;
    if (tool == Tool::TextBox) {
        if (clicked) insertTextBox((EMU)(a.x * EMU_PT), (EMU)(a.y * EMU_PT), 914400, 369332, false);
        else insertTextBox((EMU)(std::min(a.x, b.x) * EMU_PT), (EMU)(std::min(a.y, b.y) * EMU_PT), (EMU)(fabsf(b.x - a.x) * EMU_PT), (EMU)(fabsf(b.y - a.y) * EMU_PT), true);
        return;
    }
    bool line = geom == "line" || geom == "straightConnector1";
    if (line) {
        if (clicked) b = P(a.x + 144, a.y);
        b = constrainLine(a, b);
        insertShape(geom, 0, 0, 1, 1);
        Slide &s = mutSlide();
        setLineEnds(s.shapes.back(), a, b);
        refresh();
        return;
    }
    if (clicked) { a = P(a.x - 36, a.y - 36); b = P(a.x + 72, a.y + 72); }
    else if (GetKeyState(VK_SHIFT) < 0) {   // square / circle
        float d = std::max(fabsf(b.x - a.x), fabsf(b.y - a.y));
        b = P(a.x + (b.x < a.x ? -d : d), a.y + (b.y < a.y ? -d : d));
    }
    insertShape(geom, (EMU)(std::min(a.x, b.x) * EMU_PT), (EMU)(std::min(a.y, b.y) * EMU_PT), (EMU)(fabsf(b.x - a.x) * EMU_PT), (EMU)(fabsf(b.y - a.y) * EMU_PT));
}

void canvasCancelDrag() {
    if (drag.mode != D_NONE && GetCapture() == app.canvas) ReleaseCapture();
    drag.mode = D_NONE;
    drag.guideX.clear();
    drag.guideY.clear();
}

static bool isTextShape(int i) {
    const Shape &sh = slide().shapes[i];
    return sh.kind == Shape::Sp;
}
static bool emptyPlaceholder(int i) {
    const Shape &sh = slide().shapes[i];
    return sh.kind == Shape::Sp && sh.ph && (!sh.hasText || sh.text.empty()) && sh.phType != "pic" && sh.phType != "chart" && sh.phType != "tbl";
}

static void onDown(POINT px, bool shift, bool ctrl, bool dbl) {
    SetFocus(app.canvas);
    D2D1_POINT_2F p = toSlide(px);
    drag = {};
    drag.down = px;
    drag.p0 = drag.p1 = p;
    if (app.tool != Tool::Select) {
        exitTextEdit();
        drag.mode = D_CREATE;
        SetCapture(app.canvas);
        return;
    }
    // inside the shape being edited: place the caret / select a word
    if (app.edit >= 0 && hitShapeAt(app.edit, p, 3) && hitHandle(px) < 0) {
        TextPos t = hitText(app.edit, p);
        if (dbl) {
            std::wstring s = slide().shapes[app.edit].hasText ? slide().shapes[app.edit].text.paras[t.para].text() : L"";
            app.anchor = {t.para, wordBoundary(s, std::min((int)s.size(), t.off + 1), -1)};
            app.caret = {t.para, wordBoundary(s, t.off, 1)};
            while (app.caret.off > app.anchor.off && iswspace(s[app.caret.off - 1])) app.caret.off--;
        } else {
            app.caret = t;
            if (!shift) app.anchor = t;
            drag.mode = D_TEXT;
            SetCapture(app.canvas);
        }
        app.caretX = -1;
        app.hasPending = false;
        app.lastUndoKind = 0;
        canvasEnsureCaret();
        frameRefresh();
        return;
    }
    int h = hitHandle(px);
    if (h >= 0) {
        int i = app.sel[0];
        exitTextEdit();
        if (i >= (int)slide().shapes.size()) return;
        app.sel = {i};
        drag.start = {xfOf(i)};
        drag.handle = h;
        drag.mode = slide().shapes[i].isLine() ? D_LINEEND : h == 8 ? D_ROTATE : D_RESIZE;
        SetCapture(app.canvas);
        return;
    }
    int hit = hitShape(p);
    if (hit < 0) {
        exitTextEdit();
        drag.baseSel = shift || ctrl ? app.sel : std::vector<int>{};
        app.sel = drag.baseSel;
        drag.mode = D_MARQUEE;
        SetCapture(app.canvas);
        refresh(false);
        return;
    }
    bool selected = std::find(app.sel.begin(), app.sel.end(), hit) != app.sel.end();
    if (dbl && isTextShape(hit)) {
        enterTextEdit(hit, false);
        TextPos t = hitText(hit, p);
        std::wstring s = slide().shapes[hit].hasText && t.para < (int)slide().shapes[hit].text.paras.size() ? slide().shapes[hit].text.paras[t.para].text() : L"";
        app.anchor = {t.para, wordBoundary(s, std::min((int)s.size(), t.off + 1), -1)};
        app.caret = {t.para, wordBoundary(s, t.off, 1)};
        while (app.caret.off > app.anchor.off && iswspace(s[app.caret.off - 1])) app.caret.off--;
        refresh(false);
        return;
    }
    if (shift || ctrl) {
        exitTextEdit();
        if (selected) app.sel.erase(std::find(app.sel.begin(), app.sel.end(), hit));
        else app.sel.push_back(hit);
        refresh(false);
        return;
    }
    // a click on an empty placeholder starts typing; on a selected shape with text it does so unless the mouse moves
    drag.clickToEdit = selected && app.sel.size() == 1 && isTextShape(hit) && slide().shapes[hit].hasText && !slide().shapes[hit].text.empty();
    if (emptyPlaceholder(hit)) {
        enterTextEdit(hit, false);
        app.caret = app.anchor = hitText(hit, p);
        drag.mode = D_TEXT;
        drag.pressShape = hit;
        SetCapture(app.canvas);
        refresh(false);
        return;
    }
    if (app.edit != hit) exitTextEdit();
    if (!selected) app.sel = {hit};
    drag.mode = D_PRESS;
    drag.pressShape = hit;
    for (int i : app.sel) drag.start.push_back(xfOf(i));
    SetCapture(app.canvas);
    refresh(false);
}

static void onMove(POINT px) {
    D2D1_POINT_2F p = toSlide(px);
    drag.p1 = p;
    switch (drag.mode) {
    case D_PRESS:
        if (abs(px.x - drag.down.x) + abs(px.y - drag.down.y) < dpiScale(4)) return;
        drag.mode = D_MOVE;
        [[fallthrough]];
    case D_MOVE: doMove(p); break;
    case D_RESIZE: doResize(p); break;
    case D_LINEEND: doLineEnd(p); break;
    case D_ROTATE: doRotate(p); break;
    case D_TEXT: {
        TextPos t = hitText(app.edit, p);
        if (t != app.caret) { app.caret = t; caretOn = true; frameRefresh(); }
        break;
    }
    case D_MARQUEE: {
        app.sel = drag.baseSel;
        float l = std::min(drag.p0.x, p.x), r = std::max(drag.p0.x, p.x), t = std::min(drag.p0.y, p.y), b = std::max(drag.p0.y, p.y);
        for (int i = 0; i < (int)slide().shapes.size(); i++) {
            Xfrm x = xfOf(i);
            if (pt(x.x) >= l && pt(x.y) >= t && pt(x.x + x.cx) <= r && pt(x.y + x.cy) <= b && std::find(app.sel.begin(), app.sel.end(), i) == app.sel.end()) app.sel.push_back(i);
        }
        break;
    }
    default: return;
    }
    InvalidateRect(app.canvas, nullptr, FALSE);
}

static void onUp() {
    Mode m = drag.mode;
    if (GetCapture() == app.canvas) ReleaseCapture();
    drag.mode = D_NONE;
    drag.guideX.clear();
    drag.guideY.clear();
    if (m == D_CREATE) finishCreate();
    else if (m == D_PRESS && drag.clickToEdit) {
        enterTextEdit(drag.pressShape, false);
        app.caret = app.anchor = hitText(drag.pressShape, drag.p0);
    } else if (m == D_PRESS && app.sel.size() > 1 && drag.pressShape >= 0) app.sel = {drag.pressShape};   // plain click in a group selection picks that one
    if (drag.pushed) thumbsInvalidate(false);
    refresh(drag.pushed);
}

// ---------------- keyboard ----------------
static const Shape &editShape() { return slide().shapes[app.edit]; }
static std::wstring paraText(int p) { return editShape().hasText && p < (int)editShape().text.paras.size() ? editShape().text.paras[p].text() : L""; }
static int paraCount() { return editShape().hasText ? (int)editShape().text.paras.size() : 1; }

static void moveCaret(TextPos t, bool extend) {
    app.caret = t;
    if (!extend) app.anchor = t;
    app.hasPending = false;
    app.lastUndoKind = 0;
    canvasEnsureCaret();
    frameRefresh();
}

static void verticalMove(int dir, bool extend) {
    LaidText lt;
    D2D1_MATRIX_3X2_F toLocal;
    laidOut(app.edit, lt, toLocal);
    float x, y, h;
    if (!caretRect(app.edit, lt, app.caret, x, y, h)) return;
    if (app.caretX < 0) app.caretX = x;
    float keepX = app.caretX;
    TextPos t = hitLocal(app.edit, lt, P(keepX, dir < 0 ? y - 1 : y + h + 1));
    if (dir < 0 && y - 1 < lt.paras[0].y) t = {0, 0};
    if (dir > 0 && t == app.caret) t = textEnd(editShape().text);
    moveCaret(t, extend);
    app.caretX = keepX;
}

static void eraseSel(TextPos a, TextPos b) {
    pushUndo(UNDO_DELETE);
    Slide &s = mutSlide();
    Shape &sh = s.shapes[app.edit];
    if (!sh.hasText) return;
    app.caret = app.anchor = eraseText(sh.text, a, b);
    autoFit(s, sh);
    canvasEnsureCaret();
    refresh(false);
}

static bool editKey(WPARAM vk) {
    bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    TextPos c = app.caret, a = std::min(app.caret, app.anchor), b = std::max(app.caret, app.anchor);
    std::wstring s = paraText(c.para);
    switch (vk) {
    case VK_ESCAPE: {
        int i = app.edit;
        exitTextEdit();
        if (i < (int)slide().shapes.size()) app.sel = {i};
        refresh(false);
        return true;
    }
    case VK_LEFT:
        if (!shift && a != b) { moveCaret(a, false); return true; }
        if (c.off > 0) c.off = ctrl ? wordBoundary(s, c.off, -1) : c.off - 1;
        else if (c.para > 0) c = {c.para - 1, (int)paraText(c.para - 1).size()};
        moveCaret(c, shift);
        app.caretX = -1;
        return true;
    case VK_RIGHT:
        if (!shift && a != b) { moveCaret(b, false); return true; }
        if (c.off < (int)s.size()) c.off = ctrl ? wordBoundary(s, c.off, 1) : c.off + 1;
        else if (c.para + 1 < paraCount()) c = {c.para + 1, 0};
        moveCaret(c, shift);
        app.caretX = -1;
        return true;
    case VK_UP: verticalMove(-1, shift); return true;
    case VK_DOWN: verticalMove(1, shift); return true;
    case VK_HOME: moveCaret(ctrl ? TextPos{0, 0} : TextPos{c.para, 0}, shift); app.caretX = -1; return true;
    case VK_END: moveCaret(ctrl ? textEnd(editShape().text) : TextPos{c.para, (int)s.size()}, shift); app.caretX = -1; return true;
    case VK_BACK:
        if (a != b) { eraseSel(a, b); return true; }
        if (c.off > 0) eraseSel({c.para, ctrl ? wordBoundary(s, c.off, -1) : c.off - 1}, c);
        else if (c.para > 0) {
            // at the start of an indented bullet, Backspace first outdents
            if (editShape().text.paras[c.para].pp.lvl > 0) { formatParas([](ParaProps &p) { p.lvl--; }); return true; }
            eraseSel({c.para - 1, (int)paraText(c.para - 1).size()}, c);
        }
        return true;
    case VK_DELETE:
        if (a != b) { eraseSel(a, b); return true; }
        if (c.off < (int)s.size()) eraseSel(c, {c.para, ctrl ? wordBoundary(s, c.off, 1) : c.off + 1});
        else if (c.para + 1 < paraCount()) eraseSel(c, {c.para + 1, 0});
        return true;
    case VK_RETURN:
        app.lastUndoKind = 0;
        insertTyped(shift ? L"\x2028" : L"\n");
        return true;
    case VK_TAB:
        // Tab at the start of a paragraph (or over several) changes the list level
        if (a.para != b.para || c.off == 0) {
            formatParas([shift](ParaProps &p) { p.lvl = std::clamp(p.lvl + (shift ? -1 : 1), 0, 8); });
            return true;
        }
        insertTyped(L"\t");
        return true;
    }
    return false;
}

static void nudge(int dx, int dy) {
    pushUndo(UNDO_NUDGE);
    Slide &s = mutSlide();
    for (int i : app.sel) {
        Shape &sh = s.shapes[i];
        if (!sh.xf.set) sh.xf = effXfrm(app.deck, s, sh);
        sh.xf.x += dx;
        sh.xf.y += dy;
    }
    refresh(false);
}

static bool selectKey(WPARAM vk) {
    bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    int n = (int)slide().shapes.size();
    EMU step = ctrl ? 12700 : 76200;   // 1 pt or 6 pt, like PowerPoint's grid nudge
    switch (vk) {
    case VK_ESCAPE:
        app.tool = Tool::Select;
        app.sel.clear();
        refresh(false);
        return true;
    case VK_DELETE: case VK_BACK: deleteSelection(); return true;
    case VK_TAB:
        if (n) {
            int i = app.sel.empty() ? (shift ? n - 1 : 0) : (app.sel.back() + (shift ? n - 1 : 1)) % n;
            app.sel = {i};
            refresh(false);
        }
        return true;
    case VK_RETURN: case VK_F2:
        if (app.sel.size() == 1 && isTextShape(app.sel[0])) enterTextEdit(app.sel[0], vk == VK_RETURN);
        return true;
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
        if (app.sel.empty()) {
            if (vk == VK_LEFT || vk == VK_UP) selectSlide(app.cur - 1);
            else selectSlide(app.cur + 1);
            return true;
        }
        nudge(vk == VK_LEFT ? -(int)step : vk == VK_RIGHT ? (int)step : 0, vk == VK_UP ? -(int)step : vk == VK_DOWN ? (int)step : 0);
        return true;
    case VK_PRIOR: selectSlide(app.cur - 1); return true;
    case VK_NEXT: selectSlide(app.cur + 1); return true;
    case VK_HOME: selectSlide(0); return true;
    case VK_END: selectSlide((int)app.deck.slides.size() - 1); return true;
    }
    return false;
}

static void contextMenu(POINT px, bool fromKeyboard) {
    if (!fromKeyboard) {
        D2D1_POINT_2F p = toSlide(px);
        int hit = hitShape(p);
        if (app.edit >= 0 && hit == app.edit) {}
        else if (hit >= 0 && std::find(app.sel.begin(), app.sel.end(), hit) == app.sel.end()) { exitTextEdit(); app.sel = {hit}; }
        else if (hit < 0) { exitTextEdit(); app.sel.clear(); }
        refresh(false);
    }
    HMENU m = CreatePopupMenu();
    bool any = !app.sel.empty();
    AppendMenuW(m, any || app.edit >= 0 ? MF_STRING : MF_GRAYED, CM_CUT, L"Cu&t\tCtrl+X");
    AppendMenuW(m, any || app.edit >= 0 ? MF_STRING : MF_GRAYED, CM_COPY, L"&Copy\tCtrl+C");
    AppendMenuW(m, MF_STRING, CM_PASTE, L"&Paste\tCtrl+V");
    if (any && app.edit < 0) {
        AppendMenuW(m, MF_STRING, CM_DUPLICATE, L"D&uplicate\tCtrl+D");
        AppendMenuW(m, MF_STRING, CM_DELETE, L"&Delete\tDel");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        if (app.sel.size() == 1 && isTextShape(app.sel[0])) AppendMenuW(m, MF_STRING, CM_EDITTEXT, L"&Edit Text\tF2");
        AppendMenuW(m, MF_STRING, CM_TOFRONT, L"Bring to &Front\tCtrl+Shift+]");
        AppendMenuW(m, MF_STRING, CM_FORWARD, L"Bring For&ward");
        AppendMenuW(m, MF_STRING, CM_BACKWARD, L"Send Back&ward");
        AppendMenuW(m, MF_STRING, CM_TOBACK, L"Send to &Back\tCtrl+Shift+[");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, CM_FILLPICK, L"F&ill Color...");
        AppendMenuW(m, MF_STRING, CM_LINEPICK, L"&Outline Color...");
    } else if (app.edit < 0) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, CM_NEWSLIDE, L"&New Slide\tCtrl+M");
        AppendMenuW(m, MF_STRING, CM_LAYOUT, L"&Layout...");
        AppendMenuW(m, MF_STRING, CM_BACKGROUND, L"Format &Background...");
    }
    POINT sp = px;
    ClientToScreen(app.canvas, &sp);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sp.x, sp.y, 0, app.canvas, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(app.frame, WM_COMMAND, cmd, 2);
}

static void setCursorFor(POINT px) {
    LPCWSTR c = IDC_ARROW;
    if (app.tool != Tool::Select) c = IDC_CROSS;
    else if (int h = hitHandle(px); h >= 0) {
        if (slide().shapes[app.sel[0]].isLine()) c = IDC_CROSS;
        else if (h == 8) c = IDC_CROSS;
        else {
            // pick the arrow closest to the handle's direction on screen
            float rot = slide().shapes[app.sel[0]].xf.rot / 60000.f;
            static const float base[8] = {135, 90, 45, 0, 135, 90, 45, 0};
            float a = fmodf(base[h] + rot + 360, 180);
            int oct = (int)((a + 22.5f) / 45) % 4;
            static LPCWSTR cur[4] = {IDC_SIZEWE, IDC_SIZENESW, IDC_SIZENS, IDC_SIZENWSE};
            c = cur[oct];
        }
    } else {
        D2D1_POINT_2F p = toSlide(px);
        int hit = hitShape(p);
        if (app.edit >= 0 && hit == app.edit) c = IDC_IBEAM;
        else if (hit >= 0 && (emptyPlaceholder(hit) || (app.sel.size() == 1 && app.sel[0] == hit && isTextShape(hit) && slide().shapes[hit].hasText && !slide().shapes[hit].text.empty()))) c = IDC_IBEAM;
        else if (hit >= 0) c = IDC_SIZEALL;
    }
    SetCursor(LoadCursorW(nullptr, c));
}

static void scrollBy(int bar, int delta) {
    if (bar == SB_HORZ) scrollX += delta; else scrollY += delta;
    computeView();
    InvalidateRect(app.canvas, nullptr, FALSE);
}

static LRESULT CALLBACK canvasProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: app.canvas = h; return 0;
    case WM_SIZE:
        if (rt) rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        computeView();
        InvalidateRect(h, nullptr, FALSE);
        frameRefresh();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        paint();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == TIMER_CARET) {
            if (app.edit < 0 || GetFocus() != h) { KillTimer(h, TIMER_CARET); caretOn = false; }
            else caretOn = !caretOn;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        if (app.edit >= 0) canvasEnsureCaret();
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        onDown({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, (wp & MK_SHIFT) != 0, (wp & MK_CONTROL) != 0, msg == WM_LBUTTONDBLCLK);
        return 0;
    case WM_MOUSEMOVE:
        if (drag.mode != D_NONE) onMove({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_LBUTTONUP:
        if (drag.mode != D_NONE) onUp();
        return 0;
    case WM_CAPTURECHANGED:
        if (drag.mode != D_NONE && (HWND)lp != h) { drag.mode = D_NONE; refresh(); }
        return 0;
    case WM_RBUTTONUP:
        contextMenu({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, false);
        return 0;
    case WM_CONTEXTMENU:
        if (lp == -1) { contextMenu({20, 20}, true); return 0; }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            setCursorFor(p);
            return TRUE;
        }
        break;
    case WM_MOUSEWHEEL: {
        int d = GET_WHEEL_DELTA_WPARAM(wp);
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
            float curPct = scale * 72.f / dpiF() * 100.f;
            canvasZoom(std::round(curPct * (d > 0 ? 1.1f : 1 / 1.1f)));
        } else if (app.zoom > 0 && contentH > 0) scrollBy(SB_VERT, -d * dpiScale(60) / WHEEL_DELTA);
        else if (app.edit < 0) selectSlide(app.cur + (d < 0 ? 1 : -1));
        return 0;
    }
    case WM_HSCROLL: case WM_VSCROLL: {
        int bar = msg == WM_HSCROLL ? SB_HORZ : SB_VERT;
        SCROLLINFO si{sizeof si, SIF_ALL};
        GetScrollInfo(h, bar, &si);
        int pos = si.nPos;
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= dpiScale(40); break;
        case SB_LINEDOWN: pos += dpiScale(40); break;
        case SB_PAGEUP: pos -= si.nPage; break;
        case SB_PAGEDOWN: pos += si.nPage; break;
        case SB_THUMBTRACK: pos = si.nTrackPos; break;
        }
        scrollBy(bar, pos - si.nPos);
        return 0;
    }
    case WM_KEYDOWN:
        if (app.edit >= 0 ? editKey(wp) : selectKey(wp)) return 0;
        break;
    case WM_CHAR: {
        wchar_t ch = (wchar_t)wp;
        if (ch < 32 || ch == 127) return 0;
        if (app.edit < 0) {
            // typing with one text shape selected replaces its text
            if (app.sel.size() != 1 || !isTextShape(app.sel[0])) return 0;
            enterTextEdit(app.sel[0], true);
        }
        insertTyped(std::wstring(1, ch));
        return 0;
    }
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void registerCanvas() {
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = canvasProc;
    wc.hInstance = app.inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"BildspelCanvas";
    RegisterClassW(&wc);
}
