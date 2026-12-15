// Self-test for the setup: checksums, the release list, zip safety and unpacking, and a full
// install + uninstall into two scratch keys that stand in for HKCU and HKLM (every registry function takes its
// root as a parameter, so the real machine is never touched). The registry must come back byte for byte.
#include "setup.h"
#include <objbase.h>
#include <cstdio>
#include <filesystem>
#include "miniz.h"

static int g_fail = 0, g_count = 0;
#define CHECK(c) do { g_count++; if (!(c)) { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::wstring regStr(HKEY root, const std::wstring& key, const wchar_t* name) {
    wchar_t buf[1024];
    DWORD sz = sizeof buf;
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &sz)) return L"<none>";
    return buf;
}
static DWORD regDw(HKEY root, const std::wstring& key, const wchar_t* name) {
    DWORD v = 0xFFFFFFFF, sz = 4;
    RegGetValueW(root, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v;
}
static bool hasValue(HKEY root, const std::wstring& key, const wchar_t* name) {
    return !RegGetValueW(root, key.c_str(), name, RRF_RT_ANY, nullptr, nullptr, nullptr);
}
static void put(const std::wstring& path, const char* text) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    fputs(text, f);
    fclose(f);
}
static std::string slurp(const std::wstring& path) {
    std::string s;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return "<missing>";
    char b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f);
    return s;
}

static void testBasics() {
    CHECK(sha256Hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256Hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    std::string name, hash;
    std::wstring ver;
    std::string sums =
        "1111111111111111111111111111111111111111111111111111111111111111  lean-windows-setup.exe\r\n"
        "ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef0123456789 *lean-windows-1.2.3-x64.zip\r\n";
    CHECK(parseSums(sums, name, hash, ver));
    CHECK(name == "lean-windows-1.2.3-x64.zip");
    CHECK(hash == "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789");
    CHECK(ver == L"1.2.3");
    CHECK(!parseSums("nothing here\n", name, hash, ver));
    CHECK(safeZipPath("Anteckna/anteckna.exe"));
    CHECK(safeZipPath("lw-redirect.exe"));
    CHECK(!safeZipPath("../evil.exe"));
    CHECK(!safeZipPath("Anteckna/../../evil.exe"));
    CHECK(!safeZipPath("/abs.exe"));
    CHECK(!safeZipPath("\\abs.exe"));
    CHECK(!safeZipPath("C:/x.exe"));
    CHECK(!safeZipPath("a/b.txt:stream"));
    CHECK(!safeZipPath(""));
    CHECK(widen(narrow(L"Åsa \x2192 ok")) == L"Åsa \x2192 ok");
}

static std::string makeZip(const std::vector<std::pair<std::string, std::string>>& files) {
    mz_zip_archive za{};
    mz_zip_writer_init_heap(&za, 0, 0);
    for (auto& f : files) mz_zip_writer_add_mem(&za, f.first.c_str(), f.second.data(), f.second.size(), (mz_uint)MZ_DEFAULT_COMPRESSION);
    void* buf = nullptr;
    size_t size = 0;
    mz_zip_writer_finalize_heap_archive(&za, &buf, &size);
    std::string s((const char*)buf, size);
    mz_zip_writer_end(&za);
    return s;
}

static void testExtract(const std::wstring& tmp) {
    std::wstring root = tmp + L"\\extract";
    std::string zip = makeZip({{"Anteckna/anteckna.exe", "A"}, {"Klipp/klipp.exe", "K"}, {"lw-redirect.exe", "R"},
                               {"Dokvy/pdfium.dll", "P"}, {"Dokvy/dokvy.exe", "D"}});
    std::wstring err;
    CHECK(extractApps(zip, root, {L"Anteckna", L"Dokvy"}, nullptr, err));
    CHECK(slurp(root + L"\\Anteckna\\anteckna.exe") == "A");
    CHECK(slurp(root + L"\\Dokvy\\pdfium.dll") == "P");
    CHECK(slurp(root + L"\\lw-redirect.exe") == "R");
    CHECK(GetFileAttributesW((root + L"\\Klipp").c_str()) == INVALID_FILE_ATTRIBUTES);
    // replacing a file that is open (as a running exe would be) still works
    HANDLE open = CreateFileW((root + L"\\Anteckna\\anteckna.exe").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    std::string zip2 = makeZip({{"Anteckna/anteckna.exe", "A2"}});
    CHECK(extractApps(zip2, root, {L"Anteckna"}, nullptr, err));
    CloseHandle(open);
    CHECK(slurp(root + L"\\Anteckna\\anteckna.exe") == "A2");
    std::string bad = makeZip({{"Anteckna/../../escaped.txt", "X"}});
    CHECK(!extractApps(bad, root, {L"Anteckna"}, nullptr, err));
    CHECK(GetFileAttributesW((tmp + L"\\escaped.txt").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(!extractApps("not a zip", root, {L"Anteckna"}, nullptr, err));
}

// Seeds what a real Windows 11 machine has, so restoring is tested against existing values.
static void seed(HKEY cu, HKEY lm) {
    RegSetKeyValueW(cu, L"Control Panel\\Keyboard", L"PrintScreenKeyForSnippingEnabled", REG_DWORD, "\x01\0\0\0", 4);
    RegSetKeyValueW(cu, L"Software\\Classes\\.txt", nullptr, REG_SZ, L"txtfile", 16);
    RegSetKeyValueW(cu, L"Software\\Classes\\.txt\\OpenWithProgids", L"txtfile", REG_NONE, nullptr, 0);
    RegSetKeyValueW(cu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Other", REG_SZ, L"x.exe", 12);
    RegSetKeyValueW(cu, L"Software\\Klipp", L"Tray", REG_DWORD, "\0\0\0\0", 4);
    RegSetKeyValueW(cu, L"Software\\RegisteredApplications", L"Someone", REG_SZ, L"Software\\X", 22);
    std::wstring np = std::wstring(kIfeoKey) + L"notepad.exe";
    RegSetKeyValueW(lm, np.c_str(), L"UseFilter", REG_DWORD, "\x01\0\0\0", 4);
    RegSetKeyValueW(lm, (np + L"\\0").c_str(), L"FilterFullPath", REG_SZ, L"C:\\Windows\\System32\\notepad.exe", 66);
    RegSetKeyValueW(lm, (np + L"\\0").c_str(), L"AppExecutionAliasRedirect", REG_DWORD, "\x01\0\0\0", 4);
    RegSetKeyValueW(lm, (np + L"\\1").c_str(), L"FilterFullPath", REG_SZ, L"C:\\Windows\\notepad.exe", 46);
    RegSetKeyValueW(lm, (std::wstring(kIfeoKey) + L"other.exe").c_str(), L"GlobalFlag", REG_DWORD, "\x02\0\0\0", 4);
}

static HKEY CU, LM;  // the stand-ins

static void install(const Ctx& c, unsigned opts) {
    replayJournal(CU);
    replayJournal(LM);
    {
        Journal lm(LM);
        CHECK(lm.ok());
        applyAdminOptions(lm, c, opts & kAdminOpts);
    }
    Journal cu(CU);
    CHECK(cu.ok());
    for (int i = 0; i < kAppCount; i++) registerApp(cu, c, kApps[i]);
    applyUserOptions(cu, c, opts);
    registerUninstall(cu, c, L"9.9.9", 1234);
}

static void testRegistry(const std::wstring& tmp) {
    std::wstring base = L"Software\\LeanWindowsSelfTest\\" + std::to_wstring(GetCurrentProcessId());
    HKEY cu, lm;
    CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, (base + L"\\cu").c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &cu, nullptr));
    CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, (base + L"\\lm").c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &lm, nullptr));
    seed(cu, lm);
    CU = cu, LM = lm;

    Ctx c;
    c.root = tmp + L"\\Programs\\LeanWindows";
    c.startMenu = tmp + L"\\StartMenu";
    c.machineDir = tmp + L"\\ProgramFiles\\LeanWindows";
    c.migrate = false, c.notify = false;
    std::filesystem::create_directories(c.root);
    std::filesystem::create_directories(c.startMenu);
    std::filesystem::create_directories(c.machineDir);
    put(c.root + L"\\lw-redirect.exe", "redirector");
    put(c.startMenu + L"\\Anteckna.lnk", "an older shortcut");  // must come back unchanged
    std::wstring cuBefore = regSnapshot(CU, L""), lmBefore = regSnapshot(LM, L"");

    for (int round = 0; round < 2; round++) {  // the second round is a repair over an existing install
        install(c, kDefaultOpts | OPT_HITTA);
        std::wstring redirect = L"\"" + c.machineDir + L"\\lw-redirect.exe\"";
        std::wstring np = std::wstring(kIfeoKey) + L"notepad.exe";
        CHECK(regStr(LM, std::wstring(kIfeoKey) + L"taskmgr.exe", L"Debugger") == redirect);
        CHECK(regStr(LM, np, L"Debugger") == redirect);
        CHECK(regStr(LM, np + L"\\0", L"Debugger") == redirect);
        CHECK(regStr(LM, np + L"\\1", L"Debugger") == redirect);
        CHECK(regDw(LM, np + L"\\0", L"AppExecutionAliasRedirect") == 1);  // left alone
        for (auto img : {L"calc.exe", L"CalculatorApp.exe", L"SnippingTool.exe", L"Photos.exe",
                         L"Microsoft.Media.Player.exe", L"wmplayer.exe", L"Video.UI.exe"})
            CHECK(regStr(LM, std::wstring(kIfeoKey) + img, L"Debugger") == redirect);
        CHECK(!hasValue(LM, std::wstring(kIfeoKey) + L"msedge.exe", L"Debugger"));
        CHECK(!hasValue(LM, std::wstring(kIfeoKey) + L"WINWORD.EXE", L"Debugger"));
        CHECK(slurp(c.machineDir + L"\\lw-redirect.exe") == "redirector");

        std::wstring anteckna = c.root + L"\\Anteckna\\anteckna.exe";
        CHECK(hasValue(CU, L"Software\\Classes\\.txt\\OpenWithProgids", L"LeanWindows.Anteckna"));
        CHECK(hasValue(CU, L"Software\\Classes\\.txt\\OpenWithProgids", L"txtfile"));
        CHECK(regStr(CU, L"Software\\Classes\\.txt", nullptr) == L"txtfile");  // default not hijacked
        CHECK(regStr(CU, L"Software\\Classes\\LeanWindows.Anteckna\\shell\\open\\command", nullptr) ==
              L"\"" + anteckna + L"\" \"%1\"");
        CHECK(regStr(CU, L"Software\\LeanWindows\\Capabilities\\Dokvy\\FileAssociations", L".pdf") ==
              L"LeanWindows.Dokvy");
        CHECK(regStr(CU, L"Software\\LeanWindows\\Capabilities\\Spela\\FileAssociations", L".flac") ==
              L"LeanWindows.Spela");
        CHECK(regStr(CU, L"Software\\LeanWindows\\Capabilities\\Klipp\\URLAssociations", L"ms-screenclip") ==
              L"LeanWindows.Klipp.ScreenClip");
        CHECK(regStr(CU, L"Software\\RegisteredApplications", L"Bildvy") ==
              L"Software\\LeanWindows\\Capabilities\\Bildvy");
        CHECK(regStr(CU, L"Software\\RegisteredApplications", L"Someone") == L"Software\\X");
        CHECK(!hasValue(CU, L"Software\\RegisteredApplications", L"Aktivitet"));  // no file types
        CHECK(regStr(CU, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\anteckna.exe", nullptr) == anteckna);
        CHECK(regStr(CU, L"Software\\Classes\\SystemFileAssociations\\.7z\\shell\\Packa.ExtractHere\\command",
                     nullptr) == L"\"" + c.root + L"\\Packa\\packa.exe\" xh \"%1\"");
        CHECK(regDw(CU, L"Control Panel\\Keyboard", L"PrintScreenKeyForSnippingEnabled") == 0);
        CHECK(regDw(CU, L"Software\\Klipp", L"Hotkey") == 1);
        CHECK(regDw(CU, L"Software\\Klipp", L"Tray") == 1);
        CHECK(regStr(CU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Klipp") ==
              L"\"" + c.root + L"\\Klipp\\klipp.exe\" /background");
        CHECK(regStr(CU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Hitta") ==
              L"\"" + c.root + L"\\Hitta\\hitta.exe\" --background");
        CHECK(regDw(CU, L"Software\\LeanWindows", L"Takeovers") == (kDefaultOpts | OPT_HITTA));
        CHECK(regStr(CU, L"Software\\LeanWindows", L"InstallRoot") == c.root);
        CHECK(regStr(CU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LeanWindows",
                     L"UninstallString") == L"\"" + c.root + L"\\lean-windows-setup.exe\" /uninstall");
        CHECK(slurp(c.startMenu + L"\\Anteckna.lnk").substr(0, 4) == std::string("L\0\0\0", 4));  // a real shortcut
        CHECK(GetFileAttributesW((c.startMenu + L"\\Kalkylark.lnk").c_str()) != INVALID_FILE_ATTRIBUTES);
    }

    // Something else changes a value we also wrote: uninstall still puts back the original.
    RegSetKeyValueW(CU, L"Software\\Klipp", L"Hotkey", REG_DWORD, "\x02\0\0\0", 4);

    CHECK(replayJournal(LM));
    CHECK(replayJournal(CU));
    CHECK(!journalExists(CU) && !journalExists(LM));
    std::wstring cuAfter = regSnapshot(CU, L""), lmAfter = regSnapshot(LM, L"");
    // Klipp's Hotkey did not exist before; the later change to it is ours to undo too
    CHECK(cuAfter == cuBefore);
    CHECK(lmAfter == lmBefore);
    if (cuAfter != cuBefore) {
        FILE* f = _wfopen((tmp + L"\\cu-diff.txt").c_str(), L"w, ccs=UTF-8");
        fwprintf(f, L"BEFORE\n%ls\nAFTER\n%ls\n", cuBefore.c_str(), cuAfter.c_str());
        fclose(f);
    }
    CHECK(slurp(c.startMenu + L"\\Anteckna.lnk") == "an older shortcut");
    CHECK(GetFileAttributesW((c.startMenu + L"\\Kalkylark.lnk").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((c.machineDir + L"\\lw-redirect.exe").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(replayJournal(CU));  // nothing to undo twice

    RegCloseKey(cu), RegCloseKey(lm);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\LeanWindowsSelfTest");
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\LeanWindowsSelfTest");
}

int main() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t t[MAX_PATH];
    GetTempPathW(MAX_PATH, t);
    std::wstring tmp = std::wstring(t) + L"lean-windows-selftest-" + std::to_wstring(GetCurrentProcessId());
    std::filesystem::create_directories(tmp);
    testBasics();
    testExtract(tmp);
    testRegistry(tmp);
    std::error_code ec;
    if (!g_fail) std::filesystem::remove_all(tmp, ec);
    else printf("scratch kept in %ls\n", tmp.c_str());
    CoUninitialize();
    printf(g_fail ? "%d of %d checks failed\n" : "all %d checks passed\n", g_fail ? g_fail : g_count, g_count);
    return g_fail ? 1 : 0;
}
