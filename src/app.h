// Shared declarations for Aktivitet.
#pragma once
#include <windows.h>
#include <winioctl.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <atomic>
#include <functional>
#include <cmath>

typedef unsigned long long u64;

// ---------------------------------------------------------------------------
// logic.cpp - pure helpers, covered by test.exe
// ---------------------------------------------------------------------------
extern wchar_t g_dec;   // decimal separator from the user locale
extern wchar_t g_grp;   // thousands separator from the user locale

std::wstring fmtFixed(double v, int decimals);
std::wstring fmtGrouped(u64 v);
std::wstring fmtSize(double bytes, int decimals = 1);  // "1,5 GB"
std::wstring fmtMB(double bytes);                      // "12,3 MB" (Processes memory column)
std::wstring fmtK(double bytes);                       // "12 345 K" (Details memory columns)
std::wstring fmtDiskRate(double bytesPerSec);          // "0,1 MB/s"
std::wstring fmtRate(double bytesPerSec);              // "120 KB/s" (performance page)
std::wstring fmtBits(double bitsPerSec);               // "120 Kbps"
std::wstring fmtPct(double pct, int decimals);         // "12,5%"
std::wstring fmtUptime(u64 seconds);                   // "1:02:03:04"
std::wstring fmtCpuTime(u64 t100ns);                   // "0:01:23"
double cpuPercent(u64 dBusy100ns, u64 dWall100ns, int ncpu);
double systemCpuPercent(u64 dIdle, u64 dKernel, u64 dUser);  // kernel time includes idle
double ratePerSec(u64 prev, u64 cur, double seconds);
bool containsNoCase(const std::wstring& hay, const std::wstring& needle);

struct History {
    static const int N = 61;  // one minute plus "now"
    float v[N] = {};
    int head = 0, count = 0;
    void push(float x) { v[head] = x; head = (head + 1) % N; if (count < N) count++; }
    float back(int i) const { return i < count ? v[(head - 1 - i + 2 * N) % N] : 0.f; }  // 0 = newest
    float maxv() const { float m = 0; for (int i = 0; i < count; i++) m = (std::max)(m, back(i)); return m; }
};

// Table rows form a tree: section headers (Apps, Background processes...) > groups > items.
struct Row {
    int kind = 2;                    // 0 section header, 1 group, 2 item
    std::wstring key;                // stable identity for selection and expansion
    DWORD pid = 0;                   // process id for process rows, else 0
    std::wstring iconPath;           // icon is looked up lazily when painted
    std::vector<std::wstring> text;  // one per column
    std::vector<double> num;         // sort key per column, NAN = sort by text
    std::vector<float> heat;         // 0..1 per column, empty or < 0 = no tint
    std::vector<Row> kids;
    bool dim = false;                // drawn in the secondary text colour
    wchar_t glyph = 0;               // icon-font glyph when there is no file icon
};
void sortRows(std::vector<Row>& rows, int col, bool desc);  // recursive, keeps section order
bool filterRows(std::vector<Row>& rows, const std::wstring& q);  // false when nothing is left

struct PNode { DWORD pid, ppid; u64 create; };
// All descendants of root, children before their parents (the order to end them in).
// A child must have started after its parent, so recycled parent ids are ignored.
std::vector<DWORD> descendants(const std::vector<PNode>& all, DWORD root, u64 rootCreate);

std::wstring commandExe(const std::wstring& cmd);  // program part of a Run-key command
bool approvalDisabled(const BYTE* d, DWORD n);    // StartupApproved value says disabled
void makeApproval(bool enabled, FILETIME now, BYTE out[12]);
// "pid_123_luid_0x0_0x1_phys_0_eng_0_engtype_3D" -> 123, "0x0_0x1_phys_0", "3D"
bool parseGpuInstance(const std::wstring& name, DWORD& pid, std::wstring& adapter, std::wstring& engtype);
// Splits a Run-dialog command into a file and its arguments.
void splitRunCommand(const std::wstring& cmd, const std::function<bool(const std::wstring&)>& exists,
                     std::wstring& file, std::wstring& args);

// ---------------------------------------------------------------------------
// sample.cpp - collecting process and system data
// ---------------------------------------------------------------------------
struct ProcMeta { std::wstring desc, company; };  // per executable path

struct Proc {
    DWORD pid = 0, ppid = 0;
    u64 create = 0;
    std::wstring name, path, user, cmdline;
    const ProcMeta* meta = nullptr;
    DWORD session = 0;
    LONG basePri = 0;
    int threads = 0, handles = 0, arch = 0;
    u64 privWs = 0, ws = 0, peakWs = 0, commit = 0, paged = 0, npaged = 0, faults = 0, cpuTime = 0;
    u64 ioRead = 0, ioWrite = 0, ioOther = 0;
    double cpu = 0, io = 0, gpu = 0;  // over the last interval
    bool suspended = false, hung = false, cmdDone = false;
    HWND wnd = nullptr;
    std::wstring title;
    unsigned seen = 0;
    const std::wstring& display() const { return meta && !meta->desc.empty() ? meta->desc : name; }
};

struct Disk {
    int index = 0;  // \\.\PhysicalDriveN
    std::wstring label, model, letters;
    bool ssd = false, system = false, havePrev = false;
    u64 capacity = 0;
    double active = 0, read = 0, write = 0, resp = 0;
    DISK_PERFORMANCE prev{};
    History hist, rHist, wHist;
};
struct Net {
    u64 luid = 0;
    std::wstring alias, desc, ipv4, ipv6;
    bool wifi = false;
    u64 inPrev = 0, outPrev = 0, speed = 0;
    double in = 0, out = 0;  // bits per second
    History inHist, outHist;
    unsigned seen = 0;
};
struct Gpu {
    std::wstring adapter, name;
    double util = 0;
    std::map<std::wstring, double> engines;
    std::map<std::wstring, History> engHist;
    History hist, dedHist, shHist;
    u64 dedUsed = 0, dedTotal = 0, shUsed = 0, shTotal = 0;
    unsigned seen = 0;
};
struct SysInfo {
    int ncpu = 1, cores = 0, sockets = 0;
    double cpu = 0, mhz = 0, baseMhz = 0;
    std::vector<double> core;
    History cpuHist;
    std::vector<History> coreHist;
    std::wstring cpuName;
    u64 l1 = 0, l2 = 0, l3 = 0;
    u64 memTotal = 0, memAvail = 0, commit = 0, commitLimit = 0, cache = 0, paged = 0, npaged = 0, installed = 0;
    History memHist;
    int procs = 0, threads = 0, handles = 0;
    u64 uptime = 0;
    double diskMax = 0, gpuMax = 0;
    std::vector<Disk> disks;
    std::vector<Net> nets;
    std::vector<Gpu> gpus;
    bool virt = false;
};

extern std::unordered_map<DWORD, Proc> g_procs;
extern SysInfo g_sys;
extern unsigned g_tick;  // sample counter
extern std::atomic<bool> g_perfVisible;  // the Performance page is showing (enables its extra queries)
extern bool g_elevated;
extern std::unordered_map<DWORD, std::vector<std::wstring>> g_svcByPid;  // display names

void sampleInit();
void sampleStart(HWND notify, UINT msg);  // starts the sampler thread; it posts msg after each sample
void sampleRequest();                // ask for one refresh of everything, returns at once
bool sampleAdopt();                  // UI thread: make the newest sample the g_ data above
void sampleWantPdh();                // start loading CPU speed and GPU counters (once, in the background)
int iconFor(const std::wstring& path);  // system small image list index
std::wstring userOfProcess(DWORD pid);
const std::wstring& commandLineOf(Proc& p);
std::wstring archName(int machine);
std::wstring versionString(const std::wstring& path, const wchar_t* field);

// ---------------------------------------------------------------------------
// pages.cpp - what each page lists, and the actions on it
// ---------------------------------------------------------------------------
enum Page { P_PROC, P_PERF, P_STARTUP, P_USERS, P_DETAILS, P_SERVICES, P_COUNT };

struct ColDef {
    const wchar_t* name;
    int width;      // at 96 DPI
    bool right;     // right aligned (numbers)
    bool visible;
};

std::vector<ColDef> pageColumns(int page);
void buildRows(int page, const std::vector<ColDef>& cols, std::vector<Row>& rows,
               std::vector<std::wstring>& headTop, std::vector<float>& headHeat);

struct StartupItem {
    std::wstring name, desc, publisher, command, exe, location, approvalKey, valueName;
    HKEY approvalRoot = nullptr;
    bool enabled = true, folder = false;
};
extern std::vector<StartupItem> g_startup;
void loadStartup();
bool setStartupEnabled(StartupItem& it, bool enable, std::wstring& err);

struct SvcItem {
    std::wstring name, display, group, startType;
    DWORD pid = 0, state = 0;
};
extern std::vector<SvcItem> g_services;
void loadServices();
void serviceControl(HWND notify, const std::wstring& name, int op);  // 0 start, 1 stop, 2 restart (async)

bool endProcess(DWORD pid, std::wstring& err);
bool endTree(DWORD pid, std::wstring& err);
bool setPriority(DWORD pid, DWORD cls, std::wstring& err);
DWORD getPriority(DWORD pid);
void openFileLocation(const std::wstring& path);
void showProperties(HWND owner, const std::wstring& path);
std::wstring lastErrorText(DWORD e);

// ---------------------------------------------------------------------------
// UI shared state (main.cpp)
// ---------------------------------------------------------------------------
struct Theme {
    bool dark;
    COLORREF bg, nav, text, sub, line, sel, hover, accent, edit, heatLo, heatHi;
};
extern Theme T;
extern UINT g_dpi;
inline int S(int x) { return MulDiv(x, (int)g_dpi, 96); }
// g_fontIcon / g_fontSmall are the Fluent (or MDL2) icon font; the rest are Segoe UI.
extern HFONT g_font, g_fontBold, g_fontIcon, g_fontTitle, g_fontBig, g_fontValue, g_fontSmall;
extern HIMAGELIST g_icons;
extern const COLORREF kCpuColor, kMemColor, kDiskColor, kNetColor, kGpuColor;
COLORREF blend(COLORREF a, COLORREF b, float t);
void fillRect(HDC dc, const RECT& r, COLORREF c);
void drawText(HDC dc, const std::wstring& s, RECT r, COLORREF c, HFONT f, UINT flags);

// table.cpp - a virtual, owner-drawn ListView showing a Row tree
struct Table {
    int page = 0;
    HWND lv = nullptr, hdr = nullptr;
    std::vector<ColDef> cols;
    std::vector<int> vis;                 // visible column indexes
    std::vector<Row> rows;                // filtered and sorted tree
    std::vector<const Row*> flat;         // what the list shows
    std::vector<int> depth;
    std::vector<const Row*> parentOf;
    std::vector<std::wstring> headTop;
    std::vector<float> headHeat;
    std::unordered_map<std::wstring, bool> expanded;
    int sortCol = -1;
    bool sortDesc = false;
    std::wstring filter, selKey;
    int hover = -1;
    bool restoring = false;

    void create(HWND parent, int page, int id);
    void refresh();                       // rebuild from the latest sample
    void resort();
    void columnsChanged();                // after visibility, DPI or font changes
    void syncWidths();                    // remember widths the user dragged
    void applyTheme();
    void draw(const DRAWITEMSTRUCT* d);
    void onColumnClick(int sub);
    void onSelChanged();
    const Row* sel() const;
    std::vector<DWORD> selPids() const;   // the process, or every process of a group
    void select(const std::wstring& key);
    void selectPid(DWORD pid);
    void toggle(int index);
    void copySelection(HWND owner) const;
    void headerMenu(POINT pt);
    void reflatten();
};
DWORD regInt(const wchar_t* name, DWORD def);
void regSetInt(const wchar_t* name, DWORD v);
bool regBin(const wchar_t* name, void* data, DWORD size);
void regSetBin(const wchar_t* name, const void* data, DWORD size);
void loadTableSettings(Table& t);
void saveTableSettings(const Table& t);

// perf.cpp
HWND createPerfView(HWND parent);
void perfUpdate();
void perfThemeChanged();

#define WM_APP_SERVICEDONE (WM_APP + 1)
#define WM_APP_SELECTPID   (WM_APP + 2)   // test and "Go to details" hook: wParam pid, lParam page
#define WM_APP_FIRSTSAMPLE (WM_APP + 3)
#define WM_APP_SAMPLED     (WM_APP + 4)
