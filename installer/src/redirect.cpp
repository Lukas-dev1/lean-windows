// lw-redirect.exe: what Windows starts instead of a taken-over program.
//
// Setup registers this file as the Image File Execution Options "Debugger" of, for example, taskmgr.exe, so
// Windows runs `lw-redirect.exe "C:\Windows\system32\taskmgr.exe" /4`. If the current user installed the
// matching Lean Windows app and chose that takeover, the app starts. Otherwise (another account on the same
// PC, the app was removed, the box was unchecked) the original program starts exactly as asked: it is
// launched as our debuggee, which Windows does without consulting the takeover, and released at once.
#include "setup.h"
#include <shellapi.h>

static const wchar_t* skipArg(const wchar_t* s) {
    while (*s == L' ' || *s == L'\t') s++;
    if (*s == L'"') {
        s++;
        while (*s && *s != L'"') s++;
        if (*s) s++;
    }
    while (*s && *s != L' ' && *s != L'\t') s++;
    while (*s == L' ' || *s == L'\t') s++;
    return s;
}

static std::wstring regString(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    DWORD sz = sizeof buf;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\LeanWindows", name, RRF_RT_REG_SZ, nullptr, buf, &sz)) return {};
    return buf;
}

static DWORD regDword(const wchar_t* name) {
    DWORD v = 0, sz = 4;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\LeanWindows", name, RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v;
}

static bool launch(const wchar_t* app, std::wstring cmd, DWORD flags, PROCESS_INFORMATION& pi) {
    STARTUPINFOW si{sizeof si};
    GetStartupInfoW(&si);  // keep the show state the caller asked for
    si.lpReserved = nullptr, si.lpDesktop = nullptr, si.lpTitle = nullptr;
    si.cbReserved2 = 0, si.lpReserved2 = nullptr;
    return CreateProcessW(app, cmd.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi) != FALSE;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    const wchar_t* original = skipArg(GetCommandLineW());  // "<program> <its arguments>"
    const wchar_t* args = skipArg(original);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) return 1;
    std::wstring image = argv[1];
    std::wstring base = image.substr(image.find_last_of(L"\\/") + 1);  // npos + 1 == 0
    if (base.find(L'.') == std::wstring::npos) base += L".exe";       // Win+R "notepad"

    const Takeover* t = nullptr;
    for (int i = 0; i < kTakeoverCount; i++)
        if (!_wcsicmp(kTakeovers[i].image, base.c_str())) t = &kTakeovers[i];
    std::wstring root = regString(L"InstallRoot");
    if (t && !root.empty() && (regDword(L"Takeovers") & t->opt)) {
        const AppInfo* a = findApp(t->app);
        std::wstring exe = root + L"\\" + a->name + L"\\" + a->exe;
        if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::wstring cmd = L"\"" + exe + L"\"";
            if (t->opt == OPT_NOTEPAD) {
                if (*args) cmd += std::wstring(L" ") + args;  // Notepad's own switches (/p) and unquoted paths
            } else {
                // Players and viewers get the files only: packaged apps and wmplayer add switches of their own.
                for (int i = 2; i < argc; i++)
                    if (argv[i][0] != L'/' && argv[i][0] != L'-') cmd += std::wstring(L" \"") + argv[i] + L"\"";
            }
            PROCESS_INFORMATION pi;
            if (launch(exe.c_str(), cmd, 0, pi)) {
                CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
                return 0;
            }
        }
    }

    // Not for this user: start the original. As its debugger we bypass the takeover, then let it go.
    PROCESS_INFORMATION pi;
    if (launch(nullptr, original, DEBUG_ONLY_THIS_PROCESS, pi)) {
        DebugSetProcessKillOnExit(FALSE);
        DebugActiveProcessStop(pi.dwProcessId);
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
        return 0;
    }
    if (GetLastError() == ERROR_ELEVATION_REQUIRED) {  // Task Manager asks for admin rights: ask, then do the same
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring params = std::wstring(L"\"") + argv[1] + L"\" " + args;
        SHELLEXECUTEINFOW se{sizeof se};
        se.lpVerb = L"runas", se.lpFile = self, se.lpParameters = params.c_str(), se.nShow = SW_SHOWNORMAL;
        return ShellExecuteExW(&se) ? 0 : 1;
    }
    return 1;
}
