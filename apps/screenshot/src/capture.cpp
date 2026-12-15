// capture.cpp - grabbing the screen, listing windows, and the full-screen selection overlay.
#include "app.h"
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "dwmapi")
#pragma comment(lib, "shcore")

using namespace Gdiplus;

const wchar_t *const MODE_NAMES[MODE_COUNT] = {L"Rectangle", L"Window", L"Full screen", L"Freeform"};
static const COLORREF OV_ACCENT = RGB(167, 139, 250);

HBITMAP makeDib(int w, int h, uint32_t **bits) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *p = nullptr;
    HBITMAP b = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
    *bits = (uint32_t *)p;
    return b;
}

bool grabScreen(Frame &f) {
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (w <= 0 || h <= 0) return false;
    f.bmp = makeDib(w, h, &f.bits);
    if (!f.bmp) return false;
    HDC scr = GetDC(nullptr), mem = CreateCompatibleDC(scr);
    HGDIOBJ old = SelectObject(mem, f.bmp);
    BOOL ok = BitBlt(mem, 0, 0, w, h, scr, x, y, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(nullptr, scr);
    GdiFlush();
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) f.bits[i] |= 0xFF000000u;  // BitBlt leaves alpha undefined
    f.w = w, f.h = h, f.origin = {x, y, x + w, y + h};
    if (!ok) freeFrame(f);
    return ok != FALSE;
}

bool frameFromImage(Frame &f, const Picture &img) {
    f.bmp = makeDib(img.w, img.h, &f.bits);
    if (!f.bmp) return false;
    std::copy(img.px.begin(), img.px.end(), f.bits);
    f.w = img.w, f.h = img.h, f.origin = {0, 0, img.w, img.h};
    return true;
}

void freeFrame(Frame &f) {
    if (f.bmp) DeleteObject(f.bmp);
    f = Frame{};
}

std::vector<Rc> monitorRects() {
    std::vector<Rc> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        MONITORINFO mi{sizeof mi};
        if (GetMonitorInfoW(m, &mi))
            ((std::vector<Rc> *)p)->push_back({mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom});
        return TRUE;
    }, (LPARAM)&out);
    return out;
}

int monitorDpi(const Rc &r) {
    RECT rc{r.l, r.t, r.r, r.b};
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dx, &dy))) return 96;
    return (int)dx;
}

std::vector<Rc> listWindows(const Rc &bounds) {
    struct Ctx { std::vector<Rc> out; Rc b; DWORD pid; } ctx{{}, bounds, GetCurrentProcessId()};
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        Ctx &c = *(Ctx *)p;
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == c.pid) return TRUE;
        LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) return TRUE;  // click-through overlays
        if (ex & WS_EX_LAYERED) {
            BYTE a = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(h, nullptr, &a, &flags) && (flags & LWA_ALPHA) && a == 0) return TRUE;
        }
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return TRUE;
        wchar_t cls[64] = L"";
        GetClassNameW(h, cls, 64);
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return TRUE;  // the desktop itself
        RECT r{};
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(h, &r);
        Rc rc = intersect({r.left, r.top, r.right, r.bottom}, c.b);
        if (rc.w() >= 8 && rc.h() >= 8) c.out.push_back(rc);
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.out;
}

// ---------------------------------------------------------------- overlay

namespace {
struct Overlay {
    HWND owner = nullptr, hwnd = nullptr;
    Frame frame;
    HBITMAP dimBmp = nullptr;
    HDC dcBright = nullptr, dcDim = nullptr;
    HGDIOBJ oldBright = nullptr, oldDim = nullptr;
    std::vector<Rc> wins;  // frame coordinates
    int mode = MODE_RECT;
    bool test = false, dragging = false, shift = false;
    Pt a, b;
    std::vector<Pt> path;
    int hover = -1, hot = -1;
    Rc bar, btn[MODE_COUNT + 1], hint;
    int dpi = 96;
    HFONT font = nullptr;
};
Overlay *ov = nullptr;

int S(int v) { return dpiScale(v, ov->dpi); }

Rc selection() {
    Rc all{0, 0, ov->frame.w, ov->frame.h};
    switch (ov->mode) {
    case MODE_RECT:
        return ov->dragging ? intersect(ov->shift ? squareFrom(ov->a, ov->b) : dragRect(ov->a, ov->b), all) : Rc{};
    case MODE_WINDOW: return ov->hover >= 0 ? ov->wins[ov->hover] : Rc{};
    case MODE_FREE: return ov->dragging ? intersect(polygonBounds(ov->path), all) : Rc{};
    }
    return {};
}

Rc labelBox(const Rc &s) {
    int w = S(128), h = S(26), gap = S(8);
    int y = s.b + gap + h <= ov->frame.h ? s.b + gap : std::max(0, s.t - gap - h);
    return {s.l, y, s.l + w, y + h};
}

Rc dirtyArea(const Rc &s) {
    if (s.empty()) return {};
    return unite(inflateRc(s, S(4)), inflateRc(labelBox(s), 2));
}

void invalidate(const Rc &r) {
    if (r.empty()) return;
    RECT rc{r.l, r.t, r.r, r.b};
    InvalidateRect(ov->hwnd, &rc, FALSE);
}

void layoutBar(Pt cursor) {
    // Mode bar at the top centre of the monitor under the cursor (or of the frame in test mode).
    Rc mon{0, 0, ov->frame.w, ov->frame.h};
    if (!ov->test) {
        for (const Rc &m : monitorRects())
            if (m.contains(cursor.x, cursor.y)) mon = offsetRc(m, -ov->frame.origin.l, -ov->frame.origin.t);
        ov->dpi = monitorDpi(offsetRc(mon, ov->frame.origin.l, ov->frame.origin.t));
    }
    int bw = S(44), bh = S(36), pad = S(4), n = MODE_COUNT + 1;
    int w = n * bw + pad * 2 + S(9), x = (mon.l + mon.r - w) / 2, y = mon.t + S(16);
    ov->bar = {x, y, x + w, y + bh + pad * 2};
    for (int i = 0; i < n; i++) {
        int bx = x + pad + i * bw + (i == MODE_COUNT ? S(9) : 0);  // gap before the close button
        ov->btn[i] = {bx, y + pad, bx + bw, y + pad + bh};
    }
    int hw = S(300);
    ov->hint = {(mon.l + mon.r - hw) / 2, ov->bar.b + S(8), (mon.l + mon.r + hw) / 2, ov->bar.b + S(8) + S(28)};
    if (ov->font) DeleteObject(ov->font);
    ov->font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

void finish(Captured *c) {
    HWND owner = ov->owner, h = ov->hwnd;
    PostMessageW(owner, WM_APP_CAPTURED, 0, (LPARAM)c);
    DestroyWindow(h);
}

void finishRect(const Rc &s) {
    auto *c = new Captured;
    c->img = cropView(ov->frame.bits, ov->frame.w, ov->frame.h, s);
    c->screen = offsetRc(s, ov->frame.origin.l, ov->frame.origin.t);
    finish(c);
}

void setMode(int m) {
    if (m == MODE_FULL) return finishRect({0, 0, ov->frame.w, ov->frame.h});
    ov->mode = m;
    ov->dragging = false;
    ov->path.clear();
    ov->hover = -1;
    InvalidateRect(ov->hwnd, nullptr, FALSE);
}

void drawIcon(Graphics &g, int i, const Rc &r, Color col) {
    float cx = (r.l + r.r) / 2.0f, cy = (r.t + r.b) / 2.0f, u = (float)S(1);
    Pen pen(col, 1.5f * u);
    pen.SetLineJoin(LineJoinRound);
    switch (i) {
    case MODE_RECT: {
        Pen dash(col, 1.5f * u);
        dash.SetDashStyle(DashStyleDash);
        g.DrawRectangle(&dash, cx - 8 * u, cy - 6 * u, 16 * u, 12 * u);
        break;
    }
    case MODE_WINDOW:
        g.DrawRectangle(&pen, cx - 8 * u, cy - 6 * u, 16 * u, 12 * u);
        g.DrawLine(&pen, cx - 8 * u, cy - 2.5f * u, cx + 8 * u, cy - 2.5f * u);
        break;
    case MODE_FULL:
        g.DrawRectangle(&pen, cx - 9 * u, cy - 7 * u, 18 * u, 12 * u);
        g.DrawLine(&pen, cx - 4 * u, cy + 8 * u, cx + 4 * u, cy + 8 * u);
        g.DrawLine(&pen, cx, cy + 5 * u, cx, cy + 8 * u);
        break;
    case MODE_FREE: {
        PointF pts[] = {{cx - 8 * u, cy - 1 * u}, {cx - 3 * u, cy - 7 * u}, {cx + 6 * u, cy - 6 * u},
                        {cx + 8 * u, cy + 1 * u}, {cx + 2 * u, cy + 6 * u}, {cx - 6 * u, cy + 5 * u}};
        g.DrawClosedCurve(&pen, pts, 6);
        break;
    }
    default:  // close
        g.DrawLine(&pen, cx - 6 * u, cy - 6 * u, cx + 6 * u, cy + 6 * u);
        g.DrawLine(&pen, cx + 6 * u, cy - 6 * u, cx - 6 * u, cy + 6 * u);
    }
}

void drawPill(HDC dc, const Rc &r, const wchar_t *text) {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    GraphicsPath p;
    float rad = (float)S(6), l = (float)r.l, t = (float)r.t, rr = (float)r.r, b = (float)r.b;
    p.AddArc(l, t, rad * 2, rad * 2, 180, 90);
    p.AddArc(rr - rad * 2, t, rad * 2, rad * 2, 270, 90);
    p.AddArc(rr - rad * 2, b - rad * 2, rad * 2, rad * 2, 0, 90);
    p.AddArc(l, b - rad * 2, rad * 2, rad * 2, 90, 90);
    p.CloseFigure();
    SolidBrush bg(Color(235, 32, 32, 32));
    g.FillPath(&bg, &p);
    if (text) {
        HGDIOBJ of = SelectObject(dc, ov->font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT rc{r.l, r.t, r.r, r.b};
        DrawTextW(dc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
    }
}

void paint(HDC dc, const RECT &pr) {
    int pw = pr.right - pr.left, ph = pr.bottom - pr.top;
    if (pw <= 0 || ph <= 0) return;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, pw, ph);
    HGDIOBJ ob = SelectObject(mem, bmp);
    SetViewportOrgEx(mem, -pr.left, -pr.top, nullptr);
    BitBlt(mem, pr.left, pr.top, pw, ph, ov->dcDim, pr.left, pr.top, SRCCOPY);
    Rc s = selection();
    if (ov->mode == MODE_FREE && ov->dragging && ov->path.size() > 1) {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        std::vector<Point> pts;
        for (const Pt &p : ov->path) pts.push_back({p.x, p.y});
        Pen pen(Color(255, 167, 139, 250), (REAL)S(2));  // OV_ACCENT
        pen.SetLineJoin(LineJoinRound);
        g.DrawLines(&pen, pts.data(), (INT)pts.size());
    } else if (!s.empty()) {
        BitBlt(mem, s.l, s.t, s.w(), s.h(), ov->dcBright, s.l, s.t, SRCCOPY);
        HPEN pen = CreatePen(PS_SOLID, S(2), OV_ACCENT);
        HGDIOBJ op = SelectObject(mem, pen), obr = SelectObject(mem, GetStockObject(NULL_BRUSH));
        int o = S(2) / 2 + 1;
        Rectangle(mem, s.l - o, s.t - o, s.r + o, s.b + o);
        SelectObject(mem, op), SelectObject(mem, obr);
        DeleteObject(pen);
        wchar_t txt[48];
        swprintf(txt, 48, L"%d × %d", s.w(), s.h());
        drawPill(mem, labelBox(s), txt);
    }
    // mode bar and hint
    RECT bar{ov->bar.l, ov->bar.t, ov->bar.r, ov->bar.b}, isect;
    if (IntersectRect(&isect, &bar, &pr)) {
        drawPill(mem, ov->bar, nullptr);
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        for (int i = 0; i <= MODE_COUNT; i++) {
            const Rc &r = ov->btn[i];
            if (i == ov->mode || i == ov->hot) {
                SolidBrush hb(i == ov->mode ? Color(255, 91, 33, 182) : Color(255, 70, 70, 70));
                g.FillRectangle(&hb, r.l + S(2), r.t + S(2), r.w() - S(4), r.h() - S(4));
            }
            drawIcon(g, i, r, Color(255, 255, 255, 255));
        }
        Pen sep(Color(255, 90, 90, 90), 1);
        int sx = ov->btn[MODE_COUNT].l - S(5);
        g.DrawLine(&sep, sx, ov->bar.t + S(10), sx, ov->bar.b - S(10));
    }
    RECT hint{ov->hint.l, ov->hint.t, ov->hint.r, ov->hint.b};
    if (!ov->dragging && IntersectRect(&isect, &hint, &pr)) {
        static const wchar_t *hints[MODE_COUNT] = {L"Drag to capture an area · Esc to cancel",
                                                   L"Click a window to capture it · Esc to cancel", L"",
                                                   L"Draw around the area · Esc to cancel"};
        drawPill(mem, ov->hint, hints[ov->mode]);
    }
    SetViewportOrgEx(mem, 0, 0, nullptr);
    BitBlt(dc, pr.left, pr.top, pw, ph, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
}

int buttonAt(Pt p) {
    for (int i = 0; i <= MODE_COUNT; i++)
        if (ov->btn[i].contains(p.x, p.y)) return i;
    return -1;
}

LRESULT CALLBACK overlayProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (!ov) return DefWindowProcW(h, m, wp, lp);
    Pt p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc, ps.rcPaint);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {
        RECT all{0, 0, ov->frame.w, ov->frame.h};
        paint((HDC)wp, all);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_DPICHANGED: return 0;  // the overlay spans every monitor in physical pixels; never resize it
    case WM_SETCURSOR: {
        POINT c;
        GetCursorPos(&c);
        ScreenToClient(h, &c);
        SetCursor(LoadCursorW(nullptr, buttonAt({c.x, c.y}) >= 0 ? IDC_ARROW : IDC_CROSS));
        return TRUE;
    }
    case WM_MOUSEMOVE: {
        int hot = ov->dragging ? -1 : buttonAt(p);
        if (hot != ov->hot) {
            ov->hot = hot;
            invalidate(ov->bar);
        }
        Rc before = dirtyArea(selection());
        if (ov->mode == MODE_WINDOW && !ov->dragging) {
            int hv = hot >= 0 ? -1 : windowAt(ov->wins, p);
            if (hv == ov->hover) return 0;
            ov->hover = hv;
        } else if (ov->dragging && ov->mode == MODE_RECT) {
            ov->b = p;
            ov->shift = (wp & MK_SHIFT) != 0;
        } else if (ov->dragging && ov->mode == MODE_FREE) {
            Pt last = ov->path.back();
            if (last.x == p.x && last.y == p.y) return 0;
            ov->path.push_back({std::clamp(p.x, 0, ov->frame.w - 1), std::clamp(p.y, 0, ov->frame.h - 1)});
            invalidate(inflateRc(dragRect(last, p), S(4)));
            return 0;
        } else
            return 0;
        invalidate(before);
        invalidate(dirtyArea(selection()));
        if (!ov->dragging) invalidate(ov->hint);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int b = buttonAt(p);
        if (b == MODE_COUNT) return finish(nullptr), 0;
        if (b >= 0) return setMode(b), 0;
        if (ov->mode == MODE_WINDOW) return 0;
        ov->dragging = true;
        ov->a = ov->b = p;
        ov->shift = (wp & MK_SHIFT) != 0;
        ov->path.assign(1, p);
        SetCapture(h);
        invalidate(ov->hint);
        invalidate(ov->bar);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (ov->mode == MODE_WINDOW) {
            if (buttonAt(p) < 0 && ov->hover >= 0) finishRect(ov->wins[ov->hover]);
            return 0;
        }
        if (!ov->dragging) return 0;
        ReleaseCapture();
        if (ov->mode == MODE_RECT) {
            ov->b = p;
            Rc s = selection();
            if (s.w() >= 2 && s.h() >= 2) return finishRect(s), 0;
        } else if (ov->path.size() >= 3) {
            Rc bnd = intersect(polygonBounds(ov->path), {0, 0, ov->frame.w, ov->frame.h});
            if (bnd.w() >= 2 && bnd.h() >= 2) {
                auto *c = new Captured;
                c->img = freeformCut(ov->frame.bits, ov->frame.w, ov->frame.h, ov->path);
                c->screen = offsetRc(bnd, ov->frame.origin.l, ov->frame.origin.t);
                return finish(c), 0;
            }
        }
        ov->dragging = false;  // a click without a drag: start over
        ov->path.clear();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_RBUTTONUP:
        if (ov->dragging) {
            ov->dragging = false;
            ReleaseCapture();
            InvalidateRect(h, nullptr, FALSE);
        } else
            finish(nullptr);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) finish(nullptr);
        return 0;
    case WM_DESTROY: {
        SelectObject(ov->dcBright, ov->oldBright);
        SelectObject(ov->dcDim, ov->oldDim);
        DeleteDC(ov->dcBright);
        DeleteDC(ov->dcDim);
        DeleteObject(ov->dimBmp);
        DeleteObject(ov->font);
        freeFrame(ov->frame);
        delete ov;
        ov = nullptr;
        return 0;
    }
    }
    return DefWindowProcW(h, m, wp, lp);
}
}  // namespace

HWND startOverlay(HWND owner, Frame frame, std::vector<Rc> windows, int mode, bool test) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = overlayProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"KlippOverlay";
        RegisterClassExW(&wc);
        reg = true;
    }
    if (ov) DestroyWindow(ov->hwnd);
    ov = new Overlay;
    ov->owner = owner;
    ov->frame = frame;
    ov->mode = mode == MODE_FULL ? MODE_RECT : mode;
    ov->test = test;
    for (Rc &r : windows) {
        Rc f = intersect(offsetRc(r, -frame.origin.l, -frame.origin.t), {0, 0, frame.w, frame.h});
        if (!f.empty()) ov->wins.push_back(f);
    }
    uint32_t *dimBits = nullptr;
    ov->dimBmp = makeDib(frame.w, frame.h, &dimBits);
    for (size_t i = 0, n = (size_t)frame.w * frame.h; i < n; i++) dimBits[i] = dimPixel(frame.bits[i]);
    ov->dcBright = CreateCompatibleDC(nullptr);
    ov->dcDim = CreateCompatibleDC(nullptr);
    ov->oldBright = SelectObject(ov->dcBright, frame.bmp);
    ov->oldDim = SelectObject(ov->dcDim, ov->dimBmp);
    POINT cur{};
    GetCursorPos(&cur);
    layoutBar({(int)cur.x, (int)cur.y});
    // Test mode: far outside every monitor, not topmost, never activated.
    int x = test ? -32000 + 100 : frame.origin.l, y = test ? -32000 + 100 : frame.origin.t;
    HWND h = CreateWindowExW(test ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                             L"KlippOverlay", L"Klipp capture", WS_POPUP, x, y, frame.w, frame.h, owner, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    ov->hwnd = h;
    if (!h) {
        overlayProc(nullptr, WM_DESTROY, 0, 0);
        PostMessageW(owner, WM_APP_CAPTURED, 0, 0);
        return nullptr;
    }
    if (test) {
        ShowWindow(h, SW_SHOWNOACTIVATE);
    } else {
        ShowWindow(h, SW_SHOW);
        SetForegroundWindow(h);
        SetFocus(h);
    }
    return h;
}
