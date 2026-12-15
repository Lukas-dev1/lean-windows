// Self-test for the pure logic. Run by build.bat; exits non-zero on the first failure.
#include "app.h"
#include "nvml.h"
#include <cstdio>
#include <cstring>
#include <windows.h>

static int fails = 0;
static void check(bool ok, const char* what, int line) {
    if (!ok) { printf("FAIL line %d: %s\n", line, what); fails++; }
}
#define CHECK(x) check((x), #x, __LINE__)
#define EQ(a, b) check(std::wstring(a) == std::wstring(b), #a " == " #b, __LINE__)

static Row item(const wchar_t* name, double v, const wchar_t* key) {
    Row r;
    r.key = key;
    r.text = { name, L"" };
    r.num = { NAN, v };
    return r;
}

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "--nvml")) {  // manual check against nvidia-smi: test.exe --nvml
        std::vector<NvGpu> nv;
        for (int i = 0; i < 5; i++) {
            if (!nvmlRead(nv)) { puts("NVML not available"); return 0; }
            for (auto& g : nv) {
                printf("%ls: %u %%", g.name.c_str(), g.util);
                for (auto& [pid, sm] : g.procs) printf("  pid %u: %u %%", pid, sm);
                puts("");
            }
            Sleep(1000);
        }
        return 0;
    }
    // Formatting with Swedish separators
    g_dec = L','; g_grp = 0xA0;
    EQ(fmtFixed(1.26, 1), L"1,3");
    EQ(fmtFixed(-0.01, 1), L"0,0");
    EQ(fmtGrouped(1234567), L"1\xA0" L"234\xA0" L"567");
    EQ(fmtGrouped(999), L"999");
    EQ(fmtSize(512), L"512 B");
    EQ(fmtSize(1536), L"1,5 KB");
    EQ(fmtSize(1048000), L"1,0 MB");
    EQ(fmtSize(16.0 * 1073741824), L"16,0 GB");
    EQ(fmtMB(52428800), L"50,0 MB");
    EQ(fmtMB(5214.2 * 1048576), L"5\xA0" L"214,2 MB");
    EQ(fmtK(123456789), L"120\xA0" L"563 K");
    EQ(fmtDiskRate(0), L"0 MB/s");
    EQ(fmtDiskRate(104857.6), L"0,1 MB/s");
    EQ(fmtRate(0), L"0 KB/s");
    EQ(fmtRate(5 * 1024), L"5,0 KB/s");
    EQ(fmtRate(250 * 1024), L"250 KB/s");
    EQ(fmtRate(3.5 * 1048576), L"3,5 MB/s");
    EQ(fmtBits(0), L"0 Kbps");
    EQ(fmtBits(8000), L"8,0 Kbps");
    EQ(fmtBits(2500000), L"2,5 Mbps");
    EQ(fmtBits(1.2e9), L"1,2 Gbps");
    EQ(fmtPct(12.345, 1), L"12,3%");
    EQ(fmtUptime(93784), L"1:02:03:04");
    EQ(fmtCpuTime(5000000000ULL), L"0:08:20");
    g_dec = L'.'; g_grp = L',';
    EQ(fmtFixed(2.5, 1), L"2.5");
    EQ(fmtGrouped(1000), L"1,000");

    // Rates
    CHECK(cpuPercent(5000000, 10000000, 1) == 50);
    CHECK(cpuPercent(5000000, 10000000, 4) == 12.5);
    CHECK(cpuPercent(50000000, 10000000, 2) == 100);  // clamped
    CHECK(cpuPercent(1, 0, 4) == 0);
    CHECK(systemCpuPercent(75, 100, 0) == 25);         // kernel includes idle
    CHECK(systemCpuPercent(50, 60, 40) == 50);
    CHECK(systemCpuPercent(0, 0, 0) == 0);
    CHECK(ratePerSec(100, 300, 2) == 100);
    CHECK(ratePerSec(300, 100, 1) == 0);
    CHECK(ratePerSec(0, 10, 0) == 0);
    CHECK(containsNoCase(L"Google Chrome", L"chrome"));
    CHECK(containsNoCase(L"\x00C4rende", L"\x00E4"));  // Ärende contains ä
    CHECK(!containsNoCase(L"svchost", L"chrome"));

    // History ring
    History h;
    CHECK(h.back(0) == 0 && h.maxv() == 0);
    for (int i = 1; i <= 70; i++) h.push((float)i);
    CHECK(h.count == History::N && h.back(0) == 70 && h.back(1) == 69 && h.back(History::N - 1) == 70 - History::N + 1);
    CHECK(h.maxv() == 70);

    // Sorting: sections keep order, siblings sort, ties fall back to name
    std::vector<Row> rows(2);
    rows[0].kind = 0; rows[0].key = L"apps";
    rows[1].kind = 0; rows[1].key = L"bg";
    rows[0].kids = { item(L"b", 5, L"1"), item(L"a", 9, L"2"), item(L"c", 5, L"3") };
    rows[1].kids = { item(L"z10", 1, L"4"), item(L"z9", 2, L"5") };
    rows[0].kids[0].kids = { item(L"y", 1, L"6"), item(L"x", 2, L"7") };
    sortRows(rows, 1, true);
    CHECK(rows[0].key == L"apps" && rows[1].key == L"bg");
    CHECK(rows[0].kids[0].key == L"2" && rows[0].kids[1].key == L"1" && rows[0].kids[2].key == L"3");
    CHECK(rows[0].kids[1].kids[0].key == L"7");
    sortRows(rows, 0, false);
    CHECK(rows[1].kids[0].text[0] == L"z9");  // digits compare as numbers
    CHECK(rows[0].kids[0].text[0] == L"a");

    // Filtering keeps parents of matches, and all children of a matching parent
    std::vector<Row> f = rows;
    CHECK(filterRows(f, L"x"));
    CHECK(f.size() == 1 && f[0].kids.size() == 1 && f[0].kids[0].key == L"1" && f[0].kids[0].kids.size() == 1);
    f = rows;
    CHECK(filterRows(f, L"B"));
    CHECK(f.size() == 1 && f[0].kids[0].kids.size() == 2);
    f = rows;
    CHECK(!filterRows(f, L"nothing"));
    f = rows;
    f[1].kids[0].pid = 4242;
    CHECK(filterRows(f, L"4242") && f.size() == 1 && f[0].key == L"bg");

    // Process tree: recycled parent ids are not followed
    std::vector<PNode> all = {
        { 10, 1, 100 }, { 11, 10, 110 }, { 12, 11, 120 }, { 13, 10, 90 },  // 13 predates 10: stale ppid
        { 14, 12, 130 }, { 15, 2, 50 },
    };
    auto d = descendants(all, 10, 100);
    CHECK(d.size() == 3);
    CHECK(d.size() == 3 && d[0] == 14 && d[1] == 12 && d[2] == 11);  // children first
    CHECK(descendants(all, 15, 50).empty());
    std::vector<PNode> loop = { { 20, 21, 1 }, { 21, 20, 1 } };
    CHECK(descendants(loop, 20, 1).size() == 1);

    // Startup commands
    EQ(commandExe(L"\"C:\\Program Files\\App\\app.exe\" --min"), L"C:\\Program Files\\App\\app.exe");
    EQ(commandExe(L"C:\\Program Files\\App\\app.exe /background"), L"C:\\Program Files\\App\\app.exe");
    EQ(commandExe(L"C:\\Tools\\run.EXE"), L"C:\\Tools\\run.EXE");
    EQ(commandExe(L"rundll32.exe shell32.dll,Control_RunDLL"), L"rundll32.exe");
    EQ(commandExe(L"  foo bar"), L"foo");
    BYTE on[12] = { 2 }, off[12] = { 3, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 }, six[12] = { 6 }, seven[12] = { 7 };
    CHECK(!approvalDisabled(on, 12) && approvalDisabled(off, 12));
    CHECK(!approvalDisabled(six, 12) && approvalDisabled(seven, 12) && !approvalDisabled(on, 0));
    BYTE b[12];
    FILETIME ft = { 0x11223344, 0x55667788 };
    makeApproval(false, ft, b);
    CHECK(b[0] == 3 && b[4] == 0x44 && b[11] == 0x55 && approvalDisabled(b, 12));
    makeApproval(true, ft, b);
    CHECK(b[0] == 2 && b[4] == 0 && !approvalDisabled(b, 12));

    // GPU counter instance names
    DWORD pid = 0;
    std::wstring ad, et;
    CHECK(parseGpuInstance(L"pid_1234_luid_0x00000000_0x0000D1B4_phys_0_eng_3_engtype_VideoDecode", pid, ad, et));
    CHECK(pid == 1234 && ad == L"0x00000000_0x0000D1B4_phys_0" && et == L"VideoDecode");
    CHECK(!parseGpuInstance(L"luid_0x0_0x1_phys_0", pid, ad, et));

    // Run dialog
    auto exists = [](const std::wstring& s) {
        return s == L"notepad" || s == L"C:\\Program Files" || s == L"C:\\Program Files\\My App\\x.exe";
    };
    std::wstring file, args;
    splitRunCommand(L"notepad foo.txt", exists, file, args);
    CHECK(file == L"notepad" && args == L"foo.txt");
    splitRunCommand(L"C:\\Program Files\\My App\\x.exe -a b", exists, file, args);
    CHECK(file == L"C:\\Program Files\\My App\\x.exe" && args == L"-a b");
    splitRunCommand(L"\"C:\\a b\\c.exe\" x", exists, file, args);
    CHECK(file == L"C:\\a b\\c.exe" && args == L"x");
    splitRunCommand(L"https://example.com", exists, file, args);
    CHECK(file == L"https://example.com" && args.empty());
    splitRunCommand(L"unknown thing here", exists, file, args);
    CHECK(file == L"unknown" && args == L"thing here");
    splitRunCommand(L"   ", exists, file, args);
    CHECK(file.empty());

    if (fails) { printf("%d test(s) failed\n", fails); return 1; }
    printf("all tests passed\n");
    return 0;
}
