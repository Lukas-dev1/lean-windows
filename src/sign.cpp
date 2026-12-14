// Signatures: the "Add signature" dialog (draw / type / picture) and the saved signatures.
#include "ui.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <windowsx.h>
#include <algorithm>

using namespace Gdiplus;

// ---------------------------------------------------------------- storage
struct Saved {
    std::wstring file;
    std::shared_ptr<Art> art;
};
static std::vector<Saved> g_saved;
static std::vector<std::shared_ptr<Art>> g_savedArt;
static bool g_loaded = false;

static std::wstring sigDir() {
    PWSTR p = nullptr;
    std::wstring d;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) d = std::wstring(p) + L"\\Dokvy\\Signatures";
    CoTaskMemFree(p);
    return d;
}

static void loadSaved() {
    g_loaded = true;
    g_saved.clear();
    std::wstring dir = sigDir();
    if (dir.empty()) return;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*.dsig").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring path = dir + L"\\" + fd.cFileName;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DWORD n = GetFileSize(h, nullptr), got = 0;
        std::string s(n, '\0');
        BOOL ok = n < (64u << 20) && ReadFile(h, s.data(), n, &got, nullptr) && got == n;
        CloseHandle(h);
        if (auto a = ok ? artParse(s) : nullptr) g_saved.push_back({path, a});
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    std::sort(g_saved.begin(), g_saved.end(), [](const Saved& a, const Saved& b) { return a.file < b.file; });
    if (g_saved.size() > 50) g_saved.resize(50);
}

const std::vector<std::shared_ptr<Art>>& savedSignatures() {
    if (!g_loaded) loadSaved();
    g_savedArt.clear();
    for (auto& s : g_saved) g_savedArt.push_back(s.art);
    return g_savedArt;
}

void deleteSignature(size_t i) {
    if (i >= g_saved.size()) return;
    DeleteFileW(g_saved[i].file.c_str());
    g_saved.erase(g_saved.begin() + i);
}

static bool saveSignature(const std::shared_ptr<Art>& a) {
    std::wstring dir = sigDir();
    if (dir.empty()) return false;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    wchar_t name[64];
    swprintf_s(name, L"\\sig-%016llx.dsig", ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
    std::wstring path = dir + name;
    std::string s = artSerialize(*a);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    BOOL ok = WriteFile(h, s.data(), (DWORD)s.size(), &put, nullptr) && put == s.size();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(path.c_str());
        return false;
    }
    if (!g_loaded) loadSaved();
    else g_saved.push_back({path, a});
    return true;
}

// ---------------------------------------------------------------- dialog
static int g_mode = 0;  // 0 draw, 1 type, 2 picture
static std::vector<std::vector<Pt>> g_strokes;
static bool g_drawing = false;
static std::shared_ptr<Art> g_typed, g_picture, g_result;
static std::wstring g_pictureFile;
static COLORREF g_color = RGB(0, 0, 0);
static HWND g_dlg = nullptr;
static const COLORREF kColors[] = {RGB(0, 0, 0), RGB(0, 51, 153)};

static std::shared_ptr<Art> currentArt() {
    if (g_mode == 0) {
        RECT rc;
        GetClientRect(GetDlgItem(g_dlg, IDC_PAD), &rc);
        std::vector<std::vector<Pt>> s;
        for (auto& st : g_strokes)
            if (!st.empty()) s.push_back(st);
        // the pad's width corresponds to about 7 cm on paper
        return artFromStrokes(s, 200.f / std::max(1L, rc.right), (float)S(2) + 0.5f, g_color);
    }
    if (g_mode == 1) return g_typed;
    return g_picture;
}

static void updateTyped() {
    wchar_t text[200] = {}, font[LF_FACESIZE] = {};
    GetDlgItemTextW(g_dlg, IDC_TYPETEXT, text, 200);
    HWND cb = GetDlgItem(g_dlg, IDC_FONT);
    int sel = ComboBox_GetCurSel(cb);
    if (sel >= 0) ComboBox_GetLBText(cb, sel, font);
    std::wstring t = text;
    while (!t.empty() && t.back() == L' ') t.pop_back();
    g_typed = t.empty() ? nullptr : artFromText(t, font, g_color);
}

static void updateButtons() {
    EnableWindow(GetDlgItem(g_dlg, IDOK), currentArt() != nullptr);
    InvalidateRect(GetDlgItem(g_dlg, IDC_PAD), nullptr, FALSE);
}

static void showMode(int m) {
    g_mode = m;
    auto show = [](int id, bool on) { ShowWindow(GetDlgItem(g_dlg, id), on ? SW_SHOW : SW_HIDE); };
    show(IDC_CLEAR, m == 0);
    show(IDC_TYPELABEL, m == 1), show(IDC_TYPETEXT, m == 1), show(IDC_FONTLABEL, m == 1), show(IDC_FONT, m == 1);
    show(IDC_IMAGE, m == 2), show(IDC_REMOVEBG, m == 2);
    bool colored = m != 2;
    EnableWindow(GetDlgItem(g_dlg, IDC_COLOR), colored);
    EnableWindow(GetDlgItem(g_dlg, IDC_COLORLABEL), colored);
    if (m == 1) SetFocus(GetDlgItem(g_dlg, IDC_TYPETEXT));
    updateButtons();
}

static void choosePicture() {
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = g_dlg;
    of.lpstrFilter = L"Pictures\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic\0All files\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&of)) return;
    g_pictureFile = file;
    g_picture = artFromImage(g_pictureFile, IsDlgButtonChecked(g_dlg, IDC_REMOVEBG) == BST_CHECKED);
    if (!g_picture) MessageBoxW(g_dlg, L"This picture could not be used. It may be empty or in an unsupported format.", L"Dokvy", MB_OK | MB_ICONWARNING);
    updateButtons();
}

static LRESULT CALLBACK padProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_LBUTTONDOWN:
        if (g_mode != 0) return 0;
        SetCapture(h);
        g_drawing = true;
        g_strokes.push_back({{(float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp)}});
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_MOUSEMOVE:
        if (g_drawing) {
            g_strokes.back().push_back({(float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp)});
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_drawing) {
            g_drawing = false;
            ReleaseCapture();
            updateButtons();
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        SelectObject(mem, bmp);
        FillRect(mem, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
        {
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            Pen line(Color(255, 190, 190, 190), 1);
            int by = rc.bottom * 3 / 4;
            g.DrawLine(&line, S(16), by, rc.right - S(16), by);
            FontFamily ff(L"Segoe UI");
            Font tiny(&ff, (REAL)S(16), FontStyleRegular, UnitPixel);
            SolidBrush grey(Color(255, 150, 150, 150));
            g.DrawString(L"×", -1, &tiny, PointF((REAL)S(14), (REAL)(by - S(22))), &grey);
            std::shared_ptr<Art> a = g_mode == 0 ? nullptr : currentArt();
            if (g_mode == 0) {
                Pen pen(Color(255, GetRValue(g_color), GetGValue(g_color), GetBValue(g_color)), (REAL)S(2) + 0.5f);
                pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                pen.SetLineJoin(LineJoinRound);
                for (auto& st : g_strokes) {
                    std::vector<PointF> p;
                    for (auto& q : st) p.emplace_back(q.x, q.y);
                    if (p.size() == 1) p.push_back(PointF(p[0].X + 0.5f, p[0].Y));
                    g.DrawLines(&pen, p.data(), (INT)p.size());
                }
                if (g_strokes.empty()) {
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentCenter);
                    g.DrawString(L"Draw your signature here", -1, &tiny, RectF(0, (REAL)(rc.bottom / 3), (REAL)rc.right, (REAL)S(30)), &sf, &grey);
                }
            } else if (a) {
                double k = std::min((rc.right - S(40)) / (double)a->w, (rc.bottom - S(30)) / (double)a->h);
                k = std::min(k, 3.0 * g_dpi / 96);
                double w = a->w * k, hh = a->h * k;
                drawArt(g, *a, a->color, {k, 0, 0, k, (rc.right - w) / 2, (rc.bottom - hh) / 2});
            } else {
                StringFormat sf;
                sf.SetAlignment(StringAlignmentCenter);
                const wchar_t* hint = g_mode == 1 ? L"Type your name below" : L"Choose a picture of your signature";
                g.DrawString(hint, -1, &tiny, RectF(0, (REAL)(rc.bottom / 3), (REAL)rc.right, (REAL)S(30)), &sf, &grey);
            }
        }
        HBRUSH frame = CreateSolidBrush(RGB(180, 180, 180));
        FrameRect(mem, &rc, frame);
        DeleteObject(frame);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static int CALLBACK fontExists(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) {
    *(bool*)lp = true;
    return 0;
}

static INT_PTR CALLBACK signProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG: {
        g_dlg = h;
        centerOnOwner(h);
        g_strokes.clear();
        g_typed = g_picture = nullptr;
        g_pictureFile.clear();
        HWND tabs = GetDlgItem(h, IDC_TABS);
        const wchar_t* names[] = {L"Draw", L"Type", L"Picture"};
        for (int i = 0; i < 3; i++) {
            TCITEMW ti{TCIF_TEXT};
            ti.pszText = const_cast<wchar_t*>(names[i]);
            TabCtrl_InsertItem(tabs, i, &ti);
        }
        HWND cb = GetDlgItem(h, IDC_FONT);
        const wchar_t* fonts[] = {L"Segoe Script", L"Ink Free", L"Lucida Handwriting", L"Segoe Print", L"Freestyle Script",
                                  L"Brush Script MT", L"Mistral", L"Kristen ITC"};
        HDC dc = GetDC(h);
        for (const wchar_t* f : fonts) {
            LOGFONTW lf{};
            lf.lfCharSet = DEFAULT_CHARSET;
            wcscpy_s(lf.lfFaceName, f);
            bool ok = false;
            EnumFontFamiliesExW(dc, &lf, fontExists, (LPARAM)&ok, 0);
            if (ok) ComboBox_AddString(cb, f);
        }
        ReleaseDC(h, dc);
        if (ComboBox_GetCount(cb) == 0) ComboBox_AddString(cb, L"Segoe UI");
        ComboBox_SetCurSel(cb, 0);
        HWND col = GetDlgItem(h, IDC_COLOR);
        ComboBox_AddString(col, L"Black");
        ComboBox_AddString(col, L"Blue");
        ComboBox_SetCurSel(col, g_color == kColors[1] ? 1 : 0);
        CheckDlgButton(h, IDC_REMOVEBG, BST_CHECKED);
        CheckDlgButton(h, IDC_SAVESIG, BST_CHECKED);
        TabCtrl_SetCurSel(tabs, g_mode);
        showMode(g_mode);
        return TRUE;
    }
    case WM_NOTIFY:
        if (((NMHDR*)lp)->idFrom == IDC_TABS && ((NMHDR*)lp)->code == TCN_SELCHANGE) showMode(TabCtrl_GetCurSel(GetDlgItem(h, IDC_TABS)));
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_CLEAR:
            g_strokes.clear();
            updateButtons();
            return TRUE;
        case IDC_TYPETEXT:
            if (HIWORD(wp) == EN_CHANGE) updateTyped(), updateButtons();
            return TRUE;
        case IDC_FONT:
            if (HIWORD(wp) == CBN_SELCHANGE) updateTyped(), updateButtons();
            return TRUE;
        case IDC_COLOR:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                g_color = kColors[std::clamp(ComboBox_GetCurSel(GetDlgItem(h, IDC_COLOR)), 0, 1)];
                updateTyped();
                updateButtons();
            }
            return TRUE;
        case IDC_IMAGE:
            choosePicture();
            return TRUE;
        case IDC_REMOVEBG:
            if (!g_pictureFile.empty()) g_picture = artFromImage(g_pictureFile, IsDlgButtonChecked(h, IDC_REMOVEBG) == BST_CHECKED);
            updateButtons();
            return TRUE;
        case IDOK: {
            auto a = currentArt();
            if (!a) return TRUE;
            if (IsDlgButtonChecked(h, IDC_SAVESIG) == BST_CHECKED && !saveSignature(a))
                MessageBoxW(h, L"The signature could not be saved for later, but you can still use it now.", L"Dokvy", MB_OK | MB_ICONWARNING);
            g_result = a;
            EndDialog(h, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(h, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

std::shared_ptr<Art> signatureDialog(HWND owner) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = padProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = L"DokvyPad";
        RegisterClassExW(&wc);
        reg = true;
    }
    g_result = nullptr;
    if (DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_SIGN), owner, signProc, 0) != IDOK) return nullptr;
    return g_result;
}
