// Packa archive core: zip reading/writing (own engine, multithreaded) and every other
// format through Windows' bundled libarchive (archiveint.dll). No GUI code in here.
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct Entry {
    std::wstring path;          // sanitized, '/'-separated, relative; directories have no trailing '/'
    std::wstring rawPath;       // name as stored (decoded), shown when the entry is unsafe
    uint64_t size = 0, packed = 0;
    FILETIME mtime{};           // UTC, zero when unknown
    DWORD attrs = 0;            // FILE_ATTRIBUTE_* bits worth restoring
    bool dir = false, encrypted = false, implied = false, unsafe = false, link = false;
    // zip only
    uint64_t localOfs = 0, cdOfs = 0;
    uint32_t crc = 0, cdLen = 0;
    uint16_t method = 0, flags = 0, dosTime = 0, aesStrength = 0, aesMethod = 0, aesVersion = 0;
    bool zip64 = false;
};

struct Progress {
    std::atomic<uint64_t> done{0}, total{0};
    std::atomic<bool> cancel{false};
    std::mutex m;
    std::wstring current;                 // file being worked on (guarded by m)
    std::vector<std::wstring> warnings;   // non-fatal problems (guarded by m)
    void setCurrent(const std::wstring& s) { std::lock_guard l(m); current = s; }
    void warn(const std::wstring& s) { std::lock_guard l(m); if (warnings.size() < 1000) warnings.push_back(s); }
};

enum class Overwrite { Replace, Skip, Fail };

struct Archive {
    std::wstring file, format;        // format: "ZIP", "7-Zip", "RAR", ...
    bool isZip = false;               // own engine; false = libarchive
    bool zipFallback = false;         // zip uses a method we don't do natively (bzip2, lzma, ...) -> libarchive extracts
    bool needsPassword = false;       // libarchive said the listing itself is encrypted
    std::vector<Entry> entries;       // archive order, then implied directories
    uint64_t fileSize = 0;
    std::string password;             // UTF-8, empty = none known yet
    // zip mapping
    HANDLE hFile = INVALID_HANDLE_VALUE, hMap = nullptr;
    const uint8_t* base = nullptr;
    uint64_t prefix = 0;              // bytes before the zip (self-extractors)
    ~Archive() { close(); }
    void close();
};

// Opening and listing. Runs on a worker thread for slow formats (tar.gz must be read to list).
bool openArchive(const std::wstring& file, Archive& a, std::wstring& err, Progress* p = nullptr);

// Extract entries (indices into a.entries; empty = everything) under dest. stripPrefix is removed
// from each path ("" or "folder/sub"). dest empty = test only (decompress and verify, write nothing).
// Returns "" on success, otherwise an error message ("Cancelled" when p.cancel was set).
std::wstring extractArchive(Archive& a, const std::vector<size_t>& sel, const std::wstring& dest,
                            const std::wstring& stripPrefix, Overwrite ow, Progress& p);

// True when the password unlocks the first encrypted zip entry among sel (zip only; libarchive
// formats can't be checked up front and return true).
bool checkPassword(Archive& a, const std::vector<size_t>& sel, const std::string& pw);
bool anyEncrypted(const Archive& a, const std::vector<size_t>& sel);

// Everything selected plus all descendants of selected directories.
std::vector<size_t> expandSelection(const Archive& a, const std::vector<size_t>& sel);

struct NewItem {
    std::wstring src;          // file or directory on disk; empty = use mem
    std::wstring name;         // path inside the archive ('/'-separated)
    bool dir = false;
    uint64_t size = 0;
    FILETIME mtime{}, atime{}, ctime{};
    DWORD attrs = 0;
    std::string mem;           // test data
};

// Collect files/folders (recursively) the way Explorer names them: relative to their parent.
// prefix is prepended to every name ("" or "folder/"). Skips `exclude` (the archive being written).
void collectItems(const std::vector<std::wstring>& paths, const std::wstring& prefix, const std::wstring& exclude,
                  std::vector<NewItem>& out, Progress* p = nullptr);

struct ZipOptions {
    int level = 6;              // 0 store, 1 fastest .. 9 max
    std::string password;       // non-empty = AES-256 (WinZip AE-2)
    bool forceZip64 = false;    // tests
    int threads = 0;            // 0 = all logical processors
};

// Write a zip. `keep` = entries of `src` copied byte for byte (no recompression); src may be null.
// Writes to a temporary file next to out and renames it into place at the end.
std::wstring writeZip(const std::wstring& out, Archive* src, const std::vector<size_t>& keep,
                      std::vector<NewItem>& items, const ZipOptions& o, Progress& p);

// Worker threads for zip compression and extraction; 0 = one per logical processor.
extern int g_threads;

// Helpers shared with the GUI
std::wstring sanitizePath(const std::wstring& raw, bool& unsafe);
std::wstring longPath(const std::wstring& path);
std::wstring formatSize(uint64_t bytes);
std::string toUtf8(const std::wstring& s);
std::wstring fromUtf8(const std::string& s);
uint32_t crc32Combine(uint32_t crc1, uint32_t crc2, uint64_t len2);
bool libarchiveAvailable();
std::wstring smartExtractDest(const Archive& a, std::wstring& stripPrefix);  // "Extract here" target
