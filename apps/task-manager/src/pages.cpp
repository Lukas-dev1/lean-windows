// What each page lists (as Row trees), plus the data and actions behind Startup apps and Services.
#include "app.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <wtsapi32.h>
#include <thread>
#include <algorithm>

#pragma comment(lib, "wtsapi32")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "ole32")

std::vector<StartupItem> g_startup;
std::vector<SvcItem> g_services;

std::vector<ColDef> pageColumns(int page) {
    switch (page) {
    case P_PROC:
        return { { L"Name", 280, false, true }, { L"Status", 110, false, true }, { L"CPU", 72, true, true },
                 { L"Memory", 92, true, true }, { L"Disk", 82, true, true }, { L"GPU", 72, true, false },
                 { L"PID", 64, true, false }, { L"Process name", 150, false, false }, { L"Publisher", 170, false, false },
                 { L"Type", 140, false, false }, { L"Command line", 320, false, false } };
    case P_DETAILS:
        return { { L"Name", 190, false, true }, { L"PID", 64, true, true }, { L"Status", 100, false, true },
                 { L"User name", 110, false, true }, { L"CPU", 50, true, true },
                 { L"Memory (active private working set)", 110, true, true }, { L"Architecture", 90, false, true },
                 { L"Description", 260, false, true }, { L"Session ID", 76, true, false }, { L"Threads", 70, true, false },
                 { L"Handles", 70, true, false }, { L"Base priority", 100, false, false }, { L"CPU time", 90, true, false },
                 { L"Working set (memory)", 110, true, false }, { L"Peak working set (memory)", 110, true, false },
                 { L"Commit size", 100, true, false }, { L"Paged pool", 90, true, false }, { L"NP pool", 80, true, false },
                 { L"Page faults", 100, true, false }, { L"I/O read bytes", 110, true, false },
                 { L"I/O write bytes", 110, true, false }, { L"I/O other bytes", 110, true, false },
                 { L"Image path name", 300, false, false }, { L"Command line", 320, false, false },
                 { L"GPU", 50, true, false }, { L"Parent PID", 80, true, false }, { L"Disk", 80, true, false } };
    case P_USERS:
        return { { L"User", 300, false, true }, { L"Status", 110, false, true }, { L"CPU", 72, true, true },
                 { L"Memory", 92, true, true }, { L"Disk", 82, true, true }, { L"GPU", 72, true, false } };
    case P_SERVICES:
        return { { L"Name", 190, false, true }, { L"PID", 64, true, true }, { L"Description", 320, false, true },
                 { L"Status", 100, false, true }, { L"Group", 190, false, true }, { L"Startup type", 140, false, false } };
    case P_STARTUP:
        return { { L"Name", 260, false, true }, { L"Publisher", 220, false, true }, { L"Status", 100, false, true },
                 { L"Startup impact", 120, false, true }, { L"Startup type", 100, false, false },
                 { L"Command line", 360, false, false }, { L"Location", 300, false, false } };
    }
    return {};
}

// ---- helpers ----------------------------------------------------------------

static std::wstring cpuText(double v) { return v < 0.05 ? L"0%" : fmtPct(v, 1); }

static std::wstring lower(std::wstring s) { CharLowerBuffW(s.data(), (DWORD)s.size()); return s; }

static Row mkRow(int kind, const std::wstring& key, size_t ncols) {
    Row r;
    r.kind = kind;
    r.key = key;
    r.text.resize(ncols);
    r.num.assign(ncols, NAN);
    return r;
}

struct Load { double cpu = 0, mem = 0, io = 0, gpu = 0; };

static void putLoad(Row& r, const Load& l, int c0, bool heat) {
    r.text[c0] = cpuText(l.cpu);          r.num[c0] = l.cpu;
    r.text[c0 + 1] = fmtMB(l.mem);        r.num[c0 + 1] = l.mem;
    r.text[c0 + 2] = fmtDiskRate(l.io);   r.num[c0 + 2] = l.io;
    r.text[c0 + 3] = cpuText(l.gpu);      r.num[c0 + 3] = l.gpu;
    if (!heat) return;
    r.heat.assign(r.text.size(), -1.f);
    double memTotal = g_sys.memTotal ? (double)g_sys.memTotal : 1;
    r.heat[c0] = (float)(l.cpu / 100);
    r.heat[c0 + 1] = (float)(std::min)(1.0, l.mem / memTotal * 4);  // a quarter of RAM is "hot"
    r.heat[c0 + 2] = (float)(std::min)(1.0, l.io / (50.0 * 1048576));
    r.heat[c0 + 3] = (float)(l.gpu / 100);
}

static Load loadOf(const Proc& p) { return { p.cpu, (double)p.privWs, p.io, p.gpu }; }
static void add(Load& a, const Load& b) { a.cpu += b.cpu; a.mem += b.mem; a.io += b.io; a.gpu += b.gpu; }

static std::wstring statusOf(const Proc& p, bool details) {
    if (p.suspended) return L"Suspended";
    if (p.hung) return L"Not responding";
    return details ? L"Running" : L"";
}

static std::wstring procName(const Proc& p) {
    if (!_wcsicmp(p.name.c_str(), L"svchost.exe")) {  // like Task Manager: name the service it hosts
        auto it = g_svcByPid.find(p.pid);
        if (it != g_svcByPid.end() && !it->second.empty())
            return L"Service Host: " + it->second[0] + (it->second.size() > 1 ? L" (" + std::to_wstring(it->second.size()) + L")" : L"");
    }
    return p.display();
}

static void headerTotals(std::vector<std::wstring>& top, std::vector<float>& heat, int c0) {
    double mem = g_sys.memTotal ? 100.0 * (double)(g_sys.memTotal - g_sys.memAvail) / (double)g_sys.memTotal : 0;
    double v[4] = { g_sys.cpu, mem, g_sys.diskMax, g_sys.gpuMax };
    for (int i = 0; i < 4; i++) {
        top[c0 + i] = fmtPct(v[i], 0);
        heat[c0 + i] = (float)(v[i] / 100);
    }
}

// ---- Processes ------------------------------------------------------------------

static void buildProcesses(std::vector<Row>& rows, const std::vector<ColDef>& cols) {
    static std::wstring winDir = [] { wchar_t w[MAX_PATH]; GetWindowsDirectoryW(w, MAX_PATH); return lower(w) + L"\\"; }();
    size_t nc = cols.size();
    std::map<std::wstring, std::vector<Proc*>> groups;
    for (auto& [pid, p] : g_procs) {
        if (!pid) continue;  // the idle process is only listed in Details
        std::wstring k = !_wcsicmp(p.name.c_str(), L"svchost.exe") ? L"pid:" + std::to_wstring(pid)
                         : p.path.empty() ? L"name:" + lower(p.name) : lower(p.path);
        groups[k].push_back(&p);
    }
    static const wchar_t* catName[] = { L"Apps", L"Background processes", L"Windows processes" };
    static const wchar_t* typeName[] = { L"App", L"Background process", L"Windows process" };
    std::vector<Row> cats[3];
    bool wantCmd = cols[10].visible;
    for (auto& [k, list] : groups) {
        std::sort(list.begin(), list.end(), [](Proc* a, Proc* b) { return a->create < b->create; });
        bool windowed = false;
        for (auto* p : list) windowed |= p->wnd != nullptr;
        Proc& first = *list[0];
        std::wstring pl = lower(first.path);
        int cat = windowed ? 0 : (first.path.empty() || first.pid == 4 || pl.compare(0, winDir.size(), winDir) == 0) ? 2 : 1;
        auto fill = [&](Row& r, Proc& p, const std::wstring& name) {
            r.pid = p.pid;
            r.iconPath = p.path;
            r.text[0] = name;
            r.text[1] = statusOf(p, false);
            r.dim = p.suspended;
            r.text[6] = std::to_wstring(p.pid); r.num[6] = p.pid;
            r.text[7] = p.name;
            r.text[8] = p.meta ? p.meta->company : L"";
            r.text[9] = typeName[cat];
            if (wantCmd) r.text[10] = commandLineOf(p);
        };
        if (list.size() == 1) {
            Row r = mkRow(2, L"p" + std::to_wstring(first.pid), nc);
            fill(r, first, procName(first));
            putLoad(r, loadOf(first), 2, true);
            cats[cat].push_back(std::move(r));
            continue;
        }
        Row g = mkRow(1, L"g" + k, nc);
        Load sum;
        bool hung = false, allSusp = true;
        for (auto* p : list) {
            Row r = mkRow(2, L"p" + std::to_wstring(p->pid), nc);
            fill(r, *p, p->wnd && !p->title.empty() ? p->title : procName(*p));
            putLoad(r, loadOf(*p), 2, true);
            g.kids.push_back(std::move(r));
            add(sum, loadOf(*p));
            hung |= p->hung;
            allSusp &= p->suspended;
        }
        fill(g, first, first.display() + L" (" + std::to_wstring(list.size()) + L")");
        g.pid = 0;  // actions on a group apply to every process in it
        g.text[1] = allSusp ? L"Suspended" : hung ? L"Not responding" : L"";
        g.text[6].clear(); g.num[6] = NAN;
        g.dim = allSusp;
        putLoad(g, sum, 2, true);
        cats[cat].push_back(std::move(g));
    }
    // Memory in use that no process owns privately: kernel and driver memory (including GPU drivers), file cache in
    // use, and pages shared between processes. Task Manager leaves it out, so its rows add up to far less than "in use".
    if (g_sys.memTotal) {
        double owned = 0;
        for (auto& [pid, p] : g_procs) owned += (double)p.privWs;
        double rest = (double)(g_sys.memTotal - g_sys.memAvail) - owned;
        if (rest > 0) {
            Row r = mkRow(2, L"sysmem", nc);
            r.glyph = 0xE950;  // component
            r.text[0] = L"Kernel, drivers & shared";
            r.text[9] = L"Not a process";
            putLoad(r, { 0, rest, 0, 0 }, 2, true);
            r.text[2].clear(); r.text[4].clear(); r.text[5].clear();  // only the memory figure applies
            cats[2].push_back(std::move(r));
        }
    }
    for (int c = 0; c < 3; c++) {
        if (cats[c].empty()) continue;
        Row s = mkRow(0, L"s" + std::to_wstring(c), nc);
        s.text[0] = std::wstring(catName[c]) + L" (" + std::to_wstring(cats[c].size()) + L")";
        s.kids = std::move(cats[c]);
        rows.push_back(std::move(s));
    }
}

// ---- Details ----------------------------------------------------------------------

static std::wstring priorityName(LONG base) {
    if (base >= 24) return L"Realtime";
    if (base >= 13) return L"High";
    if (base >= 10) return L"Above normal";
    if (base >= 8) return L"Normal";
    if (base >= 6) return L"Below normal";
    return L"Low";
}

static void buildDetails(std::vector<Row>& rows, const std::vector<ColDef>& cols) {
    size_t nc = cols.size();
    for (auto& [pid, p] : g_procs) {
        Row r = mkRow(2, L"p" + std::to_wstring(pid), nc);
        r.pid = pid;
        r.iconPath = p.path;
        r.dim = p.suspended;
        auto num = [&](int c, double v, std::wstring t) { r.text[c] = std::move(t); r.num[c] = v; };
        r.text[0] = p.name;
        num(1, pid, std::to_wstring(pid));
        r.text[2] = statusOf(p, true);
        r.text[3] = p.user;
        wchar_t b[16];
        swprintf(b, 16, L"%02d", (int)(p.cpu + 0.5));
        num(4, p.cpu, b);
        num(5, (double)p.privWs, fmtK((double)p.privWs));
        r.text[6] = archName(p.arch);
        r.text[7] = p.pid == 0 ? L"Percentage of time the processor is idle" : p.meta ? p.meta->desc : L"";
        num(8, p.session, std::to_wstring(p.session));
        num(9, p.threads, fmtGrouped(p.threads));
        num(10, p.handles, fmtGrouped(p.handles));
        num(11, p.basePri, p.pid ? priorityName(p.basePri) : L"N/A");
        num(12, (double)p.cpuTime, fmtCpuTime(p.cpuTime));
        num(13, (double)p.ws, fmtK((double)p.ws));
        num(14, (double)p.peakWs, fmtK((double)p.peakWs));
        num(15, (double)p.commit, fmtK((double)p.commit));
        num(16, (double)p.paged, fmtK((double)p.paged));
        num(17, (double)p.npaged, fmtK((double)p.npaged));
        num(18, (double)p.faults, fmtGrouped(p.faults));
        num(19, (double)p.ioRead, fmtGrouped(p.ioRead));
        num(20, (double)p.ioWrite, fmtGrouped(p.ioWrite));
        num(21, (double)p.ioOther, fmtGrouped(p.ioOther));
        r.text[22] = p.path;
        if (cols[23].visible) r.text[23] = commandLineOf(p);
        swprintf(b, 16, L"%02d", (int)(p.gpu + 0.5));
        num(24, p.gpu, b);
        num(25, p.ppid, std::to_wstring(p.ppid));
        num(26, p.io, fmtDiskRate(p.io));
        rows.push_back(std::move(r));
    }
}

// ---- Users --------------------------------------------------------------------------

static void buildUsers(std::vector<Row>& rows, const std::vector<ColDef>& cols) {
    size_t nc = cols.size();
    WTS_SESSION_INFOW* si = nullptr;
    DWORD n = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &si, &n)) return;
    for (DWORD i = 0; i < n; i++) {
        wchar_t* user = nullptr;
        DWORD len = 0;
        if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, si[i].SessionId, WTSUserName, &user, &len)) continue;
        std::wstring name = user ? user : L"";
        WTSFreeMemory(user);
        if (name.empty()) continue;
        Row u = mkRow(1, L"u" + std::to_wstring(si[i].SessionId), nc);
        u.glyph = 0xE77B;  // contact
        Load sum;
        for (auto& [pid, p] : g_procs) {
            if (!pid || p.session != si[i].SessionId) continue;
            Row r = mkRow(2, L"p" + std::to_wstring(pid), nc);
            r.pid = pid;
            r.iconPath = p.path;
            r.text[0] = procName(p);
            r.text[1] = statusOf(p, false);
            r.dim = p.suspended;
            putLoad(r, loadOf(p), 2, true);
            add(sum, loadOf(p));
            u.kids.push_back(std::move(r));
        }
        u.text[0] = name + L" (" + std::to_wstring(u.kids.size()) + L")";
        u.text[1] = si[i].State == WTSActive ? L"" : si[i].State == WTSDisconnected ? L"Disconnected" : L"";
        putLoad(u, sum, 2, true);
        rows.push_back(std::move(u));
    }
    WTSFreeMemory(si);
}

// ---- Services -------------------------------------------------------------------------

void loadServices() {
    static std::unordered_map<std::wstring, std::pair<std::wstring, std::wstring>> config;  // name -> group, start type
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
    if (!scm) return;
    DWORD need = 0, count = 0, resume = 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, nullptr, 0, &need, &count, &resume, nullptr);
    std::vector<BYTE> b(need + 8192);
    resume = 0;
    std::vector<SvcItem> out;
    if (EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, b.data(), (DWORD)b.size(), &need, &count, &resume, nullptr)) {
        auto* s = (ENUM_SERVICE_STATUS_PROCESSW*)b.data();
        for (DWORD i = 0; i < count; i++) {
            SvcItem it;
            it.name = s[i].lpServiceName;
            it.display = s[i].lpDisplayName;
            it.pid = s[i].ServiceStatusProcess.dwProcessId;
            it.state = s[i].ServiceStatusProcess.dwCurrentState;
            auto c = config.find(it.name);
            if (c == config.end()) {
                std::wstring group, type;
                if (SC_HANDLE h = OpenServiceW(scm, it.name.c_str(), SERVICE_QUERY_CONFIG)) {
                    DWORD n = 0;
                    QueryServiceConfigW(h, nullptr, 0, &n);
                    std::vector<BYTE> cb(n + 16);
                    auto* qc = (QUERY_SERVICE_CONFIGW*)cb.data();
                    if (QueryServiceConfigW(h, qc, (DWORD)cb.size(), &n)) {
                        std::wstring bin = qc->lpBinaryPathName ? qc->lpBinaryPathName : L"";
                        size_t k = lower(bin).find(L" -k ");
                        if (k != std::wstring::npos) group = bin.substr(k + 4, bin.find(L' ', k + 4) - (k + 4));
                        switch (qc->dwStartType) {
                        case SERVICE_AUTO_START: {
                            type = L"Automatic";
                            SERVICE_DELAYED_AUTO_START_INFO d{};
                            if (QueryServiceConfig2W(h, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, (BYTE*)&d, sizeof d, &n) && d.fDelayedAutostart)
                                type = L"Automatic (delayed start)";
                            break;
                        }
                        case SERVICE_DEMAND_START: type = L"Manual"; break;
                        case SERVICE_DISABLED: type = L"Disabled"; break;
                        default: type = L"Boot"; break;
                        }
                    }
                    CloseServiceHandle(h);
                }
                c = config.emplace(it.name, std::make_pair(group, type)).first;
            }
            it.group = c->second.first;
            it.startType = c->second.second;
            out.push_back(std::move(it));
        }
    }
    CloseServiceHandle(scm);
    g_services.swap(out);
}

static const wchar_t* svcState(DWORD s) {
    switch (s) {
    case SERVICE_RUNNING: return L"Running";
    case SERVICE_STOPPED: return L"Stopped";
    case SERVICE_START_PENDING: return L"Starting";
    case SERVICE_STOP_PENDING: return L"Stopping";
    case SERVICE_PAUSED: return L"Paused";
    case SERVICE_PAUSE_PENDING: return L"Pausing";
    case SERVICE_CONTINUE_PENDING: return L"Resuming";
    }
    return L"";
}

static void buildServices(std::vector<Row>& rows, const std::vector<ColDef>& cols) {
    if (g_tick % 3 == 0 || g_services.empty()) loadServices();
    for (auto& s : g_services) {
        Row r = mkRow(2, L"s" + s.name, cols.size());
        r.pid = s.pid;
        r.glyph = 0xE912;  // gear
        r.text[0] = s.name;
        if (s.pid) { r.text[1] = std::to_wstring(s.pid); r.num[1] = s.pid; }
        r.text[2] = s.display;
        r.text[3] = svcState(s.state);
        r.text[4] = s.group;
        r.text[5] = s.startType;
        rows.push_back(std::move(r));
    }
}

void serviceControl(HWND notify, const std::wstring& name, int op) {
    std::thread([notify, name, op] {
        DWORD err = 0;
        SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        SC_HANDLE h = scm ? OpenServiceW(scm, name.c_str(), SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS) : nullptr;
        if (!h) err = GetLastError();
        auto waitFor = [&](DWORD want) {
            SERVICE_STATUS_PROCESS st{};
            DWORD n;
            for (int i = 0; i < 300; i++) {  // up to 30 seconds, like services.msc
                if (!QueryServiceStatusEx(h, SC_STATUS_PROCESS_INFO, (BYTE*)&st, sizeof st, &n)) return false;
                if (st.dwCurrentState == want) return true;
                Sleep(100);
            }
            return false;
        };
        if (h && op != 0) {
            SERVICE_STATUS st;
            if (!ControlService(h, SERVICE_CONTROL_STOP, &st) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE) err = GetLastError();
            else if (!waitFor(SERVICE_STOPPED)) err = ERROR_SERVICE_REQUEST_TIMEOUT;
        }
        if (h && !err && op != 1) {
            if (!StartServiceW(h, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) err = GetLastError();
            else waitFor(SERVICE_RUNNING);
        }
        if (h) CloseServiceHandle(h);
        if (scm) CloseServiceHandle(scm);
        PostMessageW(notify, WM_APP_SERVICEDONE, err, (LPARAM) new std::wstring(name));
    }).detach();
}

// ---- Startup apps ----------------------------------------------------------------------

static const wchar_t* kApproved = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\";

static bool readApproval(HKEY root, const std::wstring& sub, const std::wstring& value) {
    BYTE d[64];
    DWORD n = sizeof d;
    if (RegGetValueW(root, (std::wstring(kApproved) + sub).c_str(), value.c_str(), RRF_RT_REG_BINARY, nullptr, d, &n)) return true;
    return !approvalDisabled(d, n);
}

static std::wstring resolveExe(const std::wstring& cmd) {
    wchar_t ex[MAX_PATH * 2];
    ExpandEnvironmentStringsW(commandExe(cmd).c_str(), ex, MAX_PATH * 2);
    std::wstring e = ex;
    if (e.find(L'\\') == std::wstring::npos) {
        wchar_t found[MAX_PATH];
        if (SearchPathW(nullptr, e.c_str(), L".exe", MAX_PATH, found, nullptr)) e = found;
    }
    return e;
}

static std::wstring shortcutTarget(const std::wstring& lnk) {
    std::wstring out;
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return out;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
        wchar_t p[MAX_PATH];
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ)) && SUCCEEDED(sl->GetPath(p, MAX_PATH, nullptr, 0))) out = p;
        pf->Release();
    }
    sl->Release();
    return out;
}

static void describe(StartupItem& it, const std::wstring& fallback) {
    it.desc = it.exe.empty() ? L"" : versionString(it.exe, L"FileDescription");
    it.publisher = it.exe.empty() ? L"" : versionString(it.exe, L"CompanyName");
    it.name = it.desc.empty() ? fallback : it.desc;
}

void loadStartup() {
    std::vector<StartupItem> out;
    struct Src { HKEY root; REGSAM view; const wchar_t* key; const wchar_t* approval; const wchar_t* where; };
    const Src srcs[] = {
        { HKEY_CURRENT_USER, 0, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run", L"HKCU\\...\\Run" },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run", L"HKLM\\...\\Run" },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run32", L"HKLM\\WOW6432Node\\...\\Run" },
    };
    for (auto& s : srcs) {
        HKEY k;
        if (RegOpenKeyExW(s.root, s.key, 0, KEY_READ | s.view, &k)) continue;
        for (DWORD i = 0;; i++) {
            wchar_t name[256];
            DWORD nn = 256, type, dn = 0;
            if (RegEnumValueW(k, i, name, &nn, nullptr, &type, nullptr, &dn)) break;
            if ((type != REG_SZ && type != REG_EXPAND_SZ) || !name[0]) continue;
            std::wstring data(dn / sizeof(wchar_t) + 1, L'\0');
            nn = 256;
            DWORD dn2 = (DWORD)(data.size() * sizeof(wchar_t));
            if (RegEnumValueW(k, i, name, &nn, nullptr, &type, (BYTE*)data.data(), &dn2)) continue;
            data.resize(wcslen(data.c_str()));
            StartupItem it;
            it.valueName = name;
            it.command = data;
            it.exe = resolveExe(data);
            it.location = s.where;
            it.approvalRoot = s.root;
            it.approvalKey = s.approval;
            it.enabled = readApproval(s.root, s.approval, name);
            describe(it, name);
            out.push_back(std::move(it));
        }
        RegCloseKey(k);
    }
    const std::pair<REFKNOWNFOLDERID, HKEY> folders[] = { { FOLDERID_Startup, HKEY_CURRENT_USER }, { FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE } };
    for (auto& [fid, root] : folders) {
        wchar_t* dir = nullptr;
        if (FAILED(SHGetKnownFolderPath(fid, 0, nullptr, &dir))) continue;
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((std::wstring(dir) + L"\\*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
                std::wstring full = std::wstring(dir) + L"\\" + fd.cFileName;
                StartupItem it;
                it.folder = true;
                it.valueName = fd.cFileName;
                it.command = full;
                it.exe = !_wcsicmp(PathFindExtensionW(fd.cFileName), L".lnk") ? shortcutTarget(full) : full;
                it.location = dir;
                it.approvalRoot = root;
                it.approvalKey = L"StartupFolder";
                it.enabled = readApproval(root, L"StartupFolder", fd.cFileName);
                std::wstring base = fd.cFileName;
                base = base.substr(0, base.rfind(L'.'));
                describe(it, base);
                out.push_back(std::move(it));
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        CoTaskMemFree(dir);
    }
    g_startup.swap(out);
}

bool setStartupEnabled(StartupItem& it, bool enable, std::wstring& err) {
    HKEY k;
    LSTATUS r = RegCreateKeyExW(it.approvalRoot, (std::wstring(kApproved) + it.approvalKey).c_str(), 0, nullptr, 0,
                                KEY_SET_VALUE, nullptr, &k, nullptr);
    if (!r) {
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        BYTE d[12];
        makeApproval(enable, now, d);
        r = RegSetValueExW(k, it.valueName.c_str(), 0, REG_BINARY, d, sizeof d);
        RegCloseKey(k);
    }
    if (r) { err = lastErrorText(r); return false; }
    it.enabled = enable;
    return true;
}

static void buildStartup(std::vector<Row>& rows, const std::vector<ColDef>& cols) {
    if (g_startup.empty() || g_tick % 10 == 0) loadStartup();
    for (auto& s : g_startup) {
        Row r = mkRow(2, L"t" + s.location + L"|" + s.valueName, cols.size());
        r.iconPath = s.exe;
        r.text[0] = s.name;
        r.text[1] = s.publisher;
        r.text[2] = s.enabled ? L"Enabled" : L"Disabled";
        r.text[3] = L"Not measured";
        r.text[4] = s.folder ? L"Folder" : L"Registry";
        r.text[5] = s.command;
        r.text[6] = s.location;
        r.dim = !s.enabled;
        rows.push_back(std::move(r));
    }
}

void buildRows(int page, const std::vector<ColDef>& cols, std::vector<Row>& rows,
               std::vector<std::wstring>& headTop, std::vector<float>& headHeat) {
    rows.clear();
    headTop.assign(cols.size(), L"");
    headHeat.assign(cols.size(), -1.f);
    switch (page) {
    case P_PROC: buildProcesses(rows, cols); headerTotals(headTop, headHeat, 2); break;
    case P_DETAILS: buildDetails(rows, cols); break;
    case P_USERS: buildUsers(rows, cols); headerTotals(headTop, headHeat, 2); break;
    case P_SERVICES: buildServices(rows, cols); break;
    case P_STARTUP: buildStartup(rows, cols); break;
    }
}

// ---- process actions ------------------------------------------------------------------

std::wstring lastErrorText(DWORD e) {
    wchar_t* m = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, (wchar_t*)&m, 0, nullptr);
    std::wstring s = m ? m : L"Error " + std::to_wstring(e);
    if (m) LocalFree(m);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
    return s;
}

bool endProcess(DWORD pid, std::wstring& err) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!h || !TerminateProcess(h, 1)) {
        err = lastErrorText(GetLastError());
        if (h) CloseHandle(h);
        return false;
    }
    CloseHandle(h);
    return true;
}

bool endTree(DWORD pid, std::wstring& err) {
    auto it = g_procs.find(pid);
    if (it == g_procs.end()) { err = lastErrorText(ERROR_INVALID_PARAMETER); return false; }
    std::vector<PNode> all;
    for (auto& [id, p] : g_procs) all.push_back({ id, p.ppid, p.create });
    bool ok = true;
    for (DWORD k : descendants(all, pid, it->second.create)) {
        std::wstring e;
        if (!endProcess(k, e) && ok) { ok = false; err = e; }
    }
    std::wstring e;
    if (!endProcess(pid, e) && ok) { ok = false; err = e; }
    return ok;
}

bool setPriority(DWORD pid, DWORD cls, std::wstring& err) {
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
    bool ok = h && SetPriorityClass(h, cls);
    if (!ok) err = lastErrorText(GetLastError());
    if (h) CloseHandle(h);
    return ok;
}

DWORD getPriority(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    DWORD c = h ? GetPriorityClass(h) : 0;
    if (h) CloseHandle(h);
    return c;
}

void openFileLocation(const std::wstring& path) {
    if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str())) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
    }
}

void showProperties(HWND owner, const std::wstring& path) { SHObjectProperties(owner, SHOP_FILEPATH, path.c_str(), nullptr); }
