// Collects process, CPU, memory, disk, network and GPU data once per refresh.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "app.h"
#include "nvml.h"
#include <winternl.h>
#include <psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <sddl.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <winioctl.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <intrin.h>

#pragma comment(lib, "ntdll")
#pragma comment(lib, "pdh")
#pragma comment(lib, "iphlpapi")
#pragma comment(lib, "version")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "ws2_32")

// What the UI shows. Only the UI thread touches these; sampleAdopt() swaps in each new snapshot.
std::unordered_map<DWORD, Proc> g_procs;
SysInfo g_sys;
unsigned g_tick = 0;
std::atomic<bool> g_perfVisible{ false };
bool g_elevated = false;
std::unordered_map<DWORD, std::vector<std::wstring>> g_svcByPid;

// The same data while it is being collected. Only the sampler thread touches these (after sampleInit).
static std::unordered_map<DWORD, Proc> w_procs;
static SysInfo w_sys;
static unsigned w_tick = 0;
static std::unordered_map<DWORD, std::vector<std::wstring>> w_svcByPid;

// The documented SYSTEM_PROCESS_INFORMATION hides most fields; this is the full x64 layout.
struct SPI {
    ULONG next, threads;
    LARGE_INTEGER privWs;
    ULONG hardFaults, threadsHigh;
    ULONGLONG cycles;
    LARGE_INTEGER create, user, kernel;
    UNICODE_STRING name;
    LONG basePri;
    HANDLE pid, ppid;
    ULONG handles, session;
    ULONG_PTR key;
    SIZE_T peakVirtual, virt;
    ULONG faults;
    SIZE_T peakWs, ws, qPeakPaged, qPaged, qPeakNp, qNp, pagefile, peakPagefile, privPages;
    LARGE_INTEGER readOps, writeOps, otherOps, readBytes, writeBytes, otherBytes;
};
struct STI {
    LARGE_INTEGER kernel, user, create;
    ULONG wait;
    PVOID start;
    HANDLE pid, tid;
    LONG pri, basePri;
    ULONG switches, state, waitReason;
};
static_assert(sizeof(SPI) == 256 && sizeof(STI) == 80, "x64 layout");
struct SPPI { LARGE_INTEGER idle, kernel, user, dpc, interrupt; ULONG interrupts; };

static std::vector<BYTE> s_buf;
static u64 s_lastWall = 0;
static u64 s_sysIdle, s_sysKernel, s_sysUser;
static std::vector<SPPI> s_cores;
static std::unordered_map<std::wstring, ProcMeta> s_meta;   // by lower-case path
static std::unordered_map<std::wstring, std::wstring> s_sidNames;
static PDH_HQUERY s_query, s_gpuQuery;
static PDH_HCOUNTER c_perf, c_gEng, c_gDed, c_gSh;
static int s_iconSize = 0;
static std::unordered_map<std::wstring, int> s_iconIdx;    // path -> image list index, UI thread only

static u64 nowWall() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (u64)((double)c.QuadPart * 1e7 / (double)f.QuadPart);
}
static u64 ft(const FILETIME& f) { return ((u64)f.dwHighDateTime << 32) | f.dwLowDateTime; }

std::wstring versionString(const std::wstring& path, const wchar_t* field) {
    DWORD dummy, n = GetFileVersionInfoSizeExW(FILE_VER_GET_NEUTRAL, path.c_str(), &dummy);
    if (!n) return L"";
    std::vector<BYTE> v(n);
    if (!GetFileVersionInfoExW(FILE_VER_GET_NEUTRAL, path.c_str(), 0, n, v.data())) return L"";
    struct LangCp { WORD lang, cp; } *tr = nullptr;
    UINT len = 0;
    std::vector<std::wstring> tries;
    if (VerQueryValueW(v.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &len) && len >= sizeof(LangCp)) {
        wchar_t b[64];
        swprintf(b, 64, L"\\StringFileInfo\\%04x%04x\\", tr->lang, tr->cp);
        tries.push_back(b);
    }
    tries.push_back(L"\\StringFileInfo\\040904b0\\");
    tries.push_back(L"\\StringFileInfo\\040904e4\\");
    for (auto& t : tries) {
        wchar_t* s = nullptr;
        if (VerQueryValueW(v.data(), (t + field).c_str(), (void**)&s, &len) && len > 1) {
            std::wstring r(s);
            while (!r.empty() && r.back() == L' ') r.pop_back();
            return r;
        }
    }
    return L"";
}

static const ProcMeta* metaFor(const std::wstring& path) {
    if (path.empty()) return nullptr;
    std::wstring k = path;
    CharLowerBuffW(k.data(), (DWORD)k.size());
    auto it = s_meta.find(k);
    if (it != s_meta.end()) return &it->second;
    ProcMeta& m = s_meta[k];
    m.desc = versionString(path, L"FileDescription");
    m.company = versionString(path, L"CompanyName");
    return &m;
}

// Our own image list at the current DPI: far lighter than the shell's system image list.
// Index 0 is the generic program icon.
int iconFor(const std::wstring& path) {
    int sz = S(16);
    if (!g_icons || s_iconSize != sz) {
        if (g_icons) ImageList_Destroy(g_icons);
        g_icons = ImageList_Create(sz, sz, ILC_COLOR32, 64, 64);
        s_iconSize = sz;
        s_iconIdx.clear();
        HICON g = nullptr;
        if (SUCCEEDED(LoadIconWithScaleDown(nullptr, IDI_APPLICATION, sz, sz, &g))) { ImageList_AddIcon(g_icons, g); DestroyIcon(g); }
    }
    if (path.empty()) return 0;
    auto [it, fresh] = s_iconIdx.try_emplace(path, 0);
    if (fresh) {
        HICON hi = nullptr;
        UINT id = 0;
        if (PrivateExtractIconsW(path.c_str(), 0, sz, sz, &hi, &id, 1, LR_DEFAULTCOLOR) == 1 && hi) {
            it->second = (std::max)(0, ImageList_AddIcon(g_icons, hi));
            DestroyIcon(hi);
        }
    }
    return it->second;
}

std::wstring userOfProcess(DWORD pid) {
    if (pid == 0 || pid == 4) return L"SYSTEM";
    std::wstring out;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), tok = nullptr;
    if (h && OpenProcessToken(h, TOKEN_QUERY, &tok)) {
        BYTE buf[256];
        DWORD n = 0;
        if (GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n)) {
            PSID sid = ((TOKEN_USER*)buf)->User.Sid;
            wchar_t* ss = nullptr;
            if (ConvertSidToStringSidW(sid, &ss)) {
                auto it = s_sidNames.find(ss);
                if (it != s_sidNames.end()) out = it->second;
                else {
                    wchar_t name[256], dom[256];
                    DWORD nn = 256, dn = 256;
                    SID_NAME_USE use;
                    out = LookupAccountSidW(nullptr, sid, name, &nn, dom, &dn, &use) ? name : ss;
                    s_sidNames[ss] = out;
                }
                LocalFree(ss);
            }
        }
        CloseHandle(tok);
    }
    if (h) CloseHandle(h);
    return out;
}

const std::wstring& commandLineOf(Proc& p) {
    if (p.cmdDone) return p.cmdline;
    p.cmdDone = true;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
    if (!h) return p.cmdline;
    ULONG n = 0;
    NtQueryInformationProcess(h, (PROCESSINFOCLASS)60 /*ProcessCommandLineInformation*/, nullptr, 0, &n);
    if (n) {
        std::vector<BYTE> b(n);
        if (NT_SUCCESS(NtQueryInformationProcess(h, (PROCESSINFOCLASS)60, b.data(), n, &n))) {
            auto* us = (UNICODE_STRING*)b.data();
            p.cmdline.assign(us->Buffer, us->Length / sizeof(wchar_t));
        }
    }
    CloseHandle(h);
    return p.cmdline;
}

std::wstring archName(int m) {
    switch (m) {
    case IMAGE_FILE_MACHINE_AMD64: return L"x64";
    case IMAGE_FILE_MACHINE_I386: return L"x86";
    case IMAGE_FILE_MACHINE_ARM64: return L"ARM64";
    case IMAGE_FILE_MACHINE_ARMNT: return L"ARM";
    default: return L"";
    }
}

// Things that never change for a process: path, description, user, architecture.
static void fillStatic(Proc& p) {
    if (p.pid == 0) { p.name = L"System Idle Process"; p.user = L"SYSTEM"; return; }
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
    if (h) {
        wchar_t path[MAX_PATH * 4];
        DWORD n = MAX_PATH * 4;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) p.path.assign(path, n);
        USHORT pm = 0, nm = 0;
        if (IsWow64Process2(h, &pm, &nm)) p.arch = pm == IMAGE_FILE_MACHINE_UNKNOWN ? nm : pm;
        CloseHandle(h);
    }
    if (p.path.empty() && p.pid == 4) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        p.path = std::wstring(sys) + L"\\ntoskrnl.exe";
    }
    if (!p.arch) { SYSTEM_INFO si; GetNativeSystemInfo(&si); p.arch = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? IMAGE_FILE_MACHINE_ARM64 : IMAGE_FILE_MACHINE_AMD64; }
    p.meta = metaFor(p.path);
    p.user = userOfProcess(p.pid);
}

// ---- windows -> apps ------------------------------------------------------

static BOOL CALLBACK findCore(HWND h, LPARAM lp) {
    wchar_t cls[64];
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Windows.UI.Core.CoreWindow")) { *(HWND*)lp = h; return FALSE; }
    return TRUE;
}

static BOOL CALLBACK onWindow(HWND h, LPARAM) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
    int cloaked = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return TRUE;
    wchar_t cls[64], title[256];
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd")) return TRUE;
    if (!GetWindowTextW(h, title, 256)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!wcscmp(cls, L"ApplicationFrameWindow")) {  // UWP: the frame belongs to ApplicationFrameHost
        HWND core = nullptr;
        EnumChildWindows(h, findCore, (LPARAM)&core);
        if (core) GetWindowThreadProcessId(core, &pid);
    }
    auto it = w_procs.find(pid);
    if (it != w_procs.end() && !it->second.wnd) {
        it->second.wnd = h;
        it->second.title = title;
        it->second.hung = IsHungAppWindow(h) != 0;
    }
    return TRUE;
}

// ---- static machine info --------------------------------------------------

static void cpuStatic() {
    SysInfo& s = w_sys;
    s.ncpu = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    HKEY k;
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k)) {
        wchar_t name[128];
        DWORD n = sizeof name, mhz = 0, mn = sizeof mhz;
        if (!RegQueryValueExW(k, L"ProcessorNameString", nullptr, nullptr, (BYTE*)name, &n)) {
            s.cpuName = name;
            while (!s.cpuName.empty() && s.cpuName.back() == L' ') s.cpuName.pop_back();
        }
        if (!RegQueryValueExW(k, L"~MHz", nullptr, nullptr, (BYTE*)&mhz, &mn)) s.baseMhz = mhz;
        RegCloseKey(k);
    }
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    std::vector<BYTE> b(len);
    if (GetLogicalProcessorInformationEx(RelationAll, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)b.data(), &len)) {
        for (DWORD off = 0; off < len;) {
            auto* e = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(b.data() + off);
            if (e->Relationship == RelationProcessorCore) s.cores++;
            else if (e->Relationship == RelationProcessorPackage) s.sockets++;
            else if (e->Relationship == RelationCache) {
                if (e->Cache.Level == 1) s.l1 += e->Cache.CacheSize;
                else if (e->Cache.Level == 2) s.l2 += e->Cache.CacheSize;
                else if (e->Cache.Level == 3) s.l3 += e->Cache.CacheSize;
            }
            off += e->Size;
        }
    }
    // With Hyper-V running the firmware flag reads false, but virtualization is plainly on.
    int regs[4];
    __cpuid(regs, 1);
    s.virt = IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED) || (regs[2] & (1 << 31));
    ULONGLONG kb = 0;
    if (GetPhysicallyInstalledSystemMemory(&kb)) s.installed = kb * 1024;
    s.coreHist.resize(s.ncpu);
    s.core.resize(s.ncpu);
}

// Opening a physical disk with no access rights is allowed for standard users and enough for queries.
static HANDLE openDisk(int idx) {
    wchar_t dev[64];
    swprintf(dev, 64, L"\\\\.\\PhysicalDrive%d", idx);
    return CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
}

// "C: E:" - the drive letters whose volumes live on disk idx.
static std::wstring diskLetters(int idx) {
    std::wstring out;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask >> i & 1)) continue;
        wchar_t vol[] = L"\\\\.\\A:";
        vol[4] = (wchar_t)(L'A' + i);
        HANDLE h = CreateFileW(vol, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        BYTE buf[sizeof(VOLUME_DISK_EXTENTS) + 8 * sizeof(DISK_EXTENT)];
        DWORD n;
        if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf, sizeof buf, &n, nullptr)) {
            auto* e = (VOLUME_DISK_EXTENTS*)buf;
            for (DWORD k = 0; k < e->NumberOfDiskExtents; k++)
                if ((int)e->Extents[k].DiskNumber == idx) { if (!out.empty()) out += L' '; out += vol + 4; break; }
        }
        CloseHandle(h);
    }
    return out;
}

static void diskStatic(Disk& d) {
    d.letters = diskLetters(d.index);
    d.label = L"Disk " + std::to_wstring(d.index) + (d.letters.empty() ? L"" : L" (" + d.letters + L")");
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    d.system = d.letters.find(std::wstring(win, 2)) != std::wstring::npos;
    HANDLE h = openDisk(d.index);
    if (h == INVALID_HANDLE_VALUE) return;
    STORAGE_PROPERTY_QUERY q{ StorageDeviceProperty, PropertyStandardQuery };
    BYTE buf[1024] = {};
    DWORD n = 0;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf, &n, nullptr)) {
        auto* sd = (STORAGE_DEVICE_DESCRIPTOR*)buf;
        auto str = [&](DWORD off) {
            std::string s = off && off < n ? std::string((char*)buf + off) : std::string();
            size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);  // fields are space padded
        };
        std::string m = str(sd->VendorIdOffset), p = str(sd->ProductIdOffset);
        m = m.empty() || p.compare(0, m.size(), m) == 0 ? p : m + " " + p;
        d.model.assign(m.begin(), m.end());
    }
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &sp, sizeof sp, &n, nullptr))
        d.ssd = !sp.IncursSeekPenalty;
    DISK_GEOMETRY_EX g{};
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &g, sizeof g, &n, nullptr))
        d.capacity = (u64)g.DiskSize.QuadPart;
    CloseHandle(h);
}

static void gpuStatic(std::vector<Gpu>& gpus) {
    HMODULE dx = LoadLibraryW(L"dxgi.dll");
    if (!dx) return;
    auto create = (HRESULT(WINAPI*)(REFIID, void**))GetProcAddress(dx, "CreateDXGIFactory1");
    IDXGIFactory1* f = nullptr;
    if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), (void**)&f))) {
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                wchar_t k[64];
                swprintf(k, 64, L"0x%08X_0x%08X_phys_0", (unsigned)d.AdapterLuid.HighPart, (unsigned)d.AdapterLuid.LowPart);
                bool dup = false;
                for (auto& g : gpus) dup |= g.adapter == k;
                if (!dup) {
                    Gpu g;
                    g.adapter = k;
                    g.name = d.Description;
                    g.dedTotal = d.DedicatedVideoMemory;
                    g.shTotal = d.SharedSystemMemory;
                    gpus.push_back(std::move(g));
                }
            }
            a->Release();
        }
        f->Release();
    }
    FreeLibrary(dx);
}

void sampleInit() {
    HANDLE tok;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        TOKEN_ELEVATION e{};
        DWORD n;
        if (GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n)) g_elevated = e.TokenIsElevated != 0;
        CloseHandle(tok);
    }
    cpuStatic();
    g_sys = w_sys;
}

// PDH (performance counters) costs ~6 MB and a few hundred ms to start, so it is only loaded, on a
// worker thread, once something on screen needs CPU speed or GPU figures.
static std::atomic<int> s_pdhState{ 0 };  // 0 off, 1 loading, 2 ready
static std::vector<Gpu> s_newGpus;
static bool s_gpusAdopted = false;

void sampleWantPdh() {
    int expected = 0;
    if (!s_pdhState.compare_exchange_strong(expected, 1)) return;
    std::thread([] {
        // English counter names work on every display language.
        if (!PdhOpenQueryW(nullptr, 0, &s_query)) {
            PdhAddEnglishCounterW(s_query, L"\\Processor Information(_Total)\\% Processor Performance", 0, &c_perf);
            PdhCollectQueryData(s_query);
        }
        gpuStatic(s_newGpus);
        nvmlOpen();  // loads the NVIDIA driver's library here, off the UI thread
        if (!s_newGpus.empty() && !PdhOpenQueryW(nullptr, 0, &s_gpuQuery)) {
            PdhAddEnglishCounterW(s_gpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c_gEng);
            PdhAddEnglishCounterW(s_gpuQuery, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &c_gDed);
            PdhAddEnglishCounterW(s_gpuQuery, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &c_gSh);
            PdhCollectQueryData(s_gpuQuery);
        }
        s_pdhState = 2;
    }).detach();
}

static void readArray(PDH_HCOUNTER c, const std::function<void(const wchar_t*, double)>& f) {
    if (!c) return;
    static std::vector<BYTE> buf;
    DWORD size = 0, n = 0;
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &n, nullptr) != PDH_MORE_DATA) return;
    buf.resize(size);
    auto* it = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &n, it)) return;
    for (DWORD i = 0; i < n; i++)
        if (it[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || it[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
            f(it[i].szName, it[i].FmtValue.doubleValue);
}

static void sampleDisks(double secs) {
    if (w_tick % 30 == 1) {  // look for added or removed disks now and then
        std::vector<Disk> found;
        for (int i = 0; i < 32; i++) {
            HANDLE h = openDisk(i);
            if (h == INVALID_HANDLE_VALUE) continue;
            CloseHandle(h);
            auto it = std::find_if(w_sys.disks.begin(), w_sys.disks.end(), [&](const Disk& d) { return d.index == i; });
            if (it != w_sys.disks.end()) { found.push_back(std::move(*it)); continue; }
            Disk d;
            d.index = i;
            diskStatic(d);
            found.push_back(std::move(d));
        }
        w_sys.disks.swap(found);
    }
    w_sys.diskMax = 0;
    for (auto& d : w_sys.disks) {
        HANDLE h = openDisk(d.index);
        DISK_PERFORMANCE p{};
        DWORD n;
        bool ok = h != INVALID_HANDLE_VALUE && DeviceIoControl(h, IOCTL_DISK_PERFORMANCE, nullptr, 0, &p, sizeof p, &n, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (ok && d.havePrev) {
            u64 dq = (u64)(p.QueryTime.QuadPart - d.prev.QueryTime.QuadPart);
            u64 di = (u64)(p.IdleTime.QuadPart - d.prev.IdleTime.QuadPart);
            d.active = dq ? std::clamp(100.0 - 100.0 * (double)di / (double)dq, 0.0, 100.0) : 0;
            d.read = ratePerSec((u64)d.prev.BytesRead.QuadPart, (u64)p.BytesRead.QuadPart, secs);
            d.write = ratePerSec((u64)d.prev.BytesWritten.QuadPart, (u64)p.BytesWritten.QuadPart, secs);
            u64 ops = (u64)(p.ReadCount - d.prev.ReadCount) + (u64)(p.WriteCount - d.prev.WriteCount);
            u64 busy = (u64)(p.ReadTime.QuadPart - d.prev.ReadTime.QuadPart) + (u64)(p.WriteTime.QuadPart - d.prev.WriteTime.QuadPart);
            d.resp = ops ? (double)busy / (double)ops / 10000.0 : 0;  // 100 ns units -> ms
        }
        if (ok) { d.prev = p; d.havePrev = true; }
        d.hist.push((float)d.active);
        d.rHist.push((float)d.read);
        d.wHist.push((float)d.write);
        w_sys.diskMax = (std::max)(w_sys.diskMax, d.active);
    }
}

static void sampleGpu() {
    if (!s_gpuQuery) return;
    std::unordered_map<std::wstring, std::map<std::wstring, double>> perAdapter;
    std::unordered_map<DWORD, std::map<std::wstring, double>> perPid;
    readArray(c_gEng, [&](const wchar_t* n, double x) {
        DWORD pid;
        std::wstring ad, et;
        if (!parseGpuInstance(n, pid, ad, et)) return;
        perAdapter[ad][et] += x;
        perPid[pid][et] += x;
    });
    for (auto& [pid, m] : perPid) {
        auto it = w_procs.find(pid);
        if (it == w_procs.end()) continue;
        double mx = 0;
        for (auto& [k, x] : m) mx = (std::max)(mx, x);
        it->second.gpu = (std::min)(mx, 100.0);
    }
    // NVIDIA: CUDA work is invisible to the counters above, so add NVML's figures as a "CUDA" engine.
    static std::vector<NvGpu> nv;
    nvmlRead(nv);
    std::unordered_map<std::wstring, double> cuda;  // adapter -> %
    int nvAdapters = 0;
    for (auto& g : w_sys.gpus) nvAdapters += g.name.rfind(L"NVIDIA", 0) == 0;
    for (auto& d : nv) {
        const Gpu* match = nullptr;
        for (auto& g : w_sys.gpus) if (g.name == d.name) match = &g;
        if (!match && nvAdapters == 1 && nv.size() == 1)
            for (auto& g : w_sys.gpus) if (g.name.rfind(L"NVIDIA", 0) == 0) match = &g;
        if (match) cuda[match->adapter] = d.util;
        for (auto& [pid, sm] : d.procs) {
            auto it = w_procs.find(pid);
            if (it != w_procs.end()) it->second.gpu = (std::max)(it->second.gpu, (double)(std::min)(sm, 100u));
        }
    }
    auto mem = [](const wchar_t* n) { return wcsncmp(n, L"luid_", 5) ? std::wstring(n) : std::wstring(n + 5); };
    readArray(c_gDed, [&](const wchar_t* n, double x) { for (auto& g : w_sys.gpus) if (g.adapter == mem(n)) g.dedUsed = (u64)x; });
    readArray(c_gSh, [&](const wchar_t* n, double x) { for (auto& g : w_sys.gpus) if (g.adapter == mem(n)) g.shUsed = (u64)x; });
    w_sys.gpuMax = 0;
    for (auto& g : w_sys.gpus) {
        g.engines = perAdapter[g.adapter];
        if (auto c = cuda.find(g.adapter); c != cuda.end()) g.engines[L"CUDA"] = c->second;
        g.util = 0;
        for (auto& [k, x] : g.engines) g.util = (std::max)(g.util, (std::min)(x, 100.0));
        for (auto& [k, x] : g.engines) g.engHist[k];  // engines seen once keep a history
        for (auto& [k, h] : g.engHist) { auto it = g.engines.find(k); h.push(it == g.engines.end() ? 0.f : (float)(std::min)(it->second, 100.0)); }
        g.hist.push((float)g.util);
        g.dedHist.push((float)g.dedUsed);
        g.shHist.push((float)g.shUsed);
        w_sys.gpuMax = (std::max)(w_sys.gpuMax, g.util);
    }
}

static void netAddresses() {
    ULONG size = 16384;
    std::vector<BYTE> b;
    ULONG r;
    do {
        b.resize(size);
        r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                 (IP_ADAPTER_ADDRESSES*)b.data(), &size);
    } while (r == ERROR_BUFFER_OVERFLOW);
    if (r) return;
    for (auto* a = (IP_ADAPTER_ADDRESSES*)b.data(); a; a = a->Next) {
        for (auto& n : w_sys.nets) {
            if (n.luid != a->Luid.Value) continue;
            n.ipv4.clear(); n.ipv6.clear();
            for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
                wchar_t s[64];
                auto* sa = u->Address.lpSockaddr;
                bool v4 = sa->sa_family == AF_INET;
                if (!InetNtopW(sa->sa_family, v4 ? (void*)&((sockaddr_in*)sa)->sin_addr : (void*)&((sockaddr_in6*)sa)->sin6_addr, s, 64)) continue;
                std::wstring& dst = v4 ? n.ipv4 : n.ipv6;
                if (dst.empty() || (!wcsncmp(dst.c_str(), L"fe80", 4) && wcsncmp(s, L"fe80", 4))) dst = s;  // prefer a global address
            }
        }
    }
}

static void netRow(const MIB_IF_ROW2& r, double secs, bool& added) {
    if (!r.InterfaceAndOperStatusFlags.HardwareInterface || r.InterfaceAndOperStatusFlags.FilterInterface) return;
    if (r.Type != IF_TYPE_ETHERNET_CSMACD && r.Type != IF_TYPE_IEEE80211) return;
    if (r.OperStatus != IfOperStatusUp) return;
    Net* n = nullptr;
    for (auto& x : w_sys.nets) if (x.luid == r.InterfaceLuid.Value) n = &x;
    if (!n) {
        Net x;
        x.luid = r.InterfaceLuid.Value;
        x.alias = r.Alias;
        x.desc = r.Description;
        x.wifi = r.Type == IF_TYPE_IEEE80211;
        x.inPrev = r.InOctets;
        x.outPrev = r.OutOctets;
        w_sys.nets.push_back(std::move(x));
        n = &w_sys.nets.back();
        added = true;
    }
    n->in = ratePerSec(n->inPrev, r.InOctets, secs) * 8;
    n->out = ratePerSec(n->outPrev, r.OutOctets, secs) * 8;
    n->inPrev = r.InOctets;
    n->outPrev = r.OutOctets;
    n->speed = r.ReceiveLinkSpeed;
    n->seen = w_tick;
}

static void sampleNet(double secs) {
    bool added = false;
    if (w_tick % 30 == 1) {  // the full table is slow (several ms); look for new adapters only now and then
        MIB_IF_TABLE2* t = nullptr;
        if (GetIfTable2(&t)) return;
        for (ULONG i = 0; i < t->NumEntries; i++) netRow(t->Table[i], secs, added);
        FreeMibTable(t);
    } else {
        for (size_t i = 0; i < w_sys.nets.size(); i++) {
            MIB_IF_ROW2 r{};
            r.InterfaceLuid.Value = w_sys.nets[i].luid;
            if (!GetIfEntry2(&r)) netRow(r, secs, added);
        }
    }
    w_sys.nets.erase(std::remove_if(w_sys.nets.begin(), w_sys.nets.end(), [](const Net& n) { return n.seen != w_tick; }), w_sys.nets.end());
    for (auto& n : w_sys.nets) { n.inHist.push((float)n.in); n.outHist.push((float)n.out); }
    if (added || w_tick % 30 == 0) netAddresses();
}

static void refreshServiceMap() {
    w_svcByPid.clear();
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return;
    DWORD need = 0, count = 0, resume = 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, nullptr, 0, &need, &count, &resume, nullptr);
    std::vector<BYTE> b(need + 4096);
    resume = 0;
    if (EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, b.data(), (DWORD)b.size(), &need, &count, &resume, nullptr)) {
        auto* s = (ENUM_SERVICE_STATUS_PROCESSW*)b.data();
        for (DWORD i = 0; i < count; i++)
            if (s[i].ServiceStatusProcess.dwProcessId) w_svcByPid[s[i].ServiceStatusProcess.dwProcessId].push_back(s[i].lpDisplayName);
    }
    CloseServiceHandle(scm);
}

static void sampleNow() {
    w_tick++;
    u64 wall = nowWall();
    double secs = s_lastWall ? (wall - s_lastWall) / 1e7 : 0;
    u64 dWall = s_lastWall ? wall - s_lastWall : 0;
    s_lastWall = wall;
    SysInfo& s = w_sys;

    // Processes
    ULONG need = 0;
    if (s_buf.empty()) s_buf.resize(1 << 20);
    NTSTATUS st;
    while ((st = NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)5, s_buf.data(), (ULONG)s_buf.size(), &need)) == (NTSTATUS)0xC0000004L)
        s_buf.resize(need + (64 << 10));
    s.procs = s.threads = s.handles = 0;
    bool newHost = false;
    if (NT_SUCCESS(st)) {
        for (BYTE* at = s_buf.data();;) {
            auto* e = (SPI*)at;
            DWORD pid = (DWORD)(ULONG_PTR)e->pid;
            Proc& p = w_procs[pid];
            if (p.seen && p.create != (u64)e->create.QuadPart) p = Proc();  // pid was reused
            bool fresh = !p.seen;
            u64 cpuT = (u64)e->kernel.QuadPart + (u64)e->user.QuadPart;
            u64 io = (u64)e->readBytes.QuadPart + (u64)e->writeBytes.QuadPart;
            if (!fresh && dWall) {
                p.cpu = cpuPercent(cpuT - (std::min)(cpuT, p.cpuTime), dWall, s.ncpu);
                p.io = ratePerSec(p.ioRead + p.ioWrite, io, secs);
            }
            p.pid = pid;
            p.ppid = (DWORD)(ULONG_PTR)e->ppid;
            p.create = (u64)e->create.QuadPart;
            p.cpuTime = cpuT;
            p.ioRead = (u64)e->readBytes.QuadPart;
            p.ioWrite = (u64)e->writeBytes.QuadPart;
            p.ioOther = (u64)e->otherBytes.QuadPart;
            p.threads = (int)e->threads;
            p.handles = (int)e->handles;
            p.session = e->session;
            p.basePri = e->basePri;
            p.privWs = (u64)e->privWs.QuadPart;
            p.ws = e->ws;
            p.peakWs = e->peakWs;
            p.commit = e->privPages;
            p.paged = e->qPaged;
            p.npaged = e->qNp;
            p.faults = e->faults;
            p.gpu = 0;
            p.wnd = nullptr;
            if (fresh) {
                p.name.assign(e->name.Buffer ? e->name.Buffer : L"", e->name.Length / sizeof(wchar_t));
                if (pid == 4 && p.name.empty()) p.name = L"System";
                fillStatic(p);
                newHost |= !_wcsicmp(p.name.c_str(), L"svchost.exe");
            }
            auto* th = (STI*)(at + sizeof(SPI));
            bool susp = e->threads > 0;
            for (ULONG i = 0; i < e->threads && susp; i++) susp = th[i].state == 5 && th[i].waitReason == 5;
            p.suspended = susp && pid > 4;
            p.seen = w_tick;
            if (pid) { s.procs++; s.threads += (int)e->threads; s.handles += (int)e->handles; }
            if (!e->next) break;
            at += e->next;
        }
    }
    for (auto it = w_procs.begin(); it != w_procs.end();) it = it->second.seen != w_tick ? w_procs.erase(it) : std::next(it);
    EnumWindows(onWindow, 0);
    if (newHost || w_tick % 30 == 1) refreshServiceMap();  // services can also start in an existing host

    // CPU
    FILETIME fi, fk, fu;
    GetSystemTimes(&fi, &fk, &fu);
    if (w_tick > 1) s.cpu = systemCpuPercent(ft(fi) - s_sysIdle, ft(fk) - s_sysKernel, ft(fu) - s_sysUser);
    s_sysIdle = ft(fi); s_sysKernel = ft(fk); s_sysUser = ft(fu);
    s.cpuHist.push((float)s.cpu);
    std::vector<SPPI> cores(s.ncpu);
    if (NT_SUCCESS(NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)8, cores.data(), (ULONG)(cores.size() * sizeof(SPPI)), &need))) {
        int n = (std::min)((int)(need / sizeof(SPPI)), s.ncpu);
        for (int i = 0; i < n; i++) {
            if (!s_cores.empty())
                s.core[i] = systemCpuPercent(cores[i].idle.QuadPart - s_cores[i].idle.QuadPart,
                                             cores[i].kernel.QuadPart - s_cores[i].kernel.QuadPart,
                                             cores[i].user.QuadPart - s_cores[i].user.QuadPart);
            s.coreHist[i].push((float)s.core[i]);
        }
        s_cores = cores;
    }

    // Memory
    MEMORYSTATUSEX ms{ sizeof ms };
    GlobalMemoryStatusEx(&ms);
    s.memTotal = ms.ullTotalPhys;
    s.memAvail = ms.ullAvailPhys;
    PERFORMANCE_INFORMATION pi{ sizeof pi };
    if (g_perfVisible && GetPerformanceInfo(&pi, sizeof pi)) {  // slow-ish, and only the Memory page shows it
        s.commit = (u64)pi.CommitTotal * pi.PageSize;
        s.commitLimit = (u64)pi.CommitLimit * pi.PageSize;
        s.cache = (u64)pi.SystemCache * pi.PageSize;
        s.paged = (u64)pi.KernelPaged * pi.PageSize;
        s.npaged = (u64)pi.KernelNonpaged * pi.PageSize;
    }
    s.memHist.push((float)(s.memTotal - s.memAvail));
    s.uptime = GetTickCount64() / 1000;

    sampleDisks(secs);
    if (s_pdhState == 2) {
        if (!s_gpusAdopted) { w_sys.gpus = std::move(s_newGpus); s_gpusAdopted = true; }
        PDH_FMT_COUNTERVALUE v;
        if (s_query && !PdhCollectQueryData(s_query) && !PdhGetFormattedCounterValue(c_perf, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &v)
            && v.doubleValue > 0 && s.baseMhz)
            s.mhz = s.baseMhz * v.doubleValue / 100;
        if (s_gpuQuery) { PdhCollectQueryData(s_gpuQuery); sampleGpu(); }
    }
    sampleNet(secs);
}

// ---- sampler thread -------------------------------------------------------
// Sampling takes ~5 ms on an idle machine but hundreds when every core is busy, so it must never
// run on the UI thread. The sampler publishes a copy; the UI swaps it in when told.

struct Snapshot {
    std::unordered_map<DWORD, Proc> procs;
    SysInfo sys;
    std::unordered_map<DWORD, std::vector<std::wstring>> svc;
    unsigned tick = 0;
};
static std::mutex s_snapLock;
static Snapshot s_snap;
static bool s_snapNew = false;
static HANDLE s_wake;

void sampleStart(HWND notify, UINT msg) {
    s_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread([notify, msg] {
        for (;;) {
            WaitForSingleObject(s_wake, INFINITE);
            sampleNow();
            Snapshot n{ w_procs, w_sys, w_svcByPid, w_tick };
            {
                std::lock_guard g(s_snapLock);
                std::swap(s_snap, n);
                s_snapNew = true;
            }
            PostMessageW(notify, msg, 0, 0);
        }
    }).detach();
}

void sampleRequest() { SetEvent(s_wake); }  // requests made while one is running collapse into one

bool sampleAdopt() {
    Snapshot n;
    {
        std::lock_guard g(s_snapLock);
        if (!s_snapNew) return false;
        std::swap(s_snap, n);
        s_snapNew = false;
    }
    for (auto& [pid, p] : n.procs) {  // command lines are read on demand by the UI; keep them
        auto old = g_procs.find(pid);
        if (old == g_procs.end() || !old->second.cmdDone || old->second.create != p.create) continue;
        p.cmdline = std::move(old->second.cmdline);
        p.cmdDone = true;
    }
    g_procs.swap(n.procs);
    std::swap(g_sys, n.sys);
    g_svcByPid.swap(n.svc);
    g_tick = n.tick;
    return true;
}
