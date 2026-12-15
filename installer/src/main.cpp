// lean-windows-setup.exe: downloads the Lean Windows apps, registers them with Windows and, if asked,
// redirects the built-in programs to them. Nothing of Windows is removed or disabled.
//
//   lean-windows-setup                      window
//   lean-windows-setup /S [/noreplace]      silent install of everything (with the default takeovers)
//   lean-windows-setup /uninstall [/S]      remove everything and restore what was there before
//   lean-windows-setup /source file.zip     install from a local release zip instead of downloading
//   lean-windows-setup /download-only dir   download, verify and unpack every app into dir (testing)
//   lean-windows-setup /elevated apply|restore opts "root"   the administrator half (started by setup)
#include "setup.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <filesystem>
#include <thread>
#include "resource.h"

static const wchar_t* kTitle = L"Lean Windows setup";

// ---------------------------------------------------------------- options shown in the window

struct OptRow { unsigned opt; const wchar_t* app; const wchar_t* label; };
static const OptRow kOptRows[] = {
    {OPT_TASKMGR, L"Aktivitet", L"Task Manager and Ctrl+Shift+Esc open Aktivitet"},
    {OPT_NOTEPAD, L"Anteckna", L"Notepad opens Anteckna"},
    {OPT_CALC, L"Kalkylator", L"Calculator opens Kalkylator"},
    {OPT_SNIP, L"Klipp", L"Snipping Tool opens Klipp"},
    {OPT_PHOTOS, L"Bildvy", L"Photos opens Bildvy"},
    {OPT_MEDIA, L"Spela", L"Media Player, Windows Media Player and Movies && TV open Spela"},
    {OPT_PRTSCN, L"Klipp", L"The Print Screen key opens Klipp"},
    {OPT_HITTA, L"Hitta", L"Start Hitta with Windows, show it with Ctrl+Alt+Space"},
};
constexpr int kOptCount = int(sizeof kOptRows / sizeof kOptRows[0]);

static unsigned appsNeeded(unsigned opts, const std::vector<std::wstring>& apps) {
    unsigned ok = 0;
    for (auto& r : kOptRows)
        for (auto& a : apps)
            if ((opts & r.opt) && !_wcsicmp(a.c_str(), r.app)) ok |= r.opt;
    return ok;
}

// ---------------------------------------------------------------- helpers

static std::wstring selfPath() {
    wchar_t p[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, p, MAX_PATH * 2);
    return p;
}

static bool readFile(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    bool ok = out.empty() || (ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size());
    CloseHandle(f);
    return ok;
}

static bool installed() {
    wchar_t buf[MAX_PATH];
    DWORD sz = sizeof buf;
    return !RegGetValueW(HKEY_CURRENT_USER, L"Software\\LeanWindows", L"InstallRoot", RRF_RT_REG_SZ, nullptr, buf, &sz);
}

// Runs the administrator half in a second copy of setup. Returns false if the prompt was declined.
static bool runElevated(const std::wstring& params, bool& declined) {
    declined = false;
    std::wstring self = selfPath();
    SHELLEXECUTEINFOW se{sizeof se};
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    se.lpVerb = L"runas";
    se.lpFile = self.c_str();
    se.lpParameters = params.c_str();
    se.nShow = SW_HIDE;
    if (!ShellExecuteExW(&se)) {
        declined = GetLastError() == ERROR_CANCELLED;
        return false;
    }
    WaitForSingleObject(se.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(se.hProcess, &code);
    CloseHandle(se.hProcess);
    return code == 0;
}

// Closes the Lean Windows apps that run from the install folder (tray apps such as Klipp), so files can go.
static void stopAppsIn(const std::wstring& root) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof pe};
    std::wstring prefix = root + L"\\";
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId()) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
        if (!p) continue;
        wchar_t path[MAX_PATH * 2];
        DWORD n = MAX_PATH * 2;
        if (QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsnicmp(path, prefix.c_str(), prefix.size()))
            TerminateProcess(p, 0);
        CloseHandle(p);
    }
    CloseHandle(snap);
}

static DWORD folderSizeKB(const std::wstring& dir) {
    uint64_t total = 0;
    std::error_code ec;
    for (auto& e : std::filesystem::recursive_directory_iterator(dir, ec))
        if (e.is_regular_file(ec)) total += e.file_size(ec);
    return DWORD(total / 1024);
}

static void startDetached(const std::wstring& exe, const wchar_t* args) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
}

// ---------------------------------------------------------------- the work

struct Job {
    Ctx ctx = defaultCtx();
    std::vector<std::wstring> apps;
    unsigned opts = kDefaultOpts;
    std::wstring source;  // local zip instead of downloading
    std::function<void(int)> progress = [](int) {};
    std::function<void(const std::wstring&)> status = [](const std::wstring&) {};
    std::wstring error, warning;
};

static bool fetchRelease(Job& j, std::string& zip, std::wstring& version) {
    if (!j.source.empty()) {
        version = LW_VERSION;
        if (!readFile(j.source, zip)) return j.error = L"Could not read " + j.source, false;
        return true;
    }
    std::wstring base = L"https://github.com/" LW_REPO L"/releases/latest/download/";
    std::string sums, name, hash;
    j.status(L"Looking up the latest release...");
    if (!httpGet(base + L"SHA256SUMS.txt", sums, nullptr, j.error)) return false;
    if (!parseSums(sums, name, hash, version)) return j.error = L"The release has no lean-windows zip", false;
    j.status(L"Downloading Lean Windows " + version + L"...");
    if (!httpGet(base + widen(name), zip, [&](uint64_t d, uint64_t t) { if (t) j.progress(int(5 + 55 * d / t)); },
                 j.error))
        return false;
    if (sha256Hex(zip.data(), zip.size()) != hash)
        return j.error = L"The download does not match its published checksum, so nothing was installed.", false;
    return true;
}

static bool doInstall(Job& j) {
    std::string zip;
    std::wstring version;
    j.progress(2);
    if (!fetchRelease(j, zip, version)) return false;

    j.status(L"Unpacking...");
    std::error_code ec;
    std::filesystem::create_directories(j.ctx.root, ec);
    if (!extractApps(zip, j.ctx.root, j.apps, [&](uint64_t d, uint64_t t) { j.progress(int(60 + 20 * d / t)); },
                     j.error))
        return false;
    std::wstring self = selfPath(), setupCopy = j.ctx.root + L"\\lean-windows-setup.exe";
    if (_wcsicmp(self.c_str(), setupCopy.c_str())) CopyFileW(self.c_str(), setupCopy.c_str(), FALSE);
    if (j.ctx.migrate) migrateOldInstalls(j.ctx);

    // The administrator half: one prompt, only if a takeover is chosen or an old one has to be undone.
    unsigned opts = appsNeeded(j.opts, j.apps);
    unsigned adminOpts = opts & kAdminOpts, applied = 0;
    if (adminOpts || journalExists(HKEY_LOCAL_MACHINE)) {
        j.status(L"Waiting for the administrator prompt...");
        bool declined;
        std::wstring params = std::wstring(adminOpts ? L"/elevated apply " : L"/elevated restore ") +
                              std::to_wstring(adminOpts) + L" \"" + j.ctx.root + L"\"";
        if (runElevated(params, declined)) applied = adminOpts;
        else if (adminOpts)
            j.warning = declined ? L"The administrator prompt was declined, so Task Manager, Notepad and the other "
                                   L"built-in programs still open as before."
                                 : L"The program takeovers could not be set up.";
    }

    j.status(L"Registering the apps with Windows...");
    j.progress(85);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    replayJournal(HKEY_CURRENT_USER);  // repair/update: start from what was there before Lean Windows
    {
        Journal jr(HKEY_CURRENT_USER);
        if (!jr.ok()) return j.error = L"Could not write to the registry", false;
        for (auto& name : j.apps)
            if (auto a = findApp(name.c_str())) registerApp(jr, j.ctx, *a);
        applyUserOptions(jr, j.ctx, (opts & ~kAdminOpts) | applied);
        registerUninstall(jr, j.ctx, version, folderSizeKB(j.ctx.root));
    }
    CoUninitialize();
    if (j.ctx.notify) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (opts & OPT_PRTSCN) startDetached(appExe(j.ctx, *findApp(L"Klipp")), L"/background");
    if (opts & OPT_HITTA) startDetached(appExe(j.ctx, *findApp(L"Hitta")), L"--background");
    j.progress(100);
    return true;
}

static bool doUninstall(Job& j) {
    j.status(L"Removing...");
    if (journalExists(HKEY_LOCAL_MACHINE)) {
        j.status(L"Waiting for the administrator prompt to restore Task Manager, Notepad and the others...");
        bool declined;
        if (!runElevated(L"/elevated restore 0 \"" + j.ctx.root + L"\"", declined))
            j.warning = L"The program takeovers were left in place because the administrator prompt was declined. "
                        L"They fall back to the original Windows programs now that the apps are gone; run setup "
                        L"again and choose Uninstall to remove them completely.";
    }
    j.progress(30);
    stopAppsIn(j.ctx.root);
    replayJournal(HKEY_CURRENT_USER);
    j.progress(60);
    std::error_code ec;
    std::wstring self = selfPath();
    for (auto& e : std::filesystem::directory_iterator(j.ctx.root, ec))
        if (_wcsicmp(e.path().c_str(), self.c_str())) std::filesystem::remove_all(e.path(), ec);
    RemoveDirectoryW(j.ctx.root.c_str());
    if (j.ctx.notify) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    j.progress(100);
    return true;
}

static int elevatedMain(int argc, wchar_t** argv) {
    // /elevated apply|restore <opts> "<root>"
    if (argc < 5) return 2;
    Ctx c = defaultCtx();
    c.root = argv[4];
    bool apply = !wcscmp(argv[2], L"apply");
    unsigned opts = (unsigned)_wtoi(argv[3]) & kAdminOpts;
    if (!replayJournal(HKEY_LOCAL_MACHINE)) return 3;
    if (!apply || !opts) {
        RemoveDirectoryW(c.machineDir.c_str());
        return 0;
    }
    Journal j(HKEY_LOCAL_MACHINE);
    if (!j.ok()) return 4;
    applyAdminOptions(j, c, opts);
    return GetFileAttributesW((c.machineDir + L"\\lw-redirect.exe").c_str()) == INVALID_FILE_ATTRIBUTES ? 5 : 0;
}

// ---------------------------------------------------------------- window

enum { ID_APP = 100, ID_OPT = 200, ID_PROGRESS = 300, ID_STATUS, ID_NOTE, ID_INTRO, ID_TITLE, ID_GAPPS, ID_GOPTS,
       ID_INSTALL = 400, ID_UNINSTALL, ID_DEFAULTS, ID_CLOSE };
enum { WM_PROGRESS = WM_APP + 1, WM_STATUS, WM_DONE };

static HWND g_wnd;
static HFONT g_font, g_bold;
static UINT g_dpi = 96;
static bool g_busy;
static HBRUSH g_white = CreateSolidBrush(RGB(255, 255, 255));
static Job* g_job;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static HWND item(int id) { return GetDlgItem(g_wnd, id); }

static void makeFonts() {
    if (g_font) DeleteObject(g_font), DeleteObject(g_bold);
    NONCLIENTMETRICSW m{sizeof m};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, g_dpi);
    g_font = CreateFontIndirectW(&m.lfMessageFont);
    m.lfMessageFont.lfWeight = FW_SEMIBOLD;
    m.lfMessageFont.lfHeight = -S(22);
    g_bold = CreateFontIndirectW(&m.lfMessageFont);
}

static void layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    int w = rc.right, x = S(24), y = S(18), inner = w - 2 * x;
    auto place = [](int id, int x0, int y0, int cx, int cy) { SetWindowPos(item(id), nullptr, x0, y0, cx, cy, SWP_NOZORDER); };
    place(ID_TITLE, x, y, inner, S(34)), y += S(38);
    place(ID_INTRO, x, y, inner, S(52)), y += S(58);
    int rows = (kAppCount + 1) / 2;
    place(ID_GAPPS, x, y, inner, S(28 + rows * 24)), y += S(24);
    for (int i = 0; i < kAppCount; i++)
        place(ID_APP + i, x + S(14) + (i % 2) * (inner / 2), y + (i / 2) * S(24), inner / 2 - S(20), S(22));
    y += rows * S(24) + S(14);
    place(ID_GOPTS, x, y, inner, S(30 + kOptCount * 24)), y += S(24);
    for (int i = 0; i < kOptCount; i++) place(ID_OPT + i, x + S(14), y + i * S(24), inner - S(28), S(22));
    y += kOptCount * S(24) + S(16);
    place(ID_NOTE, x, y, inner, S(52)), y += S(58);
    place(ID_PROGRESS, x, y, inner, S(8)), y += S(16);
    place(ID_STATUS, x, y, inner, S(36)), y += S(44);
    int bw = S(118), bh = S(30), bx = w - x - bw;
    place(ID_CLOSE, bx, y, bw, bh), bx -= bw + S(8);
    place(ID_INSTALL, bx, y, bw, bh), bx -= bw + S(8);
    place(ID_UNINSTALL, bx, y, bw, bh);
    place(ID_DEFAULTS, x, y, S(150), bh);
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        SendMessageW(c, WM_SETFONT, (WPARAM)(GetDlgCtrlID(c) == ID_TITLE ? g_bold : g_font), TRUE);
}

static int clientHeight() {
    int rows = (kAppCount + 1) / 2;
    return S(18 + 38 + 58 + 24 + rows * 24 + 14 + 24 + kOptCount * 24 + 16 + 58 + 16 + 44 + 30 + 20);
}

static void refreshButtons() {
    bool inst = installed();
    SetWindowTextW(item(ID_INSTALL), inst ? L"Update / repair" : L"Install");
    EnableWindow(item(ID_INSTALL), !g_busy);
    EnableWindow(item(ID_UNINSTALL), !g_busy && inst);
    EnableWindow(item(ID_DEFAULTS), !g_busy && inst);
    EnableWindow(item(ID_CLOSE), !g_busy);
    for (int i = 0; i < kAppCount; i++) EnableWindow(item(ID_APP + i), !g_busy);
    for (int i = 0; i < kOptCount; i++) {
        bool appOn = false;
        for (int k = 0; k < kAppCount; k++)
            if (!_wcsicmp(kApps[k].name, kOptRows[i].app)) appOn = IsDlgButtonChecked(g_wnd, ID_APP + k) == BST_CHECKED;
        EnableWindow(item(ID_OPT + i), !g_busy && appOn);
    }
}

static void startJob(bool uninstall) {
    if (uninstall && MessageBoxW(g_wnd,
                                 L"Remove all Lean Windows apps and undo every change setup made?\n\n"
                                 L"Task Manager, Notepad, Print Screen and your file types go back to exactly how "
                                 L"they were before.",
                                 kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    auto* j = new Job;
    j->ctx = g_job ? g_job->ctx : defaultCtx();
    j->source = g_job ? g_job->source : L"";
    j->opts = 0;
    for (int i = 0; i < kAppCount; i++)
        if (IsDlgButtonChecked(g_wnd, ID_APP + i) == BST_CHECKED) j->apps.push_back(kApps[i].name);
    for (int i = 0; i < kOptCount; i++)
        if (IsDlgButtonChecked(g_wnd, ID_OPT + i) == BST_CHECKED) j->opts |= kOptRows[i].opt;
    if (!uninstall && j->apps.empty()) return delete j, void();
    HWND w = g_wnd;
    j->progress = [w](int p) { PostMessageW(w, WM_PROGRESS, p, 0); };
    j->status = [w](const std::wstring& s) { PostMessageW(w, WM_STATUS, 0, (LPARAM) new std::wstring(s)); };
    g_busy = true;
    refreshButtons();
    std::thread([j, uninstall, w] {
        bool ok = uninstall ? doUninstall(*j) : doInstall(*j);
        PostMessageW(w, WM_DONE, (ok ? 1 : 0) | (uninstall ? 2 : 0), (LPARAM)j);
    }).detach();
}

static void defaultsMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Open Settings \x2192 Default apps");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    for (int i = 0; i < kAppCount; i++)
        if (*kApps[i].exts) AppendMenuW(m, MF_STRING, 10 + i, (std::wstring(kApps[i].name) + L"  (" + kApps[i].replaces + L")").c_str());
    RECT r;
    GetWindowRect(item(ID_DEFAULTS), &r);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (!cmd) return;
    std::wstring uri = L"ms-settings:defaultapps";
    if (cmd >= 10) uri += std::wstring(L"?registeredAppUser=") + kApps[cmd - 10].name;
    ShellExecuteW(g_wnd, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_wnd = h;
        g_dpi = GetDpiForWindow(h);
        makeFonts();
        HINSTANCE hi = GetModuleHandleW(nullptr);
        auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
            return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, h, (HMENU)(INT_PTR)id, hi, nullptr);
        };
        mk(L"STATIC", L"Lean Windows", 0, ID_TITLE);
        mk(L"STATIC",
           L"Small, fast replacements for the apps that come with Windows. Nothing of Windows is removed or "
           L"disabled: the originals stay installed and work exactly as before when a box is unchecked or Lean "
           L"Windows is uninstalled.",
           0, ID_INTRO);
        mk(L"BUTTON", L"Apps", BS_GROUPBOX, ID_GAPPS);
        for (int i = 0; i < kAppCount; i++) {
            std::wstring t = std::wstring(kApps[i].name) + L"  \x2014  instead of " + kApps[i].replaces;
            mk(L"BUTTON", t.c_str(), BS_AUTOCHECKBOX | WS_TABSTOP, ID_APP + i);
            CheckDlgButton(h, ID_APP + i, BST_CHECKED);
        }
        mk(L"BUTTON", L"Replace Windows defaults  \x2014  redirected at launch, undone by unchecking or uninstalling", BS_GROUPBOX, ID_GOPTS);
        for (int i = 0; i < kOptCount; i++) {
            std::wstring t = kOptRows[i].label;
            if (kOptRows[i].opt & kAdminOpts) t += L"   (admin)";
            mk(L"BUTTON", t.c_str(), BS_AUTOCHECKBOX | WS_TABSTOP, ID_OPT + i);
            if (kDefaultOpts & kOptRows[i].opt) CheckDlgButton(h, ID_OPT + i, BST_CHECKED);
        }
        mk(L"STATIC",
           L"Every app is added to Explorer's \"Open with\" menu and to Settings \x2192 Default apps. Windows only lets "
           L"you choose default apps yourself, so after installing click \"Choose defaults\". \"(admin)\" items share one "
           L"administrator prompt.",
           0, ID_NOTE);
        mk(PROGRESS_CLASSW, L"", 0, ID_PROGRESS);
        mk(L"STATIC", installed() ? L"Lean Windows is installed." : L"Ready.", SS_NOPREFIX, ID_STATUS);
        mk(L"BUTTON", L"Choose defaults\x2026", WS_TABSTOP, ID_DEFAULTS);
        mk(L"BUTTON", L"Uninstall", WS_TABSTOP, ID_UNINSTALL);
        mk(L"BUTTON", L"Install", WS_TABSTOP | BS_DEFPUSHBUTTON, ID_INSTALL);
        mk(L"BUTTON", L"Close", WS_TABSTOP, ID_CLOSE);
        layout();
        refreshButtons();
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        makeFonts();
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
        layout();
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN:
        SetBkColor((HDC)wp, RGB(255, 255, 255));
        SetTextColor((HDC)wp, GetDlgCtrlID((HWND)lp) == ID_INTRO || GetDlgCtrlID((HWND)lp) == ID_NOTE ? RGB(80, 80, 80) : RGB(20, 20, 20));
        return (LRESULT)g_white;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_INSTALL: startJob(false); break;
        case ID_UNINSTALL: startJob(true); break;
        case ID_DEFAULTS: defaultsMenu(); break;
        case ID_CLOSE: if (!g_busy) DestroyWindow(h); break;
        default:
            if (LOWORD(wp) >= ID_APP && LOWORD(wp) < ID_APP + kAppCount) refreshButtons();
        }
        return 0;
    case WM_PROGRESS: SendMessageW(item(ID_PROGRESS), PBM_SETPOS, wp, 0); return 0;
    case WM_STATUS: {
        auto* s = (std::wstring*)lp;
        SetWindowTextW(item(ID_STATUS), s->c_str());
        delete s;
        return 0;
    }
    case WM_DONE: {
        Job* j = (Job*)lp;
        bool ok = wp & 1, un = (wp & 2) != 0;
        std::wstring s = !ok ? j->error
                       : un ? L"Lean Windows is removed and every change is undone."
                            : L"Installed. Search for the apps in Start, or click \"Choose defaults\" so your files open in them.";
        if (!j->warning.empty()) s += L"\n" + j->warning;
        SetWindowTextW(item(ID_STATUS), s.c_str());
        delete j;
        g_busy = false;
        refreshButtons();
        if (!ok) SendMessageW(item(ID_PROGRESS), PBM_SETPOS, 0, 0);
        return 0;
    }
    case WM_CLOSE:
        if (!g_busy) DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// If setup runs from the folder it is about to delete, continue from a copy in %TEMP%.
static bool relaunchFromTemp(const Ctx& c, const std::wstring& args) {
    std::wstring self = selfPath();
    if (_wcsnicmp(self.c_str(), (c.root + L"\\").c_str(), c.root.size() + 1)) return false;
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring copy = std::wstring(tmp) + L"lean-windows-uninstall.exe";
    if (!CopyFileW(self.c_str(), copy.c_str(), FALSE)) return false;
    startDetached(copy, (args + L" /fromtemp").c_str());
    return true;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 2 && !wcscmp(argv[1], L"/elevated")) return elevatedMain(argc, argv);

    Job job;
    bool silent = false, uninstall = false, fromTemp = false, offscreen = false;
    std::wstring downloadOnly, rawArgs;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a != L"/fromtemp") rawArgs += L"\"" + a + L"\" ";
        if (a == L"/S" || a == L"/s") silent = true;
        else if (a == L"/uninstall") uninstall = true;
        else if (a == L"/noreplace") job.opts = 0;
        else if (a == L"/fromtemp") fromTemp = true;
        else if (a == L"/offscreen") offscreen = true;  // screenshots and tests: never in front of anyone
        else if (a == L"/source" && i + 1 < argc) job.source = argv[++i];
        else if (a == L"/root" && i + 1 < argc) job.ctx.root = argv[++i], job.ctx.migrate = false;
        else if (a == L"/download-only" && i + 1 < argc) downloadOnly = argv[++i];
    }
    for (int i = 0; i < kAppCount; i++) job.apps.push_back(kApps[i].name);

    if (!downloadOnly.empty()) {  // fetch + verify + unpack, nothing registered
        std::string zip;
        std::wstring version;
        job.ctx.root = downloadOnly;
        if (!fetchRelease(job, zip, version) || !extractApps(zip, downloadOnly, job.apps, nullptr, job.error)) return 1;
        return 0;
    }
    if (uninstall && !fromTemp && relaunchFromTemp(job.ctx, rawArgs)) return 0;
    if (uninstall && fromTemp) {  // the copy in %TEMP% removes itself a moment after it exits
        static std::wstring s_del = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /q \"" + selfPath() + L"\"";
        std::atexit([] {
            STARTUPINFOW si{sizeof si};
            si.dwFlags = STARTF_USESHOWWINDOW, si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi;
            if (CreateProcessW(nullptr, s_del.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
                CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
        });
    }
    if (silent) {
        bool ok = uninstall ? doUninstall(job) : doInstall(job);
        return ok ? 0 : 1;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    g_job = &job;
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hi;
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = g_white;
    wc.lpszClassName = L"LeanWindowsSetup";
    RegisterClassExW(&wc);
    UINT dpi = GetDpiForSystem();
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    g_dpi = dpi;
    RECT r{0, 0, S(640), clientHeight()};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    HWND h = CreateWindowExW(offscreen ? WS_EX_TOOLWINDOW : 0, wc.lpszClassName, kTitle, style,
                             offscreen ? -6000 : CW_USEDEFAULT, offscreen ? -6000 : CW_USEDEFAULT, r.right - r.left,
                             r.bottom - r.top, nullptr, nullptr, hi, nullptr);
    if (uninstall) PostMessageW(h, WM_COMMAND, ID_UNINSTALL, 0);
    ShowWindow(h, offscreen ? SW_SHOWNOACTIVATE : show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (IsDialogMessageW(h, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
