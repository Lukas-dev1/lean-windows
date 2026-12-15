// Packa: window, commands and the command line. The archive work itself lives in zip.cpp/libarc.cpp
// and runs on a worker thread; this file shows progress, asks questions and lists entries.
#include "arc.h"
#include "resource.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static const wchar_t* APP = L"Packa";
static const wchar_t* REGKEY = L"Software\\Packa";
enum { WM_JOBDONE = WM_APP + 1, TIMER_PROGRESS = 1, TIMER_SHOWPROGRESS = 2 };

// ---------------------------------------------------------------- state

static HINSTANCE g_inst;
static HWND g_main, g_list, g_progWnd, g_progBar, g_progCancel;
static UINT g_dpi = 96;
static HFONT g_font, g_fontBold, g_glyphs, g_bigGlyphs;
static bool g_offscreen;  // tests: window lives off-screen and never takes focus
static int g_forceTheme;  // 0 = follow Windows, 1 = light, 2 = dark
static std::unique_ptr<Archive> g_arc;
static std::wstring g_cwd;                                        // folder inside the archive
static std::unordered_map<std::wstring, std::vector<size_t>> g_children;
static std::vector<size_t> g_view;
static int g_sortCol = 0;
static bool g_sortDesc = false;
static int g_level = 6;
static bool g_openAfter = true;
static std::wstring g_tempRoot;
static int g_tempSeq;
static ITaskbarList3* g_taskbar;

struct Theme { bool dark; COLORREF bg, bar, text, dim, line, hover, accent, sel; } T;

struct Job {
    std::thread th;
    Progress prog;
    std::wstring title, result;
    std::function<std::wstring(Progress&)> work;
    std::function<void(const std::wstring&, Progress&)> done;
    DWORD start = 0;
    uint64_t lastDone = 0;
    DWORD lastTick = 0;
    double speed = 0;
};
static std::unique_ptr<Job> g_job;

static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }
static void layout();

// ---------------------------------------------------------------- settings

static DWORD regGet(const wchar_t* name, DWORD def) {
    DWORD v = def, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, REGKEY, name, RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v;
}
static void regSet(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, name, REG_DWORD, &v, sizeof v);
}

// ---------------------------------------------------------------- theme

static bool systemDark() {
    if (g_forceTheme) return g_forceTheme == 2;  // --dark / --light, for screenshots of both themes
    DWORD v = 1, n = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v == 0;
}
static COLORREF blend(COLORREF a, COLORREF b, float t) {
    return RGB(GetRValue(a) * (1 - t) + GetRValue(b) * t, GetGValue(a) * (1 - t) + GetGValue(b) * t,
               GetBValue(a) * (1 - t) + GetBValue(b) * t);
}
static void applyTheme() {
    bool dark = systemDark();
    COLORREF accent = RGB(0xB8, 0x78, 0x30);
    if (dark) T = { true, RGB(32, 32, 32), RGB(43, 43, 43), RGB(240, 240, 240), RGB(165, 165, 165), RGB(60, 60, 60),
                    RGB(58, 58, 58), RGB(0xE0, 0xA4, 0x5C), 0 };
    else T = { false, RGB(255, 255, 255), RGB(246, 244, 241), RGB(28, 28, 28), RGB(100, 100, 100), RGB(225, 222, 218),
               RGB(234, 229, 222), accent, 0 };
    T.sel = blend(T.accent, T.bg, dark ? 0.7f : 0.82f);
    BOOL d = dark;
    if (g_main) DwmSetWindowAttribute(g_main, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &d, sizeof d);
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (ux) {
        auto setMode = (int(WINAPI*)(int))GetProcAddress(ux, MAKEINTRESOURCEA(135));
        auto allow = (BOOL(WINAPI*)(HWND, BOOL))GetProcAddress(ux, MAKEINTRESOURCEA(133));
        auto flush = (void(WINAPI*)())GetProcAddress(ux, MAKEINTRESOURCEA(136));
        if (setMode) setMode(dark ? 2 : 3);
        if (flush) flush();
        if (allow && g_list) allow(g_list, dark);
    }
    if (g_list) {
        SetWindowTheme(g_list, dark ? L"DarkMode_ItemsView" : L"ItemsView", nullptr);
        SetWindowTheme(ListView_GetHeader(g_list), dark ? L"DarkMode_ItemsView" : L"ItemsView", nullptr);
        ListView_SetBkColor(g_list, T.bg);
        ListView_SetTextBkColor(g_list, T.bg);
        ListView_SetTextColor(g_list, T.text);
    }
    if (g_main) {
        DrawMenuBar(g_main);
        InvalidateRect(g_main, nullptr, TRUE);
    }
}

static void makeFonts() {
    for (HFONT f : { g_font, g_fontBold, g_glyphs, g_bigGlyphs }) if (f) DeleteObject(f);
    NONCLIENTMETRICSW nm{ sizeof nm };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0, g_dpi);
    g_font = CreateFontIndirectW(&nm.lfMessageFont);
    nm.lfMessageFont.lfWeight = FW_SEMIBOLD;
    g_fontBold = CreateFontIndirectW(&nm.lfMessageFont);
    // Segoe Fluent Icons on Windows 11, Segoe MDL2 Assets (same code points) on Windows 10
    bool fluent = false;
    HDC dc = GetDC(nullptr);
    LOGFONTW lf{};
    wcscpy_s(lf.lfFaceName, L"Segoe Fluent Icons");
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) { *(bool*)p = true; return 0; }, (LPARAM)&fluent, 0);
    ReleaseDC(nullptr, dc);
    const wchar_t* face = fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    g_glyphs = CreateFontW(-S(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    g_bigGlyphs = CreateFontW(-S(56), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    if (g_list) SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, TRUE);
}

// ---------------------------------------------------------------- small UI helpers

static std::wstring fileName(const std::wstring& p) { return p.substr(p.find_last_of(L"\\/") + 1); }
static std::wstring folderOf(const std::wstring& p) {
    size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? L"." : p.substr(0, k);
}

static int message(const std::wstring& main, const std::wstring& content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons,
                   PCWSTR icon, const TASKDIALOG_BUTTON* custom = nullptr, UINT nCustom = 0) {
    TASKDIALOGCONFIG c{ sizeof c };
    c.hwndParent = g_main && IsWindowVisible(g_main) ? g_main : nullptr;
    c.hInstance = g_inst;
    c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    c.pszWindowTitle = APP;
    c.pszMainIcon = icon;
    c.pszMainInstruction = main.c_str();
    c.pszContent = content.empty() ? nullptr : content.c_str();
    c.dwCommonButtons = buttons;
    c.pButtons = custom;
    c.cButtons = nCustom;
    int r = IDCANCEL;
    TaskDialogIndirect(&c, &r, nullptr, nullptr);
    return r;
}
static void showError(const std::wstring& main, const std::wstring& detail) { message(main, detail, TDCBF_OK_BUTTON, TD_ERROR_ICON); }

static std::wstring warningsText(Progress& p) {
    std::lock_guard l(p.m);
    std::wstring s;
    for (size_t i = 0; i < p.warnings.size() && i < 12; ++i) s += p.warnings[i] + L"\n";
    if (p.warnings.size() > 12) s += L"(" + std::to_wstring(p.warnings.size() - 12) + L" more)";
    return s;
}

// Password dialog
struct PwCtx { std::wstring prompt, value; };
static INT_PTR CALLBACK pwProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* c = (PwCtx*)GetWindowLongPtrW(h, DWLP_USER);
    switch (m) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(h, DWLP_USER, l);
        c = (PwCtx*)l;
        SetDlgItemTextW(h, IDC_PWTEXT, c->prompt.c_str());
        SetFocus(GetDlgItem(h, IDC_PW));
        return FALSE;
    case WM_COMMAND:
        if (LOWORD(w) == IDC_SHOWPW) {
            bool show = IsDlgButtonChecked(h, IDC_SHOWPW);
            SendDlgItemMessageW(h, IDC_PW, EM_SETPASSWORDCHAR, show ? 0 : 0x25CF, 0);
            InvalidateRect(GetDlgItem(h, IDC_PW), nullptr, TRUE);
        } else if (LOWORD(w) == IDOK) {
            wchar_t buf[512];
            GetDlgItemTextW(h, IDC_PW, buf, 512);
            c->value = buf;
            EndDialog(h, IDOK);
        } else if (LOWORD(w) == IDCANCEL) {
            EndDialog(h, IDCANCEL);
        }
        return TRUE;
    }
    return FALSE;
}
static bool askPassword(const std::wstring& prompt, std::string& out) {
    PwCtx c{ prompt, L"" };
    if (DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_PASSWORD), g_main, pwProc, (LPARAM)&c) != IDOK) return false;
    out = toUtf8(c.value);
    SecureZeroMemory(c.value.data(), c.value.size() * sizeof(wchar_t));
    return true;
}

// Asks until the password unlocks the selection; false = user cancelled.
static bool ensurePassword(Archive& a, const std::vector<size_t>& sel) {
    if (!anyEncrypted(a, sel)) return true;
    if (!a.password.empty() && checkPassword(a, sel, a.password)) return true;
    std::wstring prompt = L"\"" + fileName(a.file) + L"\" is password protected. Enter the password:";
    for (;;) {
        std::string pw;
        if (!askPassword(prompt, pw)) return false;
        if (checkPassword(a, sel, pw)) { a.password = pw; return true; }
        prompt = L"That password is wrong. Try again:";
    }
}

// ---------------------------------------------------------------- file dialogs

static std::vector<std::wstring> pickFiles(bool folders, bool multi, const wchar_t* title, bool archives) {
    std::vector<std::wstring> out;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return out;
    DWORD opts = 0;
    d->GetOptions(&opts);
    d->SetOptions(opts | FOS_FORCEFILESYSTEM | (folders ? FOS_PICKFOLDERS : 0) | (multi ? FOS_ALLOWMULTISELECT : 0));
    d->SetTitle(title);
    if (archives) {
        COMDLG_FILTERSPEC f[] = { { L"Archives", L"*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.tbz2;*.xz;*.txz;*.zst;*.tzst;*.lz;*.lzma;*.cab;*.iso;*.cpio;*.jar;*.apk;*.xpi;*.epub;*.nupkg;*.whl" },
                                  { L"All files", L"*.*" } };
        d->SetFileTypes(2, f);
    }
    if (SUCCEEDED(d->Show(g_main))) {
        IShellItemArray* arr = nullptr;
        if (SUCCEEDED(d->GetResults(&arr))) {
            DWORD n = 0;
            arr->GetCount(&n);
            for (DWORD i = 0; i < n; ++i) {
                IShellItem* it;
                PWSTR p;
                if (SUCCEEDED(arr->GetItemAt(i, &it))) {
                    if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out.push_back(p); CoTaskMemFree(p); }
                    it->Release();
                }
            }
            arr->Release();
        }
    }
    d->Release();
    return out;
}

// Save dialog with the compression level and an optional password right in it.
static bool pickZipTarget(const std::wstring& suggestFolder, const std::wstring& suggestName, std::wstring& path,
                          int& level, std::string& password) {
    IFileSaveDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    COMDLG_FILTERSPEC f[] = { { L"Zip archive", L"*.zip" } };
    d->SetFileTypes(1, f);
    d->SetDefaultExtension(L"zip");
    d->SetTitle(L"Create zip");
    d->SetFileName(suggestName.c_str());
    IShellItem* folder = nullptr;
    if (!suggestFolder.empty() && SUCCEEDED(SHCreateItemFromParsingName(suggestFolder.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
        d->SetFolder(folder);
        folder->Release();
    }
    IFileDialogCustomize* c = nullptr;
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&c)))) {
        c->StartVisualGroup(1, L"Compression:");
        c->AddComboBox(2);
        c->AddControlItem(2, 0, L"Store (no compression)");
        c->AddControlItem(2, 1, L"Fastest");
        c->AddControlItem(2, 6, L"Normal");
        c->AddControlItem(2, 9, L"Maximum");
        c->SetSelectedControlItem(2, level);
        c->EndVisualGroup();
        c->StartVisualGroup(3, L"Password (optional, AES-256):");
        c->AddEditBox(4, L"");
        c->EndVisualGroup();
    }
    bool ok = SUCCEEDED(d->Show(g_main));
    if (ok) {
        IShellItem* it;
        PWSTR p;
        if (SUCCEEDED(d->GetResult(&it))) {
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { path = p; CoTaskMemFree(p); }
            it->Release();
        }
        if (c) {
            DWORD sel = (DWORD)level;
            if (SUCCEEDED(c->GetSelectedControlItem(2, &sel))) level = (int)sel;
            PWSTR pw = nullptr;
            if (SUCCEEDED(c->GetEditBoxText(4, &pw)) && pw) { password = toUtf8(pw); CoTaskMemFree(pw); }
        }
    }
    if (c) c->Release();
    d->Release();
    return ok && !path.empty();
}

// ---------------------------------------------------------------- jobs (work on a thread, progress here)

static void layoutProgress();
static void updateProgress();

static LRESULT CALLBACK progProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL && g_job) { g_job->prog.cancel = true; EnableWindow(g_progCancel, FALSE); }
        return 0;
    case WM_CLOSE:
        if (g_job) { g_job->prog.cancel = true; EnableWindow(g_progCancel, FALSE); }
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN:
        SetBkColor((HDC)w, T.bg);
        SetTextColor((HDC)w, T.text);
        return (LRESULT)GetStockObject(DC_BRUSH);
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mdc = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        SelectObject(mdc, bmp);
        SetDCBrushColor(mdc, T.bg);
        FillRect(mdc, &rc, (HBRUSH)GetStockObject(DC_BRUSH));
        SetBkMode(mdc, TRANSPARENT);
        if (g_job) {
            SelectObject(mdc, g_fontBold);
            SetTextColor(mdc, T.text);
            RECT t{ S(20), S(16), rc.right - S(20), S(40) };
            uint64_t done = g_job->prog.done, total = g_job->prog.total;
            int pct = total ? (int)std::min<uint64_t>(100, done * 100 / total) : 0;
            std::wstring head = g_job->title + (total ? L" \x2013 " + std::to_wstring(pct) + L"%" : L"");
            DrawTextW(mdc, head.c_str(), -1, &t, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(mdc, g_font);
            SetTextColor(mdc, T.dim);
            std::wstring cur;
            { std::lock_guard lk(g_job->prog.m); cur = g_job->prog.current; }
            RECT c{ S(20), S(42), rc.right - S(20), S(62) };
            DrawTextW(mdc, cur.c_str(), -1, &c, DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
            std::wstring stats = formatSize(done) + (total ? L" of " + formatSize(total) : L"");
            if (g_job->speed > 0) {
                stats += L"  \x00B7  " + formatSize((uint64_t)g_job->speed) + L"/s";
                if (total > done) {
                    int secs = (int)((total - done) / g_job->speed) + 1;
                    wchar_t buf[64];
                    if (secs < 60) swprintf_s(buf, L"  \x00B7  about %d s left", secs);
                    else if (secs < 3600) swprintf_s(buf, L"  \x00B7  about %d min %d s left", secs / 60, secs % 60);
                    else swprintf_s(buf, L"  \x00B7  about %d h %d min left", secs / 3600, secs / 60 % 60);
                    stats += buf;
                }
            }
            RECT st{ S(20), S(98), rc.right - S(110), S(120) };
            DrawTextW(mdc, stats.c_str(), -1, &st, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mdc, 0, 0, SRCCOPY);
        DeleteObject(bmp);
        DeleteDC(mdc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) SendMessageW(h, WM_COMMAND, IDCANCEL, 0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void showProgressWindow() {
    if (g_progWnd || !g_job) return;
    RECT mr{};
    if (g_main) GetWindowRect(g_main, &mr);
    RECT wr{ 0, 0, S(460), S(138) };  // client area; the frame is added around it
    AdjustWindowRectExForDpi(&wr, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME, g_dpi);
    int w = wr.right - wr.left, hgt = wr.bottom - wr.top;
    int x = g_main ? (mr.left + mr.right - w) / 2 : (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = g_main ? (mr.top + mr.bottom - hgt) / 2 : (GetSystemMetrics(SM_CYSCREEN) - hgt) / 2;
    g_progWnd = CreateWindowExW(WS_EX_DLGMODALFRAME | (g_main ? 0 : WS_EX_APPWINDOW), L"PackaProgress", APP,
                                WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, hgt, g_main, nullptr, g_inst, nullptr);
    BOOL d = T.dark;
    DwmSetWindowAttribute(g_progWnd, 20, &d, sizeof d);
    g_progBar = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE | PBS_SMOOTH, 0, 0, 0, 0, g_progWnd, nullptr, g_inst, nullptr);
    SendMessageW(g_progBar, PBM_SETRANGE32, 0, 1000);
    g_progCancel = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0,
                                   g_progWnd, (HMENU)IDCANCEL, g_inst, nullptr);
    SendMessageW(g_progCancel, WM_SETFONT, (WPARAM)g_font, FALSE);
    if (T.dark) SetWindowTheme(g_progCancel, L"DarkMode_Explorer", nullptr);
    RECT rc;
    GetClientRect(g_progWnd, &rc);
    MoveWindow(g_progBar, S(20), S(70), rc.right - S(40), S(16), FALSE);
    MoveWindow(g_progCancel, rc.right - S(100), S(94), S(80), S(28), FALSE);
    bool fg = g_main ? GetForegroundWindow() == g_main : !g_offscreen;
    ShowWindow(g_progWnd, fg ? SW_SHOW : SW_SHOWNOACTIVATE);
    updateProgress();
}

static void updateProgress() {
    if (!g_job) return;
    Job& j = *g_job;
    DWORD now = GetTickCount();
    uint64_t done = j.prog.done, total = j.prog.total;
    if (now - j.lastTick >= 1000) {  // speed over the last second, smoothed
        double inst = (double)(done - std::min(done, j.lastDone)) * 1000.0 / std::max<DWORD>(1, now - j.lastTick);
        j.speed = j.speed > 0 ? j.speed * 0.5 + inst * 0.5 : inst;
        j.lastDone = done;
        j.lastTick = now;
    }
    int pos = total ? (int)std::min<uint64_t>(1000, done * 1000 / total) : 0;
    if (g_progBar) SendMessageW(g_progBar, PBM_SETPOS, pos, 0);
    if (g_progWnd) InvalidateRect(g_progWnd, nullptr, FALSE);
    if (g_taskbar && g_main) g_taskbar->SetProgressValue(g_main, pos, 1000);
}

// Windows runs processes without a foreground window on efficiency cores at low clock speed
// ("EcoQoS"). A compression job the user started should get the fast cores while it runs.
static void fullSpeed(bool on) {
    PROCESS_POWER_THROTTLING_STATE st{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, on ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0u, 0 };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st);
}

static void runJob(const std::wstring& title, std::function<std::wstring(Progress&)> work,
                   std::function<void(const std::wstring&, Progress&)> done) {
    g_job = std::make_unique<Job>();
    g_job->title = title;
    g_job->work = std::move(work);
    g_job->done = std::move(done);
    g_job->start = g_job->lastTick = GetTickCount();
    fullSpeed(true);
    if (g_main) {
        EnableWindow(g_main, FALSE);
        SetTimer(g_main, TIMER_PROGRESS, 100, nullptr);
        SetTimer(g_main, TIMER_SHOWPROGRESS, 350, nullptr);
        if (g_taskbar) g_taskbar->SetProgressState(g_main, TBPF_NORMAL);
    }
    Job* j = g_job.get();
    HWND notify = g_main;
    DWORD tid = GetCurrentThreadId();
    j->th = std::thread([j, notify, tid] {
        j->result = j->work(j->prog);
        if (notify) PostMessageW(notify, WM_JOBDONE, 0, 0);
        else PostThreadMessageW(tid, WM_JOBDONE, 0, 0);
    });
}

static void finishJob() {
    if (!g_job) return;
    g_job->th.join();
    fullSpeed(false);
    std::unique_ptr<Job> j = std::move(g_job);
    if (g_main) {
        KillTimer(g_main, TIMER_PROGRESS);
        KillTimer(g_main, TIMER_SHOWPROGRESS);
        if (g_taskbar) g_taskbar->SetProgressState(g_main, TBPF_NOPROGRESS);
        EnableWindow(g_main, TRUE);
    }
    if (g_progWnd) { DestroyWindow(g_progWnd); g_progWnd = nullptr; }
    if (j->done) j->done(j->result, j->prog);
}

// ---------------------------------------------------------------- listing

static std::unordered_map<std::wstring, int> g_iconCache;
static std::unordered_map<std::wstring, std::wstring> g_typeCache;

static std::wstring extOf(const std::wstring& name) {
    size_t d = name.rfind(L'.');
    std::wstring e = d == std::wstring::npos || d == 0 ? L"" : name.substr(d);
    for (auto& c : e) c = towlower(c);
    return e;
}
static void iconAndType(const Entry& e, int& icon, std::wstring& type) {
    std::wstring key = e.dir ? L"<dir>" : extOf(fileName(e.path));
    auto it = g_iconCache.find(key);
    if (it == g_iconCache.end()) {
        SHFILEINFOW fi{};
        std::wstring probe = e.dir ? L"folder" : L"file" + key;
        SHGetFileInfoW(probe.c_str(), e.dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi,
                       SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_TYPENAME);
        it = g_iconCache.emplace(key, fi.iIcon).first;
        g_typeCache[key] = fi.szTypeName;
    }
    icon = it->second;
    type = g_typeCache[key];
}

static std::wstring formatTime(const FILETIME& ft) {
    if (!(ft.dwLowDateTime | ft.dwHighDateTime)) return L"";
    SYSTEMTIME utc, st;
    FileTimeToSystemTime(&ft, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &st);
    wchar_t d[64], t[32];
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, d, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, t, 32);
    return std::wstring(d) + L" " + t;
}

static void buildChildren() {
    g_children.clear();
    if (!g_arc) return;
    for (size_t i = 0; i < g_arc->entries.size(); ++i) {
        const Entry& e = g_arc->entries[i];
        if (e.path.empty()) continue;
        size_t k = e.path.rfind(L'/');
        g_children[k == std::wstring::npos ? L"" : e.path.substr(0, k)].push_back(i);
    }
}

static void sortView() {
    if (!g_arc) return;
    auto& en = g_arc->entries;
    std::stable_sort(g_view.begin(), g_view.end(), [&](size_t a, size_t b) {
        const Entry &x = en[a], &y = en[b];
        if (x.dir != y.dir) return x.dir;
        int c = 0;
        switch (g_sortCol) {
        case 1: c = x.size < y.size ? -1 : x.size > y.size; break;
        case 2: c = x.packed < y.packed ? -1 : x.packed > y.packed; break;
        case 3: c = CompareFileTime(&x.mtime, &y.mtime); break;
        case 4: c = _wcsicmp(extOf(x.path).c_str(), extOf(y.path).c_str()); break;
        }
        if (!c) c = StrCmpLogicalW(fileName(x.path).c_str(), fileName(y.path).c_str());
        return g_sortDesc ? c > 0 : c < 0;
    });
}

static void updateTitle() {
    std::wstring t = g_arc ? fileName(g_arc->file) + L" - " + APP : APP;
    SetWindowTextW(g_main, t.c_str());
}

static void navigate(const std::wstring& folder, const std::wstring& select = L"") {
    g_cwd = folder;
    g_view.clear();
    auto it = g_children.find(folder);
    if (it != g_children.end()) g_view = it->second;
    sortView();
    ListView_SetItemCountEx(g_list, (int)g_view.size(), 0);
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    int focus = 0;
    for (size_t i = 0; i < g_view.size(); ++i)
        if (!select.empty() && g_arc->entries[g_view[i]].path == select) focus = (int)i;
    if (!g_view.empty()) {
        ListView_SetItemState(g_list, focus, LVIS_FOCUSED | (select.empty() ? 0 : LVIS_SELECTED), LVIS_FOCUSED | LVIS_SELECTED);
        ListView_EnsureVisible(g_list, focus, FALSE);
    }
    InvalidateRect(g_list, nullptr, TRUE);
    InvalidateRect(g_main, nullptr, FALSE);
}

static std::vector<size_t> selectedEntries() {
    std::vector<size_t> out;
    for (int i = ListView_GetNextItem(g_list, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(g_list, i, LVNI_SELECTED))
        if (i < (int)g_view.size()) out.push_back(g_view[i]);
    return out;
}

static void closeArchive() {
    g_arc.reset();
    g_children.clear();
    g_view.clear();
    g_cwd.clear();
    ListView_SetItemCountEx(g_list, 0, 0);
    ShowWindow(g_list, SW_HIDE);
    layout();
    updateTitle();
    InvalidateRect(g_main, nullptr, TRUE);
}

static bool canModify() { return g_arc && g_arc->isZip && !g_arc->zipFallback; }

// ---------------------------------------------------------------- commands

static void openFile(const std::wstring& file, const std::wstring& folder = L"", const std::wstring& select = L"");
static void layout();

static void afterOpen(std::unique_ptr<Archive> a, const std::wstring& folder, const std::wstring& select) {
    g_arc = std::move(a);
    buildChildren();
    ShowWindow(g_list, SW_SHOW);
    layout();
    std::wstring f = folder;
    while (!f.empty() && !g_children.count(f)) {
        size_t k = f.rfind(L'/');
        f = k == std::wstring::npos ? L"" : f.substr(0, k);
    }
    navigate(f, select);
    updateTitle();
    if (!g_offscreen) SHAddToRecentDocs(SHARD_PATHW, g_arc->file.c_str());
    if (!g_offscreen) SetFocus(g_list);
}

static void openFile(const std::wstring& file, const std::wstring& folder, const std::wstring& select) {
    auto a = std::make_shared<std::unique_ptr<Archive>>(std::make_unique<Archive>());
    std::string pw = g_arc && g_arc->file == file ? g_arc->password : "";
    (*a)->password = pw;
    runJob(L"Opening " + fileName(file), [a, file](Progress& p) {
        std::wstring err;
        if (!openArchive(file, **a, err, &p)) return err.empty() ? std::wstring(L"Could not open the file.") : err;
        return std::wstring();
    }, [a, file, folder, select](const std::wstring& err, Progress&) {
        if (err == L"Cancelled") return;
        if (!err.empty()) {
            if ((*a)->needsPassword) {
                std::string pw;
                if (askPassword(L"\"" + fileName(file) + L"\" is password protected. Enter the password:", pw)) {
                    // retry with the password (libarchive formats ask up front)
                    auto b = std::make_unique<Archive>();
                    b->password = pw;
                    std::wstring e2;
                    if (openArchive(file, *b, e2)) { afterOpen(std::move(b), folder, select); return; }
                    showError(L"Packa couldn't open \"" + fileName(file) + L"\"", e2);
                }
                return;
            }
            showError(L"Packa couldn't open \"" + fileName(file) + L"\"", err);
            return;
        }
        afterOpen(std::move(*a), folder, select);
    });
}

static void reopen() {
    if (!g_arc) return;
    std::wstring f = g_arc->file, cwd = g_cwd;
    std::string pw = g_arc->password;
    auto a = std::make_unique<Archive>();
    a->password = pw;
    std::wstring err;
    if (openArchive(f, *a, err)) afterOpen(std::move(a), cwd, L"");
    else { closeArchive(); showError(L"Packa couldn't open \"" + fileName(f) + L"\"", err); }
}

static void openFolderAfter(const std::wstring& dest) {
    if (!g_openAfter || g_offscreen) return;
    ShellExecuteW(nullptr, L"open", dest.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// Extracts sel (empty = all) into dest. Asks about existing files first.
static void doExtract(std::vector<size_t> sel, const std::wstring& dest, const std::wstring& strip, bool freshDest) {
    Archive& a = *g_arc;
    std::vector<size_t> all = sel.empty() ? std::vector<size_t>() : expandSelection(a, sel);
    std::vector<size_t> scope = all;
    if (sel.empty()) for (size_t i = 0; i < a.entries.size(); ++i) scope.push_back(i);
    if (!ensurePassword(a, scope)) return;
    Overwrite ow = Overwrite::Replace;
    if (!freshDest) {
        size_t existing = 0;
        std::wstring example;
        for (size_t i : scope) {
            const Entry& e = a.entries[i];
            if (e.dir || e.unsafe) continue;
            std::wstring rel = strip.empty() ? e.path : (e.path.rfind(strip + L"/", 0) == 0 ? e.path.substr(strip.size() + 1) : L"");
            if (rel.empty()) continue;
            std::wstring t = dest + L"\\" + rel;
            for (auto& c : t) if (c == L'/') c = L'\\';
            if (GetFileAttributesW(longPath(t).c_str()) != INVALID_FILE_ATTRIBUTES) { if (!existing++) example = rel; }
        }
        if (existing) {
            TASKDIALOG_BUTTON b[] = { { 1001, L"Replace the files" }, { 1002, L"Skip these files" } };
            std::wstring text = existing == 1 ? L"\"" + example + L"\" already exists in the destination."
                                               : std::to_wstring(existing) + L" files already exist in the destination, for example \"" + example + L"\".";
            int r = message(L"Replace existing files?", text, TDCBF_CANCEL_BUTTON, TD_WARNING_ICON, b, 2);
            if (r == 1002) ow = Overwrite::Skip;
            else if (r != 1001) return;
        }
    }
    Archive* ap = g_arc.get();
    runJob(L"Extracting " + fileName(a.file), [ap, sel, dest, strip, ow](Progress& p) {
        return extractArchive(*ap, sel, dest, strip, ow, p);
    }, [dest](const std::wstring& err, Progress& p) {
        std::wstring w = warningsText(p);
        if (err == L"Cancelled") return;
        if (!err.empty()) { showError(L"Some files couldn't be extracted", err + (w.empty() ? L"" : L"\n\n" + w)); return; }
        if (!w.empty()) message(L"Extracted, with warnings", w, TDCBF_OK_BUTTON, TD_WARNING_ICON);
        openFolderAfter(dest);
    });
}

static void cmdExtractHere() {
    if (!g_arc) return;
    std::wstring strip;
    std::wstring dest = smartExtractDest(*g_arc, strip);
    bool fresh = GetFileAttributesW(longPath(dest).c_str()) == INVALID_FILE_ATTRIBUTES;
    doExtract({}, dest, strip, fresh);
}

static void cmdExtractTo() {
    if (!g_arc) return;
    auto sel = selectedEntries();
    auto r = pickFiles(true, false, sel.empty() ? L"Extract all files to" : L"Extract the selected items to", false);
    if (r.empty()) return;
    doExtract(sel, r[0], sel.empty() ? L"" : g_cwd, false);
}

static void cmdTest() {
    if (!g_arc) return;
    std::vector<size_t> all;
    for (size_t i = 0; i < g_arc->entries.size(); ++i) all.push_back(i);
    if (!ensurePassword(*g_arc, all)) return;
    Archive* ap = g_arc.get();
    runJob(L"Testing " + fileName(ap->file), [ap](Progress& p) {
        return extractArchive(*ap, {}, L"", L"", Overwrite::Replace, p);
    }, [ap](const std::wstring& err, Progress& p) {
        if (err == L"Cancelled") return;
        std::wstring w = warningsText(p);
        if (!err.empty()) { showError(L"The archive has errors", err + (w.empty() ? L"" : L"\n\n" + w)); return; }
        size_t files = 0;
        for (auto& e : ap->entries) files += !e.dir;
        message(L"No errors found", std::to_wstring(files) + L" files, " + formatSize(p.total) + L" checked." +
                (w.empty() ? L"" : L"\n\n" + w), TDCBF_OK_BUTTON, TD_INFORMATION_ICON);
    });
}

// Adds files to the open zip (into the current folder), or creates a new zip from them.
static void addToZip(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::wstring prefix = g_cwd.empty() ? L"" : g_cwd + L"/";
    Archive* ap = g_arc.get();
    std::string pw;
    if (anyEncrypted(*ap, [&] { std::vector<size_t> v; for (size_t i = 0; i < ap->entries.size(); ++i) v.push_back(i); return v; }()))
        pw = ap->password;
    int level = g_level;
    std::wstring file = ap->file;
    runJob(L"Adding to " + fileName(file), [ap, paths, prefix, pw, level, file](Progress& p) {
        std::vector<NewItem> items;
        collectItems(paths, prefix, file, items, &p);
        if (p.cancel) return std::wstring(L"Cancelled");
        std::unordered_set<std::wstring> names;
        for (auto& it : items) names.insert(it.name);
        std::vector<size_t> keep;
        for (size_t i = 0; i < ap->entries.size(); ++i) {
            const Entry& e = ap->entries[i];
            if (!e.implied && !names.count(e.path)) keep.push_back(i);
        }
        ZipOptions o;
        o.level = level;
        o.password = pw;
        return writeZip(file, ap, keep, items, o, p);
    }, [](const std::wstring& err, Progress& p) {
        reopen();
        std::wstring w = warningsText(p);
        if (err == L"Cancelled") return;
        if (!err.empty()) showError(L"Couldn't add the files", err);
        else if (!w.empty()) message(L"Added, with warnings", w, TDCBF_OK_BUTTON, TD_WARNING_ICON);
    });
}

static void createZip(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::wstring first = paths[0];
    while (first.size() > 3 && (first.back() == L'\\' || first.back() == L'/')) first.pop_back();
    std::wstring base = fileName(first);
    if (paths.size() == 1 && !(GetFileAttributesW(first.c_str()) & FILE_ATTRIBUTE_DIRECTORY)) {
        size_t d = base.rfind(L'.');
        if (d != std::wstring::npos && d) base.resize(d);
    }
    if (paths.size() > 1) base = fileName(folderOf(first));
    if (base.empty() || base.back() == L':') base = L"Archive";
    std::wstring out;
    int level = g_level;
    std::string pw;
    if (!pickZipTarget(folderOf(first), base + L".zip", out, level, pw)) return;
    if (level != g_level) { g_level = level; regSet(L"Level", (DWORD)level); }
    runJob(L"Creating " + fileName(out), [paths, out, level, pw](Progress& p) {
        std::vector<NewItem> items;
        collectItems(paths, L"", out, items, &p);
        if (p.cancel) return std::wstring(L"Cancelled");
        ZipOptions o;
        o.level = level;
        o.password = pw;
        return writeZip(out, nullptr, {}, items, o, p);
    }, [out, pw](const std::wstring& err, Progress& p) {
        if (err == L"Cancelled") return;
        if (!err.empty()) { showError(L"Couldn't create the zip", err); return; }
        std::wstring w = warningsText(p);
        if (!w.empty()) message(L"Created, with warnings", w, TDCBF_OK_BUTTON, TD_WARNING_ICON);
        if (g_arc) closeArchive();
        auto a = std::make_unique<Archive>();
        a->password = pw;
        std::wstring e2;
        if (openArchive(out, *a, e2)) afterOpen(std::move(a), L"", L"");
    });
}

static void cmdDelete() {
    if (!canModify()) return;
    auto sel = selectedEntries();
    if (sel.empty()) return;
    auto gone = expandSelection(*g_arc, sel);
    std::wstring what = sel.size() == 1 ? L"\"" + fileName(g_arc->entries[sel[0]].path) + L"\"" : std::to_wstring(sel.size()) + L" items";
    TASKDIALOG_BUTTON b[] = { { 1001, L"Delete" } };
    if (message(L"Delete " + what + L" from the archive?", L"This can't be undone.", TDCBF_CANCEL_BUTTON, TD_WARNING_ICON, b, 1) != 1001)
        return;
    std::vector<char> drop(g_arc->entries.size());
    for (size_t i : gone) drop[i] = 1;
    std::vector<size_t> keep;
    for (size_t i = 0; i < g_arc->entries.size(); ++i)
        if (!drop[i] && !g_arc->entries[i].implied) keep.push_back(i);
    Archive* ap = g_arc.get();
    runJob(L"Deleting from " + fileName(ap->file), [ap, keep](Progress& p) {
        std::vector<NewItem> none;
        return writeZip(ap->file, ap, keep, none, ZipOptions{}, p);
    }, [](const std::wstring& err, Progress&) {
        reopen();
        if (!err.empty() && err != L"Cancelled") showError(L"Couldn't delete the items", err);
    });
}

static std::wstring newTempDir() {
    if (g_tempRoot.empty()) {
        wchar_t t[MAX_PATH];
        GetTempPathW(MAX_PATH, t);
        g_tempRoot = std::wstring(t) + L"Packa\\" + std::to_wstring(GetCurrentProcessId());
    }
    std::wstring d = g_tempRoot + L"\\" + std::to_wstring(++g_tempSeq);
    SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    return d;
}

static void deleteTree(const std::wstring& dir) {
    std::wstring from = dir + L'\0';
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_NO_UI;
    SHFileOperationW(&op);
}

// Old temp folders from Packa windows that are gone (crash, logoff)
static void cleanStaleTemp() {
    wchar_t t[MAX_PATH];
    GetTempPathW(MAX_PATH, t);
    std::wstring root = std::wstring(t) + L"Packa";
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        DWORD pid = wcstoul(fd.cFileName, nullptr, 10);
        if (!pid) continue;
        HANDLE pr = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (pr) { CloseHandle(pr); continue; }
        deleteTree(root + L"\\" + fd.cFileName);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

// Extracts the selection into a fresh temp folder and waits; returns the top-level paths.
static std::vector<std::wstring> extractToTemp(const std::vector<size_t>& sel) {
    std::vector<std::wstring> out;
    if (!g_arc || sel.empty() || !ensurePassword(*g_arc, expandSelection(*g_arc, sel))) return out;
    std::wstring dir = newTempDir();
    Archive* ap = g_arc.get();
    std::wstring strip = g_cwd, err;
    bool ok = false;
    runJob(L"Extracting", [ap, sel, dir, strip](Progress& p) { return extractArchive(*ap, sel, dir, strip, Overwrite::Replace, p); },
           [&](const std::wstring& e, Progress&) { err = e; ok = true; });
    while (g_job) {
        MSG msg;
        if (!GetMessageW(&msg, nullptr, 0, 0)) { PostQuitMessage((int)msg.wParam); break; }
        if (g_progWnd && IsDialogMessageW(g_progWnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (!ok || err == L"Cancelled") return out;
    if (!err.empty()) { showError(L"Couldn't extract", err); return out; }
    for (size_t i : sel) {
        std::wstring rel = g_arc->entries[i].path;
        if (!strip.empty()) rel = rel.substr(strip.size() + 1);
        std::wstring p = dir + L"\\" + rel;
        for (auto& c : p) if (c == L'/') c = L'\\';
        out.push_back(p);
    }
    return out;
}

static void openItem(int row) {
    if (row < 0 || row >= (int)g_view.size()) return;
    const Entry& e = g_arc->entries[g_view[row]];
    if (e.dir) { navigate(e.path); return; }
    auto files = extractToTemp({ g_view[row] });
    if (!files.empty()) ShellExecuteW(g_main, nullptr, files[0].c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void goUp() {
    if (g_cwd.empty()) return;
    size_t k = g_cwd.rfind(L'/');
    std::wstring from = g_cwd;
    navigate(k == std::wstring::npos ? L"" : g_cwd.substr(0, k), from);
}

// Drag out: extract first, then hand Explorer a normal shell data object for the temp files.
struct DropSource : IDropSource {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IDropSource) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --ref; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD keys) override {
        if (esc) return DRAGDROP_S_CANCEL;
        if (!(keys & (MK_LBUTTON | MK_RBUTTON))) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

static void dragOut() {
    auto sel = selectedEntries();
    if (sel.empty()) return;
    auto files = extractToTemp(sel);
    if (files.empty()) return;
    // The button may have been released while extracting: then don't drop wherever the mouse is.
    if (!(GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) return;
    std::vector<PIDLIST_ABSOLUTE> abs;
    for (auto& f : files) {
        PIDLIST_ABSOLUTE p = nullptr;
        if (SUCCEEDED(SHParseDisplayName(f.c_str(), nullptr, &p, 0, nullptr))) abs.push_back(p);
    }
    if (!abs.empty()) {
        PIDLIST_ABSOLUTE parent = ILClone(abs[0]);
        ILRemoveLastID(parent);
        std::vector<PCUITEMID_CHILD> kids;
        for (auto p : abs) kids.push_back(ILFindLastID(p));
        IDataObject* obj = nullptr;
        if (SUCCEEDED(SHCreateDataObject(parent, (UINT)kids.size(), kids.data(), nullptr, IID_PPV_ARGS(&obj)))) {
            auto* src = new DropSource;
            DWORD eff = 0;
            DoDragDrop(obj, src, DROPEFFECT_COPY, &eff);
            src->Release();
            obj->Release();
        }
        ILFree(parent);
    }
    for (auto p : abs) ILFree(p);
}

// ---------------------------------------------------------------- Explorer menu

static const wchar_t* kShellExts[] = { L".zip", L".7z", L".rar", L".tar", L".gz", L".tgz", L".bz2", L".tbz2", L".xz",
                                       L".txz", L".zst", L".tzst", L".cab", L".iso", L".lz" };
static bool shellMenuOn() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\SystemFileAssociations\\.zip\\shell\\Packa.ExtractHere", 0, KEY_READ, &k))
        return false;
    RegCloseKey(k);
    return true;
}
static void setShellMenu(bool on) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    for (auto ext : kShellExts) {
        std::wstring base = std::wstring(L"Software\\Classes\\SystemFileAssociations\\") + ext + L"\\shell\\";
        for (auto verb : { L"Packa.ExtractHere", L"Packa.Open" }) {
            std::wstring key = base + verb;
            if (!on) { RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()); continue; }
            bool extract = !wcscmp(verb, L"Packa.ExtractHere");
            std::wstring label = extract ? L"Extract here (Packa)" : L"Open with Packa";
            std::wstring icon = std::wstring(exe) + L",0";
            std::wstring cmd = L"\"" + std::wstring(exe) + L"\" " + (extract ? L"xh " : L"") + L"\"%1\"";
            RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"MUIVerb", REG_SZ, label.c_str(), DWORD((label.size() + 1) * 2));
            RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"Icon", REG_SZ, icon.c_str(), DWORD((icon.size() + 1) * 2));
            RegSetKeyValueW(HKEY_CURRENT_USER, (key + L"\\command").c_str(), nullptr, REG_SZ, cmd.c_str(), DWORD((cmd.size() + 1) * 2));
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

// ---------------------------------------------------------------- main window painting

struct Button { int cmd; wchar_t glyph; const wchar_t* label; RECT rc; bool enabled; };
static std::vector<Button> g_buttons;
static std::vector<std::pair<RECT, std::wstring>> g_crumbs;  // breadcrumb hit boxes -> folder
static RECT g_upRc;
static int g_hot = -1;  // hovered button / crumb (crumbs offset by 1000, up = 999)

static int toolbarH() { return S(48); }
static int pathH() { return S(36); }
static int statusH() { return S(28); }

static void layout() {
    RECT rc;
    GetClientRect(g_main, &rc);
    int top = toolbarH() + (g_arc ? pathH() : 0);
    MoveWindow(g_list, 0, top, rc.right, std::max(0, (int)rc.bottom - top - statusH()), TRUE);
    InvalidateRect(g_main, nullptr, FALSE);
}

static void buildButtons(HDC dc, int width) {
    g_buttons = { { CM_OPEN, 0xED25, L"Open", {}, true }, { CM_NEWFILES, 0xE710, L"New zip", {}, true },
                  { CM_EXTRACTHERE, 0xE896, L"Extract here", {}, (bool)g_arc }, { CM_EXTRACTTO, 0xE8DA, L"Extract to\x2026", {}, (bool)g_arc },
                  { CM_ADD, 0xECC8, L"Add", {}, canModify() }, { CM_DELETE, 0xE74D, L"Delete", {}, canModify() && ListView_GetSelectedCount(g_list) > 0 },
                  { CM_TEST, 0xE73E, L"Test", {}, (bool)g_arc } };
    int x = S(8);
    SelectObject(dc, g_font);
    for (auto& b : g_buttons) {
        SIZE sz;
        GetTextExtentPoint32W(dc, b.label, (int)wcslen(b.label), &sz);
        int w = S(12) + S(16) + S(8) + sz.cx + S(12);
        b.rc = { x, S(8), x + w, toolbarH() - S(8) };
        x += w + S(4);
        if (b.cmd == CM_NEWFILES || b.cmd == CM_EXTRACTTO) x += S(10);
    }
    g_buttons.push_back({ CM_MORE, 0xE712, L"", { width - S(52), S(8), width - S(8), toolbarH() - S(8) }, true });
}

static void paintMain(HDC dc, const RECT& rc) {
    SetBkMode(dc, TRANSPARENT);
    // toolbar
    RECT tb{ 0, 0, rc.right, toolbarH() };
    SetDCBrushColor(dc, T.bar);
    FillRect(dc, &tb, (HBRUSH)GetStockObject(DC_BRUSH));
    buildButtons(dc, rc.right);
    for (size_t i = 0; i < g_buttons.size(); ++i) {
        auto& b = g_buttons[i];
        if ((int)i == g_hot && b.enabled) {
            SetDCBrushColor(dc, T.hover);
            HRGN r = CreateRoundRectRgn(b.rc.left, b.rc.top, b.rc.right + 1, b.rc.bottom + 1, S(8), S(8));
            FillRgn(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
            DeleteObject(r);
        }
        COLORREF fg = b.enabled ? T.text : blend(T.dim, T.bar, 0.45f);
        SelectObject(dc, g_glyphs);
        SetTextColor(dc, b.enabled ? (b.cmd == CM_EXTRACTHERE || b.cmd == CM_NEWFILES ? T.accent : fg) : fg);
        RECT g{ b.rc.left + S(12), b.rc.top, b.rc.left + S(12) + S(16), b.rc.bottom };
        if (!*b.label) g = b.rc;
        wchar_t gl[2] = { b.glyph, 0 };
        DrawTextW(dc, gl, 1, &g, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        SelectObject(dc, g_font);
        SetTextColor(dc, fg);
        RECT t{ g.right + S(8), b.rc.top, b.rc.right, b.rc.bottom };
        DrawTextW(dc, b.label, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    // path bar
    g_crumbs.clear();
    if (g_arc) {
        RECT pb{ 0, toolbarH(), rc.right, toolbarH() + pathH() };
        SetDCBrushColor(dc, T.bg);
        FillRect(dc, &pb, (HBRUSH)GetStockObject(DC_BRUSH));
        RECT line{ 0, toolbarH(), rc.right, toolbarH() + 1 };
        SetDCBrushColor(dc, T.line);
        FillRect(dc, &line, (HBRUSH)GetStockObject(DC_BRUSH));
        g_upRc = { S(8), pb.top + S(4), S(8) + S(28), pb.bottom - S(4) };
        if (g_hot == 999 && !g_cwd.empty()) {
            SetDCBrushColor(dc, T.hover);
            HRGN r = CreateRoundRectRgn(g_upRc.left, g_upRc.top, g_upRc.right + 1, g_upRc.bottom + 1, S(6), S(6));
            FillRgn(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
            DeleteObject(r);
        }
        SelectObject(dc, g_glyphs);
        SetTextColor(dc, g_cwd.empty() ? blend(T.dim, T.bg, 0.5f) : T.text);
        wchar_t up[2] = { 0xE74A, 0 };
        DrawTextW(dc, up, 1, &g_upRc, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        std::vector<std::pair<std::wstring, std::wstring>> parts{ { fileName(g_arc->file), L"" } };
        for (size_t i = 0, j; i < g_cwd.size(); i = j + 1) {
            j = g_cwd.find(L'/', i);
            if (j == std::wstring::npos) j = g_cwd.size();
            parts.push_back({ g_cwd.substr(i, j - i), g_cwd.substr(0, j) });
        }
        int x = g_upRc.right + S(10);
        for (size_t i = 0; i < parts.size(); ++i) {
            SelectObject(dc, i + 1 == parts.size() ? g_fontBold : g_font);
            SIZE sz;
            GetTextExtentPoint32W(dc, parts[i].first.c_str(), (int)parts[i].first.size(), &sz);
            RECT r{ x, pb.top + S(4), x + sz.cx + S(12), pb.bottom - S(4) };
            if (g_hot == 1000 + (int)i) {
                SetDCBrushColor(dc, T.hover);
                HRGN rg = CreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, S(6), S(6));
                FillRgn(dc, rg, (HBRUSH)GetStockObject(DC_BRUSH));
                DeleteObject(rg);
            }
            SetTextColor(dc, T.text);
            DrawTextW(dc, parts[i].first.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
            g_crumbs.push_back({ r, parts[i].second });
            x = r.right;
            if (i + 1 < parts.size()) {
                SelectObject(dc, g_glyphs);
                SetTextColor(dc, T.dim);
                RECT s{ x, r.top, x + S(18), r.bottom };
                wchar_t chev[2] = { 0xE76C, 0 };
                HFONT chevFont = CreateFontW(-S(10), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe MDL2 Assets");
                HGDIOBJ old = SelectObject(dc, chevFont);
                DrawTextW(dc, chev, 1, &s, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
                SelectObject(dc, old);
                DeleteObject(chevFont);
                x = s.right;
            }
        }
    }
    // empty state
    if (!g_arc) {
        RECT body{ 0, toolbarH(), rc.right, rc.bottom - statusH() };
        SetDCBrushColor(dc, T.bg);
        FillRect(dc, &body, (HBRUSH)GetStockObject(DC_BRUSH));
        int cy = (body.top + body.bottom) / 2;
        SelectObject(dc, g_bigGlyphs);
        SetTextColor(dc, T.accent);
        RECT g{ 0, cy - S(100), rc.right, cy - S(20) };
        wchar_t box[2] = { 0xF012, 0 };  // zip folder glyph
        DrawTextW(dc, box, 1, &g, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        SelectObject(dc, g_fontBold);
        SetTextColor(dc, T.text);
        RECT t1{ 0, cy - S(10), rc.right, cy + S(14) };
        DrawTextW(dc, L"Drop an archive here to open it", -1, &t1, DT_SINGLELINE | DT_CENTER);
        SelectObject(dc, g_font);
        SetTextColor(dc, T.dim);
        RECT t2{ 0, cy + S(18), rc.right, cy + S(40) };
        DrawTextW(dc, L"or drop files and folders to make a new zip", -1, &t2, DT_SINGLELINE | DT_CENTER);
        RECT t3{ 0, cy + S(46), rc.right, cy + S(68) };
        DrawTextW(dc, L"zip \x00B7 7z \x00B7 rar \x00B7 tar \x00B7 gz \x00B7 xz \x00B7 bz2 \x00B7 zst \x00B7 cab \x00B7 iso", -1, &t3, DT_SINGLELINE | DT_CENTER);
    }
    // status bar
    RECT sb{ 0, rc.bottom - statusH(), rc.right, rc.bottom };
    SetDCBrushColor(dc, T.bar);
    FillRect(dc, &sb, (HBRUSH)GetStockObject(DC_BRUSH));
    SelectObject(dc, g_font);
    SetTextColor(dc, T.dim);
    std::wstring left, right;
    if (g_arc) {
        UINT nsel = ListView_GetSelectedCount(g_list);
        if (nsel) {
            uint64_t sz = 0;
            for (size_t i : selectedEntries()) sz += g_arc->entries[i].size;
            left = std::to_wstring(nsel) + (nsel == 1 ? L" item selected" : L" items selected") + (sz ? L", " + formatSize(sz) : L"");
        } else {
            left = std::to_wstring(g_view.size()) + (g_view.size() == 1 ? L" item" : L" items");
        }
        uint64_t total = 0, packed = 0;
        size_t files = 0;
        for (auto& e : g_arc->entries) if (!e.dir) { total += e.size; packed += e.packed; ++files; }
        right = g_arc->format + L"  \x00B7  " + std::to_wstring(files) + L" files, " + formatSize(total);
        if (packed && g_arc->isZip) {
            wchar_t r[32];
            swprintf_s(r, L", packed to %d%%", total ? (int)(packed * 100 / total) : 100);
            right += r;
        }
        if (g_arc->entries.size() && anyEncrypted(*g_arc, [] { std::vector<size_t> v; for (size_t i = 0; i < g_arc->entries.size(); ++i) v.push_back(i); return v; }()))
            right += L"  \x00B7  encrypted";
    } else {
        left = L"Ready";
    }
    RECT l{ S(12), sb.top, rc.right / 2, sb.bottom };
    DrawTextW(dc, left.c_str(), -1, &l, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RECT r{ rc.right / 3, sb.top, rc.right - S(12), sb.bottom };
    DrawTextW(dc, right.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS | DT_NOPREFIX);
}

// ---------------------------------------------------------------- menu

static HMENU g_menu;  // everything, behind the "..." button (F10); no menu bar so the window stays dark in dark mode

static HMENU buildMenu() {
    HMENU m = CreatePopupMenu(), lvl = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CM_OPEN, L"&Open archive\x2026\tCtrl+O");
    AppendMenuW(m, MF_STRING, CM_NEWFILES, L"&New zip from files\x2026\tCtrl+N");
    AppendMenuW(m, MF_STRING, CM_NEWFOLDER, L"New zip from a &folder\x2026\tCtrl+Shift+N");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_EXTRACTHERE, L"Extract &here\tCtrl+E");
    AppendMenuW(m, MF_STRING, CM_EXTRACTTO, L"Extract &to\x2026\tCtrl+Shift+E");
    AppendMenuW(m, MF_STRING, CM_TEST, L"Te&st archive\tCtrl+T");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_ADD, L"&Add files\x2026\tCtrl+Shift+A");
    AppendMenuW(m, MF_STRING, CM_ADDFOLDER, L"Add a fo&lder\x2026");
    AppendMenuW(m, MF_STRING, CM_DELETE, L"&Delete from archive\tDel");
    AppendMenuW(m, MF_STRING, CM_SELECTALL, L"Select a&ll\tCtrl+A");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(lvl, MF_STRING, CM_LEVEL0, L"&Store (no compression)");
    AppendMenuW(lvl, MF_STRING, CM_LEVEL1, L"&Fastest");
    AppendMenuW(lvl, MF_STRING, CM_LEVEL6, L"&Normal");
    AppendMenuW(lvl, MF_STRING, CM_LEVEL9, L"&Maximum");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)lvl, L"&Compression for new zips");
    AppendMenuW(m, MF_STRING, CM_OPENAFTER, L"Open the folder after e&xtracting");
    AppendMenuW(m, MF_STRING, CM_SHELLMENU, L"Show Packa in Explorer's &right-click menu");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_CLOSE, L"&Close archive\tCtrl+W");
    AppendMenuW(m, MF_STRING, CM_ABOUT, L"A&bout Packa");
    AppendMenuW(m, MF_STRING, CM_EXIT, L"E&xit");
    return m;
}
static void updateMenu(HMENU m) {
    auto en = [&](int id, bool on) { EnableMenuItem(m, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED)); };
    bool sel = g_arc && ListView_GetSelectedCount(g_list) > 0;
    en(CM_EXTRACTHERE, (bool)g_arc);
    en(CM_EXTRACTTO, (bool)g_arc);
    en(CM_TEST, (bool)g_arc);
    en(CM_CLOSE, (bool)g_arc);
    en(CM_ADD, canModify());
    en(CM_ADDFOLDER, canModify());
    en(CM_DELETE, canModify() && sel);
    en(CM_SELECTALL, (bool)g_arc);
    en(CM_OPENITEM, sel);
    en(CM_UP, g_arc && !g_cwd.empty());
    CheckMenuRadioItem(m, CM_LEVEL0, CM_LEVEL9, g_level == 0 ? CM_LEVEL0 : g_level <= 2 ? CM_LEVEL1 : g_level >= 8 ? CM_LEVEL9 : CM_LEVEL6, MF_BYCOMMAND);
    CheckMenuItem(m, CM_OPENAFTER, MF_BYCOMMAND | (g_openAfter ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, CM_SHELLMENU, MF_BYCOMMAND | (shellMenuOn() ? MF_CHECKED : MF_UNCHECKED));
}

static void command(int id) {
    if (g_job) return;
    switch (id) {
    case CM_OPEN: { auto f = pickFiles(false, false, L"Open archive", true); if (!f.empty()) openFile(f[0]); break; }
    case CM_NEWFILES: createZip(pickFiles(false, true, L"Choose files for the new zip", false)); break;
    case CM_NEWFOLDER: createZip(pickFiles(true, false, L"Choose a folder for the new zip", false)); break;
    case CM_EXTRACTHERE: cmdExtractHere(); break;
    case CM_EXTRACTTO: cmdExtractTo(); break;
    case CM_TEST: cmdTest(); break;
    case CM_ADD: if (canModify()) addToZip(pickFiles(false, true, L"Add files to the zip", false)); break;
    case CM_ADDFOLDER: if (canModify()) addToZip(pickFiles(true, false, L"Add a folder to the zip", false)); break;
    case CM_DELETE: cmdDelete(); break;
    case CM_CLOSE: closeArchive(); break;
    case CM_EXIT: PostMessageW(g_main, WM_CLOSE, 0, 0); break;
    case CM_SELECTALL: ListView_SetItemState(g_list, -1, LVIS_SELECTED, LVIS_SELECTED); break;
    case CM_OPENITEM: openItem(ListView_GetNextItem(g_list, -1, LVNI_FOCUSED)); break;
    case CM_UP: goUp(); break;
    case CM_MORE: {
        RECT r{};
        for (auto& b : g_buttons) if (b.cmd == CM_MORE) r = b.rc;
        POINT pt{ r.right, r.bottom };
        ClientToScreen(g_main, &pt);
        updateMenu(g_menu);
        TrackPopupMenuEx(g_menu, TPM_RIGHTALIGN | TPM_TOPALIGN, pt.x, pt.y, g_main, nullptr);
        break;
    }
    case CM_LEVEL0: case CM_LEVEL1: case CM_LEVEL6: case CM_LEVEL9:
        g_level = id == CM_LEVEL0 ? 0 : id == CM_LEVEL1 ? 1 : id == CM_LEVEL6 ? 6 : 9;
        regSet(L"Level", (DWORD)g_level);
        break;
    case CM_OPENAFTER: g_openAfter = !g_openAfter; regSet(L"OpenAfter", g_openAfter); break;
    case CM_SHELLMENU: setShellMenu(!shellMenuOn()); break;
    case CM_ABOUT:
        message(L"Packa 1.0.0", L"A fast archive tool for Windows.\n\nZip is read and written by Packa itself, compressing on every "
                L"processor core. 7z, RAR, tar, gz, xz, bz2, zstd, cab and iso are read with Windows' built-in archive library.\n\n"
                L"Uses miniz (MIT licence).", TDCBF_OK_BUTTON, nullptr);
        break;
    }
    InvalidateRect(g_main, nullptr, FALSE);
}

// ---------------------------------------------------------------- list view

static LRESULT CALLBACK listSub(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NOTIFY && ((NMHDR*)l)->hwndFrom == ListView_GetHeader(h) && ((NMHDR*)l)->code == NM_CUSTOMDRAW) {
        auto* cd = (NMCUSTOMDRAW*)l;  // the header reports to the list, not to the main window
        if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) { SetTextColor(cd->hdc, T.text); return CDRF_DODEFAULT; }
    }
    if (m == WM_KEYDOWN) {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (w == VK_RETURN) { openItem(ListView_GetNextItem(h, -1, LVNI_FOCUSED)); return 0; }
        if (w == VK_BACK) { goUp(); return 0; }
        if (w == VK_DELETE) { command(CM_DELETE); return 0; }
        if (ctrl && w == 'A') { command(CM_SELECTALL); return 0; }
    }
    if (m == WM_GETDLGCODE && l && ((MSG*)l)->message == WM_KEYDOWN && ((MSG*)l)->wParam == VK_RETURN) return DLGC_WANTALLKEYS;
    return DefSubclassProc(h, m, w, l);
}

static LRESULT onNotify(NMHDR* n) {
    if (n->hwndFrom == g_list) {
        switch (n->code) {
        case LVN_GETDISPINFOW: {
            auto* d = (NMLVDISPINFOW*)n;
            if (!g_arc || d->item.iItem >= (int)g_view.size()) return 0;
            const Entry& e = g_arc->entries[g_view[d->item.iItem]];
            static std::wstring buf;
            int icon;
            std::wstring type;
            iconAndType(e, icon, type);
            if (d->item.mask & LVIF_IMAGE) d->item.iImage = icon;
            if (d->item.mask & LVIF_TEXT) {
                switch (d->item.iSubItem) {
                case 0: buf = fileName(e.path) + (e.encrypted ? L" \x2731" : L"") + (e.unsafe ? L"  (unsafe path: " + e.rawPath + L")" : L""); break;
                case 1: buf = e.dir ? L"" : formatSize(e.size); break;
                case 2: buf = e.dir || !g_arc->isZip ? L"" : formatSize(e.packed); break;
                case 3: buf = formatTime(e.mtime); break;
                case 4: buf = type; break;
                }
                wcsncpy_s(d->item.pszText, d->item.cchTextMax, buf.c_str(), _TRUNCATE);
            }
            return 0;
        }
        case NM_DBLCLK: openItem(((NMITEMACTIVATE*)n)->iItem); return 0;
        case NM_RCLICK: {
            HMENU c = CreatePopupMenu();
            bool any = ListView_GetSelectedCount(g_list) > 0;
            AppendMenuW(c, MF_STRING | (any ? 0 : MF_GRAYED), CM_OPENITEM, L"&Open");
            AppendMenuW(c, MF_STRING, CM_EXTRACTTO, any ? L"&Extract selected to\x2026" : L"&Extract all to\x2026");
            if (canModify()) AppendMenuW(c, MF_STRING | (any ? 0 : MF_GRAYED), CM_DELETE, L"&Delete from archive");
            AppendMenuW(c, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(c, MF_STRING, CM_SELECTALL, L"Select &all");
            POINT pt;
            GetCursorPos(&pt);
            TrackPopupMenuEx(c, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, g_main, nullptr);
            DestroyMenu(c);
            return 0;
        }
        case LVN_ITEMCHANGED: InvalidateRect(g_main, nullptr, FALSE); return 0;
        case LVN_BEGINDRAG: case LVN_BEGINRDRAG: dragOut(); return 0;
        case LVN_COLUMNCLICK: {
            int col = ((NMLISTVIEW*)n)->iSubItem;
            g_sortDesc = col == g_sortCol ? !g_sortDesc : false;
            g_sortCol = col;
            HWND hdr = ListView_GetHeader(g_list);
            for (int i = 0; i < 5; ++i) {
                HDITEMW it{ HDI_FORMAT };
                Header_GetItem(hdr, i, &it);
                it.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                if (i == col) it.fmt |= g_sortDesc ? HDF_SORTDOWN : HDF_SORTUP;
                Header_SetItem(hdr, i, &it);
            }
            std::vector<size_t> sel = selectedEntries();
            sortView();
            ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED);
            for (size_t i = 0; i < g_view.size(); ++i)
                if (std::find(sel.begin(), sel.end(), g_view[i]) != sel.end()) ListView_SetItemState(g_list, (int)i, LVIS_SELECTED, LVIS_SELECTED);
            InvalidateRect(g_list, nullptr, FALSE);
            return 0;
        }
        case NM_CUSTOMDRAW: return CDRF_DODEFAULT;
        }
    }
    return 0;
}

static void createList() {
    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_CLIPSIBLINGS | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS |
                             LVS_SHAREIMAGELISTS, 0, 0, 0, 0, g_main, (HMENU)10, g_inst, nullptr);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP);
    SHFILEINFOW fi{};
    HIMAGELIST sys = (HIMAGELIST)SHGetFileInfoW(L"x", FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi, SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    ListView_SetImageList(g_list, sys, LVSIL_SMALL);
    struct { const wchar_t* name; int w; int fmt; } cols[] = { { L"Name", 320, LVCFMT_LEFT }, { L"Size", 90, LVCFMT_RIGHT },
        { L"Packed", 90, LVCFMT_RIGHT }, { L"Modified", 140, LVCFMT_LEFT }, { L"Type", 150, LVCFMT_LEFT } };
    for (int i = 0; i < 5; ++i) {
        LVCOLUMNW c{ LVCF_TEXT | LVCF_WIDTH | LVCF_FMT };
        c.pszText = (LPWSTR)cols[i].name;
        c.cx = S(cols[i].w);
        c.fmt = cols[i].fmt;
        ListView_InsertColumn(g_list, i, &c);
    }
    HDITEMW it{ HDI_FORMAT };
    HWND hdr = ListView_GetHeader(g_list);
    Header_GetItem(hdr, 0, &it);
    it.fmt |= HDF_SORTUP;
    Header_SetItem(hdr, 0, &it);
    SetWindowSubclass(g_list, listSub, 1, 0);
    SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, FALSE);
}

static bool looksLikeArchive(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_DIRECTORY) return false;
    std::wstring e = extOf(path);
    for (auto x : { L".zip", L".7z", L".rar", L".tar", L".gz", L".tgz", L".bz2", L".tbz2", L".xz", L".txz", L".zst", L".tzst",
                    L".lz", L".lzma", L".cab", L".iso", L".cpio", L".jar", L".apk", L".xpi", L".epub", L".nupkg", L".whl", L".z" })
        if (e == x) return true;
    return false;
}

static void onDrop(HDROP d) {
    std::vector<std::wstring> files;
    UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; ++i) {
        UINT len = DragQueryFileW(d, i, nullptr, 0);
        std::wstring f(len, L'\0');
        DragQueryFileW(d, i, f.data(), len + 1);
        files.push_back(f);
    }
    DragFinish(d);
    if (files.empty() || g_job) return;
    if (files.size() == 1 && looksLikeArchive(files[0]) && !(canModify())) { openFile(files[0]); return; }
    if (files.size() == 1 && looksLikeArchive(files[0]) && canModify()) {
        TASKDIALOG_BUTTON b[] = { { 1001, L"Open it" }, { 1002, L"Add it to this zip" } };
        int r = message(L"Open \"" + fileName(files[0]) + L"\" or add it to the open zip?", L"", TDCBF_CANCEL_BUTTON, nullptr, b, 2);
        if (r == 1001) openFile(files[0]);
        else if (r == 1002) addToZip(files);
        return;
    }
    if (canModify()) addToZip(files);
    else createZip(files);
}

// ---------------------------------------------------------------- window procedure

static int hitTest(POINT pt) {
    for (size_t i = 0; i < g_buttons.size(); ++i) if (PtInRect(&g_buttons[i].rc, pt)) return (int)i;
    if (g_arc && PtInRect(&g_upRc, pt)) return 999;
    for (size_t i = 0; i < g_crumbs.size(); ++i) if (PtInRect(&g_crumbs[i].first, pt)) return 1000 + (int)i;
    return -1;
}

static void savePlacement() {
    if (g_offscreen) return;
    WINDOWPLACEMENT wp{ sizeof wp };
    GetWindowPlacement(g_main, &wp);
    RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, L"Placement", REG_BINARY, &wp, sizeof wp);
}

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_main = h;
        g_dpi = GetDpiForWindow(h);
        makeFonts();
        createList();
        applyTheme();
        DragAcceptFiles(h, TRUE);
        return 0;
    }
    case WM_SIZE: layout(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mdc = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mdc, bmp);
        paintMain(mdc, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mdc, 0, 0, SRCCOPY);
        SelectObject(mdc, old);
        DeleteObject(bmp);
        DeleteDC(mdc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt{ (short)LOWORD(l), (short)HIWORD(l) };
        int hot = hitTest(pt);
        if (hot != g_hot) {
            g_hot = hot;
            InvalidateRect(h, nullptr, FALSE);
            TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, h, 0 };
            TrackMouseEvent(&t);
        }
        return 0;
    }
    case WM_MOUSELEAVE: g_hot = -1; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: {
        POINT pt{ (short)LOWORD(l), (short)HIWORD(l) };
        int hit = hitTest(pt);
        if (hit >= 0 && hit < (int)g_buttons.size() && g_buttons[hit].enabled) command(g_buttons[hit].cmd);
        else if (hit == 999) goUp();
        else if (hit >= 1000 && hit - 1000 < (int)g_crumbs.size()) navigate(g_crumbs[hit - 1000].second);
        return 0;
    }
    case WM_XBUTTONUP: if (GET_XBUTTON_WPARAM(w) == XBUTTON1) goUp(); return TRUE;
    case WM_COMMAND: command(LOWORD(w)); return 0;
    case WM_INITMENUPOPUP: updateMenu(g_menu); return 0;
    case WM_NOTIFY: return onNotify((NMHDR*)l);
    case WM_DROPFILES: onDrop((HDROP)w); return 0;
    case WM_TIMER:
        if (w == TIMER_SHOWPROGRESS) { KillTimer(h, TIMER_SHOWPROGRESS); showProgressWindow(); }
        else if (w == TIMER_PROGRESS) updateProgress();
        return 0;
    case WM_JOBDONE: finishJob(); return 0;
    case WM_SETFOCUS: if (g_arc) SetFocus(g_list); return 0;
    case WM_SETTINGCHANGE:
        if (l && !wcscmp((const wchar_t*)l, L"ImmersiveColorSet")) applyTheme();
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(w);
        makeFonts();
        RECT* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = { S(520), S(320) }; return 0;
    case WM_CLOSE:
        if (g_job) { g_job->prog.cancel = true; return 0; }
        savePlacement();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_arc.reset();
        if (!g_tempRoot.empty()) deleteTree(g_tempRoot);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------- command line

static HANDLE g_out = INVALID_HANDLE_VALUE;
static bool g_console;
static void out(const std::wstring& s) {
    if (g_out == INVALID_HANDLE_VALUE || !g_out) return;
    DWORD w;
    if (g_console) WriteConsoleW(g_out, s.c_str(), (DWORD)s.size(), &w, nullptr);
    else { std::string u = toUtf8(s); WriteFile(g_out, u.data(), (DWORD)u.size(), &w, nullptr); }
}

static int cliRun(const std::wstring& title, std::function<std::wstring(Progress&)> work, Progress*& warnSrc, std::wstring& err) {
    // With a console: plain text progress. Without one (Explorer's "Extract here"): the progress window.
    std::wstring result;
    if (g_out != INVALID_HANDLE_VALUE && g_out) {
        fullSpeed(true);
        Progress p;
        std::thread t([&] { result = work(p); });
        DWORD last = 0;
        HANDLE th = (HANDLE)t.native_handle();
        while (WaitForSingleObject(th, 200) == WAIT_TIMEOUT) {
            if (GetTickCount() - last >= 1000 && p.total) {
                last = GetTickCount();
                wchar_t b[128];
                swprintf_s(b, L"%s: %d%% of %s\r", title.c_str(), (int)(p.done * 100 / std::max<uint64_t>(1, p.total)), formatSize(p.total).c_str());
                if (g_console) out(b);
            }
        }
        t.join();
        if (g_console) out(std::wstring(70, L' ') + L"\r");
        static Progress keep;
        { std::lock_guard l(p.m); std::lock_guard l2(keep.m); keep.warnings = p.warnings; }
        warnSrc = &keep;
        err = result;
        return 0;
    }
    applyTheme();
    makeFonts();
    runJob(title, work, [&](const std::wstring& e, Progress& p) {
        err = e;
        static Progress keep;
        { std::lock_guard l(p.m); std::lock_guard l2(keep.m); keep.warnings = p.warnings; }
        warnSrc = &keep;
    });
    // no main window: drive progress from a thread timer
    UINT_PTR timer = SetTimer(nullptr, 0, 100, nullptr);
    DWORD start = GetTickCount();
    MSG msg;
    while (g_job && GetMessageW(&msg, nullptr, 0, 0)) {
        if (msg.message == WM_JOBDONE && !msg.hwnd) { finishJob(); break; }
        if (msg.message == WM_TIMER && !msg.hwnd) {
            if (!g_progWnd && GetTickCount() - start > 350) showProgressWindow();
            updateProgress();
            continue;
        }
        if (g_progWnd && IsDialogMessageW(g_progWnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(nullptr, timer);
    return 0;
}

static int cli(int argc, wchar_t** argv) {
    std::wstring cmd = argv[1];
    std::vector<std::wstring> args;
    std::string pw;
    bool yes = false;
    int level = (int)regGet(L"Level", 6);
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a.rfind(L"-p", 0) == 0 && a.size() > 2) pw = toUtf8(a.substr(2));
        else if (a == L"-y") yes = true;
        else if (a.rfind(L"-mt", 0) == 0 && a.size() > 3) g_threads = _wtoi(a.c_str() + 3);
        else if (a.size() == 2 && a[0] == L'-' && a[1] >= L'0' && a[1] <= L'9') level = a[1] - L'0';
        else if (a == L"--offscreen" || a == L"--dark" || a == L"--light") {}
        else args.push_back(a);
    }
    bool gui = g_out == INVALID_HANDLE_VALUE || !g_out;
    auto fail = [&](const std::wstring& title, const std::wstring& e) {
        if (gui) showError(title, e);
        else out(L"Error: " + e + L"\n");
        return 1;
    };
    auto usage = [&] {
        std::wstring u = L"Packa 1.0.0\n\n"
            L"  packa [archive]                 open the window\n"
            L"  packa x <archive> [folder]      extract (default: current folder)\n"
            L"  packa xh <archive>              extract next to the archive (\"Extract here\")\n"
            L"  packa a <zip> <files...>        create a zip, or add to an existing one\n"
            L"  packa d <zip> <paths...>        delete entries from a zip\n"
            L"  packa l <archive>               list\n"
            L"  packa t <archive>               test\n\n"
            L"  -y  replace existing files   -p<password>   -0 store ... -1 fastest ... -9 maximum   -mt<n> threads\n";
        if (gui) message(L"Packa command line", u, TDCBF_OK_BUTTON, nullptr);
        else out(u);
        return 2;
    };
    if (args.empty()) return usage();
    Progress* warns = nullptr;
    std::wstring err;
    auto finish = [&](const std::wstring& title, const std::wstring& okText) {
        std::wstring w = warns ? warningsText(*warns) : L"";
        if (err == L"Cancelled") { if (!gui) out(L"Cancelled\n"); return 2; }
        if (!err.empty()) return fail(title, err + (w.empty() ? L"" : L"\n" + w));
        if (!w.empty()) { if (gui) message(L"Done, with warnings", w, TDCBF_OK_BUTTON, TD_WARNING_ICON); else out(L"Warnings:\n" + w + L"\n"); }
        if (!gui && !okText.empty()) out(okText + L"\n");
        return 0;
    };

    if (cmd == L"x" || cmd == L"xh" || cmd == L"t" || cmd == L"l") {
        Archive a;
        a.password = pw;
        if (!openArchive(args[0], a, err)) return fail(L"Packa couldn't open \"" + fileName(args[0]) + L"\"", err);
        if (cmd == L"l") {
            uint64_t total = 0;
            size_t files = 0;
            for (auto& e : a.entries) {
                if (e.implied) continue;
                wchar_t b[96];
                swprintf_s(b, L"%15llu %15llu  %-16s  ", (unsigned long long)e.size, (unsigned long long)e.packed, formatTime(e.mtime).c_str());
                out(std::wstring(b) + (e.unsafe ? e.rawPath + L"  [unsafe path]" : e.path) + (e.dir ? L"/" : L"") + (e.encrypted ? L"  *" : L"") + L"\n");
                if (!e.dir) { total += e.size; ++files; }
            }
            out(std::to_wstring(files) + L" files, " + formatSize(total) + L" (" + a.format + L")\n");
            return 0;
        }
        std::vector<size_t> all;
        for (size_t i = 0; i < a.entries.size(); ++i) all.push_back(i);
        if (anyEncrypted(a, all) && !checkPassword(a, all, a.password)) {
            if (!gui) return fail(L"", a.password.empty() ? L"The archive is encrypted: give the password with -p<password>" : L"Wrong password");
            if (!ensurePassword(a, all)) return 2;
        }
        std::wstring dest, strip;
        Overwrite ow = yes ? Overwrite::Replace : Overwrite::Skip;
        if (cmd == L"xh") { dest = smartExtractDest(a, strip); ow = yes ? Overwrite::Replace : Overwrite::Skip; }
        else if (cmd == L"x") {
            wchar_t cwd[MAX_PATH];
            GetCurrentDirectoryW(MAX_PATH, cwd);
            dest = args.size() > 1 ? args[1] : cwd;
        }
        Archive* ap = &a;
        cliRun((cmd == L"t" ? L"Testing " : L"Extracting ") + fileName(a.file),
               [ap, dest, strip, ow](Progress& p) { return extractArchive(*ap, {}, dest, strip, ow, p); }, warns, err);
        int r = finish(L"Some files couldn't be extracted", cmd == L"t" ? L"No errors found" : L"Extracted to " + dest);
        if (r == 0 && cmd == L"xh" && gui && regGet(L"OpenAfter", 1) && !g_offscreen) ShellExecuteW(nullptr, L"open", dest.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return r;
    }
    if (cmd == L"a" || cmd == L"d") {
        if (args.size() < 2) return usage();
        std::wstring zip = args[0];
        std::vector<std::wstring> rest(args.begin() + 1, args.end());
        auto a = std::make_unique<Archive>();
        bool existing = GetFileAttributesW(longPath(zip).c_str()) != INVALID_FILE_ATTRIBUTES;
        if (existing) {
            a->password = pw;
            if (!openArchive(zip, *a, err)) return fail(L"Packa couldn't open \"" + fileName(zip) + L"\"", err);
            if (!a->isZip || a->zipFallback) return fail(L"", L"Only zip archives can be changed.");
        } else if (cmd == L"d") {
            return fail(L"", L"The archive doesn't exist: " + zip);
        }
        Archive* ap = existing ? a.get() : nullptr;
        cliRun((cmd == L"a" ? L"Adding to " : L"Deleting from ") + fileName(zip), [ap, zip, rest, cmd, level, pw](Progress& p) {
            std::vector<NewItem> items;
            std::unordered_set<std::wstring> drop;
            if (cmd == L"a") {
                collectItems(rest, L"", zip, items, &p);
                for (auto& it : items) drop.insert(it.name);
            }
            std::vector<size_t> keep;
            if (ap) {
                std::vector<size_t> gone;
                if (cmd == L"d")
                    for (size_t i = 0; i < ap->entries.size(); ++i)
                        for (auto& r : rest) {
                            std::wstring q = r;
                            for (auto& c : q) if (c == L'\\') c = L'/';
                            while (!q.empty() && q.back() == L'/') q.pop_back();
                            if (ap->entries[i].path == q) gone.push_back(i);
                        }
                std::vector<char> mark(ap->entries.size());
                for (size_t i : expandSelection(*ap, gone)) mark[i] = 1;
                for (size_t i = 0; i < ap->entries.size(); ++i)
                    if (!mark[i] && !ap->entries[i].implied && !drop.count(ap->entries[i].path)) keep.push_back(i);
            }
            ZipOptions o;
            o.level = level;
            o.password = pw;
            return writeZip(zip, ap, keep, items, o, p);
        }, warns, err);
        return finish(L"Couldn't write the zip", L"Wrote " + zip);
    }
    return usage();
}

// ---------------------------------------------------------------- entry point

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_dpi = GetDpiForSystem();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    OleInitialize(nullptr);
    INITCOMMONCONTROLSEX icc{ sizeof icc, ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    g_level = (int)regGet(L"Level", 6);
    g_openAfter = regGet(L"OpenAfter", 1) != 0;

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--offscreen")) g_offscreen = true;
        if (!wcscmp(argv[i], L"--dark")) g_forceTheme = 2;
        if (!wcscmp(argv[i], L"--light")) g_forceTheme = 1;
    }

    WNDCLASSEXW pc{ sizeof pc };
    pc.lpfnWndProc = progProc;
    pc.hInstance = inst;
    pc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    pc.lpszClassName = L"PackaProgress";
    RegisterClassExW(&pc);

    static const std::unordered_set<std::wstring> cmds{ L"x", L"xh", L"a", L"d", L"l", L"t", L"/?", L"-h", L"--help" };
    if (argc > 1 && cmds.count(argv[1])) {
        HANDLE so = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode;
        if (so && so != INVALID_HANDLE_VALUE && GetFileType(so) != FILE_TYPE_UNKNOWN) {
            g_out = so;
            g_console = GetConsoleMode(so, &mode);
        } else if (wcscmp(argv[1], L"xh") && AttachConsole(ATTACH_PARENT_PROCESS)) {
            g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            g_console = true;
            out(L"\n");
        }
        applyTheme();
        makeFonts();
        int r = cli(argc, argv);
        LocalFree(argv);
        return r;
    }

    cleanStaleTemp();
    CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_taskbar));
    if (g_taskbar) g_taskbar->HrInit();

    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = L"Packa";
    RegisterClassExW(&wc);

    applyTheme();
    g_menu = buildMenu();
    HWND h = CreateWindowExW(g_offscreen ? WS_EX_TOOLWINDOW : 0, L"Packa", APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 900, 600,
                             nullptr, nullptr, inst, nullptr);
    WINDOWPLACEMENT wp{};
    DWORD n = sizeof wp;
    if (g_offscreen) {
        SetWindowPos(h, nullptr, -4000, 100, S(900), S(600), SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(h, SW_SHOWNOACTIVATE);
    } else if (!RegGetValueW(HKEY_CURRENT_USER, REGKEY, L"Placement", RRF_RT_REG_BINARY, nullptr, &wp, &n) && n == sizeof wp &&
               MonitorFromRect(&wp.rcNormalPosition, MONITOR_DEFAULTTONULL)) {
        wp.showCmd = wp.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : show;
        SetWindowPlacement(h, &wp);
    } else {
        RECT r;
        GetWindowRect(h, &r);
        SetWindowPos(h, nullptr, 0, 0, S(900), S(600), SWP_NOMOVE | SWP_NOZORDER);
        ShowWindow(h, show);
    }
    updateTitle();
    for (int i = 1; i < argc; ++i)
        if (argv[i][0] != L'-') { openFile(argv[i]); break; }
    LocalFree(argv);

    HACCEL acc;
    {
        ACCEL a[] = { { FVIRTKEY | FCONTROL, 'O', CM_OPEN }, { FVIRTKEY | FCONTROL, 'N', CM_NEWFILES },
                      { FVIRTKEY | FCONTROL | FSHIFT, 'N', CM_NEWFOLDER }, { FVIRTKEY | FCONTROL, 'E', CM_EXTRACTHERE },
                      { FVIRTKEY | FCONTROL | FSHIFT, 'E', CM_EXTRACTTO }, { FVIRTKEY | FCONTROL, 'T', CM_TEST },
                      { FVIRTKEY | FCONTROL, 'W', CM_CLOSE }, { FVIRTKEY | FCONTROL | FSHIFT, 'A', CM_ADD },
                      { FVIRTKEY | FALT, VK_UP, CM_UP }, { FVIRTKEY, VK_F10, CM_MORE }, { FVIRTKEY | FALT, 'F', CM_MORE } };
        acc = CreateAcceleratorTableW(a, ARRAYSIZE(a));
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (g_progWnd && IsDialogMessageW(g_progWnd, &msg)) continue;
        if (TranslateAcceleratorW(g_main, acc, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_taskbar) g_taskbar->Release();
    OleUninitialize();
    return (int)msg.wParam;
}
