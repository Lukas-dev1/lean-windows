// Performance page: resource list with sparklines on the left, big graphs and figures on the right.
#include "app.h"
#include <windowsx.h>

enum { R_CPU, R_MEM, R_DISK, R_NET, R_GPU };
struct Res { int kind, idx; };

static HWND s_wnd;
static std::vector<Res> s_items;
static int s_cur = 0, s_scroll = 0;
static bool s_perCore = false;
static const int kItemH = 74, kListW = 250;

static int listW() { return S(kListW); }

static std::wstring ghz(double mhz) { return fmtFixed(mhz / 1000, 2) + L" GHz"; }

static double niceMax(double v, double floor) {
    double m = floor;
    while (m < v) {
        double steps[] = { 2, 2.5, 2 };  // 1, 2, 5, 10, 20, 50...
        for (double s : steps) { m *= s; if (m >= v) break; }
    }
    return m;
}

static COLORREF resColor(const Res& r) {
    switch (r.kind) {
    case R_CPU: return kCpuColor;
    case R_MEM: return kMemColor;
    case R_DISK: return kDiskColor;
    case R_NET: return kNetColor;
    default: return kGpuColor;
    }
}

static void drawGraph(HDC dc, RECT r, const History& h, double maxv, COLORREF c, const History* dashed = nullptr, bool grid = true) {
    fillRect(dc, r, T.bg);
    int w = r.right - r.left, ht = r.bottom - r.top;
    if (w < 4 || ht < 4) return;
    if (grid) {
        HPEN gp = CreatePen(PS_SOLID, 1, blend(c, T.bg, T.dark ? 0.78f : 0.86f));
        HGDIOBJ op = SelectObject(dc, gp);
        for (int i = 1; i < 10; i++) {
            int y = r.top + ht * i / 10;
            MoveToEx(dc, r.left, y, nullptr); LineTo(dc, r.right, y);
        }
        // Vertical lines scroll left with time, like Task Manager.
        double step = w / 20.0, off = fmod(g_tick * (w / (double)(History::N - 1)), step);
        for (double x = r.right - off; x > r.left; x -= step) {
            MoveToEx(dc, (int)x, r.top, nullptr); LineTo(dc, (int)x, r.bottom);
        }
        SelectObject(dc, op);
        DeleteObject(gp);
    }
    if (maxv <= 0) maxv = 1;
    auto pts = [&](const History& hh, std::vector<POINT>& p) {
        for (int i = 0; i < hh.count; i++) {
            double v = (std::min)((double)hh.back(i), maxv);
            p.push_back({ r.right - 1 - (int)((double)i * (w - 1) / (History::N - 1)), r.bottom - 1 - (int)(v / maxv * (ht - 2)) });
        }
    };
    std::vector<POINT> p;
    pts(h, p);
    if (p.size() >= 2) {
        std::vector<POINT> poly = p;
        poly.push_back({ p.back().x, r.bottom - 1 });
        poly.push_back({ p.front().x, r.bottom - 1 });
        HBRUSH fb = CreateSolidBrush(blend(c, T.bg, T.dark ? 0.7f : 0.82f));
        HPEN np = CreatePen(PS_NULL, 0, 0);
        HGDIOBJ ob = SelectObject(dc, fb), op = SelectObject(dc, np);
        Polygon(dc, poly.data(), (int)poly.size());
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(fb); DeleteObject(np);
        HPEN lp = CreatePen(PS_SOLID, (std::max)(1, S(1)), c);
        op = SelectObject(dc, lp);
        Polyline(dc, p.data(), (int)p.size());
        SelectObject(dc, op);
        DeleteObject(lp);
    }
    if (dashed) {
        std::vector<POINT> q;
        pts(*dashed, q);
        if (q.size() >= 2) {
            HPEN dp = CreatePen(PS_DOT, 1, c);
            HGDIOBJ op = SelectObject(dc, dp);
            SetBkMode(dc, TRANSPARENT);
            Polyline(dc, q.data(), (int)q.size());
            SelectObject(dc, op);
            DeleteObject(dp);
        }
    }
    HBRUSH bb = CreateSolidBrush(c);
    FrameRect(dc, &r, bb);
    DeleteObject(bb);
}

// ---- what to show for each resource -----------------------------------------------

struct Stat { std::wstring label, value; };
struct Graph { std::wstring label, right; const History* h; const History* dashed; double maxv; };
struct Detail {
    std::wstring title, subtitle, line1, line2;  // line1/line2 are for the left list
    std::vector<Graph> graphs;
    std::vector<Stat> stats;     // big figures
    std::vector<Stat> kv;        // small key/value table
    int columns = 1;             // graph grid columns
    bool memBar = false;
};

static Detail detailOf(const Res& r) {
    SysInfo& s = g_sys;
    Detail d;
    switch (r.kind) {
    case R_CPU: {
        d.title = L"CPU";
        d.subtitle = s.cpuName;
        d.line1 = fmtPct(s.cpu, 0) + (s.mhz > 0 ? L"  " + ghz(s.mhz) : L"");
        if (s_perCore) {
            for (int i = 0; i < s.ncpu && i < (int)s.coreHist.size(); i++) d.graphs.push_back({ L"", L"", &s.coreHist[i], nullptr, 100 });
            d.columns = 1;
            while (d.columns * d.columns < s.ncpu) d.columns++;
            if (!d.graphs.empty()) { d.graphs[0].label = L"% Utilization over 60 seconds"; d.graphs[0].right = L"100%"; }
        } else {
            d.graphs.push_back({ L"% Utilization over 60 seconds", L"100%", &s.cpuHist, nullptr, 100 });
        }
        d.stats = { { L"Utilization", fmtPct(s.cpu, 0) }, { L"Speed", s.mhz > 0 ? ghz(s.mhz) : L"-" },
                    { L"Processes", fmtGrouped(s.procs) }, { L"Threads", fmtGrouped(s.threads) },
                    { L"Handles", fmtGrouped(s.handles) }, { L"Up time", fmtUptime(s.uptime) } };
        d.kv = { { L"Base speed:", s.baseMhz ? ghz(s.baseMhz) : L"-" }, { L"Sockets:", std::to_wstring(s.sockets) },
                 { L"Cores:", std::to_wstring(s.cores) }, { L"Logical processors:", std::to_wstring(s.ncpu) },
                 { L"Virtualization:", s.virt ? L"Enabled" : L"Disabled" }, { L"L1 cache:", fmtSize((double)s.l1) },
                 { L"L2 cache:", fmtSize((double)s.l2) }, { L"L3 cache:", fmtSize((double)s.l3) } };
        break;
    }
    case R_MEM: {
        u64 used = s.memTotal - s.memAvail;
        d.title = L"Memory";
        d.subtitle = fmtSize((double)(s.installed ? s.installed : s.memTotal));
        d.line1 = fmtFixed(used / 1073741824.0, 1) + L"/" + fmtSize((double)s.memTotal) + L" (" + fmtPct(s.memTotal ? 100.0 * used / s.memTotal : 0, 0) + L")";
        d.graphs.push_back({ L"Memory usage", fmtSize((double)s.memTotal), &s.memHist, nullptr, (double)s.memTotal });
        d.memBar = true;
        d.stats = { { L"In use", fmtSize((double)used) }, { L"Available", fmtSize((double)s.memAvail) },
                    { L"Committed", fmtFixed(s.commit / 1073741824.0, 1) + L"/" + fmtSize((double)s.commitLimit) },
                    { L"Cached", fmtSize((double)s.cache) }, { L"Paged pool", fmtSize((double)s.paged) },
                    { L"Non-paged pool", fmtSize((double)s.npaged) } };
        if (s.installed > s.memTotal) d.kv = { { L"Hardware reserved:", fmtSize((double)(s.installed - s.memTotal)) } };
        break;
    }
    case R_DISK: {
        Disk& k = s.disks[r.idx];
        d.title = k.label;
        d.subtitle = k.model;
        d.line1 = std::wstring(k.ssd ? L"SSD" : L"HDD");
        d.line2 = fmtPct(k.active, 0);
        double mx = niceMax((std::max)(k.rHist.maxv(), k.wHist.maxv()), 100 * 1024);
        d.graphs.push_back({ L"Active time", L"100%", &k.hist, nullptr, 100 });
        d.graphs.push_back({ L"Disk transfer rate", fmtRate(mx), &k.rHist, &k.wHist, mx });
        d.stats = { { L"Active time", fmtPct(k.active, 0) }, { L"Average response time", fmtFixed(k.resp, 1) + L" ms" },
                    { L"Read speed", fmtRate(k.read) }, { L"Write speed", fmtRate(k.write) } };
        d.kv = { { L"Capacity:", k.capacity ? fmtSize((double)k.capacity, 0) : L"-" }, { L"System disk:", k.system ? L"Yes" : L"No" },
                 { L"Type:", k.ssd ? L"SSD" : L"HDD" } };
        break;
    }
    case R_NET: {
        Net& n = s.nets[r.idx];
        d.title = n.wifi ? L"Wi-Fi" : L"Ethernet";
        d.subtitle = n.desc;
        d.line1 = L"S: " + fmtBits(n.out);
        d.line2 = L"R: " + fmtBits(n.in);
        double mx = niceMax((std::max)(n.inHist.maxv(), n.outHist.maxv()), 100000);
        d.graphs.push_back({ L"Throughput", fmtBits(mx), &n.inHist, &n.outHist, mx });
        d.stats = { { L"Send", fmtBits(n.out) }, { L"Receive", fmtBits(n.in) } };
        d.kv = { { L"Adapter name:", n.alias }, { L"Connection type:", n.wifi ? L"Wi-Fi" : L"Ethernet" },
                 { L"Link speed:", n.speed ? fmtBits((double)n.speed) : L"-" },
                 { L"IPv4 address:", n.ipv4.empty() ? L"-" : n.ipv4 }, { L"IPv6 address:", n.ipv6.empty() ? L"-" : n.ipv6 } };
        break;
    }
    case R_GPU: {
        Gpu& g = s.gpus[r.idx];
        d.title = L"GPU " + std::to_wstring(r.idx);
        d.subtitle = g.name;
        d.line1 = g.name;
        d.line2 = fmtPct(g.util, 0);
        // The four busiest engine types, Task Manager's usual 3D / Copy / Video pair first.
        std::vector<std::wstring> order;
        for (auto* e : { L"3D", L"Copy", L"VideoEncode", L"VideoDecode" }) if (g.engHist.count(e)) order.push_back(e);
        for (auto& [k, h] : g.engHist) if (order.size() < 4 && std::find(order.begin(), order.end(), k) == order.end()) order.push_back(k);
        for (auto& k : order) {
            auto it = g.engines.find(k);
            std::wstring name = k == L"VideoEncode" ? L"Video Encode" : k == L"VideoDecode" ? L"Video Decode" : k;
            d.graphs.push_back({ name, fmtPct(it == g.engines.end() ? 0 : it->second, 0), &g.engHist[k], nullptr, 100 });
        }
        if (d.graphs.empty()) d.graphs.push_back({ L"Utilization", L"100%", &g.hist, nullptr, 100 });
        d.columns = d.graphs.size() > 1 ? 2 : 1;
        d.stats = { { L"Utilization", fmtPct(g.util, 0) },
                    { L"Dedicated GPU memory", fmtFixed(g.dedUsed / 1073741824.0, 1) + L"/" + fmtSize((double)g.dedTotal) },
                    { L"Shared GPU memory", fmtFixed(g.shUsed / 1073741824.0, 1) + L"/" + fmtSize((double)g.shTotal) },
                    { L"GPU memory", fmtFixed((g.dedUsed + g.shUsed) / 1073741824.0, 1) + L"/" + fmtSize((double)(g.dedTotal + g.shTotal)) } };
        break;
    }
    }
    return d;
}

static const History& sparkOf(const Res& r, double& maxv) {
    maxv = 100;
    switch (r.kind) {
    case R_MEM: maxv = (double)g_sys.memTotal; return g_sys.memHist;
    case R_DISK: return g_sys.disks[r.idx].hist;
    case R_NET: { Net& n = g_sys.nets[r.idx]; maxv = niceMax(n.inHist.maxv(), 100000); return n.inHist; }
    case R_GPU: return g_sys.gpus[r.idx].hist;
    }
    return g_sys.cpuHist;
}

// ---- painting ----------------------------------------------------------------------

static void paintList(HDC dc, RECT cr) {
    RECT lr = { 0, 0, listW(), cr.bottom };
    fillRect(dc, lr, T.bg);
    for (int i = 0; i < (int)s_items.size(); i++) {
        RECT ir = { S(6), S(6) + i * S(kItemH) - s_scroll, listW() - S(6), S(6) + (i + 1) * S(kItemH) - s_scroll - S(4) };
        if (ir.bottom < 0 || ir.top > cr.bottom) continue;
        if (i == s_cur) {
            HBRUSH b = CreateSolidBrush(T.sel);
            HPEN p = CreatePen(PS_NULL, 0, 0);
            HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
            RoundRect(dc, ir.left, ir.top, ir.right, ir.bottom, S(8), S(8));
            SelectObject(dc, ob); SelectObject(dc, op);
            DeleteObject(b); DeleteObject(p);
        }
        const Res& r = s_items[i];
        double mx;
        const History& h = sparkOf(r, mx);
        RECT g = { ir.left + S(8), ir.top + S(10), ir.left + S(78), ir.bottom - S(10) };
        const History* dashed = r.kind == R_NET ? &g_sys.nets[r.idx].outHist : nullptr;
        drawGraph(dc, g, h, mx, resColor(r), dashed, false);
        Detail d = detailOf(r);
        RECT t1 = { g.right + S(12), ir.top + S(8), ir.right - S(4), ir.top + S(30) };
        drawText(dc, d.title, t1, T.text, g_fontTitle, DT_LEFT | DT_VCENTER);
        RECT t2 = { t1.left, t1.bottom, t1.right, t1.bottom + S(18) };
        drawText(dc, d.line1, t2, T.sub, g_font, DT_LEFT | DT_VCENTER);
        RECT t3 = { t1.left, t2.bottom, t1.right, t2.bottom + S(18) };
        drawText(dc, d.line2, t3, T.sub, g_font, DT_LEFT | DT_VCENTER);
    }
    RECT sep = { listW() - 1, 0, listW(), cr.bottom };
    fillRect(dc, sep, T.line);
}

static void paintDetail(HDC dc, RECT cr) {
    if (s_cur >= (int)s_items.size()) return;
    const Res& r = s_items[s_cur];
    COLORREF c = resColor(r);
    Detail d = detailOf(r);
    RECT a = { listW() + S(24), S(12), cr.right - S(24), cr.bottom - S(12) };
    if (a.right - a.left < S(200)) return;
    RECT tr = { a.left, a.top, a.right, a.top + S(44) };
    drawText(dc, d.title, tr, T.text, g_fontBig, DT_LEFT | DT_VCENTER);
    SIZE ts;
    HGDIOBJ of = SelectObject(dc, g_fontBig);
    GetTextExtentPoint32W(dc, d.title.c_str(), (int)d.title.size(), &ts);
    SelectObject(dc, of);
    RECT sr = { a.left + ts.cx + S(24), a.top, a.right, a.top + S(44) };
    drawText(dc, d.subtitle, sr, T.text, g_fontTitle, DT_RIGHT | DT_VCENTER);

    // Bottom block: big figures, with the key/values to their right when there is room, else below.
    int W = a.right - a.left, colW = S(160), kvW = S(300);
    bool kvRight = W >= 3 * colW + S(24) + kvW;
    int statCols = kvRight || W >= 3 * colW ? 3 : 2;
    int rowsOfStats = ((int)d.stats.size() + statCols - 1) / statCols;
    int statsH = rowsOfStats * S(52) + S(8);
    int kvH = (int)d.kv.size() * S(20);
    int bottomH = (kvRight ? (std::max)(statsH, kvH) : statsH + kvH + S(8)) + S(12);
    int barH = d.memBar ? S(64) : 0;
    int top = a.top + S(52);
    int gArea = a.bottom - bottomH - barH - top - S(22);
    if (gArea < S(60)) gArea = S(60);

    int n = (int)d.graphs.size(), colsN = (std::max)(1, d.columns), rowsN = (n + colsN - 1) / colsN;
    bool labels = s_perCore && r.kind == R_CPU ? false : true;
    int labelH = labels ? S(20) : 0;
    int gapX = S(8), gapY = labels ? S(10) : S(4);
    if (s_perCore && r.kind == R_CPU) {
        RECT lr = { a.left, top, a.right, top + S(20) };
        drawText(dc, L"% Utilization over 60 seconds", lr, T.sub, g_font, DT_LEFT | DT_VCENTER);
        drawText(dc, L"100%", lr, T.sub, g_font, DT_RIGHT | DT_VCENTER);
        top += S(22);
        gArea -= S(22);
    }
    int gw = (a.right - a.left - gapX * (colsN - 1)) / colsN;
    int gh = (gArea - (rowsN - 1) * gapY) / rowsN - labelH;
    if (gh < S(16)) gh = S(16);
    for (int i = 0; i < n; i++) {
        int cx = i % colsN, cy = i / colsN;
        int x = a.left + cx * (gw + gapX), y = top + cy * (gh + labelH + gapY);
        const Graph& g = d.graphs[i];
        if (labels) {
            RECT lr = { x, y, x + gw, y + labelH };
            drawText(dc, g.label, lr, T.sub, g_font, DT_LEFT | DT_VCENTER);
            drawText(dc, g.right, lr, T.sub, g_font, DT_RIGHT | DT_VCENTER);
        }
        RECT gr = { x, y + labelH, x + gw, y + labelH + gh };
        drawGraph(dc, gr, *g.h, g.maxv, c, g.dashed, true);
    }
    int y = top + rowsN * (gh + labelH + gapY) - gapY;
    RECT ax = { a.left, y + S(2), a.right, y + S(20) };
    drawText(dc, L"60 seconds", ax, T.sub, g_font, DT_LEFT | DT_TOP);
    drawText(dc, L"0", ax, T.sub, g_font, DT_RIGHT | DT_TOP);
    y += S(24);

    if (d.memBar) {
        SysInfo& s = g_sys;
        RECT lr = { a.left, y, a.right, y + S(20) };
        drawText(dc, L"Memory composition", lr, T.sub, g_font, DT_LEFT | DT_VCENTER);
        RECT b = { a.left, y + S(22), a.right, y + S(22) + S(32) };
        fillRect(dc, b, T.bg);
        double tot = s.memTotal ? (double)s.memTotal : 1;
        double used = (double)(s.memTotal - s.memAvail);
        double cached = (std::min)((double)s.cache, (double)s.memAvail);
        int w = b.right - b.left;
        int x1 = b.left + (int)(used / tot * w), x2 = x1 + (int)(cached / tot * w);
        RECT u = { b.left, b.top, x1, b.bottom }, ca = { x1, b.top, x2, b.bottom };
        fillRect(dc, u, blend(c, T.bg, T.dark ? 0.55f : 0.65f));
        fillRect(dc, ca, blend(c, T.bg, T.dark ? 0.8f : 0.88f));
        HBRUSH bb = CreateSolidBrush(c);
        FrameRect(dc, &b, bb);
        DeleteObject(bb);
        HPEN p = CreatePen(PS_SOLID, 1, c);
        HGDIOBJ op = SelectObject(dc, p);
        for (int xx : { x1, x2 }) if (xx > b.left && xx < b.right - 1) { MoveToEx(dc, xx, b.top, nullptr); LineTo(dc, xx, b.bottom); }
        SelectObject(dc, op);
        DeleteObject(p);
        y += barH;
    }

    int sx = a.left;
    for (int i = 0; i < (int)d.stats.size(); i++) {
        int cx = i % statCols, cy = i / statCols;
        RECT lr = { sx + cx * colW, y + cy * S(52), sx + (cx + 1) * colW - S(8), y + cy * S(52) + S(18) };
        drawText(dc, d.stats[i].label, lr, T.sub, g_font, DT_LEFT | DT_VCENTER);
        RECT vr = { lr.left, lr.bottom, lr.right + S(40), lr.bottom + S(30) };
        drawText(dc, d.stats[i].value, vr, T.text, g_fontValue, DT_LEFT | DT_VCENTER);
    }
    int kx = kvRight ? (std::max)(sx + 3 * colW + S(24), (int)a.right - kvW) : sx;
    int ky = kvRight ? y : y + statsH;
    for (int i = 0; i < (int)d.kv.size(); i++) {
        RECT kr = { kx, ky + i * S(20), kx + S(150), ky + (i + 1) * S(20) };
        drawText(dc, d.kv[i].label, kr, T.sub, g_font, DT_LEFT | DT_VCENTER);
        RECT vr = { kr.right, kr.top, a.right, kr.bottom };
        drawText(dc, d.kv[i].value, vr, T.text, g_font, DT_LEFT | DT_VCENTER);
    }
}

static std::wstring detailText() {
    if (s_cur >= (int)s_items.size()) return L"";
    Detail d = detailOf(s_items[s_cur]);
    std::wstring s = d.title + L"\r\n\r\n\t" + d.subtitle + L"\r\n";
    for (auto& x : d.stats) s += L"\t" + x.label + L"\t" + x.value + L"\r\n";
    for (auto& x : d.kv) s += L"\t" + x.label + L"\t" + x.value + L"\r\n";
    return s;
}

static void copyDetail(HWND h) {
    std::wstring s = detailText();
    if (!OpenClipboard(h)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (g) {
        memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        SetClipboardData(CF_UNICODETEXT, g);
    }
    CloseClipboard();
}

static void setCur(int i) {
    if (s_items.empty()) return;
    s_cur = (std::max)(0, (std::min)(i, (int)s_items.size() - 1));
    RECT cr;
    GetClientRect(s_wnd, &cr);
    int top = S(6) + s_cur * S(kItemH);
    if (top - s_scroll < 0) s_scroll = top - S(6);
    if (top + S(kItemH) - s_scroll > cr.bottom) s_scroll = top + S(kItemH) - cr.bottom;
    regSetInt(L"PerfItem", (DWORD)s_cur);
    InvalidateRect(s_wnd, nullptr, FALSE);
}

static LRESULT CALLBACK perfProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT cr;
        GetClientRect(h, &cr);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        fillRect(mem, cr, T.bg);
        SetBkMode(mem, TRANSPARENT);
        paintList(mem, cr);
        paintDetail(mem, cr);
        BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l) + s_scroll - S(6);
        if (x < listW() && y >= 0) setCur(y / S(kItemH));
        return 0;
    }
    case WM_MOUSEWHEEL: {
        RECT cr;
        GetClientRect(h, &cr);
        int maxScroll = (std::max)(0, S(12) + (int)s_items.size() * S(kItemH) - (int)cr.bottom);
        s_scroll = (std::max)(0, (std::min)(maxScroll, s_scroll - GET_WHEEL_DELTA_WPARAM(w) * S(kItemH) / WHEEL_DELTA));
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_KEYDOWN:
        if (w == VK_UP) setCur(s_cur - 1);
        else if (w == VK_DOWN) setCur(s_cur + 1);
        else if (w == 'C' && GetKeyState(VK_CONTROL) < 0) copyDetail(h);
        return 0;
    case WM_CONTEXTMENU: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (pt.x == -1) { RECT r; GetWindowRect(h, &r); pt = { r.left + listW() + S(40), r.top + S(80) }; }
        HMENU menu = CreatePopupMenu();
        if (s_cur < (int)s_items.size() && s_items[s_cur].kind == R_CPU) {
            HMENU sub = CreatePopupMenu();
            AppendMenuW(sub, MF_STRING | (s_perCore ? 0 : MF_CHECKED), 1, L"&Overall utilization");
            AppendMenuW(sub, MF_STRING | (s_perCore ? MF_CHECKED : 0), 2, L"&Logical processors");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"Change graph &to");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        AppendMenuW(menu, MF_STRING, 3, L"&Copy\tCtrl+C");
        int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, nullptr);
        DestroyMenu(menu);
        if (cmd == 1 || cmd == 2) { s_perCore = cmd == 2; regSetInt(L"PerCore", s_perCore); InvalidateRect(h, nullptr, FALSE); }
        if (cmd == 3) copyDetail(h);
        return 0;
    }
    case WM_SIZE:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createPerfView(HWND parent) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = perfProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"AktivitetPerf";
    wc.style = CS_DBLCLKS;
    RegisterClassW(&wc);
    s_perCore = regInt(L"PerCore", 0) != 0;
    s_cur = (int)regInt(L"PerfItem", 0);
    s_wnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_CHILD | WS_TABSTOP, 0, 0, 0, 0, parent, nullptr, wc.hInstance, nullptr);
    return s_wnd;
}

void perfUpdate() {
    s_items.clear();
    s_items.push_back({ R_CPU, 0 });
    s_items.push_back({ R_MEM, 0 });
    for (int i = 0; i < (int)g_sys.disks.size(); i++) s_items.push_back({ R_DISK, i });
    for (int i = 0; i < (int)g_sys.nets.size(); i++) s_items.push_back({ R_NET, i });
    for (int i = 0; i < (int)g_sys.gpus.size(); i++) s_items.push_back({ R_GPU, i });
    if (s_cur >= (int)s_items.size()) s_cur = 0;
    if (IsWindowVisible(s_wnd)) InvalidateRect(s_wnd, nullptr, FALSE);
}

void perfThemeChanged() { InvalidateRect(s_wnd, nullptr, FALSE); }
