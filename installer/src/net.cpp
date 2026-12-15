// Download (WinHTTP), SHA-256 (CNG) and zip extraction (miniz) for the setup.
#include "setup.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <filesystem>
#include "miniz.h"

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::wstring lastError(const wchar_t* what) {
    return std::wstring(what) + L" failed (error " + std::to_wstring(GetLastError()) + L")";
}

bool httpGet(const std::wstring& url, std::string& out, const ProgressFn& progress, std::wstring& err) {
    out.clear();
    URL_COMPONENTS uc{sizeof uc};
    wchar_t host[256], path[2048];
    uc.lpszHostName = host, uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path, uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        err = L"Bad download address";
        return false;
    }
    HINTERNET s = WinHttpOpen(L"lean-windows-setup/" LW_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s)  // Windows 8.0 and older have no automatic proxy
        s = WinHttpOpen(L"lean-windows-setup/" LW_VERSION, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return err = lastError(L"WinHttpOpen"), false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(s, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(s, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    bool ok = false;
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (!r) err = lastError(L"Connecting");
    else if (!WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
             !WinHttpReceiveResponse(r, nullptr))
        err = lastError(L"Download");
    else {
        DWORD status = 0, sz = sizeof status;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &sz, WINHTTP_NO_HEADER_INDEX);
        wchar_t lenBuf[32] = L"0";
        sz = sizeof lenBuf;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, lenBuf, &sz,
                            WINHTTP_NO_HEADER_INDEX);
        uint64_t total = _wcstoui64(lenBuf, nullptr, 10);
        if (status != 200) err = L"The server answered " + std::to_wstring(status) + L" for " + url;
        else {
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(r, &avail)) { ok = false, err = lastError(L"Download"); break; }
                if (!avail) break;
                size_t at = out.size();
                out.resize(at + avail);
                DWORD got = 0;
                if (!WinHttpReadData(r, out.data() + at, avail, &got)) { ok = false, err = lastError(L"Download"); break; }
                out.resize(at + got);
                if (progress) progress(out.size(), total);
            }
            if (ok && total && out.size() != total) ok = false, err = L"The download was cut short";
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

std::string sha256Hex(const void* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    unsigned char digest[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
            const unsigned char* p = (const unsigned char*)data;
            while (size) {  // BCryptHashData takes ULONG lengths
                ULONG n = (ULONG)(size > 0x40000000 ? 0x40000000 : size);
                BCryptHashData(h, (PUCHAR)p, n, 0);
                p += n, size -= n;
            }
            BCryptFinishHash(h, digest, 32, 0);
            BCryptDestroyHash(h);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    static const char* hx = "0123456789abcdef";
    std::string s;
    for (unsigned char b : digest) s += hx[b >> 4], s += hx[b & 15];
    return s;
}

bool parseSums(const std::string& sums, std::string& zipName, std::string& hash, std::wstring& version) {
    size_t p = 0;
    while (p < sums.size()) {
        size_t e = sums.find('\n', p);
        std::string line = sums.substr(p, e == std::string::npos ? std::string::npos : e - p);
        p = e == std::string::npos ? sums.size() : e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t sp = line.find(' ');
        if (sp != 64) continue;
        std::string h = line.substr(0, 64), name = line.substr(sp);
        while (!name.empty() && (name[0] == ' ' || name[0] == '*')) name.erase(0, 1);
        const std::string pre = "lean-windows-", suf = "-x64.zip";
        if (name.size() > pre.size() + suf.size() && !name.compare(0, pre.size(), pre) &&
            !name.compare(name.size() - suf.size(), suf.size(), suf) &&
            h.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
            zipName = name;
            hash = h;
            for (auto& ch : hash) ch = (char)tolower((unsigned char)ch);
            version = widen(name.substr(pre.size(), name.size() - pre.size() - suf.size()));
            return true;
        }
    }
    return false;
}

// Only plain relative paths: no drive, no root, no "..", no ':' (alternate streams), no control characters.
bool safeZipPath(const std::string& name) {
    if (name.empty() || name[0] == '/' || name[0] == '\\' || name.find(':') != std::string::npos) return false;
    size_t p = 0;
    while (p <= name.size()) {
        size_t e = name.find_first_of("/\\", p);
        std::string part = name.substr(p, e == std::string::npos ? std::string::npos : e - p);
        if (part == ".." || part == ".") return false;
        for (unsigned char ch : part)
            if (ch < 32 || ch == '<' || ch == '>' || ch == '"' || ch == '|' || ch == '?' || ch == '*') return false;
        if (e == std::string::npos) break;
        p = e + 1;
    }
    return true;
}

// Writes a file that may be a running program: Windows lets us rename a running exe, so move it aside first.
static bool replaceFile(const std::wstring& path, const void* data, size_t size) {
    std::wstring tmp = path + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = size == 0 || (WriteFile(f, data, (DWORD)size, &put, nullptr) && put == size);
    CloseHandle(f);
    if (!ok) return DeleteFileW(tmp.c_str()), false;
    if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    std::wstring old = path + L".old";
    DeleteFileW(old.c_str());
    if (MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) &&
        MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        return true;
    DeleteFileW(tmp.c_str());
    return false;
}

bool extractApps(const std::string& zip, const std::wstring& root, const std::vector<std::wstring>& apps,
                 const ProgressFn& progress, std::wstring& err) {
    mz_zip_archive za{};
    if (!mz_zip_reader_init_mem(&za, zip.data(), zip.size(), 0)) return err = L"The download is not a valid zip", false;
    mz_uint n = mz_zip_reader_get_num_files(&za);
    bool ok = true;
    for (mz_uint i = 0; i < n && ok; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&za, i, &st)) continue;
        std::string name = st.m_filename;
        if (st.m_is_directory) continue;
        if (!safeZipPath(name)) { ok = false, err = L"Unsafe path in the download: " + widen(name); break; }
        std::wstring wname = widen(name);
        for (auto& ch : wname) if (ch == L'/') ch = L'\\';
        size_t slash = wname.find(L'\\');
        std::wstring top = slash == std::wstring::npos ? L"" : wname.substr(0, slash);
        bool wanted = top.empty();  // top-level files (the redirector) always come along
        for (auto& a : apps) wanted = wanted || !_wcsicmp(a.c_str(), top.c_str());
        if (!wanted) continue;
        std::wstring dest = root + L"\\" + wname;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(dest).parent_path(), ec);
        size_t size = 0;
        void* data = mz_zip_reader_extract_to_heap(&za, i, &size, 0);
        if (!data) { ok = false, err = L"Could not unpack " + wname; break; }
        if (!replaceFile(dest, data, size)) ok = false, err = L"Could not write " + dest + L" (is it open?)";
        mz_free(data);
        if (progress) progress(i + 1, n);
    }
    mz_zip_reader_end(&za);
    return ok;
}
