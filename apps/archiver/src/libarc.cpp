// 7z, RAR, tar, gz, xz, bz2, zstd, cab, iso ... through Windows' own libarchive (archiveint.dll,
// the library behind tar.exe and Explorer's archive support). Loaded on demand; nothing to ship.
#include "internal.h"
#include <unordered_map>

namespace {
struct la_archive;
struct la_entry;
enum { OK = 0, EOF_ = 1, WARN = -20, FAILED = -25, FATAL = -30 };
struct Lib {
    HMODULE h = nullptr;
    la_archive* (*read_new)();
    int (*support_filter_all)(la_archive*);
    int (*support_format_all)(la_archive*);
    int (*support_format_raw)(la_archive*);
    int (*add_passphrase)(la_archive*, const char*);
    int (*open_filename_w)(la_archive*, const wchar_t*, size_t);
    int (*next_header)(la_archive*, la_entry**);
    int (*data_block)(la_archive*, const void**, size_t*, int64_t*);
    int (*data_skip)(la_archive*);
    int (*free_)(la_archive*);
    const char* (*error_string)(la_archive*);
    const char* (*format_name)(la_archive*);
    int64_t (*filter_bytes)(la_archive*, int);
    const wchar_t* (*pathname_w)(la_entry*);
    const char* (*pathname_utf8)(la_entry*);
    const char* (*pathname)(la_entry*);
    int64_t (*size)(la_entry*);
    int (*size_is_set)(la_entry*);
    int64_t (*mtime)(la_entry*);
    long (*mtime_nsec)(la_entry*);
    int (*mtime_is_set)(la_entry*);
    unsigned (*filetype)(la_entry*);
    unsigned (*mode)(la_entry*);
    int (*is_encrypted)(la_entry*);
    bool ok = false;
    Lib() {
        h = LoadLibraryExW(L"archiveint.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!h) return;
        ok = true;
        auto get = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(h, name));
            if (!fn) ok = false;
        };
        get(read_new, "archive_read_new");
        get(support_filter_all, "archive_read_support_filter_all");
        get(support_format_all, "archive_read_support_format_all");
        get(support_format_raw, "archive_read_support_format_raw");
        get(add_passphrase, "archive_read_add_passphrase");
        get(open_filename_w, "archive_read_open_filename_w");
        get(next_header, "archive_read_next_header");
        get(data_block, "archive_read_data_block");
        get(data_skip, "archive_read_data_skip");
        get(free_, "archive_read_free");
        get(error_string, "archive_error_string");
        get(format_name, "archive_format_name");
        get(filter_bytes, "archive_filter_bytes");
        get(pathname_w, "archive_entry_pathname_w");
        get(pathname_utf8, "archive_entry_pathname_utf8");
        get(pathname, "archive_entry_pathname");
        get(size, "archive_entry_size");
        get(size_is_set, "archive_entry_size_is_set");
        get(mtime, "archive_entry_mtime");
        get(mtime_nsec, "archive_entry_mtime_nsec");
        get(mtime_is_set, "archive_entry_mtime_is_set");
        get(filetype, "archive_entry_filetype");
        get(mode, "archive_entry_mode");
        get(is_encrypted, "archive_entry_is_encrypted");
    }
};
Lib& lib() {
    static Lib l;
    return l;
}

std::wstring libError(la_archive* a) {
    const char* s = lib().error_string(a);
    std::wstring w = s ? fromUtf8(s) : L"Unknown error";
    if (w.find(L"assphrase") != std::wstring::npos || w.find(L"ncrypt") != std::wstring::npos)
        w += L"\nEncrypted 7-Zip and RAR archives aren't supported by Windows' archive library.";
    return w;
}

bool rawCandidate(const std::wstring& file) {
    size_t d = file.rfind(L'.');
    if (d == std::wstring::npos) return false;
    std::wstring ext = file.substr(d);
    for (auto e : { L".gz", L".xz", L".bz2", L".zst", L".lz", L".lzma", L".z", L".lz4", L".lzo" })
        if (!_wcsicmp(ext.c_str(), e)) return true;
    return false;
}

la_archive* openReader(const Archive& a, bool raw, std::wstring& err) {
    Lib& L = lib();
    la_archive* ar = L.read_new();
    L.support_filter_all(ar);
    if (raw) L.support_format_raw(ar);
    else L.support_format_all(ar);
    if (!a.password.empty()) L.add_passphrase(ar, a.password.c_str());
    if (L.open_filename_w(ar, a.file.c_str(), 1 << 16) != OK) {
        err = libError(ar);
        L.free_(ar);
        return nullptr;
    }
    return ar;
}

std::wstring entryName(la_entry* e) {
    Lib& L = lib();
    // Tar stores bytes; libarchive decodes them with the ANSI code page, which garbles the UTF-8 names
    // Linux and 7-Zip write. Valid non-ASCII UTF-8 is taken as UTF-8 (ANSI text almost never is).
    if (const char* raw = L.pathname(e)) {
        size_t n = strlen(raw);
        bool high = false;
        for (size_t i = 0; i < n; ++i) high |= (unsigned char)raw[i] >= 0x80;
        if (high && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw, (int)n, nullptr, 0) > 0) return fromUtf8(raw);
    }
    if (const wchar_t* w = L.pathname_w(e)) return w;
    if (const char* u = L.pathname_utf8(e)) return fromUtf8(u);
    if (const char* s = L.pathname(e)) { int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0); std::wstring r(n, 0); MultiByteToWideChar(CP_ACP, 0, s, -1, r.data(), n); r.resize(n ? n - 1 : 0); return r; }
    return L"";
}

FILETIME toFileTime(int64_t t, long ns) {
    uint64_t v = uint64_t(t * 10000000 + 116444736000000000LL + ns / 100);
    return { DWORD(v), DWORD(v >> 32) };
}
}  // namespace

bool libarchiveAvailable() { return lib().ok; }

bool openLib(const std::wstring& file, Archive& a, std::wstring& err, Progress* p) {
    Lib& L = lib();
    if (!L.ok) { err = L"This format needs Windows 10 (version 1803) or newer."; return false; }
    a.file = file;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    GetFileAttributesExW(longPath(file).c_str(), GetFileExInfoStandard, &fa);
    a.fileSize = uint64_t(fa.nFileSizeHigh) << 32 | fa.nFileSizeLow;
    if (p) p->total = a.fileSize;
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool raw = attempt == 1;
        if (raw && !rawCandidate(file)) break;
        a.entries.clear();
        err.clear();
        la_archive* ar = openReader(a, raw, err);
        if (!ar) {
            if (err.find(L"nrecognized") == std::wstring::npos) return false;
            if (!raw && rawCandidate(file)) continue;
            err = L"This isn't an archive Packa can open.";
            return false;
        }
        la_entry* le;
        int r;
        while ((r = L.next_header(ar, &le)) == OK || r == WARN) {
            Entry e;
            e.rawPath = entryName(le);
            if (raw) {
                size_t s = file.find_last_of(L"\\/") + 1, d = file.rfind(L'.');
                e.rawPath = file.substr(s, d > s ? d - s : std::wstring::npos);
            }
            unsigned type = L.filetype(le);
            e.dir = type == 0040000;
            e.link = type == 0120000;
            e.size = L.size_is_set(le) ? (uint64_t)L.size(le) : 0;
            if (L.mtime_is_set(le)) e.mtime = toFileTime(L.mtime(le), L.mtime_nsec(le));
            unsigned mode = L.mode(le);
            if (mode && !(mode & 0200)) e.attrs |= FILE_ATTRIBUTE_READONLY;
            if (e.dir) e.attrs |= FILE_ATTRIBUTE_DIRECTORY;
            e.encrypted = L.is_encrypted(le) > 0;
            e.path = sanitizePath(e.rawPath, e.unsafe);
            if (!e.path.empty() || e.unsafe) a.entries.push_back(std::move(e));
            if (p) {
                p->done = (uint64_t)std::max<int64_t>(0, L.filter_bytes(ar, -1));
                if (p->cancel) { L.free_(ar); err = L"Cancelled"; return false; }
            }
        }
        if (r != EOF_) {
            err = libError(ar);
            bool unrecognized = err.find(L"nrecognized") != std::wstring::npos;
            if (err.find(L"assphrase") != std::wstring::npos) a.needsPassword = true;
            L.free_(ar);
            if (unrecognized && !raw && rawCandidate(file)) continue;
            if (unrecognized) err = L"This isn't an archive Packa can open.";
            return false;
        }
        const char* fmt = L.format_name(ar);
        a.format = fmt ? fromUtf8(fmt) : L"Archive";
        if (raw) a.format = L"Compressed file";
        L.free_(ar);
        return true;
    }
    err = L"This isn't an archive Packa can open.";
    return false;
}

std::wstring extractLib(Archive& a, const std::vector<size_t>& sel, const std::wstring& dest, const std::wstring& strip,
                        Overwrite ow, Progress& p) {
    Lib& L = lib();
    if (!L.ok) return L"This format needs Windows 10 (version 1803) or newer.";
    bool test = dest.empty();
    std::vector<char> want(a.entries.size());
    std::unordered_map<std::wstring, size_t> byPath;  // zips read by libarchive: match by name, not order
    uint64_t total = 0;
    int unsafe = 0;
    for (size_t i : sel) {
        if (a.entries[i].unsafe) { ++unsafe; continue; }
        want[i] = 1;
        if (!a.entries[i].dir) total += a.entries[i].size;
        if (a.isZip) byPath[a.entries[i].rawPath] = i;
    }
    if (unsafe) p.warn(std::to_wstring(unsafe) + L" entr" + (unsafe == 1 ? L"y" : L"ies") +
                       L" with paths outside the destination (\"..\") were skipped for safety.");
    p.total = total;
    std::wstring err;
    bool raw = a.format == L"Compressed file";
    la_archive* ar = openReader(a, raw, err);
    if (!ar) return err;
    std::vector<std::pair<std::wstring, FILETIME>> dirs;
    size_t idx = 0;
    int r;
    la_entry* le;
    int errors = 0;
    while ((r = L.next_header(ar, &le)) == OK || r == WARN) {
        if (p.cancel) break;
        size_t i = idx++;
        if (a.isZip) {
            auto it = byPath.find(entryName(le));
            i = it == byPath.end() ? SIZE_MAX : it->second;
        }
        if (i >= a.entries.size() || !want[i]) continue;  // the next header skips the data
        const Entry& e = a.entries[i];
        std::wstring rel = stripRel(e.path, strip);
        if (rel.empty()) continue;
        std::wstring target = test ? L"" : joinTarget(dest, rel);
        if (e.dir) {
            if (!test) {
                if (!createDirs(longPath(target))) { err = sysError(GetLastError()) + L": " + target; break; }
                dirs.push_back({ target, e.mtime });
            }
            continue;
        }
        if (e.link) {
            p.warn(L"Symbolic link stored as a plain entry was skipped: " + e.path);
            continue;
        }
        p.setCurrent(e.path);
        OutFile out;
        if (!test) {
            int o = out.open(target, ow, e.size, err);
            if (o == 1) { p.done += e.size; err.clear(); continue; }
            if (o < 0) break;
        }
        const void* buf;
        size_t n;
        int64_t off;
        uint64_t pos = 0;
        int d;
        while ((d = L.data_block(ar, &buf, &n, &off)) == OK || d == WARN) {
            if (p.cancel) break;
            if (!test && off >= 0 && (uint64_t)off != pos) {
                if ((uint64_t)off > pos) {  // sparse hole
                    if (!out.seek((uint64_t)off)) { err = sysError(GetLastError()) + L": " + target; break; }
                }
                pos = (uint64_t)off;
            }
            if (!test && n && !out.write(buf, n)) { err = sysError(GetLastError()) + L": " + target; break; }
            pos += n;
            p.done += n;
        }
        if (!err.empty()) break;
        if (p.cancel) break;
        if (d != EOF_) {
            ++errors;
            err = libError(ar) + L"\n" + e.path;
            out.abort();
            if (d <= FATAL || a.password.empty()) break;
            continue;
        }
        if (!test && pos < e.size && !out.seek(e.size)) { err = sysError(GetLastError()) + L": " + target; break; }
        if (!test) out.finish(e.mtime, e.attrs);
    }
    if (err.empty() && r != EOF_ && r != OK && r != WARN && !p.cancel) err = libError(ar);
    L.free_(ar);
    if (!test) setDirTimes(dirs);
    if (p.cancel) return L"Cancelled";
    return err;
}
