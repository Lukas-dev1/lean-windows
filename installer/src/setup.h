// Lean Windows setup: shared declarations.
#pragma once
#include <windows.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#ifndef LW_VERSION
#define LW_VERSION L"dev"
#endif

#define LW_REPO L"Lukas-dev1/lean-windows"

struct AppInfo {
    const wchar_t* name;      // brand name, also the folder in the release zip: "Anteckna"
    const wchar_t* exe;       // "anteckna.exe"
    const wchar_t* replaces;  // "Notepad"
    const wchar_t* desc;      // one line for Settings -> Default apps
    const wchar_t* exts;      // file types for "Open with", space separated, may be empty
};
extern const AppInfo kApps[];
extern const int kAppCount;
const AppInfo* findApp(const wchar_t* name);

// "Replace Windows defaults" options
enum : unsigned {
    OPT_TASKMGR = 1,    // Ctrl+Shift+Esc / taskmgr.exe -> Aktivitet (IFEO, admin)
    OPT_NOTEPAD = 2,    // notepad.exe -> Anteckna (IFEO, admin)
    OPT_CALC = 4,       // calc.exe and the Calculator app -> Kalkylator (IFEO, admin)
    OPT_SNIP = 8,       // Snipping Tool app -> Klipp (IFEO, admin)
    OPT_PHOTOS = 16,    // Photos app -> Bildvy (IFEO, admin)
    OPT_MEDIA = 32,     // Media Player, Windows Media Player, Movies & TV -> Spela (IFEO, admin)
    OPT_PRTSCN = 64,    // Print Screen key -> Klipp (per user)
    OPT_HITTA = 128,    // start Hitta with Windows, Ctrl+Alt+Space (per user)
};
constexpr unsigned kAdminOpts = OPT_TASKMGR | OPT_NOTEPAD | OPT_CALC | OPT_SNIP | OPT_PHOTOS | OPT_MEDIA;
constexpr unsigned kDefaultOpts = kAdminOpts | OPT_PRTSCN;

// One program-name takeover: Windows starts `debugger "original.exe" args` instead of original.exe.
struct Takeover {
    unsigned opt;
    const wchar_t* image;  // IFEO key name, e.g. "taskmgr.exe"
    const wchar_t* app;    // our app's name
};
extern const Takeover kTakeovers[];
extern const int kTakeoverCount;
constexpr const wchar_t* kIfeoKey = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\";

struct Ctx {
    std::wstring root;       // install folder: %LOCALAPPDATA%\Programs\LeanWindows
    std::wstring startMenu;  // %APPDATA%\Microsoft\Windows\Start Menu\Programs
    std::wstring machineDir; // %ProgramFiles%\LeanWindows: the redirector the takeovers point at
    bool migrate = true;     // remove the old one-app-per-folder installs
    bool notify = true;      // tell Explorer about association changes
};
Ctx defaultCtx();
std::wstring appDir(const Ctx& c, const AppInfo& a);
std::wstring appExe(const Ctx& c, const AppInfo& a);

// ---------------------------------------------------------------- reg.cpp
// Every registry or shortcut change goes through a Journal, which first records the old state under
// <root>\Software\LeanWindows\Backup. Uninstall replays it backwards, so what was there before comes back
// exactly: values, value types, keys we created, and shortcut files we replaced.
class Journal {
public:
    explicit Journal(HKEY root);
    ~Journal();
    bool ok() const { return backup_ != nullptr; }
    HKEY root() const { return root_; }
    void ensureKey(const std::wstring& key);
    void setValue(const std::wstring& key, const wchar_t* name, DWORD type, const void* data, DWORD size);
    void setString(const std::wstring& key, const wchar_t* name, const std::wstring& s);
    void setDword(const std::wstring& key, const wchar_t* name, DWORD v);
    bool writeFile(const std::wstring& path, const std::function<bool()>& create);  // records old bytes first
private:
    void record(DWORD op, const std::wstring& key, const wchar_t* name, bool existed, DWORD type,
                const std::vector<BYTE>& data);
    HKEY root_;
    HKEY backup_ = nullptr;
    DWORD next_ = 0;
};
constexpr const wchar_t* kBackupKey = L"Software\\LeanWindows\\Backup";
bool journalExists(HKEY root);
bool replayJournal(HKEY root);  // undo everything recorded, newest first; deletes the journal

void registerApp(Journal& j, const Ctx& c, const AppInfo& a);
void registerUninstall(Journal& j, const Ctx& c, const std::wstring& version, DWORD sizeKB);
void applyUserOptions(Journal& j, const Ctx& c, unsigned opts);   // HKCU part: Print Screen, Hitta
void applyAdminOptions(Journal& j, const Ctx& c, unsigned opts);  // HKLM part: IFEO debuggers
void migrateOldInstalls(const Ctx& c);
bool createShortcut(const std::wstring& lnk, const std::wstring& target, const std::wstring& desc);
std::wstring regSnapshot(HKEY root, const std::wstring& key);  // for the self-test

// ---------------------------------------------------------------- net.cpp
using ProgressFn = std::function<void(uint64_t done, uint64_t total)>;
bool httpGet(const std::wstring& url, std::string& out, const ProgressFn& progress, std::wstring& err);
std::string sha256Hex(const void* data, size_t size);
// Finds the "lean-windows-<ver>-x64.zip" line in a SHA256SUMS.txt
bool parseSums(const std::string& sums, std::string& zipName, std::string& hash, std::wstring& version);
bool safeZipPath(const std::string& name);
// Extracts the folders of the chosen apps (top-level folder = app name) into root.
bool extractApps(const std::string& zip, const std::wstring& root, const std::vector<std::wstring>& apps,
                 const ProgressFn& progress, std::wstring& err);
std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);
