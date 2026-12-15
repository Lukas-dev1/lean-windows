// nvml.cpp - NVIDIA GPU load through NVML (nvml.dll ships with every NVIDIA driver).
// CUDA work (AI training, compute) is not reported through the Windows "GPU Engine" counters on
// NVIDIA cards, so Windows and Task Manager show ~0 % while the GPU is busy. NVML reports it.
#include "nvml.h"
#include <windows.h>

typedef void* nvDev;
struct nvUtil { unsigned gpu, memory; };
struct nvProcSample { unsigned pid; unsigned long long ts; unsigned sm, mem, enc, dec; };

static int (*pInit)();
static int (*pCount)(unsigned*);
static int (*pHandle)(unsigned, nvDev*);
static int (*pName)(nvDev, char*, unsigned);
static int (*pUtil)(nvDev, nvUtil*);
static int (*pProc)(nvDev, nvProcSample*, unsigned*, unsigned long long);
static unsigned long long s_lastTs[16];

bool nvmlOpen() {
    static int state = 0;  // 0 untried, 1 ok, 2 unavailable
    if (state) return state == 1;
    state = 2;
    wchar_t path[MAX_PATH];
    GetSystemDirectoryW(path, MAX_PATH);
    wcscat_s(path, L"\\nvml.dll");  // load by full path only, never from the current directory
    HMODULE m = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return false;
    pInit = (int (*)())GetProcAddress(m, "nvmlInit_v2");
    pCount = (int (*)(unsigned*))GetProcAddress(m, "nvmlDeviceGetCount_v2");
    pHandle = (int (*)(unsigned, nvDev*))GetProcAddress(m, "nvmlDeviceGetHandleByIndex_v2");
    pName = (int (*)(nvDev, char*, unsigned))GetProcAddress(m, "nvmlDeviceGetName");
    pUtil = (int (*)(nvDev, nvUtil*))GetProcAddress(m, "nvmlDeviceGetUtilizationRates");
    pProc = (int (*)(nvDev, nvProcSample*, unsigned*, unsigned long long))GetProcAddress(m, "nvmlDeviceGetProcessUtilization");
    if (!pInit || !pCount || !pHandle || !pName || !pUtil || pInit() != 0) return false;
    state = 1;
    return true;
}

bool nvmlRead(std::vector<NvGpu>& out) {
    out.clear();
    unsigned n = 0;
    if (!nvmlOpen() || pCount(&n) != 0) return false;
    for (unsigned i = 0; i < n && i < 16; i++) {
        nvDev d;
        if (pHandle(i, &d) != 0) continue;
        NvGpu g;
        char name[96] = {};
        if (pName(d, name, sizeof name) == 0) g.name.assign(name, name + strlen(name));
        nvUtil u{};
        if (pUtil(d, &u) == 0) g.util = u.gpu;
        if (pProc) {  // per-process SM load since the last call; not supported on every driver mode
            unsigned cnt = 0;
            if (pProc(d, nullptr, &cnt, s_lastTs[i]) == 7 /* insufficient size */ && cnt) {
                std::vector<nvProcSample> s(cnt);
                if (pProc(d, s.data(), &cnt, s_lastTs[i]) == 0)
                    for (unsigned k = 0; k < cnt; k++) {
                        g.procs.push_back({ s[k].pid, s[k].sm });
                        if (s[k].ts > s_lastTs[i]) s_lastTs[i] = s[k].ts;
                    }
            }
        }
        out.push_back(std::move(g));
    }
    return true;
}
