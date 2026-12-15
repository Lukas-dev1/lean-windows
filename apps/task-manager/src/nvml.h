// nvml.h - NVIDIA GPU load via NVML, for CUDA work Windows' counters don't see.
#pragma once
#include <string>
#include <utility>
#include <vector>

struct NvGpu {
    std::wstring name;                                  // e.g. "NVIDIA GeForce RTX 4050 Laptop GPU", same as DXGI's description
    unsigned util = 0;                                  // % of time a kernel was running
    std::vector<std::pair<unsigned, unsigned>> procs;   // pid, SM %
};
bool nvmlOpen();                      // false when no NVIDIA driver is installed
bool nvmlRead(std::vector<NvGpu>& out);
