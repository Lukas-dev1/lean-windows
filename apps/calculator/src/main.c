/* main.c - kalkylator: native Win32 front end for engine.c. */
#define _CRT_SECURE_NO_WARNINGS
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include "engine.c"

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "advapi32")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

enum { U_2ND = 1000, U_HYP, U_ANGLE };   /* UI-only keys */
enum { ID_KEY = 1000, ID_STD = 3000, ID_SCI, ID_HIST, ID_HISTCLEAR, ID_COPY, ID_PASTE,
       ID_DEG, ID_RAD, ID_GRAD, ID_TOP, ID_LIST };
#define MAXHIST 100

typedef struct { const wchar_t *t, *t2; int k, k2; } Btn;   /* label, 2nd label, key, 2nd key */
static wchar_t decLabel[2] = L".";

static const Btn STD[] = {
    {L"%", 0, K_PCT}, {L"CE", 0, K_CE}, {L"C", 0, K_CLEAR}, {L"\x232B", 0, K_BACK},
    {L"1/x", 0, K_INV}, {L"x\xB2", 0, K_SQR}, {L"\x221Ax", 0, K_SQRT}, {L"\xF7", 0, K_DIV},
    {L"7", 0, 7}, {L"8", 0, 8}, {L"9", 0, 9}, {L"\xD7", 0, K_MUL},
    {L"4", 0, 4}, {L"5", 0, 5}, {L"6", 0, 6}, {L"\x2212", 0, K_SUB},
    {L"1", 0, 1}, {L"2", 0, 2}, {L"3", 0, 3}, {L"+", 0, K_ADD},
    {L"+/\x2212", 0, K_NEG}, {L"0", 0, 0}, {decLabel, 0, K_DOT}, {L"=", 0, K_EQ},
};
static const Btn SCI[] = {
    {L"2nd", 0, U_2ND}, {L"DEG", 0, U_ANGLE}, {L"sin", 0, K_SIN}, {L"cos", 0, K_COS}, {L"tan", 0, K_TAN},
    {L"HYP", 0, U_HYP}, {L"\x3C0", 0, K_PI}, {L"e", 0, K_E}, {L"exp", 0, K_EXP}, {L"mod", 0, K_MOD},
    {L"x\xB2", L"x\xB3", K_SQR, K_CUBE}, {L"1/x", L"|x|", K_INV, K_ABS}, {L"CE", 0, K_CE}, {L"C", 0, K_CLEAR}, {L"\x232B", 0, K_BACK},
    {L"\x221Ax", L"\x221Bx", K_SQRT, K_CBRT}, {L"(", 0, K_LPAR}, {L")", 0, K_RPAR}, {L"n!", 0, K_FACT}, {L"\xF7", 0, K_DIV},
    {L"x\x02B8", L"\x02B8\x221Ax", K_POW, K_ROOT}, {L"7", 0, 7}, {L"8", 0, 8}, {L"9", 0, 9}, {L"\xD7", 0, K_MUL},
    {L"10\x02E3", L"2\x02E3", K_POW10, K_POW2}, {L"4", 0, 4}, {L"5", 0, 5}, {L"6", 0, 6}, {L"\x2212", 0, K_SUB},
    {L"log", L"log\x1D67x", K_LOG, K_LOGY}, {L"1", 0, 1}, {L"2", 0, 2}, {L"3", 0, 3}, {L"+", 0, K_ADD},
    {L"ln", L"e\x02E3", K_LN, K_EXPE}, {L"+/\x2212", 0, K_NEG}, {L"0", 0, 0}, {decLabel, 0, K_DOT}, {L"=", 0, K_EQ},
};
static const Btn MEM[] = { {L"MC", 0, K_MC}, {L"MR", 0, K_MR}, {L"M+", 0, K_MADD}, {L"M\x2212", 0, K_MSUB}, {L"MS", 0, K_MS} };
#define NSTD (sizeof STD / sizeof *STD)
#define NSCI (sizeof SCI / sizeof *SCI)

static Calc C;
static HWND hMain, hList, hStd[NSTD], hSci[NSCI], hMem[5];
static HFONT fBtn, fMem, fList;
static HBRUSH bg;
static HMENU menu;
static RECT rcDisp;
static int inv, hyp, showHist, onTop, lastEq;
static double hist[MAXHIST];
static int nHist;

typedef struct { int sci, angle, hist, top; RECT rc; } Saved;
#define REGKEY L"Software\\kalkylator"

static int px(int v) { return MulDiv(v, GetDpiForWindow(hMain), 96); }

static void syncUi(void) {
    static const wchar_t *ang[] = { L"DEG", L"RAD", L"GRAD" };
    static const wchar_t *trig[] = { L"sin", L"cos", L"tan" };
    size_t i;
    for (i = 0; i < NSCI; i++) {
        const Btn *b = &SCI[i];
        wchar_t t[32];
        if (b->k >= K_SIN && b->k <= K_TAN) {
            swprintf(t, 32, L"%s%s%s", trig[b->k - K_SIN], hyp ? L"h" : L"", inv ? L"\x207B\xB9" : L"");
            SetWindowTextW(hSci[i], t);
        } else if (b->t2) {
            SetWindowTextW(hSci[i], inv ? b->t2 : b->t);
        }
    }
    SetWindowTextW(hSci[1], ang[C.angle]);
    SendMessageW(hSci[0], BM_SETCHECK, inv, 0);
    SendMessageW(hSci[5], BM_SETCHECK, hyp, 0);
    EnableWindow(hMem[0], C.hasMem);
    EnableWindow(hMem[1], C.hasMem);
    CheckMenuRadioItem(menu, ID_STD, ID_SCI, C.sci ? ID_SCI : ID_STD, MF_BYCOMMAND);
    CheckMenuRadioItem(menu, ID_DEG, ID_GRAD, ID_DEG + C.angle, MF_BYCOMMAND);
    CheckMenuItem(menu, ID_HIST, showHist ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(menu, ID_TOP, onTop ? MF_CHECKED : MF_UNCHECKED);
    InvalidateRect(hMain, &rcDisp, FALSE);
}

static void addHist(void) {
    wchar_t line[2200], m[128];
    calc_expr_text(&C, line);
    calc_main_text(&C, m, 1);
    cat(line, 2200, L" ");
    cat(line, 2200, m);
    if (nHist == MAXHIST) SendMessageW(hList, LB_DELETESTRING, --nHist, 0);
    memmove(hist + 1, hist, nHist++ * sizeof *hist);
    hist[0] = C.cur;
    SendMessageW(hList, LB_INSERTSTRING, 0, (LPARAM)line);
}

static void press(int k) {
    if (k == U_2ND) inv = !inv;
    else if (k == U_HYP) hyp = !hyp;
    else if (k == U_ANGLE) C.angle = (C.angle + 1) % 3;
    else calc_press(&C, k);
    if (C.eqCount != lastEq) { lastEq = C.eqCount; addHist(); }
    syncUi();
}

static int charKey(wchar_t ch) {
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    switch (ch) {
    case L'.': case L',': return K_DOT;
    case L'+': return K_ADD;
    case L'-': case 0x2212: return K_SUB;
    case L'*': case 0xD7: return K_MUL;
    case L'/': case 0xF7: return K_DIV;
    case L'%': return C.sci ? K_MOD : K_PCT;
    case L'^': return K_POW;
    case L'(': return K_LPAR;
    case L')': return K_RPAR;
    case L'!': return K_FACT;
    case L'=': case L'\r': return K_EQ;
    case L'\b': return K_BACK;
    case 27: return K_CLEAR;
    case L'e': case L'E': case L'x': return K_EXP;
    case L'r': return K_INV;
    case L'@': return K_SQRT;
    case L'q': return K_SQR;
    case L'#': return K_CUBE;
    case L'y': return K_ROOT;
    case L'|': return K_ABS;
    case L'p': return K_PI;
    case L's': return K_SIN;
    case L'o': return K_COS;
    case L't': return K_TAN;
    case L'l': return K_LOG;
    case L'n': return K_LN;
    }
    return -1;
}

static void copy(void) {
    wchar_t t[128];
    HGLOBAL g;
    if (C.err || !OpenClipboard(hMain)) return;
    calc_main_text(&C, t, 0);
    EmptyClipboard();
    g = GlobalAlloc(GMEM_MOVEABLE, (wcslen(t) + 1) * sizeof *t);
    if (g) {
        memcpy(GlobalLock(g), t, (wcslen(t) + 1) * sizeof *t);
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

/* A plain number is taken as is; anything else is typed key by key ("12+5*3="). */
static void paste(void) {
    wchar_t s[1024], *end;
    size_t n = 0;
    HANDLE g;
    double v;
    if (!OpenClipboard(hMain)) return;
    if ((g = GetClipboardData(CF_UNICODETEXT)) != NULL) {
        const wchar_t *p = GlobalLock(g);
        for (; p && *p && n < 1023; p++) {
            if (*p <= L' ' || *p == 0xA0 || *p == 0x202F || *p == g_grp) continue;
            s[n++] = *p == g_dec ? L'.' : *p;
        }
        GlobalUnlock(g);
    }
    CloseClipboard();
    s[n] = 0;
    if (!n) return;
    v = wcstod(s, &end);
    if (!*end && isfinite(v)) { calc_value(&C, v); syncUi(); return; }
    for (n = 0; s[n]; n++) { int k = charKey(s[n]); if (k >= 0) press(k); }
}

static HFONT font(int h, int weight) {
    return CreateFontW(-h, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

static void layout(void) {
    RECT r;
    int W, H, w, hw, g = px(2), cols = C.sci ? 5 : 4, rows = C.sci ? 8 : 6, dh, mh, top, i, fh;
    HWND *hb = C.sci ? hSci : hStd;
    int n = C.sci ? (int)NSCI : (int)NSTD;
    GetClientRect(hMain, &r);
    W = r.right; H = r.bottom;
    hw = showHist ? min(px(260), W / 2) : 0;
    w = W - hw;
    dh = H * (C.sci ? 20 : 26) / 100;
    mh = H * 6 / 100;
    top = dh + mh + g;
    SetRect(&rcDisp, 0, 0, w, dh);
    for (i = 0; i < 5; i++)
        MoveWindow(hMem[i], g + (w - g) * i / 5, dh, (w - g) / 5 - g, mh, TRUE);
    for (i = 0; i < n; i++) {
        int c = i % cols, rr = i / cols;
        int x0 = g + (w - g) * c / cols, x1 = g + (w - g) * (c + 1) / cols;
        int y0 = top + (H - top) * rr / rows, y1 = top + (H - top) * (rr + 1) / rows;
        MoveWindow(hb[i], x0, y0, x1 - x0 - g, y1 - y0 - g, TRUE);
    }
    for (i = 0; i < (int)NSTD; i++) ShowWindow(hStd[i], C.sci ? SW_HIDE : SW_SHOW);
    for (i = 0; i < (int)NSCI; i++) ShowWindow(hSci[i], C.sci ? SW_SHOW : SW_HIDE);
    MoveWindow(hList, w, g, hw - g, H - 2 * g, TRUE);
    ShowWindow(hList, showHist ? SW_SHOW : SW_HIDE);

    fh = min((H - top) / rows * 40 / 100, (w / cols) * 30 / 100);
    if (fBtn) DeleteObject(fBtn);
    if (fMem) DeleteObject(fMem);
    if (fList) DeleteObject(fList);
    fBtn = font(max(fh, 8), FW_NORMAL);
    fMem = font(max(min(mh * 45 / 100, fh), 8), FW_NORMAL);
    fList = font(px(14), FW_NORMAL);
    for (i = 0; i < n; i++) SendMessageW(hb[i], WM_SETFONT, (WPARAM)fBtn, TRUE);
    for (i = 0; i < 5; i++) SendMessageW(hMem[i], WM_SETFONT, (WPARAM)fMem, TRUE);
    SendMessageW(hList, WM_SETFONT, (WPARAM)fList, TRUE);
    InvalidateRect(hMain, NULL, TRUE);
}

static void paintDisplay(HDC dc) {
    int w = rcDisp.right, h = rcDisp.bottom, pad = px(12), eh = max(h / 7, 8), fh, avail = w - 2 * pad;
    HDC m = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, w, h), obm = SelectObject(m, bm);
    HFONT f = font(eh, FW_NORMAL), of = SelectObject(m, f);
    wchar_t ex[2048], mt[128], st[16] = L"";
    const wchar_t *p = ex;
    RECT r = { 0, 0, w, h };
    SIZE sz;
    int parens = openParens(&C), stw = 0;

    FillRect(m, &r, bg);
    SetBkMode(m, TRANSPARENT);

    /* status (memory, open parens) left, expression right */
    if (C.hasMem) cat(st, 16, L"M  ");
    if (parens) swprintf(st + wcslen(st), 8, L"(%d", parens);
    SetTextColor(m, RGB(110, 110, 110));
    if (*st) {
        SetRect(&r, pad, pad, w - pad, pad + eh * 3 / 2);
        DrawTextW(m, st, -1, &r, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
        GetTextExtentPoint32W(m, st, (int)wcslen(st), &sz);
        stw = sz.cx + pad;
    }
    calc_expr_text(&C, ex);
    while (*p && GetTextExtentPoint32W(m, p, (int)wcslen(p), &sz) && sz.cx > avail - stw) p++;
    SetRect(&r, pad + stw, pad, w - pad, pad + eh * 3 / 2);
    DrawTextW(m, p, -1, &r, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);

    /* main number, shrunk to fit */
    calc_main_text(&C, mt, 1);
    fh = C.err ? h / 4 : h * 45 / 100;
    for (;;) {
        SelectObject(m, of);
        DeleteObject(f);
        f = font(fh, FW_SEMIBOLD);
        SelectObject(m, f);
        GetTextExtentPoint32W(m, mt, (int)wcslen(mt), &sz);
        if (sz.cx <= avail || fh <= 8) break;
        fh = max(8, fh * avail / sz.cx - 1);
    }
    SetTextColor(m, RGB(20, 20, 20));
    SetRect(&r, pad, 0, w - pad, h - pad / 2);
    DrawTextW(m, mt, -1, &r, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);

    BitBlt(dc, 0, 0, w, h, m, 0, 0, SRCCOPY);
    SelectObject(m, of); DeleteObject(f);
    SelectObject(m, obm); DeleteObject(bm);
    DeleteDC(m);
}

static void setHist(int on) {
    RECT r;
    int d = px(260);
    if (on == showHist) return;
    showHist = on;
    if (!IsZoomed(hMain)) {
        GetWindowRect(hMain, &r);
        SetWindowPos(hMain, 0, 0, 0, r.right - r.left + (on ? d : -d), r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    }
    layout();
}

static HWND button(const Btn *b, int pushlike) {
    HWND h = CreateWindowW(L"BUTTON", b->t, WS_CHILD | (pushlike ? BS_CHECKBOX | BS_PUSHLIKE : BS_PUSHBUTTON),
                           0, 0, 0, 0, hMain, (HMENU)(INT_PTR)(ID_KEY + b->k), GetModuleHandleW(0), 0);
    SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)b);
    return h;
}

static void create(void) {
    size_t i;
    HMENU view = CreatePopupMenu(), edit = CreatePopupMenu();
    for (i = 0; i < NSTD; i++) hStd[i] = button(&STD[i], 0);
    for (i = 0; i < NSCI; i++) hSci[i] = button(&SCI[i], SCI[i].k == U_2ND || SCI[i].k == U_HYP);
    for (i = 0; i < 5; i++) { hMem[i] = button(&MEM[i], 0); ShowWindow(hMem[i], SW_SHOW); }
    hList = CreateWindowExW(0, L"LISTBOX", 0, WS_CHILD | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                            0, 0, 0, 0, hMain, (HMENU)ID_LIST, GetModuleHandleW(0), 0);
    AppendMenuW(view, MF_STRING, ID_STD, L"&Standard\tAlt+1");
    AppendMenuW(view, MF_STRING, ID_SCI, L"S&cientific\tAlt+2");
    AppendMenuW(view, MF_SEPARATOR, 0, 0);
    AppendMenuW(view, MF_STRING, ID_DEG, L"&Degrees\tF3");
    AppendMenuW(view, MF_STRING, ID_RAD, L"&Radians\tF4");
    AppendMenuW(view, MF_STRING, ID_GRAD, L"&Gradians\tF5");
    AppendMenuW(view, MF_SEPARATOR, 0, 0);
    AppendMenuW(view, MF_STRING, ID_HIST, L"&History\tCtrl+H");
    AppendMenuW(view, MF_STRING, ID_TOP, L"Always on &top");
    AppendMenuW(edit, MF_STRING, ID_COPY, L"&Copy\tCtrl+C");
    AppendMenuW(edit, MF_STRING, ID_PASTE, L"&Paste\tCtrl+V");
    AppendMenuW(edit, MF_SEPARATOR, 0, 0);
    AppendMenuW(edit, MF_STRING, ID_HISTCLEAR, L"Clear &history");
    menu = CreateMenu();
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)view, L"&View");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)edit, L"&Edit");
    SetMenu(hMain, menu);
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        hMain = h;
        create();
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_GETMINMAXINFO: {
        int dpi = GetDpiForWindow(h);
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = MulDiv(280, dpi, 96);
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = MulDiv(420, dpi, 96);
        return 0;
    }
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        SetWindowPos(h, 0, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, bg);
        paintDisplay(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORBTN:
        return (LRESULT)bg;
    case WM_CHAR: {
        int k = charKey((wchar_t)wp);
        if (k >= 0) press(k);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_LIST) {
            int i = (int)SendMessageW(hList, LB_GETCURSEL, 0, 0);
            if (HIWORD(wp) == LBN_SELCHANGE && i >= 0 && i < nHist) { calc_value(&C, hist[i]); syncUi(); }
            return 0;
        }
        if (id >= ID_KEY && id < ID_STD) {
            int k = id - ID_KEY;
            if (lp) {   /* button: apply 2nd / HYP */
                const Btn *b = (const Btn *)GetWindowLongPtrW((HWND)lp, GWLP_USERDATA);
                k = inv && b->k2 ? b->k2 : b->k;
                if (k >= K_SIN && k <= K_TAN) k += (inv ? 3 : 0) + (hyp ? 6 : 0);
                SetFocus(h);
            }
            press(k);
            return 0;
        }
        switch (id) {
        case ID_STD: case ID_SCI:
            if (C.sci != (id == ID_SCI)) { C.sci = id == ID_SCI; calc_press(&C, K_CLEAR); layout(); }
            break;
        case ID_DEG: case ID_RAD: case ID_GRAD: C.angle = id - ID_DEG; break;
        case ID_HIST: setHist(!showHist); break;
        case ID_HISTCLEAR: SendMessageW(hList, LB_RESETCONTENT, 0, 0); nHist = 0; break;
        case ID_TOP:
            onTop = !onTop;
            SetWindowPos(h, onTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            break;
        case ID_COPY: copy(); break;
        case ID_PASTE: paste(); break;
        }
        syncUi();
        return 0;
    }
    case WM_DESTROY: {
        WINDOWPLACEMENT wpl = { sizeof wpl };
        Saved s;
        GetWindowPlacement(h, &wpl);
        s.sci = C.sci; s.angle = C.angle; s.hist = showHist; s.top = onTop; s.rc = wpl.rcNormalPosition;
        RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, L"state", REG_BINARY, &s, sizeof s);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    static ACCEL acc[] = {
        { FALT | FVIRTKEY, '1', ID_STD }, { FALT | FVIRTKEY, '2', ID_SCI },
        { FVIRTKEY, VK_F3, ID_DEG }, { FVIRTKEY, VK_F4, ID_RAD }, { FVIRTKEY, VK_F5, ID_GRAD },
        { FCONTROL | FVIRTKEY, 'C', ID_COPY }, { FCONTROL | FVIRTKEY, 'V', ID_PASTE },
        { FSHIFT | FVIRTKEY, VK_INSERT, ID_PASTE }, { FCONTROL | FVIRTKEY, VK_INSERT, ID_COPY },
        { FCONTROL | FVIRTKEY, 'H', ID_HIST },
        { FCONTROL | FVIRTKEY, 'M', ID_KEY + K_MS }, { FCONTROL | FVIRTKEY, 'R', ID_KEY + K_MR },
        { FCONTROL | FVIRTKEY, 'P', ID_KEY + K_MADD }, { FCONTROL | FVIRTKEY, 'Q', ID_KEY + K_MSUB },
        { FCONTROL | FVIRTKEY, 'L', ID_KEY + K_MC }, { FVIRTKEY, VK_F9, ID_KEY + K_NEG },
        { FVIRTKEY, VK_DELETE, ID_KEY + K_CE },
    };
    WNDCLASSW wc = { 0 };
    Saved s = { 0 };
    DWORD sz = sizeof s;
    wchar_t loc[8];
    HACCEL hacc;
    MSG msg;
    int dpi, x = CW_USEDEFAULT, y = CW_USEDEFAULT, w, ht;
    (void)prev; (void)cmd;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, loc, 8)) g_dec = loc[0];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, loc, 8)) g_grp = loc[0];
    decLabel[0] = g_dec;
    bg = CreateSolidBrush(RGB(243, 243, 243));

    dpi = GetDpiForSystem();
    w = MulDiv(340, dpi, 96); ht = MulDiv(540, dpi, 96);
    if (RegGetValueW(HKEY_CURRENT_USER, REGKEY, L"state", RRF_RT_REG_BINARY, 0, &s, &sz) == ERROR_SUCCESS
        && sz == sizeof s) {
        C.sci = s.sci; C.angle = s.angle % 3; onTop = s.top;
        if (MonitorFromRect(&s.rc, MONITOR_DEFAULTTONULL) && s.rc.right > s.rc.left && s.rc.bottom > s.rc.top) {
            x = s.rc.left; y = s.rc.top; w = s.rc.right - s.rc.left; ht = s.rc.bottom - s.rc.top;
            showHist = s.hist;
        }
    }

    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"kalkylator";
    RegisterClassW(&wc);
    CreateWindowExW(onTop ? WS_EX_TOPMOST : 0, wc.lpszClassName, L"Kalkylator",
                    WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, ht, 0, 0, inst, 0);
    layout();
    syncUi();
    ShowWindow(hMain, show);

    hacc = CreateAcceleratorTableW(acc, sizeof acc / sizeof *acc);
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        /* keys typed while a button has focus go to the calculator, not the button */
        if (msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST && msg.hwnd != hMain && IsChild(hMain, msg.hwnd)) {
            int nav = msg.wParam == VK_UP || msg.wParam == VK_DOWN || msg.wParam == VK_PRIOR || msg.wParam == VK_NEXT
                   || msg.wParam == VK_HOME || msg.wParam == VK_END;
            if (!(msg.hwnd == hList && msg.message == WM_KEYDOWN && nav)) msg.hwnd = hMain;
        }
        if (TranslateAcceleratorW(hMain, hacc, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
