// Zip engine: reading (ZIP64, UTF-8/OEM names, ZipCrypto and WinZip AES), parallel extraction,
// and a writer that deflates 1 MB chunks of every file on all cores and stitches them together.
#include "internal.h"
#include <bcrypt.h>
#include <algorithm>
#include <condition_variable>
#include <memory>
#include <thread>
#include <unordered_set>
#include "../vendor/miniz.h"

#pragma comment(lib, "bcrypt.lib")

int g_threads = 0;
static unsigned threadCount() { return g_threads > 0 ? (unsigned)g_threads : std::max(1u, std::thread::hardware_concurrency()); }

// ---------------------------------------------------------------- small helpers

static uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return rd16(p) | uint32_t(rd16(p + 2)) << 16; }
static uint64_t rd64(const uint8_t* p) { return rd32(p) | uint64_t(rd32(p + 4)) << 32; }
static void put16(std::string& s, uint32_t v) { s += char(v & 255); s += char(v >> 8 & 255); }
static void put32(std::string& s, uint32_t v) { put16(s, v & 0xFFFF); put16(s, v >> 16); }
static void put64(std::string& s, uint64_t v) { put32(s, uint32_t(v)); put32(s, uint32_t(v >> 32)); }

std::string toUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n, nullptr, nullptr);
    return r;
}
static std::wstring decode(UINT cp, const char* p, size_t n) {
    if (!n) return {};
    int k = MultiByteToWideChar(cp, 0, p, (int)n, nullptr, 0);
    std::wstring r(k, L'\0');
    MultiByteToWideChar(cp, 0, p, (int)n, r.data(), k);
    return r;
}
std::wstring fromUtf8(const std::string& s) { return decode(CP_UTF8, s.data(), s.size()); }
static bool validUtf8(const char* p, size_t n) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)n, nullptr, 0) > 0;
}

std::wstring sysError(DWORD code) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   code, 0, (wchar_t*)&buf, 0, nullptr);
    std::wstring r = buf ? buf : L"Error " + std::to_wstring(code);
    if (buf) LocalFree(buf);
    while (!r.empty() && (r.back() == L'\n' || r.back() == L'\r' || r.back() == L' ' || r.back() == L'.')) r.pop_back();
    return r;
}

std::wstring longPath(const std::wstring& path) {
    if (path.rfind(L"\\\\?\\", 0) == 0) return path;
    DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    std::wstring full(n, L'\0');
    n = GetFullPathNameW(path.c_str(), n, full.data(), nullptr);
    full.resize(n);
    if (full.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + full.substr(2);
    return L"\\\\?\\" + full;
}

std::wstring formatSize(uint64_t b) {
    wchar_t buf[64];
    if (b < 1024) swprintf_s(buf, L"%llu bytes", (unsigned long long)b);
    else if (b < 1024 * 1024) swprintf_s(buf, L"%.1f KB", b / 1024.0);
    else if (b < 1024ull * 1024 * 1024) swprintf_s(buf, L"%.1f MB", b / 1048576.0);
    else swprintf_s(buf, L"%.2f GB", b / 1073741824.0);
    return buf;
}

// Windows can't store some names that are fine in zips (and "..", drive letters and absolute paths
// would escape the destination). Components are made safe; anything climbing out is flagged.
std::wstring sanitizePath(const std::wstring& raw, bool& unsafe) {
    unsafe = false;
    std::wstring s = raw;
    for (auto& c : s) if (c == L'\\') c = L'/';
    if (s.size() >= 2 && s[1] == L':' && iswalpha(s[0])) s.erase(0, 2);
    std::vector<std::wstring> parts;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(L'/', i);
        if (j == std::wstring::npos) j = s.size();
        std::wstring c = s.substr(i, j - i);
        i = j + 1;
        if (c.empty() || c == L".") continue;
        if (c == L"..") {
            if (parts.empty()) unsafe = true; else parts.pop_back();
            continue;
        }
        for (auto& ch : c)
            if (ch < 32 || wcschr(L"<>:\"|?*", ch)) ch = L'_';
        for (size_t k = c.size(); k > 0 && (c[k - 1] == L' ' || c[k - 1] == L'.'); --k) c[k - 1] = L'_';
        std::wstring stem = c.substr(0, c.find(L'.'));
        for (auto& ch : stem) ch = towupper(ch);
        static const wchar_t* reserved[] = { L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"COM5",
            L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8",
            L"LPT9", L"CONIN$", L"CONOUT$" };
        for (auto r : reserved) if (stem == r) { c = L"_" + c; break; }
        parts.push_back(c);
    }
    std::wstring out;
    for (auto& p : parts) { if (!out.empty()) out += L'/'; out += p; }
    if (out.empty() && !raw.empty() && raw != L"/" && raw != L"./") unsafe = true;
    return out;
}

// zlib's crc32_combine: CRC of A+B from crc(A), crc(B) and len(B).
static uint32_t gf2Times(const uint32_t* mat, uint32_t vec) {
    uint32_t sum = 0;
    for (int i = 0; vec; vec >>= 1, ++i) if (vec & 1) sum ^= mat[i];
    return sum;
}
static void gf2Square(uint32_t* sq, const uint32_t* mat) { for (int n = 0; n < 32; ++n) sq[n] = gf2Times(mat, mat[n]); }
uint32_t crc32Combine(uint32_t c1, uint32_t c2, uint64_t len2) {
    if (!len2) return c1;
    uint32_t even[32], odd[32];
    odd[0] = 0xEDB88320u;
    for (uint32_t n = 1, row = 1; n < 32; ++n, row <<= 1) odd[n] = row;
    gf2Square(even, odd);
    gf2Square(odd, even);
    do {
        gf2Square(even, odd);
        if (len2 & 1) c1 = gf2Times(even, c1);
        len2 >>= 1;
        if (!len2) break;
        gf2Square(odd, even);
        if (len2 & 1) c1 = gf2Times(odd, c1);
        len2 >>= 1;
    } while (len2);
    return c1 ^ c2;
}
static uint32_t crcOf(uint32_t crc, const void* p, size_t n) { return (uint32_t)mz_crc32(crc, (const uint8_t*)p, n); }

// Memory-mapped reads fault with EXCEPTION_IN_PAGE_ERROR if the file vanishes (USB stick pulled,
// network drop). Every read of the mapping goes through here.
static bool safeCopy(void* dst, const void* src, size_t n) {
    __try { memcpy(dst, src, n); return true; }
    __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return false; }
}

static FILETIME dosToFileTime(uint16_t time, uint16_t date) {
    SYSTEMTIME st{};
    st.wYear = WORD(1980 + (date >> 9)); st.wMonth = WORD(date >> 5 & 15); st.wDay = WORD(date & 31);
    st.wHour = WORD(time >> 11); st.wMinute = WORD(time >> 5 & 63); st.wSecond = WORD((time & 31) * 2);
    FILETIME ft{};
    SYSTEMTIME utc;
    if (st.wMonth >= 1 && st.wMonth <= 12 && st.wDay >= 1 && TzSpecificLocalTimeToSystemTime(nullptr, &st, &utc))
        SystemTimeToFileTime(&utc, &ft);
    return ft;
}
static void fileTimeToDos(FILETIME ft, uint16_t& time, uint16_t& date) {
    SYSTEMTIME utc, st;
    if (!(ft.dwLowDateTime | ft.dwHighDateTime)) GetSystemTimeAsFileTime(&ft);
    FileTimeToSystemTime(&ft, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &st);
    if (st.wYear < 1980) { st.wYear = 1980; st.wMonth = 1; st.wDay = 1; st.wHour = st.wMinute = st.wSecond = 0; }
    if (st.wYear > 2107) st.wYear = 2107;
    time = WORD(st.wHour << 11 | st.wMinute << 5 | st.wSecond / 2);
    date = WORD((st.wYear - 1980) << 9 | st.wMonth << 5 | st.wDay);
}
static FILETIME unixToFileTime(int64_t t) {
    uint64_t v = uint64_t(t * 10000000 + 116444736000000000LL);
    return { DWORD(v), DWORD(v >> 32) };
}

// ---------------------------------------------------------------- crypto

static uint32_t g_crcTab[256];
static BCRYPT_ALG_HANDLE g_hmacAlg, g_aesAlg;
static void cryptoInit() {
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            g_crcTab[i] = c;
        }
        BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA1_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
        BCryptOpenAlgorithmProvider(&g_aesAlg, BCRYPT_AES_ALGORITHM, nullptr, 0);
        BCryptSetProperty(g_aesAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    });
}

struct ZipCrypto {
    uint32_t k0 = 0x12345678, k1 = 0x23456789, k2 = 0x34567890;
    void upd(uint8_t c) {
        k0 = g_crcTab[(k0 ^ c) & 255] ^ (k0 >> 8);
        k1 = (k1 + (k0 & 255)) * 134775813 + 1;
        k2 = g_crcTab[(k2 ^ (k1 >> 24)) & 255] ^ (k2 >> 8);
    }
    uint8_t ks() const { uint16_t t = uint16_t(k2 | 2); return uint8_t((t * (t ^ 1)) >> 8); }
    explicit ZipCrypto(const std::string& pw) { for (unsigned char c : pw) upd(c); }
    void decrypt(uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) { p[i] ^= ks(); upd(p[i]); } }
    void encrypt(uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) { uint8_t c = p[i]; p[i] ^= ks(); upd(c); } }
};

// WinZip AES (AE-1/AE-2): PBKDF2-HMAC-SHA1 x1000, AES-CTR with a little-endian counter from 1,
// HMAC-SHA1 over the ciphertext truncated to 10 bytes.
struct WzAes {
    BCRYPT_KEY_HANDLE key = nullptr;
    BCRYPT_HASH_HANDLE mac = nullptr;
    uint8_t ctr[16]{}, ks[4096], blk[4096];
    size_t ksPos = 0, ksLen = 0;
    uint8_t pwv[2]{};
    bool init(const std::string& pw, const uint8_t* salt, int strength) {
        cryptoInit();
        int keyLen = 8 * (strength + 1), saltLen = keyLen / 2;
        uint8_t dk[66];
        if (BCryptDeriveKeyPBKDF2(g_hmacAlg, (PUCHAR)pw.data(), (ULONG)pw.size(), (PUCHAR)salt, saltLen, 1000, dk,
                                  2 * keyLen + 2, 0) < 0) return false;
        if (BCryptGenerateSymmetricKey(g_aesAlg, &key, nullptr, 0, dk, keyLen, 0) < 0) return false;
        if (BCryptCreateHash(g_hmacAlg, &mac, nullptr, 0, dk + keyLen, keyLen, 0) < 0) return false;
        pwv[0] = dk[2 * keyLen]; pwv[1] = dk[2 * keyLen + 1];
        SecureZeroMemory(dk, sizeof dk);
        return true;
    }
    void refill() {
        for (size_t b = 0; b < sizeof blk; b += 16) {
            for (int i = 0; i < 16 && ++ctr[i] == 0; ++i) {}
            memcpy(blk + b, ctr, 16);
        }
        ULONG got = 0;
        BCryptEncrypt(key, blk, sizeof blk, nullptr, nullptr, 0, ks, sizeof ks, &got, 0);
        ksPos = 0; ksLen = sizeof ks;
    }
    void xcrypt(uint8_t* p, size_t n) {
        while (n) {
            if (ksPos == ksLen) refill();
            size_t k = std::min(n, ksLen - ksPos);
            for (size_t i = 0; i < k; ++i) p[i] ^= ks[ksPos + i];
            p += k; n -= k; ksPos += k;
        }
    }
    void hash(const uint8_t* p, size_t n) { BCryptHashData(mac, (PUCHAR)p, (ULONG)n, 0); }
    void final10(uint8_t* out) { uint8_t d[20]; BCryptFinishHash(mac, d, 20, 0); memcpy(out, d, 10); }
    ~WzAes() { if (mac) BCryptDestroyHash(mac); if (key) BCryptDestroyKey(key); }
};

// Passwords are UTF-8 internally; old tools used the OEM or ANSI code page, so those are tried too.
static std::vector<std::string> passwordVariants(const std::string& pw) {
    std::vector<std::string> v{ pw };
    std::wstring w = fromUtf8(pw);
    for (UINT cp : { (UINT)CP_OEMCP, (UINT)CP_ACP }) {
        int n = WideCharToMultiByte(cp, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        std::string s(n, '\0');
        WideCharToMultiByte(cp, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
        if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
    }
    return v;
}

// ---------------------------------------------------------------- opening

void Archive::close() {
    if (base) UnmapViewOfFile(base);
    if (hMap) CloseHandle(hMap);
    if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
    base = nullptr; hMap = nullptr; hFile = INVALID_HANDLE_VALUE;
}

static void addImpliedDirs(Archive& a) {
    std::unordered_set<std::wstring> have;
    for (auto& e : a.entries) if (e.dir) have.insert(e.path);
    size_t n = a.entries.size();
    for (size_t i = 0; i < n; ++i) {
        std::wstring p = a.entries[i].path;
        for (size_t k = p.rfind(L'/'); k != std::wstring::npos && k > 0; k = p.rfind(L'/')) {
            p.resize(k);
            if (!have.insert(p).second) break;
            Entry d;
            d.path = d.rawPath = p;
            d.dir = d.implied = true;
            d.attrs = FILE_ATTRIBUTE_DIRECTORY;
            a.entries.push_back(d);
        }
    }
}

// 1 = zip opened, 0 = not a zip, -1 = damaged zip (err set)
static int openZip(const std::wstring& file, Archive& a, std::wstring& err) {
    a.hFile = CreateFileW(longPath(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (a.hFile == INVALID_HANDLE_VALUE) { err = sysError(GetLastError()); return -1; }
    LARGE_INTEGER sz;
    GetFileSizeEx(a.hFile, &sz);
    a.fileSize = sz.QuadPart;
    if (a.fileSize < 22) return 0;
    a.hMap = CreateFileMappingW(a.hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!a.hMap) { err = sysError(GetLastError()); return -1; }
    a.base = (const uint8_t*)MapViewOfFile(a.hMap, FILE_MAP_READ, 0, 0, 0);
    if (!a.base) { err = sysError(GetLastError()); return -1; }

    // End of central directory: the last 64 KB (+22) can hold it, behind a comment.
    uint64_t tailLen = std::min<uint64_t>(a.fileSize, 65557);
    std::vector<uint8_t> tail(tailLen);
    if (!safeCopy(tail.data(), a.base + a.fileSize - tailLen, tailLen)) { err = L"The file could not be read."; return -1; }
    int64_t eo = -1;
    for (int64_t i = (int64_t)tailLen - 22; i >= 0; --i)
        if (rd32(&tail[i]) == 0x06054b50 && i + 22 + rd16(&tail[i + 20]) <= (int64_t)tailLen) { eo = i; break; }
    if (eo < 0) return 0;
    uint64_t eocdPos = a.fileSize - tailLen + eo;
    const uint8_t* e = &tail[eo];
    uint64_t count = rd16(e + 10), cdSize = rd32(e + 12), cdOfs = rd32(e + 16);
    uint64_t cdEnd = eocdPos;
    if (eocdPos >= 20) {
        uint8_t loc[20];
        if (safeCopy(loc, a.base + eocdPos - 20, 20) && rd32(loc) == 0x07064b50) {
            uint64_t z64 = rd64(loc + 8);
            uint8_t z[56];
            if (z64 + 56 <= a.fileSize && safeCopy(z, a.base + z64, 56) && rd32(z) == 0x06064b50) {
                count = rd64(z + 32); cdSize = rd64(z + 40); cdOfs = rd64(z + 48);
                cdEnd = z64;
            } else if (eocdPos >= 76 && safeCopy(z, a.base + eocdPos - 76, 56) && rd32(z) == 0x06064b50) {
                // locator offset is relative to a stripped prefix (self-extractor): the record sits right before it
                count = rd64(z + 32); cdSize = rd64(z + 40); cdOfs = rd64(z + 48);
                cdEnd = eocdPos - 76;
            }
        }
    }
    if (cdSize > cdEnd) { err = L"The archive's directory is damaged."; return -1; }
    uint64_t actual = cdEnd - cdSize;
    a.prefix = actual >= cdOfs ? actual - cdOfs : 0;
    std::vector<uint8_t> cd(cdSize);
    if (!safeCopy(cd.data(), a.base + actual, cdSize)) { err = L"The file could not be read."; return -1; }

    a.isZip = true;
    a.format = L"ZIP";
    size_t pos = 0;
    a.entries.reserve((size_t)std::min<uint64_t>(count, cdSize / 46));
    while (pos + 46 <= cd.size() && rd32(&cd[pos]) == 0x02014b50) {
        const uint8_t* c = &cd[pos];
        Entry en;
        uint16_t made = rd16(c + 4);
        en.flags = rd16(c + 8);
        en.method = rd16(c + 10);
        en.dosTime = rd16(c + 12);
        uint16_t dosDate = rd16(c + 14);
        en.crc = rd32(c + 16);
        en.packed = rd32(c + 20);
        en.size = rd32(c + 24);
        size_t nlen = rd16(c + 28), xlen = rd16(c + 30), clen = rd16(c + 32);
        uint32_t eattr = rd32(c + 38);
        en.localOfs = rd32(c + 42);
        if (pos + 46 + nlen + xlen + clen > cd.size()) break;
        const char* name = (const char*)c + 46;
        const uint8_t* x = c + 46 + nlen;
        std::wstring uniName;
        bool haveNtfs = false;
        for (size_t k = 0; k + 4 <= xlen;) {
            uint16_t id = rd16(x + k), len = rd16(x + k + 2);
            const uint8_t* d = x + k + 4;
            if (k + 4 + len > xlen) break;
            if (id == 0x0001) {
                size_t q = 0;
                en.zip64 = true;
                if (en.size == 0xFFFFFFFF && q + 8 <= len) { en.size = rd64(d + q); q += 8; }
                if (en.packed == 0xFFFFFFFF && q + 8 <= len) { en.packed = rd64(d + q); q += 8; }
                if (en.localOfs == 0xFFFFFFFF && q + 8 <= len) { en.localOfs = rd64(d + q); q += 8; }
            } else if (id == 0x000a && len >= 32) {
                for (size_t q = 4; q + 4 <= len;) {
                    uint16_t tag = rd16(d + q), tl = rd16(d + q + 2);
                    if (tag == 1 && tl >= 8 && q + 4 + 8 <= len) {
                        uint64_t v = rd64(d + q + 4);
                        en.mtime = { DWORD(v), DWORD(v >> 32) };
                        haveNtfs = true;
                    }
                    q += 4 + tl;
                }
            } else if (id == 0x5455 && len >= 5 && (d[0] & 1) && !haveNtfs) {
                en.mtime = unixToFileTime((int32_t)rd32(d + 1));
            } else if (id == 0x7075 && len > 5 && d[0] == 1) {
                if (rd32(d + 1) == crcOf(0, name, nlen)) uniName = decode(CP_UTF8, (const char*)d + 5, len - 5);
            } else if (id == 0x9901 && len >= 7) {
                en.aesVersion = rd16(d);
                en.aesStrength = d[4];
                en.aesMethod = rd16(d + 5);
            }
            k += 4 + len;
        }
        if (en.flags & 0x800) en.rawPath = decode(CP_UTF8, name, nlen);
        else if (!uniName.empty()) en.rawPath = uniName;
        else if (validUtf8(name, nlen)) en.rawPath = decode(CP_UTF8, name, nlen);
        else en.rawPath = decode(CP_OEMCP, name, nlen);
        if (!(en.mtime.dwLowDateTime | en.mtime.dwHighDateTime)) en.mtime = dosToFileTime(en.dosTime, dosDate);
        int host = made >> 8;
        en.attrs = (host == 3 || host == 19) ? 0 : (eattr & 0xFF & ~0x80u);  // keep R/H/S/D/A
        if (host == 3 || host == 19) {
            uint32_t mode = eattr >> 16;
            if ((mode & 0170000) == 0040000) en.attrs |= FILE_ATTRIBUTE_DIRECTORY;
            if ((mode & 0170000) == 0120000) en.link = true;
            if (mode && !(mode & 0200)) en.attrs |= FILE_ATTRIBUTE_READONLY;
            if (eattr & 0x10) en.attrs |= FILE_ATTRIBUTE_DIRECTORY;
        }
        en.dir = (nlen && (name[nlen - 1] == '/' || name[nlen - 1] == '\\')) || (en.attrs & FILE_ATTRIBUTE_DIRECTORY);
        if (en.dir) en.attrs |= FILE_ATTRIBUTE_DIRECTORY;
        en.attrs &= FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_DIRECTORY |
                    FILE_ATTRIBUTE_ARCHIVE;
        en.encrypted = en.flags & 1;
        en.path = sanitizePath(en.rawPath, en.unsafe);
        en.cdOfs = actual + pos;
        en.cdLen = uint32_t(46 + nlen + xlen + clen);
        uint16_t real = en.method == 99 ? en.aesMethod : en.method;
        if (!en.dir && (real != 0 && real != 8)) a.zipFallback = true;
        if (en.flags & 0x40) a.zipFallback = true;  // PKWARE strong encryption
        if (!en.path.empty() || !en.dir) a.entries.push_back(std::move(en));
        pos += 46 + nlen + xlen + clen;
    }
    (void)count;  // the directory itself is authoritative; counts are often wrong in damaged or old zips
    addImpliedDirs(a);
    return 1;
}

bool openArchive(const std::wstring& file, Archive& a, std::wstring& err, Progress* p) {
    a.close();
    a.entries.clear();
    a.file = file;
    a.isZip = a.zipFallback = a.needsPassword = false;
    err.clear();
    int r = openZip(file, a, err);
    if (r == 1) return true;
    if (r < 0) { a.close(); return false; }
    a.close();
    a.entries.clear();
    if (!openLib(file, a, err, p)) return false;
    addImpliedDirs(a);
    return true;
}

std::vector<size_t> expandSelection(const Archive& a, const std::vector<size_t>& sel) {
    std::unordered_set<std::wstring> dirs;
    std::vector<char> mark(a.entries.size());
    for (size_t i : sel) {
        mark[i] = 1;
        if (a.entries[i].dir) dirs.insert(a.entries[i].path);
    }
    if (!dirs.empty())
        for (size_t i = 0; i < a.entries.size(); ++i) {
            if (mark[i]) continue;
            const std::wstring& p = a.entries[i].path;
            for (size_t k = p.rfind(L'/'); k != std::wstring::npos; k = k ? p.rfind(L'/', k - 1) : std::wstring::npos) {
                if (dirs.count(p.substr(0, k))) { mark[i] = 1; break; }
                if (!k) break;
            }
        }
    std::vector<size_t> out;
    for (size_t i = 0; i < mark.size(); ++i) if (mark[i]) out.push_back(i);
    return out;
}

bool anyEncrypted(const Archive& a, const std::vector<size_t>& sel) {
    for (size_t i : sel) if (a.entries[i].encrypted && !a.entries[i].dir) return true;
    return false;
}

// ---------------------------------------------------------------- extraction helpers

bool createDirs(const std::wstring& d) {
    if (CreateDirectoryW(d.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) {
        return GetFileAttributesW(d.c_str()) & FILE_ATTRIBUTE_DIRECTORY;
    }
    if (GetLastError() != ERROR_PATH_NOT_FOUND) return false;
    size_t k = d.find_last_of(L'\\');
    if (k == std::wstring::npos || k < 7) return false;
    if (!createDirs(d.substr(0, k))) return false;
    return CreateDirectoryW(d.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

std::wstring joinTarget(const std::wstring& dest, const std::wstring& rel) {
    std::wstring t = dest;
    if (!t.empty() && t.back() != L'\\') t += L'\\';
    for (wchar_t c : rel) t += c == L'/' ? L'\\' : c;
    return t;
}

std::wstring stripRel(const std::wstring& path, const std::wstring& strip) {
    if (strip.empty()) return path;
    if (path.size() > strip.size() && path.compare(0, strip.size(), strip) == 0 && path[strip.size()] == L'/')
        return path.substr(strip.size() + 1);
    return {};
}

int OutFile::open(const std::wstring& target, Overwrite ow, uint64_t sizeHint, std::wstring& err) {
    path = longPath(target);
    size_t k = path.find_last_of(L'\\');
    if (k != std::wstring::npos) createDirs(path.substr(0, k));
    h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE && (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS)) {
        DWORD at = GetFileAttributesW(path.c_str());
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) {
            err = L"A folder with this name already exists: " + target;
            path.clear();
            return -1;
        }
        if (ow == Overwrite::Skip) { path.clear(); return 1; }
        if (ow == Overwrite::Fail) { err = L"The file already exists: " + target; path.clear(); return -1; }
        if (at & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
            SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) {
        err = sysError(GetLastError()) + L": " + target;
        path.clear();
        return -1;
    }
    if (sizeHint > (1u << 20)) {
        FILE_ALLOCATION_INFO ai{};
        ai.AllocationSize.QuadPart = (LONGLONG)sizeHint;
        SetFileInformationByHandle(h, FileAllocationInfo, &ai, sizeof ai);
    }
    return 0;
}
bool OutFile::write(const void* p, size_t n) {
    while (n) {
        DWORD k = (DWORD)std::min<size_t>(n, 1u << 30), w = 0;
        if (!WriteFile(h, p, k, &w, nullptr) || w != k) return false;
        p = (const uint8_t*)p + k; n -= k;
    }
    return true;
}
bool OutFile::seek(uint64_t pos) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)pos;
    return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && SetEndOfFile(h);
}
void OutFile::finish(const FILETIME& mtime, DWORD attrs) {
    if (h == INVALID_HANDLE_VALUE) return;
    if (mtime.dwLowDateTime | mtime.dwHighDateTime) SetFileTime(h, nullptr, nullptr, &mtime);
    CloseHandle(h);
    h = INVALID_HANDLE_VALUE;
    DWORD keep = attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    if (keep) SetFileAttributesW(path.c_str(), keep | (attrs & FILE_ATTRIBUTE_ARCHIVE));
    path.clear();
}
void OutFile::abort() {
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    if (!path.empty()) { DeleteFileW(path.c_str()); path.clear(); }
}

void setDirTimes(std::vector<std::pair<std::wstring, FILETIME>>& dirs) {
    std::sort(dirs.begin(), dirs.end(), [](auto& a, auto& b) { return a.first.size() > b.first.size(); });
    for (auto& [d, t] : dirs) {
        if (!(t.dwLowDateTime | t.dwHighDateTime)) continue;
        HANDLE h = CreateFileW(longPath(d).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, nullptr, nullptr, &t); CloseHandle(h); }
    }
}

// ---------------------------------------------------------------- zip extraction

struct EntryCrypt {
    std::unique_ptr<ZipCrypto> zc;
    std::unique_ptr<WzAes> aes;
};

// Positions the reader after the local header and any encryption header; checks the password.
// Returns "" or an error. dataOfs/dataLen describe the (still encrypted) payload.
static std::wstring prepareEntry(Archive& a, const Entry& e, const std::string& pw, EntryCrypt& cr, uint64_t& dataOfs,
                                 uint64_t& dataLen) {
    uint8_t lh[30];
    uint64_t lo = a.prefix + e.localOfs;
    if (lo + 30 > a.fileSize || !safeCopy(lh, a.base + lo, 30) || rd32(lh) != 0x04034b50)
        return L"Damaged archive (bad local header): " + e.rawPath;
    dataOfs = lo + 30 + rd16(lh + 26) + rd16(lh + 28);
    dataLen = e.packed;
    if (dataOfs + dataLen > a.fileSize) return L"Damaged archive (data runs past the end): " + e.rawPath;
    if (!e.encrypted) return {};
    if (pw.empty()) return L"A password is needed for " + e.rawPath;
    cryptoInit();
    if (e.method == 99) {
        int saltLen = 4 * (e.aesStrength + 1);
        if (e.aesStrength < 1 || e.aesStrength > 3 || dataLen < (uint64_t)saltLen + 12) return L"Damaged archive: " + e.rawPath;
        uint8_t hdr[18];
        if (!safeCopy(hdr, a.base + dataOfs, saltLen + 2)) return L"The archive could not be read.";
        for (auto& v : passwordVariants(pw)) {
            auto aes = std::make_unique<WzAes>();
            if (aes->init(v, hdr, e.aesStrength) && aes->pwv[0] == hdr[saltLen] && aes->pwv[1] == hdr[saltLen + 1]) {
                cr.aes = std::move(aes);
                break;
            }
        }
        if (!cr.aes) return L"Wrong password";
        dataOfs += saltLen + 2;
        dataLen -= saltLen + 2 + 10;
        return {};
    }
    if (dataLen < 12) return L"Damaged archive: " + e.rawPath;
    uint8_t hdr[12];
    if (!safeCopy(hdr, a.base + dataOfs, 12)) return L"The archive could not be read.";
    uint8_t check = (e.flags & 8) ? uint8_t(e.dosTime >> 8) : uint8_t(e.crc >> 24);
    for (auto& v : passwordVariants(pw)) {
        auto zc = std::make_unique<ZipCrypto>(v);
        uint8_t t[12];
        memcpy(t, hdr, 12);
        zc->decrypt(t, 12);
        if (t[11] == check) { cr.zc = std::move(zc); break; }
    }
    if (!cr.zc) return L"Wrong password";
    dataOfs += 12;
    dataLen -= 12;
    return {};
}

bool checkPassword(Archive& a, const std::vector<size_t>& sel, const std::string& pw) {
    if (!a.isZip || a.zipFallback) return true;
    for (size_t i : sel) {
        const Entry& e = a.entries[i];
        if (!e.encrypted || e.dir) continue;
        EntryCrypt cr;
        uint64_t o, l;
        return prepareEntry(a, e, pw, cr, o, l).empty();
    }
    return true;
}

static std::wstring extractZipEntry(Archive& a, const Entry& e, const std::wstring& target, Overwrite ow, Progress& p,
                                    std::vector<uint8_t>& inBuf, std::vector<uint8_t>& outBuf, bool& fatal) {
    EntryCrypt cr;
    uint64_t ofs, len;
    std::wstring err = prepareEntry(a, e, a.password, cr, ofs, len);
    if (!err.empty()) {
        fatal = err == L"Wrong password" || err.rfind(L"A password", 0) == 0;
        p.done += e.size;
        return err;
    }
    OutFile out;
    bool test = target.empty();
    if (!test) {
        int r = out.open(target, ow, e.size, err);
        if (r == 1) { p.done += e.size; return {}; }
        if (r < 0) { fatal = true; return err; }
    }
    uint16_t method = e.method == 99 ? e.aesMethod : e.method;
    uint32_t crc = 0;
    uint64_t written = 0;
    auto emit = [&](const uint8_t* d, size_t n) -> bool {
        crc = crcOf(crc, d, n);
        written += n;
        p.done += n;
        return test || out.write(d, n);
    };
    mz_stream s{};
    if (method == 8) mz_inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS);
    bool ended = method != 8;
    uint64_t left = len;
    while (true) {
        if (p.cancel) { err = L"Cancelled"; break; }
        if ((method != 8 || s.avail_in == 0) && left) {
            size_t n = (size_t)std::min<uint64_t>(left, inBuf.size());
            if (!safeCopy(inBuf.data(), a.base + ofs, n)) { err = L"The archive could not be read."; fatal = true; break; }
            ofs += n; left -= n;
            if (cr.aes) { cr.aes->hash(inBuf.data(), n); cr.aes->xcrypt(inBuf.data(), n); }
            if (cr.zc) cr.zc->decrypt(inBuf.data(), n);
            if (method != 8) {
                if (!emit(inBuf.data(), n)) { err = sysError(GetLastError()) + L": " + target; fatal = true; break; }
                continue;
            }
            s.next_in = inBuf.data();
            s.avail_in = (unsigned)n;
        }
        if (method != 8) break;
        s.next_out = outBuf.data();
        s.avail_out = (unsigned)outBuf.size();
        int r = mz_inflate(&s, MZ_SYNC_FLUSH);
        size_t got = outBuf.size() - s.avail_out;
        if (got && !emit(outBuf.data(), got)) { err = sysError(GetLastError()) + L": " + target; fatal = true; break; }
        if (r == MZ_STREAM_END) { ended = true; break; }
        if (r == MZ_BUF_ERROR && s.avail_in == 0 && left == 0 && got == 0) { err = L"Unexpected end of data in " + e.rawPath; break; }
        if (r < 0 && r != MZ_BUF_ERROR) { err = L"Data error in " + e.rawPath + (e.encrypted ? L" (wrong password?)" : L""); break; }
    }
    if (method == 8) mz_inflateEnd(&s);
    if (err.empty() && !ended) err = L"Unexpected end of data in " + e.rawPath;
    if (err.empty() && cr.aes) {
        uint8_t want[10], got[10];
        cr.aes->final10(got);
        if (!safeCopy(want, a.base + ofs, 10) || memcmp(want, got, 10)) err = L"Authentication failed (wrong password or damaged data): " + e.rawPath;
    }
    bool checkCrc = !(e.method == 99 && e.aesVersion == 2);
    if (err.empty() && checkCrc && crc != e.crc) err = L"CRC error (damaged data): " + e.rawPath;
    if (err.empty() && written != e.size) err = L"Size mismatch (damaged data): " + e.rawPath;
    if (!err.empty()) {
        p.done += e.size > written ? e.size - written : 0;
        out.abort();
        return err;
    }
    if (!test) out.finish(e.mtime, e.attrs);
    return {};
}

static std::wstring extractZip(Archive& a, const std::vector<size_t>& sel, const std::wstring& dest,
                               const std::wstring& strip, Overwrite ow, Progress& p) {
    bool test = dest.empty();
    std::vector<std::pair<size_t, std::wstring>> tasks;
    std::vector<std::pair<std::wstring, FILETIME>> dirs;
    int unsafe = 0;
    uint64_t total = 0;
    for (size_t i : sel) {
        const Entry& e = a.entries[i];
        if (e.unsafe) { ++unsafe; continue; }
        std::wstring rel = stripRel(e.path, strip);
        if (rel.empty()) continue;
        std::wstring target = test ? L"" : joinTarget(dest, rel);
        if (e.dir) {
            if (!test) {
                if (!createDirs(longPath(target))) return sysError(GetLastError()) + L": " + target;
                if (!e.implied) dirs.push_back({ target, e.mtime });
            }
            continue;
        }
        tasks.push_back({ i, target });
        total += e.size;
    }
    if (unsafe) p.warn(std::to_wstring(unsafe) + L" entr" + (unsafe == 1 ? L"y" : L"ies") +
                       L" with paths outside the destination (\"..\") were skipped for safety.");
    p.total = total;
    std::sort(tasks.begin(), tasks.end(), [&](auto& x, auto& y) { return a.entries[x.first].size > a.entries[y.first].size; });
    std::atomic<size_t> next{0};
    std::mutex em;
    std::wstring firstErr;
    int errors = 0;
    std::atomic<bool> fatalStop{false};
    unsigned nt = (unsigned)std::min<size_t>(threadCount(), tasks.size());
    auto work = [&] {
        std::vector<uint8_t> in(1 << 20), out(1 << 20);
        for (;;) {
            size_t k = next++;
            if (k >= tasks.size() || p.cancel || fatalStop) break;
            const Entry& e = a.entries[tasks[k].first];
            p.setCurrent(e.path);
            bool fatal = false;
            std::wstring err = extractZipEntry(a, e, tasks[k].second, ow, p, in, out, fatal);
            if (!err.empty() && err != L"Cancelled") {
                std::lock_guard l(em);
                if (firstErr.empty()) firstErr = err;
                ++errors;
                if (fatal) fatalStop = true;
            }
        }
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < nt; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    if (!test) setDirTimes(dirs);
    if (p.cancel) return L"Cancelled";
    if (errors > 1) firstErr += L"\n(" + std::to_wstring(errors - 1) + L" more error" + (errors > 2 ? L"s" : L"") + L")";
    return firstErr;
}

std::wstring extractArchive(Archive& a, const std::vector<size_t>& sel0, const std::wstring& dest,
                            const std::wstring& strip, Overwrite ow, Progress& p) {
    std::vector<size_t> sel;
    if (sel0.empty()) for (size_t i = 0; i < a.entries.size(); ++i) sel.push_back(i);
    else sel = expandSelection(a, sel0);
    if (!dest.empty() && !createDirs(longPath(dest))) return sysError(GetLastError()) + L": " + dest;
    std::wstring r = a.isZip && !a.zipFallback ? extractZip(a, sel, dest, strip, ow, p) : extractLib(a, sel, dest, strip, ow, p);
    if (r.empty() && p.cancel) r = L"Cancelled";
    return r;
}

std::wstring smartExtractDest(const Archive& a, std::wstring& strip) {
    strip.clear();
    std::wstring full = longPath(a.file).substr(4);
    if (full.rfind(L"UNC\\", 0) == 0) full = L"\\" + full.substr(3);
    size_t k = full.find_last_of(L'\\');
    std::wstring dir = full.substr(0, k), base = full.substr(k + 1);
    auto dropExt = [](const std::wstring& s) {
        size_t d = s.rfind(L'.');
        return d == std::wstring::npos || d == 0 ? s : s.substr(0, d);
    };
    base = dropExt(base);
    if (base.size() > 4 && _wcsicmp(base.c_str() + base.size() - 4, L".tar") == 0) base = dropExt(base);
    if (base.empty()) base = L"Extracted";
    std::unordered_set<std::wstring> tops;
    for (auto& e : a.entries)
        if (!e.unsafe && !e.path.empty()) tops.insert(e.path.substr(0, e.path.find(L'/')));
    if (tops.size() == 1 && GetFileAttributesW(longPath(joinTarget(dir, *tops.begin())).c_str()) == INVALID_FILE_ATTRIBUTES)
        return dir;
    std::wstring d = joinTarget(dir, base);
    for (int n = 2; GetFileAttributesW(longPath(d).c_str()) != INVALID_FILE_ATTRIBUTES; ++n)
        d = joinTarget(dir, base + L" (" + std::to_wstring(n) + L")");
    return d;
}

// ---------------------------------------------------------------- collecting files to add

static void addFound(const std::wstring& full, const std::wstring& name, const WIN32_FIND_DATAW& fd, const std::wstring& ex,
                     std::vector<NewItem>& out, Progress* p, int depth);

static void walkDir(const std::wstring& dir, const std::wstring& prefix, const std::wstring& ex, std::vector<NewItem>& out,
                    Progress* p, int depth) {
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND && p) p->warn(L"Could not read folder " + dir.substr(4) + L": " + sysError(GetLastError()));
        return;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (p && p->cancel) break;
        addFound(dir + L"\\" + fd.cFileName, prefix + fd.cFileName, fd, ex, out, p, depth + 1);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

static void addFound(const std::wstring& full, const std::wstring& name, const WIN32_FIND_DATAW& fd, const std::wstring& ex,
                     std::vector<NewItem>& out, Progress* p, int depth) {
    if (!ex.empty() && (_wcsicmp(full.c_str(), ex.c_str()) == 0 || _wcsicmp(full.c_str(), (ex + L".packa-tmp").c_str()) == 0))
        return;
    NewItem it;
    it.src = full;
    it.name = name;
    it.dir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    it.size = it.dir ? 0 : (uint64_t(fd.nFileSizeHigh) << 32 | fd.nFileSizeLow);
    it.mtime = fd.ftLastWriteTime;
    it.atime = fd.ftLastAccessTime;
    it.ctime = fd.ftCreationTime;
    it.attrs = fd.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                      FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_ARCHIVE);
    if (p) {
        p->total += it.size;
        if ((out.size() & 255) == 0) p->setCurrent(name);
    }
    out.push_back(it);
    // Junctions and directory symlinks are stored as empty folders: following them can loop forever.
    if (it.dir && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && depth < 512)
        walkDir(full, name + L"/", ex, out, p, depth);
}

void collectItems(const std::vector<std::wstring>& paths, const std::wstring& prefix, const std::wstring& exclude,
                  std::vector<NewItem>& out, Progress* p) {
    std::wstring ex = exclude.empty() ? L"" : longPath(exclude);
    for (auto& path : paths) {
        std::wstring lp = longPath(path);
        while (lp.size() > 7 && lp.back() == L'\\') lp.pop_back();
        WIN32_FIND_DATAW fd{};
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExW(lp.c_str(), GetFileExInfoStandard, &fa)) {
            if (p) p->warn(L"Not found: " + path);
            continue;
        }
        fd.dwFileAttributes = fa.dwFileAttributes;
        fd.ftCreationTime = fa.ftCreationTime;
        fd.ftLastAccessTime = fa.ftLastAccessTime;
        fd.ftLastWriteTime = fa.ftLastWriteTime;
        fd.nFileSizeHigh = fa.nFileSizeHigh;
        fd.nFileSizeLow = fa.nFileSizeLow;
        std::wstring name = lp.substr(lp.find_last_of(L'\\') + 1);
        if (name.size() == 2 && name[1] == L':') {  // a whole drive: add its contents
            walkDir(lp, prefix, ex, out, p, 0);
            continue;
        }
        addFound(lp, prefix + name, fd, ex, out, p, 0);
    }
}

// ---------------------------------------------------------------- zip writing

namespace {
struct BufWriter {
    HANDLE h;
    std::vector<uint8_t> buf = std::vector<uint8_t>(4 << 20);
    size_t n = 0;
    uint64_t pos = 0;
    DWORD error = 0;
    explicit BufWriter(HANDLE h) : h(h) {}
    void raw(const void* p, size_t k) {
        DWORD w = 0;
        if (!error && (!WriteFile(h, p, (DWORD)k, &w, nullptr) || w != k)) error = GetLastError() ? GetLastError() : ERROR_DISK_FULL;
    }
    void flush() { if (n) raw(buf.data(), n); n = 0; }
    void write(const void* p, size_t k) {
        pos += k;
        const uint8_t* s = (const uint8_t*)p;
        if (k >= buf.size()) { flush(); while (k) { size_t c = std::min<size_t>(k, 1 << 30); raw(s, c); s += c; k -= c; } return; }
        while (k) {
            size_t c = std::min(k, buf.size() - n);
            memcpy(buf.data() + n, s, c);
            n += c; s += c; k -= c;
            if (n == buf.size()) flush();
        }
    }
    void write(const std::string& s) { write(s.data(), s.size()); }
    void patch(uint64_t at, const std::string& s) {
        flush();
        LARGE_INTEGER li;
        li.QuadPart = (LONGLONG)at;
        SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
        raw(s.data(), s.size());
        li.QuadPart = (LONGLONG)pos;
        SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
    }
};
struct WChunk { uint32_t item, len; uint64_t off; bool first, last; };
struct WRes { std::vector<uint8_t> data; uint32_t crc = 0, inLen = 0; bool stored = false, ready = false; std::wstring err; };
struct SrcFile { std::mutex m; HANDLE h = INVALID_HANDLE_VALUE; DWORD err = 0; std::atomic<uint32_t> left{0}; };
}  // namespace

static void aesWrap(const std::string& pw, std::vector<uint8_t>& data) {
    uint8_t salt[16];
    BCryptGenRandom(nullptr, salt, 16, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    WzAes aes;
    aes.init(pw, salt, 3);
    aes.xcrypt(data.data(), data.size());
    aes.hash(data.data(), data.size());
    std::vector<uint8_t> out(salt, salt + 16);
    out.push_back(aes.pwv[0]);
    out.push_back(aes.pwv[1]);
    out.insert(out.end(), data.begin(), data.end());
    uint8_t mac[10];
    aes.final10(mac);
    out.insert(out.end(), mac, mac + 10);
    data.swap(out);
}

// Copy of a kept entry's central record with its local offset moved (and ZIP64 data rebuilt).
static std::string rebaseCentral(const uint8_t* c, uint32_t len, const Entry& e, uint64_t ofs) {
    size_t nlen = rd16(c + 28), xlen = rd16(c + 30), clen = rd16(c + 32);
    std::string other;
    const uint8_t* x = c + 46 + nlen;
    for (size_t k = 0; k + 4 <= xlen;) {
        uint16_t id = rd16(x + k), l = rd16(x + k + 2);
        if (k + 4 + l > xlen) break;
        if (id != 0x0001) other.append((const char*)x + k, 4 + l);
        k += 4 + l;
    }
    std::string z;
    if (e.size >= 0xFFFFFFFF) put64(z, e.size);
    if (e.packed >= 0xFFFFFFFF) put64(z, e.packed);
    if (ofs >= 0xFFFFFFFF) put64(z, ofs);
    std::string r((const char*)c, 46);
    auto set32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) r[at + i] = char(v >> (8 * i)); };
    set32(20, e.packed >= 0xFFFFFFFF ? 0xFFFFFFFF : uint32_t(e.packed));
    set32(24, e.size >= 0xFFFFFFFF ? 0xFFFFFFFF : uint32_t(e.size));
    set32(42, ofs >= 0xFFFFFFFF ? 0xFFFFFFFF : uint32_t(ofs));
    std::string ex;
    if (!z.empty()) { put16(ex, 1); put16(ex, (uint32_t)z.size()); ex += z; if (rd16(c + 6) < 45) { r[6] = 45; r[7] = 0; } }
    ex += other;
    r[30] = char(ex.size() & 255); r[31] = char(ex.size() >> 8);
    r.append((const char*)c + 46, nlen);
    r += ex;
    r.append((const char*)c + 46 + nlen + xlen, clen);
    (void)len;
    return r;
}

std::wstring writeZip(const std::wstring& out, Archive* src, const std::vector<size_t>& keep, std::vector<NewItem>& items,
                      const ZipOptions& o, Progress& p) {
    cryptoInit();
    std::wstring tmp = longPath(out + L".packa-tmp");
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return sysError(GetLastError()) + L": " + out;
    BufWriter w(h);
    std::vector<std::string> central;
    uint64_t total = 0;
    if (src) for (size_t i : keep) total += src->entries[i].packed;
    for (auto& it : items) total += it.size;
    p.total = total;
    p.done = 0;
    std::wstring err;
    auto fail = [&](const std::wstring& e) { if (err.empty()) err = e; };

    // 1. entries kept from the source archive, copied verbatim
    std::vector<uint8_t> copyBuf(1 << 20);
    if (src)
        for (size_t i : keep) {
            const Entry& e = src->entries[i];
            if (e.implied || p.cancel) continue;
            uint8_t lh[30];
            uint64_t lo = src->prefix + e.localOfs;
            if (!safeCopy(lh, src->base + lo, 30) || rd32(lh) != 0x04034b50) { fail(L"Damaged archive: " + e.rawPath); break; }
            uint64_t end = lo + 30 + rd16(lh + 26) + rd16(lh + 28) + e.packed;
            if (e.flags & 8) {
                uint8_t sig[4] = {};
                safeCopy(sig, src->base + end, 4);
                end += (rd32(sig) == 0x08074b50 ? 4 : 0) + 4 + (e.zip64 ? 16 : 8);
            }
            if (end > src->fileSize) { fail(L"Damaged archive: " + e.rawPath); break; }
            uint64_t ofs = w.pos;
            for (uint64_t q = lo; q < end;) {
                size_t c = (size_t)std::min<uint64_t>(end - q, copyBuf.size());
                if (!safeCopy(copyBuf.data(), src->base + q, c)) { fail(L"The archive could not be read."); break; }
                w.write(copyBuf.data(), c);
                q += c;
            }
            std::vector<uint8_t> cd(e.cdLen);
            safeCopy(cd.data(), src->base + e.cdOfs, e.cdLen);
            central.push_back(rebaseCentral(cd.data(), e.cdLen, e, ofs));
            p.done += e.packed;
        }

    // 2. new items: 1 MB chunks compressed on every core, written in order
    const uint32_t CH = 1 << 20;
    std::vector<WChunk> chunks;
    std::vector<size_t> firstChunk(items.size(), 0);
    std::vector<uint32_t> nChunks(items.size(), 0);
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].dir || !items[i].size) continue;
        uint64_t n = (items[i].size + CH - 1) / CH;
        firstChunk[i] = chunks.size();
        nChunks[i] = (uint32_t)n;
        for (uint64_t j = 0; j < n; ++j)
            chunks.push_back({ (uint32_t)i, (uint32_t)std::min<uint64_t>(CH, items[i].size - j * CH), j * CH, j == 0, j == n - 1 });
    }
    std::unique_ptr<SrcFile[]> srcFiles(new SrcFile[items.size() ? items.size() : 1]);
    for (size_t i = 0; i < items.size(); ++i) srcFiles[i].left = nChunks[i];
    unsigned nt = o.threads ? o.threads : threadCount();
    size_t ring = nt * 3;
    std::vector<WRes> slots(ring);
    std::mutex m;
    std::condition_variable cvWork, cvDone;
    size_t nextChunk = 0, consumed = 0;
    bool stop = false;
    std::vector<std::vector<uint8_t>> spare;  // output buffers handed back by the writer (no 1 MB allocation per chunk)
    mz_uint flags = tdefl_create_comp_flags_from_zip_params(std::clamp(o.level, 1, 9), -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY);

    auto process = [&](const WChunk& c, WRes& r, std::vector<uint8_t>& in, std::vector<uint8_t>& tmpOut, tdefl_compressor* comp) {
        const NewItem& it = items[c.item];
        in.resize(c.len);
        if (it.src.empty()) {
            memcpy(in.data(), it.mem.data() + c.off, c.len);
            r.inLen = c.len;
        } else {
            // One handle per file, shared by the chunks reading it: every open costs an antivirus check.
            SrcFile& sf = srcFiles[c.item];
            HANDLE f;
            {
                std::lock_guard l(sf.m);
                if (sf.h == INVALID_HANDLE_VALUE && !sf.err) {
                    sf.h = CreateFileW(it.src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                       OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                    if (sf.h == INVALID_HANDLE_VALUE) sf.err = GetLastError();
                }
                f = sf.h;
            }
            if (f == INVALID_HANDLE_VALUE) { r.err = sysError(sf.err); return; }
            DWORD got = 0, total2 = 0;
            for (;;) {
                OVERLAPPED ov{};
                uint64_t pos = c.off + total2;
                ov.Offset = DWORD(pos);
                ov.OffsetHigh = DWORD(pos >> 32);
                if (total2 >= c.len || !ReadFile(f, in.data() + total2, c.len - total2, &got, &ov) || !got) break;
                total2 += got;
            }
            DWORD le = GetLastError();
            if (--sf.left == 0) { std::lock_guard l(sf.m); CloseHandle(sf.h); sf.h = INVALID_HANDLE_VALUE; }
            if (total2 < c.len && !(c.last && (total2 > 0 || c.first))) { r.err = total2 ? L"The file changed while it was read" : sysError(le); return; }
            if (le == ERROR_HANDLE_EOF) le = 0;
            r.inLen = total2;
        }
        r.crc = crcOf(0, in.data(), r.inLen);
        bool whole = c.first && c.last;
        if (o.level == 0) {
            r.data.assign(in.begin(), in.begin() + r.inLen);
            r.stored = true;
        } else {
            tmpOut.resize(r.inLen + (r.inLen >> 8) + 128);
            tdefl_init(comp, nullptr, nullptr, (int)flags);
            size_t inPos = 0, outPos = 0;
            tdefl_flush fl = c.last ? TDEFL_FINISH : TDEFL_FULL_FLUSH;
            for (;;) {
                size_t inSz = r.inLen - inPos, outSz = tmpOut.size() - outPos;
                tdefl_status st = tdefl_compress(comp, in.data() + inPos, &inSz, tmpOut.data() + outPos, &outSz, fl);
                inPos += inSz; outPos += outSz;
                if (st < 0) { r.err = L"Compression failed"; return; }
                if (st == TDEFL_STATUS_DONE) break;
                if (outPos == tmpOut.size()) { tmpOut.resize(tmpOut.size() * 2); continue; }
                if (inPos == r.inLen && fl != TDEFL_FINISH) break;
            }
            if (whole && outPos >= r.inLen) {
                r.data.assign(in.begin(), in.begin() + r.inLen);
                r.stored = true;
            } else {
                r.data.assign(tmpOut.begin(), tmpOut.begin() + outPos);
            }
        }
        if (whole && !o.password.empty()) aesWrap(o.password, r.data);
    };
    auto worker = [&] {
        tdefl_compressor* comp = (tdefl_compressor*)malloc(sizeof(tdefl_compressor));
        std::vector<uint8_t> in, tmpOut, r0buf;
        for (;;) {
            size_t k;
            {
                std::unique_lock l(m);
                cvWork.wait(l, [&] { return stop || nextChunk >= chunks.size() || nextChunk < consumed + ring; });
                if (stop || nextChunk >= chunks.size()) break;
                k = nextChunk++;
                if (!spare.empty()) { r0buf = std::move(spare.back()); spare.pop_back(); }
            }
            WRes r;
            r.data = std::move(r0buf);
            process(chunks[k], r, in, tmpOut, comp);
            {
                std::lock_guard l(m);
                slots[k % ring] = std::move(r);
                slots[k % ring].ready = true;
            }
            cvDone.notify_all();
        }
        free(comp);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < nt && !chunks.empty(); ++t) pool.emplace_back(worker);
    auto take = [&](size_t k) {
        std::unique_lock l(m);
        cvDone.wait(l, [&] { return slots[k % ring].ready; });
        WRes r = std::move(slots[k % ring]);
        slots[k % ring] = WRes{};
        consumed = k + 1;
        l.unlock();
        cvWork.notify_all();
        return r;
    };

    auto giveBack = [&](std::vector<uint8_t>& b) {
        if (b.capacity() < (CH >> 2)) return;
        b.clear();
        std::lock_guard l(m);
        if (spare.size() < ring) spare.push_back(std::move(b));
    };
    bool enc = !o.password.empty();
    int deflHint = o.level >= 8 ? 2 : o.level <= 2 ? 4 : 0;
    for (size_t i = 0; i < items.size() && err.empty(); ++i) {
        if (p.cancel) { err = L"Cancelled"; break; }
        if (w.error) break;
        NewItem& it = items[i];
        std::string name = toUtf8(it.name);
        if (it.dir) name += '/';
        bool utf = std::any_of(name.begin(), name.end(), [](char ch) { return (unsigned char)ch >= 0x80; });
        uint16_t dt, dd;
        fileTimeToDos(it.mtime, dt, dd);
        uint32_t n = nChunks[i];
        WRes r0;
        if (n) {
            p.setCurrent(it.name);
            r0 = take(firstChunk[i]);
            if (!r0.err.empty()) {
                p.warn(L"Skipped " + it.name + L": " + r0.err);
                for (uint32_t j = 1; j < n; ++j) take(firstChunk[i] + j);
                p.done += it.size;
                continue;
            }
        }
        bool fileEnc = enc && n;
        uint16_t method = it.dir || !n ? 0 : (n == 1 ? (r0.stored ? 0 : 8) : (o.level == 0 ? 0 : 8));
        bool z64 = o.forceZip64 || it.size > 0xFF000000ull;
        uint16_t flags16 = uint16_t((utf ? 0x800 : 0) | (fileEnc ? 1 : 0) | (method == 8 ? deflHint : 0));
        uint16_t need = uint16_t(fileEnc ? 51 : z64 ? 45 : 20);
        std::string aesX;
        if (fileEnc) { put16(aesX, 0x9901); put16(aesX, 7); put16(aesX, 2); aesX += "AE"; aesX += char(3); put16(aesX, method); }

        uint64_t hdrPos = w.pos, usize = 0, csize = 0;
        uint32_t crc = 0;
        auto localHeader = [&](uint32_t crcV, uint64_t cs, uint64_t us) {
            std::string s;
            put32(s, 0x04034b50); put16(s, need); put16(s, flags16); put16(s, fileEnc ? 99 : method);
            put16(s, dt); put16(s, dd); put32(s, crcV);
            put32(s, z64 ? 0xFFFFFFFF : uint32_t(cs)); put32(s, z64 ? 0xFFFFFFFF : uint32_t(us));
            put16(s, (uint32_t)name.size()); put16(s, (z64 ? 20 : 0) + (uint32_t)aesX.size());
            s += name;
            if (z64) { put16(s, 1); put16(s, 16); put64(s, us); put64(s, cs); }
            s += aesX;
            return s;
        };
        if (n <= 1) {
            if (n == 1) { usize = r0.inLen; csize = r0.data.size(); crc = fileEnc ? 0 : r0.crc; }
            w.write(localHeader(crc, csize, usize));
            if (n == 1) { w.write(r0.data.data(), r0.data.size()); giveBack(r0.data); }
            p.done += it.size;
        } else {
            w.write(localHeader(0, 0, 0));
            std::unique_ptr<WzAes> aes;
            if (fileEnc) {
                uint8_t salt[16];
                BCryptGenRandom(nullptr, salt, 16, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
                aes = std::make_unique<WzAes>();
                aes->init(o.password, salt, 3);
                w.write(salt, 16);
                w.write(aes->pwv, 2);
                csize += 18;
            }
            WRes r = std::move(r0);
            for (uint32_t j = 0;; ++j) {
                if (j) {
                    r = take(firstChunk[i] + j);
                    if (!r.err.empty()) { fail(L"Could not read " + it.src.substr(4) + L": " + r.err); break; }
                    crc = crc32Combine(crc, r.crc, r.inLen);
                } else {
                    crc = r.crc;
                }
                if (aes) { aes->xcrypt(r.data.data(), r.data.size()); aes->hash(r.data.data(), r.data.size()); }
                w.write(r.data.data(), r.data.size());
                csize += r.data.size();
                usize += r.inLen;
                p.done += r.inLen;
                giveBack(r.data);
                if (j + 1 == n || p.cancel) break;
            }
            if (!err.empty() || p.cancel) {  // remaining chunks are abandoned when the pool stops
                if (err.empty()) err = L"Cancelled";
                break;
            }
            if (aes) { uint8_t mac[10]; aes->final10(mac); w.write(mac, 10); csize += 10; }
            if (fileEnc) crc = 0;
            std::string fix;
            put32(fix, crc);
            w.patch(hdrPos + 14, fix);
            if (z64) {
                std::string zz;
                put64(zz, usize); put64(zz, csize);
                w.patch(hdrPos + 30 + name.size() + 4, zz);
            } else {
                std::string sz;
                put32(sz, uint32_t(csize)); put32(sz, uint32_t(usize));
                w.patch(hdrPos + 18, sz);
            }
        }
        // central directory record
        bool cz = o.forceZip64 || usize >= 0xFFFFFFFF || csize >= 0xFFFFFFFF || hdrPos >= 0xFFFFFFFF;
        std::string zx;
        if (cz) {
            std::string z;
            if (o.forceZip64 || usize >= 0xFFFFFFFF) put64(z, usize);
            if (o.forceZip64 || csize >= 0xFFFFFFFF) put64(z, csize);
            if (o.forceZip64 || hdrPos >= 0xFFFFFFFF) put64(z, hdrPos);
            put16(zx, 1); put16(zx, (uint32_t)z.size()); zx += z;
        }
        std::string ntfs;
        put16(ntfs, 0x000a); put16(ntfs, 32); put32(ntfs, 0); put16(ntfs, 1); put16(ntfs, 24);
        put64(ntfs, uint64_t(it.mtime.dwHighDateTime) << 32 | it.mtime.dwLowDateTime);
        put64(ntfs, uint64_t(it.atime.dwHighDateTime) << 32 | it.atime.dwLowDateTime);
        put64(ntfs, uint64_t(it.ctime.dwHighDateTime) << 32 | it.ctime.dwLowDateTime);
        if (!(it.mtime.dwLowDateTime | it.mtime.dwHighDateTime)) ntfs.clear();
        std::string c;
        put32(c, 0x02014b50); put16(c, 0x003F); put16(c, uint32_t(std::max<int>(need, cz ? 45 : 20)));
        put16(c, flags16); put16(c, fileEnc ? 99 : method); put16(c, dt); put16(c, dd); put32(c, crc);
        put32(c, (o.forceZip64 || csize >= 0xFFFFFFFF) ? 0xFFFFFFFF : uint32_t(csize));
        put32(c, (o.forceZip64 || usize >= 0xFFFFFFFF) ? 0xFFFFFFFF : uint32_t(usize));
        put16(c, (uint32_t)name.size()); put16(c, uint32_t(zx.size() + ntfs.size() + aesX.size())); put16(c, 0);
        put16(c, 0); put16(c, 0);
        put32(c, it.attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_DIRECTORY |
                             FILE_ATTRIBUTE_ARCHIVE) | (it.dir ? FILE_ATTRIBUTE_DIRECTORY : 0));
        put32(c, (o.forceZip64 || hdrPos >= 0xFFFFFFFF) ? 0xFFFFFFFF : uint32_t(hdrPos));
        c += name; c += zx; c += ntfs; c += aesX;
        central.push_back(std::move(c));
    }
    {
        std::lock_guard l(m);
        stop = true;
    }
    cvWork.notify_all();
    for (auto& t : pool) t.join();
    for (size_t i = 0; i < items.size(); ++i)  // files left open by a cancelled or failed run
        if (srcFiles[i].h != INVALID_HANDLE_VALUE) CloseHandle(srcFiles[i].h);
    if (p.cancel && err.empty()) err = L"Cancelled";

    if (err.empty() && !w.error) {
        uint64_t cdStart = w.pos;
        for (auto& c : central) w.write(c);
        uint64_t cdSize = w.pos - cdStart, count = central.size();
        bool z64 = o.forceZip64 || count >= 0xFFFF || cdStart >= 0xFFFFFFFF || cdSize >= 0xFFFFFFFF;
        std::string e;
        if (z64) {
            uint64_t zpos = w.pos;
            put32(e, 0x06064b50); put64(e, 44); put16(e, 45); put16(e, 45); put32(e, 0); put32(e, 0);
            put64(e, count); put64(e, count); put64(e, cdSize); put64(e, cdStart);
            put32(e, 0x07064b50); put32(e, 0); put64(e, zpos); put32(e, 1);
        }
        put32(e, 0x06054b50); put16(e, 0); put16(e, 0);
        put16(e, z64 ? 0xFFFF : uint32_t(count)); put16(e, z64 ? 0xFFFF : uint32_t(count));
        put32(e, z64 ? 0xFFFFFFFF : uint32_t(cdSize)); put32(e, z64 ? 0xFFFFFFFF : uint32_t(cdStart)); put16(e, 0);
        w.write(e);
        w.flush();
    }
    if (w.error && err.empty()) err = sysError(w.error) + L": " + out;
    if (err.empty() && !FlushFileBuffers(h)) err = sysError(GetLastError()) + L": " + out;
    CloseHandle(h);
    if (src) src->close();
    if (err.empty() && !MoveFileExW(tmp.c_str(), longPath(out).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        err = sysError(GetLastError()) + L": " + out;
    if (!err.empty()) DeleteFileW(tmp.c_str());
    return err;
}
