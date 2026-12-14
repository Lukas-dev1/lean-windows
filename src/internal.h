// Pieces shared by zip.cpp and libarc.cpp (not part of the public core API).
#pragma once
#include "arc.h"

// Output file for extraction: created next to its parents, removed again on failure.
struct OutFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    std::wstring path;  // long-path form
    // 0 = opened, 1 = skipped (exists and Overwrite::Skip), -1 = error (err set)
    int open(const std::wstring& target, Overwrite ow, uint64_t sizeHint, std::wstring& err);
    bool write(const void* p, size_t n);
    bool seek(uint64_t pos);
    void finish(const FILETIME& mtime, DWORD attrs);
    void abort();
    ~OutFile() { abort(); }
};

bool createDirs(const std::wstring& longDir);
std::wstring joinTarget(const std::wstring& dest, const std::wstring& rel);   // dest + '\' + rel with '\'
std::wstring stripRel(const std::wstring& path, const std::wstring& strip);    // "" when outside strip
void setDirTimes(std::vector<std::pair<std::wstring, FILETIME>>& dirs);
std::wstring sysError(DWORD code);

bool openLib(const std::wstring& file, Archive& a, std::wstring& err, Progress* p);
std::wstring extractLib(Archive& a, const std::vector<size_t>& sel, const std::wstring& dest,
                        const std::wstring& strip, Overwrite ow, Progress& p);
