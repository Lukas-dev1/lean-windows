// Hitta self-test: folding, lookup, queries, sorting, persistence, scanning and change handling.
#include "index.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::string join(const Index& idx, const std::vector<uint32_t>& ids) {
    std::string s;
    for (uint32_t id : ids) { if (!s.empty()) s += ","; s += idx.name(id); }
    return s;
}

static std::string q(Index& idx, const wchar_t* text, int col = S_NAME, bool desc = false, bool mc = false,
                     bool mp = false, bool re = false) {
    Query qq = parseQuery(text, mc, mp, re);
    if (!qq.error.empty()) return "ERR";
    std::vector<uint32_t> out;
    search(idx, qq, col, desc, out);
    return join(idx, out);
}

static int64_t ft(int y, int m, int d) {
    SYSTEMTIME lt{(WORD)y, (WORD)m, 0, (WORD)d, 12, 0, 0, 0}, ut;
    TzSpecificLocalTimeToSystemTime(nullptr, &lt, &ut);
    FILETIME f;
    SystemTimeToFileTime(&ut, &f);
    return ((int64_t)f.dwHighDateTime << 32) | f.dwLowDateTime;
}

static void sample(Index& idx) {
    idx.clear();
    uint32_t c = idx.upsert(NONE, "C:", F_DIR | F_ROOT, -1, 0);
    uint32_t users = idx.upsert(c, "Users", F_DIR, -1, ft(2024, 1, 1));
    uint32_t docs = idx.upsert(users, "Docs", F_DIR, -1, ft(2024, 1, 2));
    idx.upsert(docs, "Report.PDF", 0, 2048, ft(2025, 3, 4));
    idx.upsert(docs, "report-old.pdf", 0, 10 * 1024 * 1024, ft(2023, 6, 1));
    idx.upsert(docs, "Budget.xlsx", 0, 5000, ft(2025, 12, 24));
    idx.upsert(docs, "Åsa.txt", 0, 1, ft(2025, 1, 1));
    uint32_t pics = idx.upsert(users, "Pictures", F_DIR, -1, ft(2024, 1, 3));
    idx.upsert(pics, "beach.jpg", 0, 3000000, ft(2022, 7, 7));
    idx.upsert(pics, "report.jpg", 0, 100, ft(2021, 1, 1));
    idx.upsert(c, "Windows", F_DIR | F_SYSTEM, -1, ft(2020, 1, 1));
    std::unique_lock lk(idx.mu);
    idx.installRanks(idx.computeRanks());
}

#include <psapi.h>
#pragma comment(lib, "psapi")

// test.exe --bench C: [D: ...] : index real drives and report timings (reads names only, changes nothing)
static int bench(int argc, wchar_t** argv) {
    auto now = [] { return std::chrono::steady_clock::now(); };
    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    auto priv = [] { PROCESS_MEMORY_COUNTERS_EX pm{sizeof pm}; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm); return pm.PrivateUsage / 1048576.0; };
    std::vector<std::wstring> drives;
    for (int i = 2; i < argc; i++) drives.push_back(argv[i]);
    Index idx;
    ScanState st;
    auto t0 = now();
    rescan(idx, drives, isElevated(), st);
    auto t1 = now();
    printf("indexed %zu entries in %.1f s (%.0f/s), index %.1f MB, private %.1f MB\n", idx.alive, ms(t0, t1) / 1000,
           idx.alive / (ms(t0, t1) / 1000), idx.memoryBytes() / 1048576.0, priv());
    idx.trim();
    auto t2 = now();
    idx.installRanks(idx.computeRanks());
    auto t3 = now();
    printf("ranks %.0f ms; after trim+ranks index %.1f MB, private %.1f MB (%.1f MB per million entries)\n", ms(t2, t3),
           idx.memoryBytes() / 1048576.0, priv(), idx.memoryBytes() / 1048576.0 / (idx.alive / 1e6));
    const wchar_t* qs[] = {L"a", L"report", L"*.pdf", L"ext:jpg;png", L"zzzq", L"windows\\system32\\drivers", L"size:>100mb", L"dm:7d", L"regex:^img_\\d+"};
    for (auto qt : qs) {
        Query q = parseQuery(qt, false, false, false);
        std::vector<uint32_t> out;
        double best = 1e9;
        for (int r = 0; r < 5; r++) { auto a = now(); search(idx, q, S_NAME, false, out); best = std::min(best, ms(a, now())); }
        auto a = now();
        search(idx, q, S_SIZE, true, out);
        printf("  %-28ls %9zu results  %7.1f ms   (sorted by size %7.1f ms)\n", qt, out.size(), best, ms(a, now()));
    }
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring file = std::wstring(tmp) + L"hitta_bench.idx";
    auto t4 = now();
    idx.save(file);
    auto t5 = now();
    Index b;
    b.load(file);
    auto t6 = now();
    b.installRanks(b.computeRanks());
    auto t7 = now();
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &fa);
    printf("save %.0f ms (%.1f MB), load %.0f ms, ranks after load %.0f ms\n", ms(t4, t5), fa.nFileSizeLow / 1048576.0 + fa.nFileSizeHigh * 4096.0,
           ms(t5, t6), ms(t6, t7));
    DeleteFileW(file.c_str());
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && !wcscmp(argv[1], L"--bench")) return bench(argc, argv);
    // folding and text
    CHECK(foldUtf8("ÅÄÖ Hej.TXT") == "åäö hej.txt");
    CHECK(foldUtf8("abc") == "abc");
    CHECK(toWide(toUtf8(L"Ölandsbro ✓")) == L"Ölandsbro ✓");
    CHECK(wildMatch("*.pdf", "report.pdf"));
    CHECK(!wildMatch("*.pdf", "report.pdfx"));
    CHECK(wildMatch("r?port*", "report.pdf"));
    CHECK(wildMatch("?sa.txt", foldUtf8("Åsa.txt")));
    CHECK(wildMatch("*", ""));
    CHECK(!wildMatch("a*b", "acd"));

    Index idx;
    sample(idx);
    // lookup and paths
    uint32_t c = idx.root("c:");
    CHECK(c != NONE);
    uint32_t users = idx.find(c, "users");
    uint32_t docs = idx.find(users, "docs");
    uint32_t rep = idx.find(docs, "report.pdf");
    CHECK(rep != NONE && idx.name(rep) == "Report.PDF");
    CHECK(idx.path(rep) == "C:\\Users\\Docs\\Report.PDF");
    CHECK(idx.path(c) == "C:\\");
    CHECK(idx.dirOf(rep) == "C:\\Users\\Docs");
    CHECK(idx.alive == 11);
    // upsert of an existing name updates in place
    CHECK(idx.upsert(docs, "report.pdf", 0, 4096, 0) == rep);
    CHECK(idx.e[rep].size == 4096 && idx.name(rep) == "report.pdf");
    idx.upsert(docs, "Report.PDF", 0, 2048, 0);

    // queries
    CHECK(q(idx, L"report") == "report-old.pdf,report.jpg,Report.PDF");
    CHECK(q(idx, L"REPORT") == "report-old.pdf,report.jpg,Report.PDF");
    CHECK(q(idx, L"Report", S_NAME, false, true) == "Report.PDF");
    CHECK(q(idx, L"report !old") == "report.jpg,Report.PDF");
    CHECK(q(idx, L"report pdf") == "report-old.pdf,Report.PDF");
    CHECK(q(idx, L"budget|beach") == "beach.jpg,Budget.xlsx");
    CHECK(q(idx, L"*.pdf") == "report-old.pdf,Report.PDF");
    CHECK(q(idx, L"ext:pdf;jpg") == "beach.jpg,report-old.pdf,report.jpg,Report.PDF");
    CHECK(q(idx, L"ext:.XLSX") == "Budget.xlsx");
    CHECK(q(idx, L"åsa") == "Åsa.txt");
    CHECK(q(idx, L"ÅSA") == "Åsa.txt");
    CHECK(q(idx, L"report path:pictures") == "report.jpg");
    CHECK(q(idx, L"pictures\\re") == "report.jpg");
    CHECK(q(idx, L"users\\docs\\") == "Budget.xlsx,report-old.pdf,Report.PDF,Åsa.txt");
    CHECK(q(idx, L"c:\\users") == "beach.jpg,Budget.xlsx,Docs,Pictures,report-old.pdf,report.jpg,Report.PDF,Users,Åsa.txt");
    CHECK(q(idx, L"s\\docs\\rep|es\\b") == "beach.jpg,report-old.pdf,Report.PDF");
    CHECK(q(idx, L"sers\\do") == "Budget.xlsx,Docs,report-old.pdf,Report.PDF,Åsa.txt");
    CHECK(q(idx, L"docs\\report.pdf", S_NAME, false, true) == "ERR" || q(idx, L"Docs\\Report.PDF", S_NAME, false, true) == "Report.PDF");
    CHECK(q(idx, L"docs", S_NAME, false, false, true) == "Budget.xlsx,Docs,report-old.pdf,Report.PDF,Åsa.txt");
    CHECK(q(idx, L"folder:") == "C:,Docs,Pictures,Users,Windows");
    CHECK(q(idx, L"file: size:>1mb") == "beach.jpg,report-old.pdf");
    CHECK(q(idx, L"size:<1kb") == "report.jpg,Åsa.txt");
    CHECK(q(idx, L"size:2kb") == "Report.PDF");
    CHECK(q(idx, L"size:1kb..5kb") == "Budget.xlsx,Report.PDF");
    CHECK(q(idx, L"dm:2025 file:") == "Budget.xlsx,Report.PDF,Åsa.txt");
    CHECK(q(idx, L"dm:2025-12") == "Budget.xlsx");
    CHECK(q(idx, L"dm:2025-03-04") == "Report.PDF");
    CHECK(q(idx, L"dm:<2022 file:") == "report.jpg");
    CHECK(q(idx, L"dm:>=2025-03-04") == "Budget.xlsx,Report.PDF");
    CHECK(q(idx, L"regex:^report\\.(pdf|jpg)$") == "report.jpg,Report.PDF");
    CHECK(q(idx, L"^b.*", S_NAME, false, false, false, true) == "beach.jpg,Budget.xlsx");
    CHECK(q(idx, L"regex:(") == "ERR");
    CHECK(q(idx, L"size:huge") == "ERR");
    CHECK(q(idx, L"\"report-old\"") == "report-old.pdf");
    CHECK(q(idx, L"zzz") == "");
    CHECK(q(idx, L"") == "beach.jpg,Budget.xlsx,C:,Docs,Pictures,report-old.pdf,report.jpg,Report.PDF,Users,Windows,Åsa.txt");

    // sorting
    CHECK(q(idx, L"file:", S_SIZE) == "Åsa.txt,report.jpg,Report.PDF,Budget.xlsx,beach.jpg,report-old.pdf");
    CHECK(q(idx, L"file:", S_SIZE, true) == "report-old.pdf,beach.jpg,Budget.xlsx,Report.PDF,report.jpg,Åsa.txt");
    CHECK(q(idx, L"file:", S_DATE) == "report.jpg,beach.jpg,report-old.pdf,Åsa.txt,Report.PDF,Budget.xlsx");
    CHECK(q(idx, L"report", S_PATH) == "report-old.pdf,Report.PDF,report.jpg");
    CHECK(q(idx, L"report", S_NAME, true) == "Report.PDF,report.jpg,report-old.pdf");

    // entries added after ranking still show up (at the end of a name sort, until re-ranked)
    uint32_t pics = idx.find(users, "pictures");
    idx.upsert(pics, "a-report.png", 0, 1, 0);
    CHECK(q(idx, L"report") == "report-old.pdf,report.jpg,Report.PDF,a-report.png");
    { std::unique_lock lk(idx.mu); idx.installRanks(idx.computeRanks()); }
    CHECK(q(idx, L"report") == "a-report.png,report-old.pdf,report.jpg,Report.PDF");

    // rename and delete
    uint32_t beach = idx.find(pics, "beach.jpg");
    idx.rename(beach, docs, "Strand.jpg");
    CHECK(idx.find(pics, "beach.jpg") == NONE && idx.find(docs, "strand.jpg") == beach);
    CHECK(q(idx, L"strand path:docs") == "Strand.jpg");
    idx.removeMany({pics});
    CHECK(idx.find(users, "pictures") == NONE);
    CHECK(q(idx, L"report") == "report-old.pdf,Report.PDF");
    CHECK(q(idx, L"strand") == "Strand.jpg");
    CHECK(idx.alive == 9);

    // persistence
    CHECK(idx.ranksStale);  // the rename above left the ranks out of date
    { std::unique_lock lk(idx.mu); idx.installRanks(idx.computeRanks()); }
    CHECK(!idx.ranksStale);
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring file = std::wstring(tmp) + L"hitta_selftest.idx";
        bool saved;
        { std::shared_lock lk(idx.mu); saved = idx.save(file); }
        CHECK(saved);
        Index b;
        CHECK(b.load(file));
        CHECK(b.alive == 9 && b.e.size() == 9);
        CHECK(b.ranked == 9);  // ranks come back from the file, no re-sort needed
        CHECK(q(b, L"report") == "report-old.pdf,Report.PDF");
        CHECK(q(b, L"report", S_PATH) == "report-old.pdf,Report.PDF");
        CHECK(q(b, L"") == "Budget.xlsx,C:,Docs,report-old.pdf,Report.PDF,Strand.jpg,Users,Windows,Åsa.txt");
        uint32_t r2 = b.find(b.find(b.find(b.root("C:"), "users"), "docs"), "report.pdf");
        CHECK(r2 != NONE && b.path(r2) == "C:\\Users\\Docs\\Report.PDF" && b.e[r2].size == 2048);
        CHECK(q(b, L"file:", S_SIZE) == "Åsa.txt,Report.PDF,Budget.xlsx,Strand.jpg,report-old.pdf");
        // corrupt file is refused
        HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        SetFilePointer(f, 100, nullptr, FILE_BEGIN);
        SetEndOfFile(f);
        CloseHandle(f);
        Index bad;
        CHECK(!bad.load(file));
        DeleteFileW(file.c_str());
    }

    // change batches
    {
        Index x;
        uint32_t r = x.upsert(NONE, "T:", F_DIR | F_ROOT, -1, 0);
        std::vector<Change> b = {
            {FILE_ACTION_ADDED, L"a\\b\\new.txt", 0, 10, 5, true},
            {FILE_ACTION_ADDED, L"a\\dir", FILE_ATTRIBUTE_DIRECTORY, 0, 5, true},
            {FILE_ACTION_MODIFIED, L"a\\b\\new.txt", 0, 20, 6, true},
            {FILE_ACTION_RENAMED_OLD_NAME, L"a\\b\\new.txt", 0, 0, 0, false},
            {FILE_ACTION_RENAMED_NEW_NAME, L"a\\renamed.txt", 0, 20, 6, true},
        };
        auto dirs = applyChanges(x, L"T:", b);
        uint32_t a = x.find(r, "a");
        CHECK(a != NONE && (x.e[a].flags & F_DIR));
        CHECK(dirs.size() == 1 && x.name(dirs[0]) == "dir");
        uint32_t rn = x.find(a, "renamed.txt");
        CHECK(rn != NONE && x.e[rn].size == 20 && x.find(x.find(a, "b"), "new.txt") == NONE);
        std::vector<Change> b2 = {
            {FILE_ACTION_REMOVED, L"a\\b", 0, 0, 0, false},
            {FILE_ACTION_REMOVED, L"a\\renamed.txt", 0, 0, 0, false},
            {FILE_ACTION_REMOVED, L"zzz\\nothing", 0, 0, 0, false},
        };
        applyChanges(x, L"T:", b2);
        CHECK(x.find(a, "b") == NONE && x.find(a, "renamed.txt") == NONE && x.find(a, "dir") != NONE);
        CHECK(x.alive == 3);
        // rename over an existing file replaces it
        std::vector<Change> b3 = {
            {FILE_ACTION_ADDED, L"one.txt", 0, 1, 1, true},
            {FILE_ACTION_ADDED, L"two.txt", 0, 2, 1, true},
            {FILE_ACTION_RENAMED_OLD_NAME, L"one.txt", 0, 0, 0, false},
            {FILE_ACTION_RENAMED_NEW_NAME, L"two.txt", 0, 1, 1, true},
        };
        applyChanges(x, L"T:", b3);
        uint32_t two = x.find(r, "two.txt");
        CHECK(two != NONE && x.e[two].size == 1 && x.find(r, "one.txt") == NONE && x.alive == 4);
    }

    // real disk: walk, rescan with sweep, and the live watcher
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring base = std::wstring(tmp) + L"hitta_selftest_tree";
        auto mk = [](const std::wstring& p, const char* data) {
            HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD w;
            WriteFile(f, data, (DWORD)strlen(data), &w, nullptr);
            CloseHandle(f);
        };
        CreateDirectoryW(base.c_str(), nullptr);
        CreateDirectoryW((base + L"\\sub").c_str(), nullptr);
        CreateDirectoryW((base + L"\\sub\\deep").c_str(), nullptr);
        mk(base + L"\\one.txt", "12345");
        mk(base + L"\\sub\\två.md", "x");
        mk(base + L"\\sub\\deep\\three.bin", "abcdefghij");

        Index x;
        std::string full = toUtf8(base);
        uint32_t cur;
        {
            std::unique_lock lk(x.mu);
            // build the chain down to the temp folder as the index would have it
            size_t s = 0, b = full.find('\\');
            cur = x.upsert(NONE, full.substr(0, b), F_DIR | F_ROOT, -1, 0);
            for (s = b + 1; s < full.size();) {
                b = full.find('\\', s);
                if (b == std::string::npos) b = full.size();
                cur = x.upsert(cur, full.substr(s, b - s), F_DIR, -1, 0);
                s = b + 1;
            }
        }
        ScanState st;
        walk(x, cur, st, 4);
        { std::unique_lock lk(x.mu); x.installRanks(x.computeRanks()); }
        CHECK(q(x, L"path:hitta_selftest_tree") == "deep,one.txt,sub,three.bin,två.md");
        uint32_t three = x.find(x.find(x.find(cur, "sub"), "deep"), "three.bin");
        CHECK(three != NONE && x.e[three].size == 10 && x.e[three].mtime > 0);

        // live watcher on that drive picks up a new file, a rename and a delete
        std::atomic<int> batches{0};
        Watcher* w = startWatcher(x, toWide(std::string(x.name(x.root(full.substr(0, 2))))), [&](bool) { batches++; });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        mk(base + L"\\sub\\live.txt", "live!");
        auto waitFor = [&](auto pred) {
            for (int i = 0; i < 100; i++) {
                { std::shared_lock lk(x.mu); if (pred()) return true; }
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
            return false;
        };
        uint32_t sub = x.find(cur, "sub");
        CHECK(waitFor([&] { uint32_t i = x.find(sub, "live.txt"); return i != NONE && x.e[i].size == 5; }));
        MoveFileW((base + L"\\sub\\live.txt").c_str(), (base + L"\\moved.txt").c_str());
        CHECK(waitFor([&] { return x.find(sub, "live.txt") == NONE && x.find(cur, "moved.txt") != NONE; }));
        CreateDirectoryW((base + L"\\newdir").c_str(), nullptr);
        CHECK(waitFor([&] { return x.find(cur, "newdir") != NONE; }));
        DeleteFileW((base + L"\\moved.txt").c_str());
        CHECK(waitFor([&] { return x.find(cur, "moved.txt") == NONE; }));
        stopWatcher(w);
        CHECK(batches > 0);

        // rescan sweeps what disappeared while nobody watched
        DeleteFileW((base + L"\\sub\\deep\\three.bin").c_str());
        RemoveDirectoryW((base + L"\\sub\\deep").c_str());
        ScanState st2;
        {
            std::shared_lock lk(x.mu);
            st2.seen.assign(x.e.size(), 1);  // only judge the test tree
            for (uint32_t id = 0; id < x.e.size(); id++)
                if (x.path(id).find("hitta_selftest_tree\\") != std::string::npos) st2.seen[id] = 0;
        }
        walk(x, cur, st2, 2);
        {
            std::unique_lock lk(x.mu);
            std::vector<uint32_t> gone;
            for (uint32_t id = 0; id < st2.seen.size(); id++) if (!st2.seen[id] && x.live(id)) gone.push_back(id);
            x.removeMany(gone);
        }
        CHECK(x.find(sub, "deep") == NONE && x.find(sub, "två.md") != NONE);

        DeleteFileW((base + L"\\sub\\två.md").c_str());
        DeleteFileW((base + L"\\one.txt").c_str());
        RemoveDirectoryW((base + L"\\sub").c_str());
        RemoveDirectoryW((base + L"\\newdir").c_str());
        RemoveDirectoryW(base.c_str());
    }

    // scale: a million synthetic entries must search fast
    {
        Index big;
        uint32_t r = big.upsert(NONE, "Z:", F_DIR | F_ROOT, -1, 0);
        char nm[64];
        uint32_t dir = r;
        for (int i = 0; i < 1000000; i++) {
            if (i % 50 == 0) { snprintf(nm, sizeof nm, "Folder %d", i / 50); dir = big.upsert(r, nm, F_DIR, -1, 0); }
            snprintf(nm, sizeof nm, "Document_%07d_%s.%s", i, i % 7 ? "draft" : "Final", i % 3 ? "docx" : "pdf");
            big.upsert(dir, nm, 0, i, 0);
        }
        auto t0 = std::chrono::steady_clock::now();
        { std::unique_lock lk(big.mu); big.installRanks(big.computeRanks()); }
        auto t1 = std::chrono::steady_clock::now();
        Query qq = parseQuery(L"final pdf", false, false, false);
        std::vector<uint32_t> out;
        search(big, qq, S_NAME, false, out);
        auto t2 = std::chrono::steady_clock::now();
        Query qs = parseQuery(L"_00012", false, false, false);
        std::vector<uint32_t> out2;
        search(big, qs, S_SIZE, true, out2);
        auto t3 = std::chrono::steady_clock::now();
        CHECK(out.size() == 47620);  // i % 21 == 0
        CHECK(out2.size() == 100 && big.e[out2[0]].size == 1299);  // Document_00012xx
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        printf("1.02M entries: ranks %.0f ms, search %.1f ms, search+size sort %.1f ms, memory %.1f MB\n",
               ms(t0, t1), ms(t1, t2), ms(t2, t3), big.memoryBytes() / 1048576.0);
        CHECK(ms(t1, t2) < 200);
    }

    printf("%d passed, %d failed\n", g_pass, g_fail);
    if (!g_fail) printf("all tests passed\n");
    return g_fail ? 1 : 0;
}
