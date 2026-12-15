// dialogs.cpp - Paragraph, Insert Table and Insert Link dialogs.
#include "app.h"
#include <cmath>
#include <algorithm>
#include <cwchar>

static bool metricUnits() {
    wchar_t m[4] = L"0";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IMEASURE, m, 4);
    return m[0] == L'0';
}
static wchar_t decimalSep() {
    wchar_t s[4] = L".";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, s, 4);
    return s[0];
}
static std::wstring num(double v) {
    wchar_t b[32];
    swprintf(b, 32, L"%.2f", v);
    std::wstring s = b;
    while (s.size() > 1 && s.back() == L'0') s.pop_back();
    if (!s.empty() && s.back() == L'.') s.pop_back();
    for (auto &c : s) if (c == L'.') c = decimalSep();
    return s;
}
static bool readNum(HWND dlg, int id, double &out) {
    wchar_t b[64];
    GetDlgItemTextW(dlg, id, b, 64);
    for (auto *p = b; *p; p++) if (*p == L',') *p = L'.';
    wchar_t *end = nullptr;
    double v = wcstod(b, &end);
    while (end && *end == L' ') end++;
    if (!end || end == b) return false;
    out = v;
    return true;
}
static void setNum(HWND dlg, int id, double v) { SetDlgItemTextW(dlg, id, num(v).c_str()); }

// ---------- Paragraph ----------
static INT_PTR CALLBACK paraProc(HWND dlg, UINT msg, WPARAM wp, LPARAM) {
    static bool metric;
    auto toUnit = [](int tw) { return metric ? tw * 2.54 / 1440 : tw / 1440.0; };
    auto fromUnit = [](double u) { return (int)std::lround(metric ? u * 1440 / 2.54 : u * 1440); };
    switch (msg) {
    case WM_INITDIALOG: {
        metric = metricUnits();
        const wchar_t *unit = metric ? L"cm" : L"\"";
        SetDlgItemTextW(dlg, IDC_UNIT1, unit);
        SetDlgItemTextW(dlg, IDC_UNIT2, unit);
        SetDlgItemTextW(dlg, IDC_UNIT3, unit);
        PARAFORMAT2 pf{};
        pf.cbSize = sizeof pf;
        SendMessageW(app.re, EM_GETPARAFORMAT, 0, (LPARAM)&pf);
        HWND al = GetDlgItem(dlg, IDC_ALIGN), sp = GetDlgItem(dlg, IDC_SPECIAL), lr = GetDlgItem(dlg, IDC_LINERULE);
        for (auto s : {L"Left", L"Centered", L"Right", L"Justified"}) SendMessageW(al, CB_ADDSTRING, 0, (LPARAM)s);
        for (auto s : {L"(none)", L"First line", L"Hanging"}) SendMessageW(sp, CB_ADDSTRING, 0, (LPARAM)s);
        for (auto s : {L"Single", L"1.5 lines", L"Double", L"At least", L"Exactly", L"Multiple"}) SendMessageW(lr, CB_ADDSTRING, 0, (LPARAM)s);
        int a = pf.wAlignment == PFA_CENTER ? 1 : pf.wAlignment == PFA_RIGHT ? 2 : pf.wAlignment == PFA_JUSTIFY ? 3 : 0;
        SendMessageW(al, CB_SETCURSEL, a, 0);
        int left = pf.dxStartIndent + pf.dxOffset, first = -pf.dxOffset;
        setNum(dlg, IDC_LEFT, toUnit(left));
        setNum(dlg, IDC_RIGHT, toUnit(pf.dxRightIndent));
        SendMessageW(sp, CB_SETCURSEL, first > 0 ? 1 : first < 0 ? 2 : 0, 0);
        setNum(dlg, IDC_BY, toUnit(std::abs(first)));
        setNum(dlg, IDC_BEFORE, pf.dySpaceBefore / 20.0);
        setNum(dlg, IDC_AFTER, pf.dySpaceAfter / 20.0);
        int rule = pf.bLineSpacingRule;
        double at = rule == 5 ? pf.dyLineSpacing / 20.0 : rule == 3 || rule == 4 ? pf.dyLineSpacing / 20.0 : 0;
        if (rule == 5 && std::fabs(at - 1) < 0.01) rule = 0;
        else if (rule == 5 && std::fabs(at - 1.5) < 0.01) rule = 1;
        else if (rule == 5 && std::fabs(at - 2) < 0.01) rule = 2;
        SendMessageW(lr, CB_SETCURSEL, std::min(rule, 5), 0);
        if (rule >= 3) setNum(dlg, IDC_AT, at);
        CheckDlgButton(dlg, IDC_KEEPNEXT, (pf.wEffects & PFE_KEEPNEXT) ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, IDC_KEEPLINES, (pf.wEffects & PFE_KEEP) ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, IDC_PAGEBREAK, (pf.wEffects & PFE_PAGEBREAKBEFORE) ? BST_CHECKED : BST_UNCHECKED);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_LINERULE && HIWORD(wp) == CBN_SELCHANGE) {
            int r = (int)SendDlgItemMessageW(dlg, IDC_LINERULE, CB_GETCURSEL, 0, 0);
            if (r == 5) setNum(dlg, IDC_AT, 1.15);
            else if (r >= 3) setNum(dlg, IDC_AT, 12);
            else SetDlgItemTextW(dlg, IDC_AT, L"");
        }
        if (LOWORD(wp) == IDOK) {
            double left = 0, right = 0, by = 0, before = 0, after = 0, at = 1;
            if (!readNum(dlg, IDC_LEFT, left) || !readNum(dlg, IDC_RIGHT, right) || !readNum(dlg, IDC_BEFORE, before) || !readNum(dlg, IDC_AFTER, after)) {
                MessageBoxW(dlg, L"Enter a number, for example 1,5.", L"Paragraph", MB_ICONWARNING);
                return TRUE;
            }
            readNum(dlg, IDC_BY, by);
            int special = (int)SendDlgItemMessageW(dlg, IDC_SPECIAL, CB_GETCURSEL, 0, 0);
            int rule = (int)SendDlgItemMessageW(dlg, IDC_LINERULE, CB_GETCURSEL, 0, 0);
            if (rule >= 3 && (!readNum(dlg, IDC_AT, at) || at <= 0)) {
                MessageBoxW(dlg, L"Enter the line spacing in the At box.", L"Paragraph", MB_ICONWARNING);
                return TRUE;
            }
            int l = fromUnit(left), first = special == 1 ? fromUnit(by) : special == 2 ? -fromUnit(by) : 0;
            PARAFORMAT2 pf{};
            pf.cbSize = sizeof pf;
            pf.dwMask = PFM_ALIGNMENT | PFM_STARTINDENT | PFM_OFFSET | PFM_RIGHTINDENT | PFM_SPACEBEFORE | PFM_SPACEAFTER | PFM_LINESPACING | PFM_KEEPNEXT | PFM_KEEP | PFM_PAGEBREAKBEFORE;
            static const WORD al[] = {PFA_LEFT, PFA_CENTER, PFA_RIGHT, PFA_JUSTIFY};
            pf.wAlignment = al[std::clamp((int)SendDlgItemMessageW(dlg, IDC_ALIGN, CB_GETCURSEL, 0, 0), 0, 3)];
            pf.dxStartIndent = l + first;
            pf.dxOffset = -first;
            pf.dxRightIndent = fromUnit(right);
            pf.dySpaceBefore = (LONG)std::lround(before * 20);
            pf.dySpaceAfter = (LONG)std::lround(after * 20);
            switch (rule) {
            case 0: pf.bLineSpacingRule = 5; pf.dyLineSpacing = 20; break;
            case 1: pf.bLineSpacingRule = 5; pf.dyLineSpacing = 30; break;
            case 2: pf.bLineSpacingRule = 5; pf.dyLineSpacing = 40; break;
            case 3: pf.bLineSpacingRule = 3; pf.dyLineSpacing = (LONG)std::lround(at * 20); break;
            case 4: pf.bLineSpacingRule = 4; pf.dyLineSpacing = (LONG)std::lround(at * 20); break;
            default: pf.bLineSpacingRule = 5; pf.dyLineSpacing = (LONG)std::lround(at * 20); break;
            }
            pf.wEffects = (IsDlgButtonChecked(dlg, IDC_KEEPNEXT) ? PFE_KEEPNEXT : 0) | (IsDlgButtonChecked(dlg, IDC_KEEPLINES) ? PFE_KEEP : 0) |
                          (IsDlgButtonChecked(dlg, IDC_PAGEBREAK) ? PFE_PAGEBREAKBEFORE : 0);
            SendMessageW(app.re, EM_SETPARAFORMAT, 0, (LPARAM)&pf);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

void paragraphDialog() { DialogBoxW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_PARA), app.frame, paraProc); }

// ---------- Insert Table ----------
static int tblRows = 2, tblCols = 5;
static INT_PTR CALLBACK tableProc(HWND dlg, UINT msg, WPARAM wp, LPARAM) {
    if (msg == WM_INITDIALOG) {
        SetDlgItemInt(dlg, IDC_COLS, tblCols, FALSE);
        SetDlgItemInt(dlg, IDC_ROWS, tblRows, FALSE);
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        BOOL a = FALSE, b = FALSE;
        int c = (int)GetDlgItemInt(dlg, IDC_COLS, &a, FALSE), r = (int)GetDlgItemInt(dlg, IDC_ROWS, &b, FALSE);
        if (!a || !b || c < 1 || c > 63 || r < 1 || r > 200) {
            MessageBoxW(dlg, L"Enter 1 to 63 columns and 1 to 200 rows.", L"Insert Table", MB_ICONWARNING);
            return TRUE;
        }
        tblCols = c;
        tblRows = r;
        EndDialog(dlg, IDOK);
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
    return FALSE;
}

bool tableDialog(int &rows, int &cols) {
    if (DialogBoxW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_TABLE), app.frame, tableProc) != IDOK) return false;
    rows = tblRows;
    cols = tblCols;
    return true;
}

// ---------- Insert Link ----------
static std::wstring *linkText, *linkUrl;
static INT_PTR CALLBACK linkProc(HWND dlg, UINT msg, WPARAM wp, LPARAM) {
    auto get = [&](int id) {
        int n = GetWindowTextLengthW(GetDlgItem(dlg, id));
        std::wstring s(n + 1, 0);
        GetDlgItemTextW(dlg, id, &s[0], n + 1);
        s.resize(n);
        return s;
    };
    if (msg == WM_INITDIALOG) {
        SetDlgItemTextW(dlg, IDC_LINKTEXT, linkText->c_str());
        SetDlgItemTextW(dlg, IDC_LINKURL, linkUrl->c_str());
        SetFocus(GetDlgItem(dlg, linkText->empty() ? IDC_LINKTEXT : IDC_LINKURL));
        return FALSE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        *linkText = get(IDC_LINKTEXT);
        *linkUrl = get(IDC_LINKURL);
        if (linkUrl->empty()) { MessageBoxW(dlg, L"Type the web address or e-mail address to link to.", L"Insert Link", MB_ICONWARNING); return TRUE; }
        EndDialog(dlg, IDOK);
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
    return FALSE;
}

bool linkDialog(std::wstring &text, std::wstring &url) {
    linkText = &text;
    linkUrl = &url;
    return DialogBoxW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_LINK), app.frame, linkProc) == IDOK;
}
