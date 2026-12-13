// dialogs.cpp - Find/Replace, Go To, Format Cells and the size prompt.
#include "app.h"
#include <commctrl.h>
#include <commdlg.h>
#include <cmath>

HWND g_findDlg;

static std::string dlgText(HWND d, int id) {
    HWND h = GetDlgItem(d, id);
    int n = GetWindowTextLengthW(h);
    std::wstring t(n + 1, 0);
    GetWindowTextW(h, &t[0], n + 1);
    t.resize(n);
    return utf8(t);
}
static bool checked(HWND d, int id) { return IsDlgButtonChecked(d, id) == BST_CHECKED; }
static void center(HWND d) {
    RECT p, r;
    GetWindowRect(app.frame, &p);
    GetWindowRect(d, &r);
    SetWindowPos(d, nullptr, p.left + ((p.right - p.left) - (r.right - r.left)) / 2, p.top + ((p.bottom - p.top) - (r.bottom - r.top)) / 3, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

// ---------------- Find / Replace (modeless) ----------------
static bool findReplaceMode = false;

static void setFindMode(HWND d, bool replace) {
    findReplaceMode = replace;
    for (int id : {IDC_LABEL, IDC_REPLACEWITH, IDC_REPLACE, IDC_REPLACEALL}) ShowWindow(GetDlgItem(d, id), replace ? SW_SHOW : SW_HIDE);
    SetWindowTextW(d, replace ? L"Replace" : L"Find");
}

static INT_PTR CALLBACK findProc(HWND d, UINT msg, WPARAM wp, LPARAM) {
    switch (msg) {
    case WM_INITDIALOG:
        center(d);
        return TRUE;
    case WM_COMMAND: {
        std::string what = dlgText(d, IDC_FINDWHAT), with = dlgText(d, IDC_REPLACEWITH);
        bool mc = checked(d, IDC_MATCHCASE), whole = checked(d, IDC_WHOLECELL), inF = checked(d, IDC_INFORMULAS);
        switch (LOWORD(wp)) {
        case IDC_FINDNEXT:
            if (!findNext(what, mc, whole, inF, GetKeyState(VK_SHIFT) < 0))
                MessageBoxW(d, L"Kalkylark can't find what you're looking for.", L"Find", MB_ICONINFORMATION);
            return TRUE;
        case IDC_REPLACE:
            if (!replaceOne(what, with, mc, whole))
                MessageBoxW(d, L"Kalkylark can't find what you're looking for.", L"Replace", MB_ICONINFORMATION);
            return TRUE;
        case IDC_REPLACEALL: {
            int n = replaceAll(what, with, mc, whole);
            std::wstring m = n ? L"All done. Kalkylark made " + std::to_wstring(n) + (n == 1 ? L" replacement." : L" replacements.")
                               : L"Kalkylark can't find what you're looking for.";
            MessageBoxW(d, m.c_str(), L"Replace", MB_ICONINFORMATION);
            return TRUE;
        }
        case IDCANCEL:
            ShowWindow(d, SW_HIDE);
            SetFocus(app.grid);
            return TRUE;
        }
        break;
    }
    case WM_CLOSE:
        ShowWindow(d, SW_HIDE);
        SetFocus(app.grid);
        return TRUE;
    }
    return FALSE;
}

void showFindDialog(bool replace) {
    if (!g_findDlg) g_findDlg = CreateDialogParamW(app.inst, MAKEINTRESOURCEW(IDD_FIND), app.frame, findProc, 0);
    setFindMode(g_findDlg, replace);
    // prefill with the active cell's text when it is a short single value
    ShowWindow(g_findDlg, SW_SHOW);
    SetFocus(GetDlgItem(g_findDlg, IDC_FINDWHAT));
    SendDlgItemMessageW(g_findDlg, IDC_FINDWHAT, EM_SETSEL, 0, -1);
}

// ---------------- Go To ----------------
static INT_PTR CALLBACK gotoProc(HWND d, UINT msg, WPARAM wp, LPARAM) {
    switch (msg) {
    case WM_INITDIALOG:
        center(d);
        SetDlgItemTextW(d, IDC_REFERENCE, wide(cellName(view().r, view().c)).c_str());
        SendDlgItemMessageW(d, IDC_REFERENCE, EM_SETSEL, 0, -1);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            if (!goToReference(dlgText(d, IDC_REFERENCE))) {
                MessageBoxW(d, L"That reference isn't valid. Use a cell such as B7, a range such as A1:D20, or Sheet2!C3.", L"Go To", MB_ICONWARNING);
                return TRUE;
            }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
    }
    return FALSE;
}
void showGotoDialog() { DialogBoxParamW(app.inst, MAKEINTRESOURCEW(IDD_GOTO), app.frame, gotoProc, 0); }

// ---------------- number prompt ----------------
struct Ask { const wchar_t *title, *label; double *value; };
static INT_PTR CALLBACK askProc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG: {
        Ask *a = (Ask *)lp;
        SetWindowLongPtrW(d, DWLP_USER, lp);
        SetWindowTextW(d, a->title);
        SetDlgItemTextW(d, IDC_LABEL, a->label);
        wchar_t b[32];
        swprintf(b, 32, L"%g", *a->value);
        SetDlgItemTextW(d, IDC_VALUE, b);
        SendDlgItemMessageW(d, IDC_VALUE, EM_SETSEL, 0, -1);
        center(d);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            Ask *a = (Ask *)GetWindowLongPtrW(d, DWLP_USER);
            std::string t = dlgText(d, IDC_VALUE);
            for (auto &ch : t) if (ch == ',') ch = '.';
            char *end;
            double v = strtod(t.c_str(), &end);
            if (t.empty() || *end || v < 0 || v > 409) {
                MessageBoxW(d, L"Enter a number between 0 and 409.", a->title, MB_ICONWARNING);
                return TRUE;
            }
            *a->value = v;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
    }
    return FALSE;
}
bool askNumber(const wchar_t *title, const wchar_t *label, double &value) {
    Ask a{title, label, &value};
    return DialogBoxParamW(app.inst, MAKEINTRESOURCEW(IDD_SIZE), app.frame, askProc, (LPARAM)&a) == IDOK;
}

// ---------------- Format Cells ----------------
enum { CAT_GENERAL, CAT_NUMBER, CAT_CURRENCY, CAT_PERCENT, CAT_SCIENTIFIC, CAT_DATE, CAT_TIME, CAT_TEXT, CAT_CUSTOM };
static const wchar_t *CATS[] = {L"General", L"Number", L"Currency", L"Percentage", L"Scientific", L"Date", L"Time", L"Text", L"Custom"};

struct FmtState {
    Style orig, cur;
    bool merged = false, origMerged = false;
    bool updating = false;
};
static FmtState fs;

static int categoryOf(const std::string &f, int &decimals, bool &thousands) {
    decimals = 2;
    thousands = f.find("#,##") != std::string::npos;
    size_t dot = f.find('.');
    if (dot != std::string::npos) {
        decimals = 0;
        while (dot + 1 + decimals < f.size() && f[dot + 1 + decimals] == '0') decimals++;
    } else decimals = 0;
    if (f.empty() || f == "General") { decimals = 2; return CAT_GENERAL; }
    if (f == "@") return CAT_TEXT;
    if (isDateFormat(f)) {
        bool date = false;
        for (char ch : f) if (ch == 'y' || ch == 'd' || ch == 'Y' || ch == 'D') date = true;
        return date ? CAT_DATE : CAT_TIME;
    }
    if (f.find('%') != std::string::npos) return CAT_PERCENT;
    if (f.find("E+") != std::string::npos) return CAT_SCIENTIFIC;
    if (f.find('"') != std::string::npos || f.find('$') != std::string::npos) return CAT_CURRENCY;
    std::string core = f;
    if (core == "0" || core == "0." + std::string(decimals, '0') || core == "#,##0" || core == "#,##0." + std::string(decimals, '0')) return CAT_NUMBER;
    return CAT_CUSTOM;
}

static std::string buildFormat(int cat, int dec, bool thousands, const std::string &custom) {
    std::string d = dec > 0 ? "." + std::string(dec, '0') : "";
    switch (cat) {
    case CAT_GENERAL: return "General";
    case CAT_NUMBER: return (thousands ? "#,##0" : "0") + d;
    case CAT_CURRENCY: return localeCurrencyFormat(dec);
    case CAT_PERCENT: return "0" + d + "%";
    case CAT_SCIENTIFIC: return "0" + d + "E+00";
    case CAT_DATE: return localeDateFormat();
    case CAT_TIME: return "hh:mm:ss";
    case CAT_TEXT: return "@";
    }
    return custom;
}

static COLORREF cref(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }

static void updateSample(HWND d) {
    const Cell *cl = sheet().get(view().r, view().c);
    Value v = cl ? cl->v : Value::num(1234.5678);
    if (v.t == VT::Empty) v = Value::num(1234.5678);
    std::string s = v.t == VT::Num && (fs.cur.fmt == "General" || fs.cur.fmt.empty()) ? generalNumber(v.n) : formatValue(v, fs.cur.fmt);
    SetDlgItemTextW(d, IDC_SAMPLE, wide(s).c_str());
    InvalidateRect(GetDlgItem(d, IDC_FCOLORSWATCH), nullptr, TRUE);
    InvalidateRect(GetDlgItem(d, IDC_FILLSWATCH), nullptr, TRUE);
}

static void syncNumberControls(HWND d, bool fromCategory) {
    if (fs.updating) return;
    fs.updating = true;
    int cat = (int)SendDlgItemMessageW(d, IDC_CATEGORY, LB_GETCURSEL, 0, 0);
    int dec = (int)GetDlgItemInt(d, IDC_DECIMALS, nullptr, FALSE);
    bool th = checked(d, IDC_THOUSANDS);
    if (fromCategory) {
        if (cat != CAT_CUSTOM) {
            fs.cur.fmt = buildFormat(cat, dec, th, fs.cur.fmt);
            SetDlgItemTextW(d, IDC_CODE, wide(fs.cur.fmt).c_str());
        }
    } else {
        fs.cur.fmt = dlgText(d, IDC_CODE);
        if (fs.cur.fmt.empty()) fs.cur.fmt = "General";
        int dd; bool t2;
        SendDlgItemMessageW(d, IDC_CATEGORY, LB_SETCURSEL, categoryOf(fs.cur.fmt, dd, t2) == CAT_GENERAL ? CAT_GENERAL : CAT_CUSTOM, 0);
    }
    bool decOn = cat == CAT_NUMBER || cat == CAT_CURRENCY || cat == CAT_PERCENT || cat == CAT_SCIENTIFIC;
    EnableWindow(GetDlgItem(d, IDC_DECIMALS), decOn);
    EnableWindow(GetDlgItem(d, IDC_DECSPIN), decOn);
    EnableWindow(GetDlgItem(d, IDC_THOUSANDS), cat == CAT_NUMBER);
    fs.updating = false;
    updateSample(d);
}

static INT_PTR CALLBACK formatProc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG: {
        center(d);
        fs = FmtState{};
        fs.orig = fs.cur = styleAt(view().r, view().c);
        fs.merged = fs.origMerged = sheet().mergeAt(view().r, view().c) != nullptr;
        fs.updating = true;
        for (auto c : CATS) SendDlgItemMessageW(d, IDC_CATEGORY, LB_ADDSTRING, 0, (LPARAM)c);
        int dec; bool th;
        int cat = categoryOf(fs.cur.fmt, dec, th);
        SendDlgItemMessageW(d, IDC_CATEGORY, LB_SETCURSEL, cat, 0);
        SendDlgItemMessageW(d, IDC_DECSPIN, UDM_SETRANGE32, 0, 30);
        SetDlgItemInt(d, IDC_DECIMALS, dec, FALSE);
        CheckDlgButton(d, IDC_THOUSANDS, th);
        SetDlgItemTextW(d, IDC_CODE, wide(fs.cur.fmt).c_str());
        for (auto s : {L"General", L"Left", L"Center", L"Right"}) SendDlgItemMessageW(d, IDC_HALIGN, CB_ADDSTRING, 0, (LPARAM)s);
        for (auto s : {L"Top", L"Center", L"Bottom"}) SendDlgItemMessageW(d, IDC_VALIGN, CB_ADDSTRING, 0, (LPARAM)s);
        SendDlgItemMessageW(d, IDC_HALIGN, CB_SETCURSEL, fs.cur.halign, 0);
        SendDlgItemMessageW(d, IDC_VALIGN, CB_SETCURSEL, fs.cur.valign, 0);
        CheckDlgButton(d, IDC_WRAPTEXT, fs.cur.wrap);
        CheckDlgButton(d, IDC_MERGECELLS, fs.merged);
        ensureFontList();
        int n = (int)SendMessageW(app.fontBox, CB_GETCOUNT, 0, 0);
        for (int i = 0; i < n; i++) {
            wchar_t b[LF_FACESIZE];
            SendMessageW(app.fontBox, CB_GETLBTEXT, i, (LPARAM)b);
            SendDlgItemMessageW(d, IDC_FONTNAME, CB_ADDSTRING, 0, (LPARAM)b);
        }
        SetDlgItemTextW(d, IDC_FONTNAME, wide(fs.cur.font).c_str());
        wchar_t sz[16];
        swprintf(sz, 16, L"%g", fs.cur.size);
        SetDlgItemTextW(d, IDC_FONTSIZE, sz);
        CheckDlgButton(d, IDC_FBOLD, fs.cur.bold);
        CheckDlgButton(d, IDC_FITALIC, fs.cur.italic);
        CheckDlgButton(d, IDC_FUNDERLINE, fs.cur.underline);
        CheckDlgButton(d, IDC_FSTRIKE, fs.cur.strike);
        CheckDlgButton(d, IDC_NOFILL, fs.cur.fill == 0);
        CheckDlgButton(d, IDC_BLEFT, (fs.cur.border & B_LEFT) != 0);
        CheckDlgButton(d, IDC_BRIGHT, (fs.cur.border & B_RIGHT) != 0);
        CheckDlgButton(d, IDC_BTOP, (fs.cur.border & B_TOP) != 0);
        CheckDlgButton(d, IDC_BBOTTOM, (fs.cur.border & B_BOTTOM) != 0);
        fs.updating = false;
        syncNumberControls(d, false);
        SendDlgItemMessageW(d, IDC_CATEGORY, LB_SETCURSEL, cat, 0);
        syncNumberControls(d, true);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC: {
        int id = GetDlgCtrlID((HWND)lp);
        if (id == IDC_FCOLORSWATCH || id == IDC_FILLSWATCH) {
            static HBRUSH br = nullptr;
            if (br) DeleteObject(br);
            uint32_t c = id == IDC_FCOLORSWATCH ? fs.cur.color : (fs.cur.fill ? fs.cur.fill : 0xFFFFFF);
            br = CreateSolidBrush(cref(c));
            return (INT_PTR)br;
        }
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        switch (id) {
        case IDC_CATEGORY: if (code == LBN_SELCHANGE) syncNumberControls(d, true); return TRUE;
        case IDC_DECIMALS: if (code == EN_CHANGE) syncNumberControls(d, true); return TRUE;
        case IDC_THOUSANDS: syncNumberControls(d, true); return TRUE;
        case IDC_CODE: if (code == EN_CHANGE && GetFocus() == GetDlgItem(d, IDC_CODE)) syncNumberControls(d, false); return TRUE;
        case IDC_FCOLOR: case IDC_FILL: {
            static COLORREF custom[16];
            CHOOSECOLORW cc{sizeof cc};
            cc.hwndOwner = d;
            cc.rgbResult = cref(id == IDC_FCOLOR ? fs.cur.color : fs.cur.fill);
            cc.lpCustColors = custom;
            cc.Flags = CC_RGBINIT | CC_FULLOPEN;
            if (ChooseColorW(&cc)) {
                uint32_t c = (GetRValue(cc.rgbResult) << 16) | (GetGValue(cc.rgbResult) << 8) | GetBValue(cc.rgbResult);
                if (id == IDC_FCOLOR) fs.cur.color = c;
                else { fs.cur.fill = 0x01000000 | c; CheckDlgButton(d, IDC_NOFILL, FALSE); }
                updateSample(d);
            }
            return TRUE;
        }
        case IDC_NOFILL:
            if (checked(d, IDC_NOFILL)) fs.cur.fill = 0;
            updateSample(d);
            return TRUE;
        case IDOK: {
            Style s = fs.cur;
            s.halign = (uint8_t)SendDlgItemMessageW(d, IDC_HALIGN, CB_GETCURSEL, 0, 0);
            s.valign = (uint8_t)SendDlgItemMessageW(d, IDC_VALIGN, CB_GETCURSEL, 0, 0);
            s.wrap = checked(d, IDC_WRAPTEXT);
            s.font = dlgText(d, IDC_FONTNAME);
            std::string szt = dlgText(d, IDC_FONTSIZE);
            for (auto &ch : szt) if (ch == ',') ch = '.';
            s.size = atof(szt.c_str());
            if (s.size < 1 || s.size > 409) { MessageBoxW(d, L"Enter a font size between 1 and 409.", L"Format Cells", MB_ICONWARNING); return TRUE; }
            if (s.font.empty()) s.font = fs.orig.font;
            s.bold = checked(d, IDC_FBOLD); s.italic = checked(d, IDC_FITALIC);
            s.underline = checked(d, IDC_FUNDERLINE); s.strike = checked(d, IDC_FSTRIKE);
            s.border = (checked(d, IDC_BLEFT) ? B_LEFT : 0) | (checked(d, IDC_BRIGHT) ? B_RIGHT : 0) |
                       (checked(d, IDC_BTOP) ? B_TOP : 0) | (checked(d, IDC_BBOTTOM) ? B_BOTTOM : 0);
            Style o = fs.orig;
            bool merge = checked(d, IDC_MERGECELLS);
            EndDialog(d, IDOK);
            // apply only what the user changed, so mixed selections keep their other attributes
            applyStyle([s, o](Style &x) {
                if (s.fmt != o.fmt) x.fmt = s.fmt;
                if (s.halign != o.halign) x.halign = s.halign;
                if (s.valign != o.valign) x.valign = s.valign;
                if (s.wrap != o.wrap) x.wrap = s.wrap;
                if (s.font != o.font) x.font = s.font;
                if (s.size != o.size) x.size = s.size;
                if (s.bold != o.bold) x.bold = s.bold;
                if (s.italic != o.italic) x.italic = s.italic;
                if (s.underline != o.underline) x.underline = s.underline;
                if (s.strike != o.strike) x.strike = s.strike;
                if (s.color != o.color) x.color = s.color;
                if (s.fill != o.fill) x.fill = s.fill;
                if (s.border != o.border) x.border = s.border;
            });
            if (merge != fs.origMerged) toggleMerge();
            return TRUE;
        }
        case IDCANCEL: EndDialog(d, IDCANCEL); return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

void showFormatDialog() { DialogBoxParamW(app.inst, MAKEINTRESOURCEW(IDD_FORMAT), app.frame, formatProc, 0); }
