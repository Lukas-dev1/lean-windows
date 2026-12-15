// Registry and shortcut changes, all recorded so uninstall can put back exactly what was there.
#include "setup.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <algorithm>
#include <filesystem>

static std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}

Ctx defaultCtx() {
    Ctx c;
    c.root = knownFolder(FOLDERID_UserProgramFiles) + L"\\LeanWindows";  // %LOCALAPPDATA%\Programs
    c.startMenu = knownFolder(FOLDERID_Programs);
    c.machineDir = knownFolder(FOLDERID_ProgramFilesX64) + L"\\LeanWindows";
    return c;
}

// ---------------------------------------------------------------- journal

static bool keyExists(HKEY root, const std::wstring& k) {
    HKEY h;
    if (RegOpenKeyExW(root, k.c_str(), 0, KEY_READ, &h)) return false;
    RegCloseKey(h);
    return true;
}

static bool readValue(HKEY root, const std::wstring& key, const wchar_t* name, DWORD& type, std::vector<BYTE>& data) {
    DWORD size = 0;
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_ANY | RRF_NOEXPAND, &type, nullptr, &size)) return false;
    data.resize(size);
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_ANY | RRF_NOEXPAND, &type, size ? data.data() : nullptr, &size))
        return false;
    data.resize(size);
    return true;
}

static bool readFileBytes(const std::wstring& path, std::vector<BYTE>& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    bool ok = sz.QuadPart < (1 << 26) && (out.empty() || ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr)) &&
              got == out.size();
    CloseHandle(f);
    return ok;
}

static bool writeFileBytes(const std::wstring& path, const std::vector<BYTE>& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = data.empty() || (WriteFile(f, data.data(), (DWORD)data.size(), &put, nullptr) && put == data.size());
    CloseHandle(f);
    return ok;
}

enum : DWORD { OP_KEY = 1, OP_VALUE = 2, OP_FILE = 3 };

Journal::Journal(HKEY root) : root_(root) {
    if (RegCreateKeyExW(root, kBackupKey, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &backup_, nullptr)) {
        backup_ = nullptr;
        return;
    }
    DWORD n = 0;
    RegQueryInfoKeyW(backup_, nullptr, nullptr, nullptr, &n, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    next_ = n;
}
Journal::~Journal() {
    if (backup_) RegCloseKey(backup_);
}

void Journal::record(DWORD op, const std::wstring& key, const wchar_t* name, bool existed, DWORD type,
                     const std::vector<BYTE>& data) {
    if (!backup_) return;
    wchar_t id[16];
    swprintf_s(id, L"%08lu", next_++);
    HKEY e;
    if (RegCreateKeyExW(backup_, id, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &e, nullptr)) return;
    std::wstring nm = name ? name : L"";
    DWORD ex = existed;
    RegSetValueExW(e, L"Op", 0, REG_DWORD, (const BYTE*)&op, 4);
    RegSetValueExW(e, L"Key", 0, REG_SZ, (const BYTE*)key.c_str(), DWORD((key.size() + 1) * 2));
    RegSetValueExW(e, L"Name", 0, REG_SZ, (const BYTE*)nm.c_str(), DWORD((nm.size() + 1) * 2));
    RegSetValueExW(e, L"Existed", 0, REG_DWORD, (const BYTE*)&ex, 4);
    RegSetValueExW(e, L"Type", 0, REG_DWORD, (const BYTE*)&type, 4);
    RegSetValueExW(e, L"Data", 0, REG_BINARY, data.empty() ? nullptr : data.data(), (DWORD)data.size());
    RegCloseKey(e);
}

void Journal::ensureKey(const std::wstring& key) {
    for (size_t p = 0;;) {
        size_t e = key.find(L'\\', p);
        std::wstring part = key.substr(0, e);
        if (!keyExists(root_, part)) {
            record(OP_KEY, part, nullptr, false, 0, {});
            HKEY h;
            if (!RegCreateKeyExW(root_, part.c_str(), 0, nullptr, 0, KEY_READ, nullptr, &h, nullptr)) RegCloseKey(h);
        }
        if (e == std::wstring::npos) break;
        p = e + 1;
    }
}

void Journal::setValue(const std::wstring& key, const wchar_t* name, DWORD type, const void* data, DWORD size) {
    ensureKey(key);
    DWORD oldType = 0;
    std::vector<BYTE> old;
    bool existed = readValue(root_, key, name, oldType, old);
    record(OP_VALUE, key, name, existed, oldType, old);
    RegSetKeyValueW(root_, key.c_str(), name, type, data, size);
}

void Journal::setString(const std::wstring& key, const wchar_t* name, const std::wstring& s) {
    setValue(key, name, REG_SZ, s.c_str(), DWORD((s.size() + 1) * sizeof(wchar_t)));
}

void Journal::setDword(const std::wstring& key, const wchar_t* name, DWORD v) { setValue(key, name, REG_DWORD, &v, 4); }

bool Journal::writeFile(const std::wstring& path, const std::function<bool()>& create) {
    std::vector<BYTE> old;
    bool existed = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && readFileBytes(path, old);
    record(OP_FILE, path, nullptr, existed, 0, old);
    return create();
}

bool journalExists(HKEY root) { return keyExists(root, kBackupKey); }

static bool keyEmpty(HKEY root, const std::wstring& key) {
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &h)) return false;
    DWORD subs = 0, vals = 0;
    RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, &subs, nullptr, nullptr, &vals, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(h);
    return !subs && !vals;
}

bool replayJournal(HKEY root) {
    HKEY b;
    if (RegOpenKeyExW(root, kBackupKey, 0, KEY_READ, &b)) return true;
    std::vector<std::wstring> ids;
    wchar_t nm[64];
    for (DWORD i = 0;; i++) {
        DWORD len = 64;
        if (RegEnumKeyExW(b, i, nm, &len, nullptr, nullptr, nullptr, nullptr)) break;
        ids.push_back(nm);
    }
    std::sort(ids.rbegin(), ids.rend());  // newest first
    bool ok = true;
    for (auto& id : ids) {
        DWORD op = 0, existed = 0, type = 0, t;
        std::vector<BYTE> keyB, nameB, data;
        DWORD dw;
        std::vector<BYTE> tmp;
        if (readValue(b, id, L"Op", t, tmp) && tmp.size() == 4) memcpy(&op, tmp.data(), 4);
        if (readValue(b, id, L"Existed", t, tmp) && tmp.size() == 4) memcpy(&existed, tmp.data(), 4);
        if (readValue(b, id, L"Type", t, tmp) && tmp.size() == 4) memcpy(&type, tmp.data(), 4);
        readValue(b, id, L"Key", dw, keyB);
        readValue(b, id, L"Name", dw, nameB);
        readValue(b, id, L"Data", dw, data);
        std::wstring key = keyB.size() >= 2 ? std::wstring((const wchar_t*)keyB.data()) : L"";
        std::wstring name = nameB.size() >= 2 ? std::wstring((const wchar_t*)nameB.data()) : L"";
        if (key.empty()) continue;
        if (op == OP_KEY) {
            if (keyEmpty(root, key)) RegDeleteKeyW(root, key.c_str());
        } else if (op == OP_VALUE) {
            if (existed) {
                if (RegSetKeyValueW(root, key.c_str(), name.c_str(), type, data.empty() ? nullptr : data.data(),
                                    (DWORD)data.size()))
                    ok = false;
            } else {
                HKEY h;
                if (!RegOpenKeyExW(root, key.c_str(), 0, KEY_SET_VALUE, &h)) {
                    RegDeleteValueW(h, name.c_str());
                    RegCloseKey(h);
                }
            }
        } else if (op == OP_FILE) {
            if (existed) ok = writeFileBytes(key, data) && ok;
            else if (GetFileAttributesW(key.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(key.c_str())) ok = false;
        }
    }
    RegCloseKey(b);
    if (ok) {
        RegDeleteTreeW(root, kBackupKey);
        RegDeleteKeyW(root, kBackupKey);
        if (keyEmpty(root, L"Software\\LeanWindows")) RegDeleteKeyW(root, L"Software\\LeanWindows");
    }
    return ok;
}

// ---------------------------------------------------------------- what gets registered

static std::vector<std::wstring> splitExts(const wchar_t* s) {
    std::vector<std::wstring> v;
    std::wstring cur;
    for (; *s; s++) {
        if (*s == L' ') {
            if (!cur.empty()) v.push_back(cur), cur.clear();
        } else
            cur += *s;
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}

static const wchar_t* kClasses = L"Software\\Classes\\";
static const wchar_t* kExtractExts[] = {L".zip", L".7z",  L".rar", L".tar",  L".gz",  L".tgz", L".bz2", L".tbz2",
                                        L".xz",  L".txz", L".zst", L".tzst", L".cab", L".iso", L".lz"};

void registerApp(Journal& j, const Ctx& c, const AppInfo& a) {
    std::wstring exe = appExe(c, a), dir = appDir(c, a), name = a.name;
    std::wstring icon = exe + L",0";
    std::wstring open = L"\"" + exe + L"\" \"%1\"";
    auto exts = splitExts(a.exts);
    if (!exts.empty()) {
        std::wstring progId = L"LeanWindows." + name;
        std::wstring pk = kClasses + progId;
        j.setString(pk, L"", name + L" file");
        j.setString(pk + L"\\DefaultIcon", L"", icon);
        j.setString(pk + L"\\shell\\open\\command", L"", open);
        std::wstring appKey = std::wstring(kClasses) + L"Applications\\" + a.exe;
        j.setString(appKey, L"FriendlyAppName", name);
        j.setString(appKey + L"\\DefaultIcon", L"", icon);
        j.setString(appKey + L"\\shell\\open\\command", L"", open);
        std::wstring cap = L"Software\\LeanWindows\\Capabilities\\" + name;
        j.setString(cap, L"ApplicationName", name);
        j.setString(cap, L"ApplicationDescription", a.desc);
        j.setString(cap, L"ApplicationIcon", icon);
        for (auto& e : exts) {
            j.setValue(kClasses + e + L"\\OpenWithProgids", progId.c_str(), REG_NONE, nullptr, 0);
            j.setString(appKey + L"\\SupportedTypes", e.c_str(), L"");
            j.setString(cap + L"\\FileAssociations", e.c_str(), progId);
        }
        if (name == L"Klipp") {
            // Lets Settings offer Klipp for the ms-screenclip: link that Snipping Tool answers.
            std::wstring up = std::wstring(kClasses) + L"LeanWindows.Klipp.ScreenClip";
            j.setString(up, L"", L"URL:Screen clip (Klipp)");
            j.setString(up, L"URL Protocol", L"");
            j.setString(up + L"\\DefaultIcon", L"", icon);
            j.setString(up + L"\\shell\\open\\command", L"", L"\"" + exe + L"\" /rect");
            j.setString(cap + L"\\URLAssociations", L"ms-screenclip", L"LeanWindows.Klipp.ScreenClip");
        }
        j.setString(L"Software\\RegisteredApplications", a.name, cap);
    }
    if (name == L"Packa") {
        for (auto e : kExtractExts) {
            std::wstring k = std::wstring(kClasses) + L"SystemFileAssociations\\" + e + L"\\shell\\Packa.ExtractHere";
            j.setString(k, L"MUIVerb", L"Extract here (Packa)");
            j.setString(k, L"Icon", icon);
            j.setString(k + L"\\command", L"", L"\"" + exe + L"\" xh \"%1\"");
        }
    }
    std::wstring ap = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\") + a.exe;
    j.setString(ap, L"", exe);
    j.setString(ap, L"Path", dir);
    std::wstring lnk = c.startMenu + L"\\" + name + L".lnk";
    j.writeFile(lnk, [&] { return createShortcut(lnk, exe, a.desc); });
}

void registerUninstall(Journal& j, const Ctx& c, const std::wstring& version, DWORD sizeKB) {
    std::wstring setup = c.root + L"\\lean-windows-setup.exe";
    std::wstring k = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LeanWindows";
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t date[16];
    swprintf_s(date, L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
    j.setString(k, L"DisplayName", L"Lean Windows");
    j.setString(k, L"DisplayVersion", version);
    j.setString(k, L"Publisher", L"Lean Windows");
    j.setString(k, L"DisplayIcon", setup + L",0");
    j.setString(k, L"InstallLocation", c.root);
    j.setString(k, L"InstallDate", date);
    j.setString(k, L"URLInfoAbout", L"https://github.com/" LW_REPO);
    j.setString(k, L"UninstallString", L"\"" + setup + L"\" /uninstall");
    j.setString(k, L"QuietUninstallString", L"\"" + setup + L"\" /uninstall /S");
    j.setString(k, L"ModifyPath", L"\"" + setup + L"\"");
    j.setDword(k, L"EstimatedSize", sizeKB);
    j.setDword(k, L"NoRepair", 1);
    j.setString(L"Software\\LeanWindows", L"InstallRoot", c.root);
    j.setString(L"Software\\LeanWindows", L"Version", version);
}

void applyUserOptions(Journal& j, const Ctx& c, unsigned opts) {
    const wchar_t* run = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    // The redirector checks these bits, so a takeover only applies to people who chose it.
    j.setDword(L"Software\\LeanWindows", L"Takeovers", opts);
    if (opts & OPT_PRTSCN) {
        j.setDword(L"Control Panel\\Keyboard", L"PrintScreenKeyForSnippingEnabled", 0);
        j.setDword(L"Software\\Klipp", L"Hotkey", 1);  // 1 = Print Screen
        j.setDword(L"Software\\Klipp", L"Tray", 1);
        j.setString(run, L"Klipp", L"\"" + appExe(c, *findApp(L"Klipp")) + L"\" /background");
    }
    if (opts & OPT_HITTA) {
        j.setDword(L"Software\\Hitta", L"Hotkey", 1);  // Ctrl+Alt+Space
        j.setString(run, L"Hitta", L"\"" + appExe(c, *findApp(L"Hitta")) + L"\" --background");
    }
}

void applyAdminOptions(Journal& j, const Ctx& c, unsigned opts) {
    std::wstring target = c.machineDir + L"\\lw-redirect.exe";
    std::wstring src = c.root + L"\\lw-redirect.exe";
    if (GetFileAttributesW(c.machineDir.c_str()) == INVALID_FILE_ATTRIBUTES) CreateDirectoryW(c.machineDir.c_str(), nullptr);
    j.writeFile(target, [&] { return CopyFileW(src.c_str(), target.c_str(), FALSE) != FALSE; });
    std::wstring cmd = L"\"" + target + L"\"";
    for (int i = 0; i < kTakeoverCount; i++) {
        if (!(opts & kTakeovers[i].opt)) continue;
        std::wstring key = std::wstring(kIfeoKey) + kTakeovers[i].image;
        // Windows 11 keeps per-path filter subkeys for notepad.exe (UseFilter); a matching filter's values
        // replace the main key's, so the debugger goes into each of those as well.
        std::vector<std::wstring> filters;
        HKEY h;
        if (!RegOpenKeyExW(j.root(), key.c_str(), 0, KEY_READ, &h)) {
            wchar_t nm[256];
            for (DWORD n = 0;; n++) {
                DWORD len = 256;
                if (RegEnumKeyExW(h, n, nm, &len, nullptr, nullptr, nullptr, nullptr)) break;
                DWORD t, sz = 0;
                if (!RegGetValueW(h, nm, L"FilterFullPath", RRF_RT_REG_SZ, &t, nullptr, &sz)) filters.push_back(nm);
            }
            RegCloseKey(h);
        }
        j.setString(key, L"Debugger", cmd);
        for (auto& f : filters) j.setString(key + L"\\" + f, L"Debugger", cmd);
    }
}

void migrateOldInstalls(const Ctx& c) {
    std::wstring programs = knownFolder(FOLDERID_UserProgramFiles);
    for (int i = 0; i < kAppCount; i++) {
        std::wstring dir = programs + L"\\" + kApps[i].name;
        if (GetFileAttributesW((dir + L"\\" + kApps[i].exe).c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        DeleteFileW((c.startMenu + L"\\" + kApps[i].name + L".lnk").c_str());
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);  // a running copy keeps its folder; harmless
    }
}

bool createShortcut(const std::wstring& lnk, const std::wstring& target, const std::wstring& desc) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return false;
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(target.substr(0, target.rfind(L'\\')).c_str());
    sl->SetDescription(desc.c_str());
    sl->SetIconLocation(target.c_str(), 0);
    IPersistFile* pf = nullptr;
    bool ok = SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
    if (pf) pf->Release();
    sl->Release();
    return ok;
}

// ---------------------------------------------------------------- snapshot (self-test)

static void snap(HKEY root, const std::wstring& key, std::vector<std::wstring>& out) {
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &h)) return;
    out.push_back(L"[" + key + L"]");
    std::vector<wchar_t> nm(16384);
    std::vector<BYTE> data(1 << 16);
    for (DWORD i = 0;; i++) {
        DWORD nl = (DWORD)nm.size(), dl = (DWORD)data.size(), t;
        if (RegEnumValueW(h, i, nm.data(), &nl, nullptr, &t, data.data(), &dl)) break;
        std::wstring line = key + L"|" + std::wstring(nm.data(), nl) + L"|" + std::to_wstring(t) + L"|";
        for (DWORD b = 0; b < dl; b++) {
            wchar_t hx[4];
            swprintf_s(hx, L"%02x", data[b]);
            line += hx;
        }
        out.push_back(line);
    }
    std::vector<std::wstring> subs;
    for (DWORD i = 0;; i++) {
        DWORD nl = (DWORD)nm.size();
        if (RegEnumKeyExW(h, i, nm.data(), &nl, nullptr, nullptr, nullptr, nullptr)) break;
        subs.emplace_back(nm.data(), nl);
    }
    RegCloseKey(h);
    for (auto& s : subs) snap(root, key.empty() ? s : key + L"\\" + s, out);
}

std::wstring regSnapshot(HKEY root, const std::wstring& key) {
    std::vector<std::wstring> lines;
    snap(root, key, lines);
    std::sort(lines.begin(), lines.end());
    std::wstring s;
    for (auto& l : lines) s += l + L"\n";
    return s;
}
