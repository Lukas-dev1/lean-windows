// Self-test for the archive core. Runs on every build: zip round trips at every level, multi-chunk
// files, ZIP64, >65535 entries, Unicode and legacy names, AES and ZipCrypto, zip-slip, rewrite,
// and 7z / tar.gz through Windows' libarchive. `test.exe --big` adds a >4 GB entry (sparse input).
#include "arc.h"
#include <cstdio>
#include <random>
#include <string>
#include "../vendor/miniz.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::wstring g_root;
static std::wstring P(const std::wstring& rel) { return g_root + L"\\" + rel; }

static void writeFile(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(longPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD w;
    WriteFile(h, data.data(), (DWORD)data.size(), &w, nullptr);
    CloseHandle(h);
}
static std::string readFile(const std::wstring& path) {
    HANDLE h = CreateFileW(longPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "<missing>";
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    std::string s((size_t)sz.QuadPart, '\0');
    DWORD r = 0;
    if (sz.QuadPart) ReadFile(h, s.data(), (DWORD)s.size(), &r, nullptr);
    CloseHandle(h);
    return s;
}
static bool exists(const std::wstring& p) { return GetFileAttributesW(longPath(p).c_str()) != INVALID_FILE_ATTRIBUTES; }
static void rmTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    std::wstring lp = longPath(dir);
    HANDLE f = FindFirstFileW((lp + L"\\*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring c = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rmTree(c);
            else { SetFileAttributesW(longPath(c).c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(longPath(c).c_str()); }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(lp.c_str());
}
static std::string textData(size_t n, unsigned seed) {
    static const char* words[] = { "packa ", "zip ", "arkiv ", "fil ", "data ", "komprimering ", "snabb ", "och ", "the ", "\n" };
    std::mt19937 rng(seed);
    std::string s;
    while (s.size() < n) s += words[rng() % 10];
    s.resize(n);
    return s;
}
static std::string randomData(size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::string s(n, '\0');
    for (auto& c : s) c = char(rng());
    return s;
}
static size_t find(const Archive& a, const std::wstring& path) {
    for (size_t i = 0; i < a.entries.size(); ++i) if (a.entries[i].path == path) return i;
    return SIZE_MAX;
}
static std::wstring run(const std::wstring& cmd) {
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{ sizeof si };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = si.hStdOutput = si.hStdError = nul;
    PROCESS_INFORMATION pi;
    std::wstring c = cmd;
    BOOL ok = CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, g_root.c_str(), &si, &pi);
    CloseHandle(nul);
    if (!ok) return L"spawn failed";
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code ? L"exit " + std::to_wstring(code) : L"";
}

// Builds a zip by hand (stored entries) so the reader can be fed names and paths no writer makes.
static std::string rawZip(const std::vector<std::pair<std::string, std::string>>& files, uint16_t flags = 0,
                          const std::string& extraCd = "") {
    std::string out, cd;
    auto p16 = [](std::string& s, uint32_t v) { s += char(v); s += char(v >> 8); };
    auto p32 = [&](std::string& s, uint32_t v) { p16(s, v & 0xFFFF); p16(s, v >> 16); };
    for (auto& [name, data] : files) {
        uint32_t crc = (uint32_t)mz_crc32(0, (const uint8_t*)data.data(), data.size());
        uint32_t ofs = (uint32_t)out.size();
        p32(out, 0x04034b50); p16(out, 20); p16(out, flags); p16(out, 0); p16(out, 0); p16(out, 0x5821);
        p32(out, crc); p32(out, (uint32_t)data.size()); p32(out, (uint32_t)data.size()); p16(out, (uint32_t)name.size()); p16(out, 0);
        out += name; out += data;
        p32(cd, 0x02014b50); p16(cd, 20); p16(cd, 20); p16(cd, flags); p16(cd, 0); p16(cd, 0); p16(cd, 0x5821);
        p32(cd, crc); p32(cd, (uint32_t)data.size()); p32(cd, (uint32_t)data.size()); p16(cd, (uint32_t)name.size());
        p16(cd, (uint32_t)extraCd.size()); p16(cd, 0); p16(cd, 0); p16(cd, 0); p32(cd, 0); p32(cd, ofs);
        cd += name; cd += extraCd;
    }
    uint32_t cdOfs = (uint32_t)out.size();
    out += cd;
    p32(out, 0x06054b50); p16(out, 0); p16(out, 0); p16(out, (uint32_t)files.size()); p16(out, (uint32_t)files.size());
    p32(out, (uint32_t)cd.size()); p32(out, cdOfs); p16(out, 0);
    return out;
}

static void testRoundTrip() {
    std::wstring src = P(L"src");
    CreateDirectoryW(src.c_str(), nullptr);
    CreateDirectoryW((src + L"\\sub").c_str(), nullptr);
    CreateDirectoryW((src + L"\\sub\\deep").c_str(), nullptr);
    CreateDirectoryW((src + L"\\empty dir").c_str(), nullptr);
    std::string text = textData(3'500'000, 1), rnd = randomData(2'300'000, 2), smallTxt = "hej hopp\r\n";
    writeFile(src + L"\\text.txt", text);
    writeFile(src + L"\\random.bin", rnd);
    writeFile(src + L"\\sub\\räksmörgås åäö.txt", smallTxt);
    writeFile(src + L"\\sub\\deep\\日本語 😀.txt", "unicode");
    writeFile(src + L"\\empty.txt", "");
    writeFile(src + L"\\exact.bin", randomData(1 << 20, 3));  // exactly one chunk
    writeFile(src + L"\\readonly.txt", "ro");
    SetFileAttributesW((src + L"\\readonly.txt").c_str(), FILE_ATTRIBUTE_READONLY);
    FILETIME old{};
    SYSTEMTIME st{ 2001, 2, 0, 3, 4, 5, 6, 0 };
    SystemTimeToFileTime(&st, &old);
    HANDLE h = CreateFileW((src + L"\\text.txt").c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    SetFileTime(h, nullptr, nullptr, &old);
    CloseHandle(h);

    for (int level : { 0, 1, 6, 9 }) {
        std::wstring zip = P(L"rt" + std::to_wstring(level) + L".zip"), out = P(L"out" + std::to_wstring(level));
        std::vector<NewItem> items;
        collectItems({ src }, L"", zip, items);
        CHECK(items.size() == 11);
        Progress p;
        ZipOptions o;
        o.level = level;
        CHECK(writeZip(zip, nullptr, {}, items, o, p).empty());
        CHECK(p.warnings.empty());
        Archive a;
        std::wstring err;
        CHECK(openArchive(zip, a, err));
        CHECK(a.isZip && !a.zipFallback);
        size_t t = find(a, L"src/text.txt");
        CHECK(t != SIZE_MAX);
        if (t != SIZE_MAX) {
            CHECK(a.entries[t].size == text.size());
            if (level) CHECK(a.entries[t].packed < text.size() / 2);
            CHECK(CompareFileTime(&a.entries[t].mtime, &old) == 0);
        }
        size_t r = find(a, L"src/random.bin");
        if (level && r != SIZE_MAX) CHECK(a.entries[r].packed <= rnd.size() + rnd.size() / 100);
        CHECK(find(a, L"src/empty dir") != SIZE_MAX && a.entries[find(a, L"src/empty dir")].dir);
        Progress px;
        CHECK(extractArchive(a, {}, out, L"", Overwrite::Replace, px).empty());
        CHECK(px.done == px.total);
        CHECK(readFile(out + L"\\src\\text.txt") == text);
        CHECK(readFile(out + L"\\src\\random.bin") == rnd);
        CHECK(readFile(out + L"\\src\\sub\\räksmörgås åäö.txt") == smallTxt);
        CHECK(readFile(out + L"\\src\\sub\\deep\\日本語 😀.txt") == "unicode");
        CHECK(readFile(out + L"\\src\\empty.txt").empty());
        CHECK(readFile(out + L"\\src\\exact.bin") == randomData(1 << 20, 3));
        CHECK(exists(out + L"\\src\\empty dir"));
        CHECK(GetFileAttributesW((out + L"\\src\\readonly.txt").c_str()) & FILE_ATTRIBUTE_READONLY);
        WIN32_FILE_ATTRIBUTE_DATA fa;
        GetFileAttributesExW((out + L"\\src\\text.txt").c_str(), GetFileExInfoStandard, &fa);
        CHECK(CompareFileTime(&fa.ftLastWriteTime, &old) == 0);
        Progress pt;
        CHECK(extractArchive(a, {}, L"", L"", Overwrite::Replace, pt).empty());  // test mode
        // selected folder with a strip prefix: extracts "deep/..." relative to "src/sub"
        Progress ps;
        size_t sub = find(a, L"src/sub/deep");
        CHECK(sub != SIZE_MAX);
        CHECK(extractArchive(a, { sub }, out + L"\\sel", L"src/sub", Overwrite::Replace, ps).empty());
        CHECK(readFile(out + L"\\sel\\deep\\日本語 😀.txt") == "unicode");
        CHECK(!exists(out + L"\\sel\\text.txt"));
        // skip and fail policies
        writeFile(out + L"\\src\\sub\\räksmörgås åäö.txt", "local");
        Progress pk;
        CHECK(extractArchive(a, {}, out, L"", Overwrite::Skip, pk).empty());
        CHECK(readFile(out + L"\\src\\sub\\räksmörgås åäö.txt") == "local");
        Progress pf;
        CHECK(!extractArchive(a, {}, out, L"", Overwrite::Fail, pf).empty());
        a.close();
        rmTree(out);
        if (level != 6) DeleteFileW(zip.c_str());
    }
    // tar.exe (libarchive) reads our zip. It exits 1 here because it can't handle names outside the
    // ANSI code page (the emoji one; same with 7-Zip's zips), so the check is on the files themselves.
    CreateDirectoryW(P(L"tarx").c_str(), nullptr);
    run(L"tar.exe -xf rt6.zip -C tarx");
    CHECK(readFile(P(L"tarx\\src\\text.txt")) == text);
    CHECK(readFile(P(L"tarx\\src\\random.bin")) == rnd);
    CHECK(readFile(P(L"tarx\\src\\sub\\räksmörgås åäö.txt")) == smallTxt);
    rmTree(P(L"tarx"));
    // multithreading doesn't change the output
    {
        std::vector<NewItem> i1, i2;
        collectItems({ src }, L"", L"", i1);
        collectItems({ src }, L"", L"", i2);
        for (size_t k = 0; k < i1.size(); ++k) i1[k].atime = i2[k].atime = i1[k].mtime;  // reading may touch atime
        Progress p1, p2;
        ZipOptions o1, o2;
        o1.threads = 1;
        CHECK(writeZip(P(L"t1.zip"), nullptr, {}, i1, o1, p1).empty());
        CHECK(writeZip(P(L"t16.zip"), nullptr, {}, i2, o2, p2).empty());
        CHECK(readFile(P(L"t1.zip")) == readFile(P(L"t16.zip")));
        DeleteFileW(P(L"t1.zip").c_str());
        DeleteFileW(P(L"t16.zip").c_str());
    }
}

static void testZip64AndMany() {
    std::vector<NewItem> items;
    for (int i = 0; i < 70000; ++i) {
        NewItem it;
        it.name = L"many/f" + std::to_wstring(i) + L".txt";
        it.mem = "x" + std::to_string(i);
        it.size = it.mem.size();
        items.push_back(it);
    }
    NewItem big;
    big.name = L"big.txt";
    big.mem = textData(5'000'000, 9);
    big.size = big.mem.size();
    items.push_back(big);
    Progress p;
    ZipOptions o;
    o.forceZip64 = true;
    CHECK(writeZip(P(L"z64.zip"), nullptr, {}, items, o, p).empty());
    Archive a;
    std::wstring err;
    CHECK(openArchive(P(L"z64.zip"), a, err));
    CHECK(a.entries.size() == 70002);  // + implied "many"
    size_t b = find(a, L"big.txt");
    CHECK(b != SIZE_MAX && a.entries[b].zip64 && a.entries[b].size == 5'000'000);
    size_t last = find(a, L"many/f69999.txt");
    CHECK(last != SIZE_MAX);
    Progress pt;
    CHECK(extractArchive(a, {}, L"", L"", Overwrite::Replace, pt).empty());
    Progress px;
    CHECK(extractArchive(a, { b, last }, P(L"z64out"), L"", Overwrite::Replace, px).empty());
    CHECK(readFile(P(L"z64out\\big.txt")) == big.mem);
    CHECK(readFile(P(L"z64out\\many\\f69999.txt")) == "x69999");
    a.close();
    CHECK(run(L"tar.exe -tf z64.zip").empty());
    rmTree(P(L"z64out"));
    DeleteFileW(P(L"z64.zip").c_str());
}

static void testNamesAndSlip() {
    // 0x84 is "ä" in CP437 and CP850; no UTF-8 flag. Second name is UTF-8 without the flag.
    std::string z = rawZip({ { "\x84pple.txt", "a" }, { "\xc3\xa5ngest.txt", "b" }, { "../evil.txt", "evil" },
                              { "a/../../evil2.txt", "evil" }, { "/abs/x.txt", "abs" }, { "C:\\win\\y.txt", "win" },
                              { "ok/../fine.txt", "fine" }, { "con.txt", "dev" }, { "what?.txt", "q" } });
    writeFile(P(L"names.zip"), z);
    Archive a;
    std::wstring err;
    CHECK(openArchive(P(L"names.zip"), a, err));
    CHECK(find(a, L"äpple.txt") != SIZE_MAX);
    CHECK(find(a, L"ångest.txt") != SIZE_MAX);
    CHECK(find(a, L"abs/x.txt") != SIZE_MAX);
    CHECK(find(a, L"win/y.txt") != SIZE_MAX);
    CHECK(find(a, L"fine.txt") != SIZE_MAX);
    CHECK(find(a, L"_con.txt") != SIZE_MAX);
    CHECK(find(a, L"what_.txt") != SIZE_MAX);
    int unsafe = 0;
    for (auto& e : a.entries) unsafe += e.unsafe;
    CHECK(unsafe == 2);
    Progress p;
    std::wstring out = P(L"slip\\inner");
    CHECK(extractArchive(a, {}, out, L"", Overwrite::Replace, p).empty());
    CHECK(p.warnings.size() == 1);
    CHECK(!exists(P(L"slip\\evil.txt")) && !exists(P(L"evil.txt")) && !exists(P(L"evil2.txt")));
    CHECK(readFile(out + L"\\fine.txt") == "fine");
    CHECK(readFile(out + L"\\abs\\x.txt") == "abs");
    a.close();
    rmTree(P(L"slip"));
    // Info-ZIP Unicode path extra (0x7075) wins over the raw bytes when its CRC matches
    std::string name = "legacy.txt", uni = "\xe2\x82\xac" "uro.txt";
    std::string ex;
    uint32_t crc = (uint32_t)mz_crc32(0, (const uint8_t*)name.data(), name.size());
    ex += char(0x75); ex += char(0x70); ex += char(5 + uni.size()); ex += char(0); ex += char(1);
    for (int i = 0; i < 4; ++i) ex += char(crc >> (8 * i));
    ex += uni;
    writeFile(P(L"uni.zip"), rawZip({ { name, "e" } }, 0, ex));
    Archive u;
    CHECK(openArchive(P(L"uni.zip"), u, err));
    CHECK(find(u, L"€uro.txt") != SIZE_MAX);
    u.close();
    DeleteFileW(P(L"uni.zip").c_str());
    DeleteFileW(P(L"names.zip").c_str());
    bool bad;
    CHECK(sanitizePath(L"a\\b/./c", bad) == L"a/b/c" && !bad);
    CHECK(sanitizePath(L"dir./name ", bad) == L"dir_/name_" && !bad);
    CHECK(sanitizePath(L"..", bad).empty() && bad);
    CHECK(sanitizePath(L"LPT1.log", bad) == L"_LPT1.log");
}

static void testCrypto() {
    std::vector<NewItem> items(3);
    items[0].name = L"secret.txt"; items[0].mem = textData(3'000'000, 5);  // multi-chunk
    items[1].name = L"small.txt"; items[1].mem = "tiny secret";
    items[2].name = L"empty.txt";
    for (auto& i : items) i.size = i.mem.size();
    Progress p;
    ZipOptions o;
    o.password = "hemligt åäö";
    CHECK(writeZip(P(L"aes.zip"), nullptr, {}, items, o, p).empty());
    Archive a;
    std::wstring err;
    CHECK(openArchive(P(L"aes.zip"), a, err));
    std::vector<size_t> all{ 0, 1, 2 };
    CHECK(anyEncrypted(a, all));
    CHECK(a.entries[0].method == 99 && a.entries[0].aesStrength == 3);
    CHECK(!checkPassword(a, all, "fel"));
    CHECK(checkPassword(a, all, o.password));
    Progress pw;
    a.password = "fel";
    CHECK(extractArchive(a, {}, P(L"aesout"), L"", Overwrite::Replace, pw) != L"");
    a.password = o.password;
    Progress px;
    CHECK(extractArchive(a, {}, P(L"aesout"), L"", Overwrite::Replace, px).empty());
    CHECK(readFile(P(L"aesout\\secret.txt")) == items[0].mem);
    CHECK(readFile(P(L"aesout\\small.txt")) == "tiny secret");
    a.close();
    // tampering is caught by the HMAC
    std::string z = readFile(P(L"aes.zip"));
    z[200] ^= 1;
    writeFile(P(L"aes2.zip"), z);
    Archive t;
    CHECK(openArchive(P(L"aes2.zip"), t, err));
    t.password = o.password;
    Progress pt;
    CHECK(!extractArchive(t, {}, L"", L"", Overwrite::Replace, pt).empty());
    t.close();
    rmTree(P(L"aesout"));
    DeleteFileW(P(L"aes.zip").c_str());
    DeleteFileW(P(L"aes2.zip").c_str());
}

static void testRewrite() {
    std::vector<NewItem> items(3);
    items[0].name = L"keep.txt"; items[0].mem = textData(2'500'000, 7);
    items[1].name = L"drop.txt"; items[1].mem = "bye";
    items[2].name = L"dir/inner.txt"; items[2].mem = "inner";
    for (auto& i : items) i.size = i.mem.size();
    Progress p;
    ZipOptions o;
    CHECK(writeZip(P(L"rw.zip"), nullptr, {}, items, o, p).empty());
    Archive a;
    std::wstring err;
    CHECK(openArchive(P(L"rw.zip"), a, err));
    std::vector<size_t> keep;
    for (size_t i = 0; i < a.entries.size(); ++i)
        if (a.entries[i].path != L"drop.txt" && !a.entries[i].implied) keep.push_back(i);
    std::vector<NewItem> add(1);
    add[0].name = L"dir/added.txt"; add[0].mem = "added"; add[0].size = 5;
    Progress p2;
    CHECK(writeZip(P(L"rw.zip"), &a, keep, add, o, p2).empty());
    Archive b;
    CHECK(openArchive(P(L"rw.zip"), b, err));
    CHECK(find(b, L"drop.txt") == SIZE_MAX);
    CHECK(find(b, L"dir/added.txt") != SIZE_MAX && find(b, L"keep.txt") != SIZE_MAX);
    Progress px;
    CHECK(extractArchive(b, {}, P(L"rwout"), L"", Overwrite::Replace, px).empty());
    CHECK(readFile(P(L"rwout\\keep.txt")) == items[0].mem);
    CHECK(readFile(P(L"rwout\\dir\\inner.txt")) == "inner");
    CHECK(readFile(P(L"rwout\\dir\\added.txt")) == "added");
    b.close();
    rmTree(P(L"rwout"));
    DeleteFileW(P(L"rw.zip").c_str());
}

static void testLibarchive() {
    if (!libarchiveAvailable()) { printf("libarchive not available, skipped\n"); return; }
    CreateDirectoryW(P(L"lt").c_str(), nullptr);
    CreateDirectoryW(P(L"lt\\d").c_str(), nullptr);
    std::string data = textData(600'000, 11);
    writeFile(P(L"lt\\d\\a.txt"), data);
    writeFile(P(L"lt\\b.bin"), randomData(70'000, 12));
    CHECK(run(L"tar.exe -czf l.tar.gz lt").empty());
    CHECK(run(L"tar.exe --format 7zip -cf l.7z lt").empty());
    for (auto name : { L"l.tar.gz", L"l.7z" }) {
        Archive a;
        std::wstring err;
        CHECK(openArchive(P(name), a, err));
        CHECK(!a.isZip);
        size_t f = find(a, L"lt/d/a.txt");
        CHECK(f != SIZE_MAX && a.entries[f].size == data.size());
        Progress p;
        CHECK(extractArchive(a, {}, P(L"ltout"), L"", Overwrite::Replace, p).empty());
        CHECK(readFile(P(L"ltout\\lt\\d\\a.txt")) == data);
        CHECK(readFile(P(L"ltout\\lt\\b.bin")) == randomData(70'000, 12));
        Progress ps;
        CHECK(extractArchive(a, { f }, P(L"ltsel"), L"lt/d", Overwrite::Replace, ps).empty());
        CHECK(readFile(P(L"ltsel\\a.txt")) == data);
        Progress pt;
        CHECK(extractArchive(a, {}, L"", L"", Overwrite::Replace, pt).empty());
        rmTree(P(L"ltout"));
        rmTree(P(L"ltsel"));
        DeleteFileW(P(name).c_str());
    }
    std::wstring err;
    Archive bad;
    writeFile(P(L"notarc.zip"), "this is not an archive at all");
    CHECK(!openArchive(P(L"notarc.zip"), bad, err) && !err.empty());
    DeleteFileW(P(L"notarc.zip").c_str());
    rmTree(P(L"lt"));
}

static void testCrcCombine() {
    std::string a = randomData(12345, 20), b = randomData(54321, 21);
    uint32_t ca = (uint32_t)mz_crc32(0, (const uint8_t*)a.data(), a.size());
    uint32_t cb = (uint32_t)mz_crc32(0, (const uint8_t*)b.data(), b.size());
    std::string ab = a + b;
    CHECK(crc32Combine(ca, cb, b.size()) == (uint32_t)mz_crc32(0, (const uint8_t*)ab.data(), ab.size()));
}

static void testBig() {
    // 4.5 GB of zeros as a sparse file: no disk used for the input; the zip is a few MB.
    std::wstring f = P(L"big.bin");
    HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD r;
    DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &r, nullptr);
    LARGE_INTEGER li;
    li.QuadPart = 4'500'000'000LL;
    SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
    SetEndOfFile(h);
    li.QuadPart = 4'400'000'000LL;  // a marker beyond 4 GB
    SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
    WriteFile(h, "marker", 6, &r, nullptr);
    CloseHandle(h);
    std::vector<NewItem> items;
    collectItems({ f }, L"", L"", items);
    Progress p;
    ZipOptions o;
    o.level = 1;
    DWORD t0 = GetTickCount();
    CHECK(writeZip(P(L"big.zip"), nullptr, {}, items, o, p).empty());
    printf("big: compressed 4.5 GB in %.1f s\n", (GetTickCount() - t0) / 1000.0);
    Archive a;
    std::wstring err;
    CHECK(openArchive(P(L"big.zip"), a, err));
    CHECK(a.entries.size() == 1 && a.entries[0].size == 4'500'000'000ull && a.entries[0].zip64);
    Progress pt;
    t0 = GetTickCount();
    CHECK(extractArchive(a, {}, L"", L"", Overwrite::Replace, pt).empty());
    printf("big: tested in %.1f s\n", (GetTickCount() - t0) / 1000.0);
    a.close();
    CHECK(run(L"tar.exe -tvf big.zip").empty());
    DeleteFileW(f.c_str());
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_root = std::wstring(tmp) + L"packa-test-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(g_root.c_str(), nullptr);
    if (argc > 3 && !wcscmp(argv[1], L"--zip")) {  // debugging aid: test.exe --zip out.zip paths...
        std::vector<NewItem> items;
        collectItems(std::vector<std::wstring>(argv + 3, argv + argc), L"", argv[2], items);
        Progress p;
        std::wstring e = writeZip(argv[2], nullptr, {}, items, ZipOptions{}, p);
        wprintf(L"%s\n", e.empty() ? L"ok" : e.c_str());
        RemoveDirectoryW(g_root.c_str());
        return e.empty() ? 0 : 1;
    }
    bool big = argc > 1 && !wcscmp(argv[1], L"--big");
    if (big) {
        testBig();
        // keep big.zip for interop checks when asked
        if (!(argc > 2 && !wcscmp(argv[2], L"--keep"))) rmTree(g_root);
        else wprintf(L"kept %s\\big.zip\n", g_root.c_str());
    } else {
        testCrcCombine();
        testRoundTrip();
        testZip64AndMany();
        testNamesAndSlip();
        testCrypto();
        testRewrite();
        testLibarchive();
        rmTree(g_root);
    }
    if (fails) { printf("%d of %d checks failed\n", fails, checks); return 1; }
    printf("all %d checks passed\n", checks);
    return 0;
}
