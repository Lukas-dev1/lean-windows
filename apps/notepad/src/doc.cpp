#include "doc.h"
#include <emmintrin.h>
#include <intrin.h>
#include <algorithm>

#pragma comment(lib, "user32")  // CharLowerBuffW, IsCharAlphaNumericW

static const Pos kCpSpacing = 1 << 16;  // a line-index checkpoint every 64K units
static const Pos kWindow = 1 << 20;     // search and save work in 1M-unit windows

// ---------------------------------------------------------------------------------------------
// units

static const uint16_t* ansiTable() {
    static uint16_t table[256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i < 256; i++) {
            char c = static_cast<char>(i);
            wchar_t w = static_cast<wchar_t>(i);
            MultiByteToWideChar(CP_ACP, 0, &c, 1, &w, 1);
            table[i] = static_cast<uint16_t>(w);
        }
    });
    return table;
}

uint16_t Source::unit(Pos i) const {
    switch (raw) {
    case Raw::Utf8: return data[i];
    case Raw::Ansi: return ansiTable()[data[i]];
    case Raw::U16LE: return static_cast<uint16_t>(data[2 * i] | data[2 * i + 1] << 8);
    default: return static_cast<uint16_t>(data[2 * i] << 8 | data[2 * i + 1]);
    }
}

// Pages of a mapped file stay in the process working set once touched; after streaming through
// a range, hand them back to the system's standby cache so a pass over a huge file does not
// crowd out everything else. VirtualUnlock on unlocked pages does exactly that.
void Source::release(Pos i, Pos n) const {
    if (!view) return;
    uintptr_t a = reinterpret_cast<uintptr_t>(data + i * unitBytes()), b = a + static_cast<uintptr_t>(n * unitBytes());
    a = (a + 4095) & ~static_cast<uintptr_t>(4095);
    b &= ~static_cast<uintptr_t>(4095);
    if (b > a) VirtualUnlock(reinterpret_cast<void*>(a), b - a);
}

void Source::read(Pos i, Pos n, uint16_t* out) const {
    const uint8_t* p = data + i * unitBytes();
    switch (raw) {
    case Raw::Utf8: for (Pos k = 0; k < n; k++) out[k] = p[k]; break;
    case Raw::Ansi: { const uint16_t* t = ansiTable(); for (Pos k = 0; k < n; k++) out[k] = t[p[k]]; break; }
    case Raw::U16LE: memcpy(out, p, static_cast<size_t>(n) * 2); break;
    default: for (Pos k = 0; k < n; k++) out[k] = static_cast<uint16_t>(p[2 * k] << 8 | p[2 * k + 1]); break;
    }
    if (n >= (1 << 16)) release(i, n);  // a streaming read (search, replace, save), not on-screen text
}

// CR and LF look the same in every raw form except the byte order of UTF-16
Pos Source::nextEol(Pos i, Pos end) const {
    if (unitBytes() == 1) {
        const __m128i lf = _mm_set1_epi8('\n'), cr = _mm_set1_epi8('\r');
        for (; i + 16 <= end; i += 16) {
            __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
            int m = _mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(v, lf), _mm_cmpeq_epi8(v, cr)));
            if (m) { unsigned long bit; _BitScanForward(&bit, static_cast<unsigned long>(m)); return i + bit; }
        }
        for (; i < end; i++) if (data[i] == '\n' || data[i] == '\r') return i;
        return end;
    }
    bool be = raw == Raw::U16BE;
    const __m128i lf = _mm_set1_epi16(be ? 0x0A00 : 0x000A), cr = _mm_set1_epi16(be ? 0x0D00 : 0x000D);
    for (; i + 8 <= end; i += 8) {
        __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 2 * i));
        int m = _mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi16(v, lf), _mm_cmpeq_epi16(v, cr)));
        if (m) { unsigned long bit; _BitScanForward(&bit, static_cast<unsigned long>(m)); return i + bit / 2; }
    }
    for (; i < end; i++) { uint16_t u = unit(i); if (u == '\n' || u == '\r') return i; }
    return end;
}

Pos Source::prevEol(Pos i, Pos lo) const {
    if (unitBytes() == 1) {
        const __m128i lf = _mm_set1_epi8('\n'), cr = _mm_set1_epi8('\r');
        for (; i - 16 >= lo; i -= 16) {
            __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i - 16));
            int m = _mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(v, lf), _mm_cmpeq_epi8(v, cr)));
            if (m) { unsigned long bit; _BitScanReverse(&bit, static_cast<unsigned long>(m)); return i - 16 + bit; }
        }
        for (; i > lo; i--) if (data[i - 1] == '\n' || data[i - 1] == '\r') return i - 1;
        return -1;
    }
    for (; i > lo; i--) { uint16_t u = unit(i - 1); if (u == '\n' || u == '\r') return i - 1; }
    return -1;
}

// ---------------------------------------------------------------------------------------------
// sources

Source::~Source() {
    stopIndexing();
    if (view) UnmapViewOfFile(view);
    if (mapping) CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (keepAlive != INVALID_HANDLE_VALUE) CloseHandle(keepAlive);
    if (mem) VirtualFree(mem, 0, MEM_RELEASE);
}

std::shared_ptr<Source> Source::memory(Raw raw) {
    auto s = std::make_shared<Source>();
    s->raw = raw;
    s->reserved = static_cast<size_t>(1) << 36;  // 64 GB of address space, committed as it fills
    s->mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, s->reserved, MEM_RESERVE, PAGE_READWRITE));
    s->data = s->mem;
    s->done = true;
    return s;
}

bool Source::append(const uint16_t* u, size_t n, bool index) {
    size_t need = static_cast<size_t>(len + static_cast<Pos>(n)) * unitBytes();
    if (!mem || need > reserved) return false;
    if (need > committed) {
        size_t grow = std::min(reserved, (need + (1 << 20)) & ~static_cast<size_t>((1 << 20) - 1));
        if (!VirtualAlloc(mem + committed, grow - committed, MEM_COMMIT, PAGE_READWRITE)) return false;
        committed = grow;
    }
    uint8_t* p = mem + static_cast<size_t>(len) * unitBytes();
    if (unitBytes() == 1) for (size_t k = 0; k < n; k++) p[k] = static_cast<uint8_t>(u[k]);
    else memcpy(p, u, n * 2);
    len += static_cast<Pos>(n);
    if (index) indexAll();
    return true;
}

void Source::indexAll() {
    indexTo(len);
    indexed = len;
}

std::shared_ptr<Source> Source::mapFile(HANDLE f, Pos size, Raw raw, Pos skip, std::wstring& err) {
    auto s = std::make_shared<Source>();
    s->raw = raw;
    s->file = f;
    if (size > 0) {
        s->mapping = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (s->mapping) s->view = MapViewOfFile(s->mapping, FILE_MAP_READ, 0, 0, 0);
        if (!s->view) {
            DWORD e = GetLastError();
            wchar_t* buf = nullptr;
            FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                           nullptr, e, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
            err = buf ? buf : L"The file could not be mapped.";
            LocalFree(buf);
            return nullptr;
        }
        s->data = static_cast<const uint8_t*>(s->view) + skip;
        s->len = (size - skip) / s->unitBytes();  // ponytail: an odd trailing byte of UTF-16 is dropped, as Notepad does
    }
    return s;
}

void Source::startIndexing() {
    if (len == 0) { done = true; return; }
    worker = std::thread([this] {
        indexTo(len);
        if (!stop) done = true;
    });
}

void Source::stopIndexing() {
    stop = true;
    if (worker.joinable()) worker.join();
}

void Source::indexTo(Pos end) {
    Pos i, r;
    {
        std::lock_guard<std::mutex> lock(mu);
        i = cps.back().pos;
        r = cps.back().rank;
    }
    while (i < end && !stop) {
        Pos limit = std::min(end, i + kCpSpacing);
        for (;;) {
            Pos k = nextEol(i, limit);
            if (k >= limit) { i = limit; break; }
            if (unit(k) == '\n' || k + 1 >= len || unit(k + 1) != '\n') r++;
            i = k + 1;
        }
        // a checkpoint at i needs unit i to know whether a CR at i-1 ends a line, so never at the end
        if (i < len) {
            std::lock_guard<std::mutex> lock(mu);
            if (i > cps.back().pos) cps.push_back({i, r});
        }
        indexed = i;
        if ((i & ((Pos(1) << 24) - 1)) < kCpSpacing) release(std::max<Pos>(0, i - (Pos(1) << 24)), Pos(1) << 24);
    }
}

Pos Source::rank(Pos x) {
    Cp c;
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = std::upper_bound(cps.begin(), cps.end(), x, [](Pos v, const Cp& cp) { return v < cp.pos; });
        c = *(it - 1);
    }
    Pos r = c.rank, i = c.pos;
    for (;;) {
        Pos k = nextEol(i, x);
        if (k >= x) break;
        if (unit(k) == '\n' || k + 1 >= len || unit(k + 1) != '\n') r++;
        i = k + 1;
    }
    return r;
}

Pos Source::select(Pos r) {
    Cp c;
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = std::lower_bound(cps.begin(), cps.end(), r, [](const Cp& cp, Pos v) { return cp.rank < v; });
        c = *(it - 1);
    }
    Pos n = c.rank, i = c.pos;
    for (;;) {
        Pos k = nextEol(i, len);
        if (k >= len) return -1;
        if (unit(k) == '\n' || k + 1 >= len || unit(k + 1) != '\n')
            if (++n == r) return k + 1;
        i = k + 1;
    }
}

// ---------------------------------------------------------------------------------------------
// encoding helpers

Raw rawFor(Enc e) {
    switch (e) {
    case Enc::Utf16Le: return Raw::U16LE;
    case Enc::Utf16Be: return Raw::U16BE;
    case Enc::Ansi: return Raw::Ansi;
    default: return Raw::Utf8;
    }
}

// length of the well-formed UTF-8 sequence at u[0], or 1 for anything else
static int utf8Len(const uint16_t* u, size_t n) {
    uint16_t b = u[0];
    if (b < 0xC2 || b > 0xF4) return 1;
    int len = b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
    if (n < static_cast<size_t>(len)) return 1;
    uint16_t lo = 0x80, hi = 0xBF;
    if (b == 0xE0) lo = 0xA0;
    else if (b == 0xED) hi = 0x9F;
    else if (b == 0xF0) lo = 0x90;
    else if (b == 0xF4) hi = 0x8F;
    if (u[1] < lo || u[1] > hi) return 1;
    for (int k = 2; k < len; k++)
        if (u[k] < 0x80 || u[k] > 0xBF) return 1;
    return len;
}

std::wstring utf8Decode(const uint16_t* u, size_t n, Pos base, std::vector<Pos>* map) {
    std::wstring out;
    out.reserve(n);
    if (map) { map->clear(); map->reserve(n + 1); }
    for (size_t i = 0; i < n;) {
        int len = utf8Len(u + i, n - i);
        uint32_t cp;
        if (len == 1) cp = u[i] < 0x80 ? u[i] : 0xFFFD;
        else if (len == 2) cp = (u[i] & 0x1F) << 6 | (u[i + 1] & 0x3F);
        else if (len == 3) cp = (u[i] & 0x0F) << 12 | (u[i + 1] & 0x3F) << 6 | (u[i + 2] & 0x3F);
        else cp = (u[i] & 0x07) << 18 | (u[i + 1] & 0x3F) << 12 | (u[i + 2] & 0x3F) << 6 | (u[i + 3] & 0x3F);
        if (cp >= 0x10000) {
            out += static_cast<wchar_t>(0xD800 + ((cp - 0x10000) >> 10));
            out += static_cast<wchar_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
            if (map) { map->push_back(base + static_cast<Pos>(i)); map->push_back(base + static_cast<Pos>(i)); }
        } else {
            out += static_cast<wchar_t>(cp);
            if (map) map->push_back(base + static_cast<Pos>(i));
        }
        i += static_cast<size_t>(len);
    }
    if (map) map->push_back(base + static_cast<Pos>(n));
    return out;
}

static void utf8Append(std::vector<uint16_t>& out, uint32_t cp) {
    if (cp < 0x80) out.push_back(static_cast<uint16_t>(cp));
    else if (cp < 0x800) {
        out.push_back(static_cast<uint16_t>(0xC0 | cp >> 6));
        out.push_back(static_cast<uint16_t>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<uint16_t>(0xE0 | cp >> 12));
        out.push_back(static_cast<uint16_t>(0x80 | (cp >> 6 & 0x3F)));
        out.push_back(static_cast<uint16_t>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<uint16_t>(0xF0 | cp >> 18));
        out.push_back(static_cast<uint16_t>(0x80 | (cp >> 12 & 0x3F)));
        out.push_back(static_cast<uint16_t>(0x80 | (cp >> 6 & 0x3F)));
        out.push_back(static_cast<uint16_t>(0x80 | (cp & 0x3F)));
    }
}

std::vector<uint16_t> Doc::encode(const std::wstring& s) const {
    std::vector<uint16_t> out;
    if (wide_) return std::vector<uint16_t>(s.begin(), s.end());
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        uint32_t c = s[i];
        if (IS_HIGH_SURROGATE(c) && i + 1 < s.size() && IS_LOW_SURROGATE(s[i + 1])) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        } else if (c >= 0xD800 && c <= 0xDFFF)
            c = 0xFFFD;  // a lone surrogate cannot be stored in UTF-8
        utf8Append(out, c);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// opening

Doc::~Doc() {
    undo_.clear();
    redo_.clear();
    pieces_.clear();
}

void Doc::initEmpty() {
    wide_ = false;
    enc_ = Enc::Utf8;
    eol_ = Eol::Crlf;
    path_.clear();
    orig_.reset();
    add_ = Source::memory(Raw::Utf8);
    pieces_.clear();
    undo_.clear();
    redo_.clear();
    savedId_ = 0;
    rebuildStarts();
}

bool Doc::open(const std::wstring& path, std::wstring& err) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        wchar_t* buf = nullptr;
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                       e, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
        err = buf ? buf : L"The file could not be opened.";
        LocalFree(buf);
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    initEmpty();
    path_ = path;
    if (size.QuadPart == 0) {
        CloseHandle(f);
        return true;
    }
    auto probe = Source::mapFile(f, size.QuadPart, Raw::Utf8, 0, err);
    if (!probe) {
        CloseHandle(f);
        return false;
    }
    // detect from the first megabyte, cut at a character start
    Pos n = std::min<Pos>(size.QuadPart, 1 << 20);
    while (n < size.QuadPart && n > 0 && (probe->data[n] & 0xC0) == 0x80) n--;
    std::string sample(reinterpret_cast<const char*>(probe->data), static_cast<size_t>(n));
    enc_ = detectEncoding(sample);
    eol_ = detectEol(decodeAs(sample, enc_));

    CPINFO cpi{};
    GetCPInfo(CP_ACP, &cpi);
    if (enc_ == Enc::Ansi && cpi.MaxCharSize > 1) {
        // ponytail: double-byte ANSI code pages are decoded up front instead of mapped
        std::string all(reinterpret_cast<const char*>(probe->data), static_cast<size_t>(size.QuadPart));
        std::wstring w = decodeAs(all, Enc::Ansi);
        wide_ = true;
        orig_ = Source::memory(Raw::U16LE);
        orig_->append(reinterpret_cast<const uint16_t*>(w.data()), w.size());
        add_ = Source::memory(Raw::U16LE);
        pieces_.push_back({orig_, 0, orig_->len});
        rebuildStarts();
        return true;  // probe closes the file
    }
    Raw raw = rawFor(enc_);
    Pos skip = 0;
    if (enc_ == Enc::Utf8Bom) skip = 3;
    else if ((enc_ == Enc::Utf16Le && sample.compare(0, 2, "\xFF\xFE") == 0) ||
             (enc_ == Enc::Utf16Be && sample.compare(0, 2, "\xFE\xFF") == 0))
        skip = 2;
    probe->raw = raw;
    probe->data += skip;
    probe->len = (size.QuadPart - skip) / probe->unitBytes();
    probe->mappedPath = path;
    orig_ = probe;
    wide_ = raw != Raw::Utf8;
    add_ = Source::memory(wide_ ? Raw::U16LE : Raw::Utf8);
    if (orig_->len) pieces_.push_back({orig_, 0, orig_->len});
    rebuildStarts();
    orig_->startIndexing();
    return true;
}

bool Doc::mapsFile(const std::wstring& path) const {
    for (const auto* list : {&pieces_})
        for (const Piece& p : *list)
            if (!p.src->mappedPath.empty() && !_wcsicmp(p.src->mappedPath.c_str(), path.c_str())) return true;
    auto check = [&](const std::vector<Edit>& v) {
        for (const Edit& e : v)
            for (const auto* list : {&e.removed, &e.inserted})
                for (const Piece& p : *list)
                    if (!p.src->mappedPath.empty() && !_wcsicmp(p.src->mappedPath.c_str(), path.c_str())) return true;
        return false;
    };
    return check(undo_) || check(redo_);
}

void Doc::adoptBackup(const std::wstring& backup) {
    if (!orig_) return;
    SetFileAttributesW(backup.c_str(), FILE_ATTRIBUTE_HIDDEN);
    orig_->keepAlive = CreateFileW(backup.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    orig_->mappedPath = backup;
}

// ---------------------------------------------------------------------------------------------
// reading and navigation

void Doc::rebuildStarts() {
    starts_.resize(pieces_.size() + 1);
    starts_[0] = 0;
    for (size_t i = 0; i < pieces_.size(); i++) starts_[i + 1] = starts_[i] + pieces_[i].len;
}

size_t Doc::pieceAt(Pos p) const {
    if (p >= length()) return pieces_.size();
    return static_cast<size_t>(std::upper_bound(starts_.begin(), starts_.end(), p) - starts_.begin() - 1);
}

uint16_t Doc::unit(Pos p) const {
    size_t i = pieceAt(p);
    if (i >= pieces_.size()) return 0;
    const Piece& pc = pieces_[i];
    return pc.src->unit(pc.start + p - starts_[i]);
}

void Doc::read(Pos p, Pos n, uint16_t* out) const {
    size_t i = pieceAt(p);
    while (n > 0 && i < pieces_.size()) {
        const Piece& pc = pieces_[i];
        Pos off = p - starts_[i], take = std::min(n, pc.len - off);
        pc.src->read(pc.start + off, take, out);
        out += take;
        p += take;
        n -= take;
        i++;
    }
}

std::wstring Doc::text(Pos a, Pos b, std::vector<Pos>* map) const {
    a = std::max<Pos>(0, a);
    b = std::min(b, length());
    if (b <= a) {
        if (map) map->assign(1, std::max<Pos>(a, 0));
        return {};
    }
    std::vector<uint16_t> u(static_cast<size_t>(b - a));
    read(a, b - a, u.data());
    if (!wide_ && !map && u.size() < (1u << 30)) {
        // valid UTF-8 (the usual case) goes through the system's vectorised decoder
        std::string bytes(u.size(), '\0');
        for (size_t i = 0; i < u.size(); i++) bytes[i] = static_cast<char>(u[i]);
        std::wstring s(bytes.size(), L'\0');  // UTF-16 never needs more units than UTF-8 has bytes
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), s.data(),
                                    static_cast<int>(s.size()));
        if (n > 0) {
            s.resize(static_cast<size_t>(n));
            return s;
        }
    }
    if (!wide_) return utf8Decode(u.data(), u.size(), a, map);
    if (map) {
        map->resize(u.size() + 1);
        for (size_t i = 0; i <= u.size(); i++) (*map)[i] = a + static_cast<Pos>(i);
    }
    return std::wstring(u.begin(), u.end());
}

static int utf8LenAt(const Doc& d, Pos s) {
    uint16_t u[4];
    Pos n = std::min<Pos>(4, d.length() - s);
    d.read(s, n, u);
    return utf8Len(u, static_cast<size_t>(n));
}

Pos Doc::alignBack(Pos p) const {
    if (p <= 0) return 0;
    if (p >= length()) return length();
    if (!wide_) {
        for (Pos s = p - 1; s >= 0 && s >= p - 3; s--)
            if ((unit(s) & 0xC0) != 0x80) {
                if (s + utf8LenAt(*this, s) > p) p = s;
                break;
            }
    } else if (IS_LOW_SURROGATE(unit(p)) && IS_HIGH_SURROGATE(unit(p - 1)))
        p--;
    if (p > 0 && unit(p) == '\n' && unit(p - 1) == '\r') p--;
    return p;
}

Pos Doc::nextChar(Pos p) const {
    Pos len = length();
    if (p >= len) return len;
    uint16_t u = unit(p);
    if (u == '\r' && p + 1 < len && unit(p + 1) == '\n') return p + 2;
    if (!wide_) return p + utf8LenAt(*this, p);
    if (IS_HIGH_SURROGATE(u) && p + 1 < len && IS_LOW_SURROGATE(unit(p + 1))) return p + 2;
    return p + 1;
}

Pos Doc::prevChar(Pos p) const {
    if (p <= 0) return 0;
    if (unit(p - 1) == '\n' && p >= 2 && unit(p - 2) == '\r') return p - 2;
    if (!wide_) {
        for (Pos s = p - 1; s >= 0 && s >= p - 4; s--)
            if ((unit(s) & 0xC0) != 0x80) return s + utf8LenAt(*this, s) == p ? s : p - 1;
        return p - 1;
    }
    if (IS_LOW_SURROGATE(unit(p - 1)) && p >= 2 && IS_HIGH_SURROGATE(unit(p - 2))) return p - 2;
    return p - 1;
}

Pos Doc::lineStart(Pos p) const {
    p = std::min(p, length());
    if (p <= 0) return 0;
    for (size_t i = pieceAt(p - 1);; i--) {
        const Piece& pc = pieces_[i];
        Pos ds = starts_[i];
        Pos k = pc.src->prevEol(pc.start + std::min(p, starts_[i + 1]) - ds, pc.start);
        if (k >= 0) return ds + (k - pc.start) + 1;
        if (i == 0) return 0;
    }
}

Pos Doc::lineEnd(Pos p, Pos limit) const {
    limit = std::min(limit, length());
    for (size_t i = pieceAt(p); i < pieces_.size() && starts_[i] < limit; i++) {
        const Piece& pc = pieces_[i];
        Pos ds = starts_[i], from = pc.start + std::max<Pos>(0, p - ds);
        Pos to = pc.start + std::min(pc.len, limit - ds);
        Pos k = pc.src->nextEol(from, to);
        if (k < to) return ds + (k - pc.start);
    }
    return limit;
}

int Doc::breakLen(Pos p) const {
    if (p >= length()) return 0;
    uint16_t u = unit(p);
    if (u == '\n') return 1;
    if (u == '\r') return p + 1 < length() && unit(p + 1) == '\n' ? 2 : 1;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// editing

size_t Doc::split(Pos p) {
    size_t i = pieceAt(p);
    if (i >= pieces_.size() || starts_[i] == p) return i;
    Piece left = pieces_[i], right = pieces_[i];
    Pos off = p - starts_[i];
    left.len = off;
    right.start += off;
    right.len -= off;
    left.inner = right.inner = -1;
    pieces_[i] = left;
    pieces_.insert(pieces_.begin() + static_cast<ptrdiff_t>(i) + 1, right);
    rebuildStarts();
    return i + 1;
}

Pos Doc::lenOf(const std::vector<Piece>& v) const {
    Pos n = 0;
    for (const Piece& p : v) n += p.len;
    return n;
}

void Doc::place(Pos a, Pos b, const std::vector<Piece>& with) {
    size_t ia = split(a), ib = split(b);
    pieces_.erase(pieces_.begin() + static_cast<ptrdiff_t>(ia), pieces_.begin() + static_cast<ptrdiff_t>(ib));
    pieces_.insert(pieces_.begin() + static_cast<ptrdiff_t>(ia), with.begin(), with.end());
    // join neighbours that continue each other in the same source (typing appends to the edit buffer)
    size_t lo = ia > 0 ? ia - 1 : 0, hi = std::min(pieces_.size(), ia + with.size() + 1);
    for (size_t i = lo; i + 1 < hi && i + 1 < pieces_.size();) {
        Piece& x = pieces_[i];
        const Piece& y = pieces_[i + 1];
        if (x.src == y.src && x.start + x.len == y.start) {
            x.len += y.len;
            x.inner = -1;
            pieces_.erase(pieces_.begin() + static_cast<ptrdiff_t>(i) + 1);
            hi--;
        } else i++;
    }
    rebuildStarts();
}

Pos Doc::replace(Pos a, Pos b, const std::wstring& s, bool merge) {
    std::vector<uint16_t> units = encode(s);
    size_t ia = split(a), ib = split(b);
    std::vector<Piece> removed(pieces_.begin() + static_cast<ptrdiff_t>(ia), pieces_.begin() + static_cast<ptrdiff_t>(ib));
    std::vector<Piece> inserted;
    if (!units.empty()) {
        Pos at = add_->len;
        if (!add_->append(units.data(), units.size())) return 0;
        inserted.push_back({add_, at, static_cast<Pos>(units.size())});
    }
    place(a, b, inserted);
    redo_.clear();
    Pos n = static_cast<Pos>(units.size());
    int kind = (a == b && n) ? 1 : (!n && b > a) ? 2 : 0;
    if (merge && mergeOpen_ && !undo_.empty() && kind) {
        Edit& t = undo_.back();
        if (kind == 1 && t.kind == 1 && a == t.a + t.insertedLen) {
            Piece& last = t.inserted.back();
            if (last.src == add_ && last.start + last.len == inserted[0].start) last.len += n;
            else t.inserted.push_back(inserted[0]);
            t.insertedLen += n;
            t.id = nextId_++;
            return n;
        }
        if (kind == 2 && t.kind == 2 && b == t.a) {  // backspace
            removed.insert(removed.end(), t.removed.begin(), t.removed.end());
            t.removed = removed;
            t.a = a;
            t.removedLen += b - a;
            t.id = nextId_++;
            return 0;
        }
        if (kind == 2 && t.kind == 2 && a == t.a) {  // forward delete
            t.removed.insert(t.removed.end(), removed.begin(), removed.end());
            t.removedLen += b - a;
            t.id = nextId_++;
            return 0;
        }
    }
    Edit e;
    e.a = a;
    e.removed = std::move(removed);
    e.inserted = std::move(inserted);
    e.removedLen = b - a;
    e.insertedLen = n;
    e.kind = kind;
    e.id = nextId_++;
    undo_.push_back(std::move(e));
    mergeOpen_ = merge;
    return n;
}

bool Doc::undo(Pos& a, Pos& b) {
    if (undo_.empty()) return false;
    Edit e = std::move(undo_.back());
    undo_.pop_back();
    place(e.a, e.a + e.insertedLen, e.removed);
    a = e.a;
    b = e.a + e.removedLen;
    redo_.push_back(std::move(e));
    mergeOpen_ = false;
    return true;
}

bool Doc::redo(Pos& a, Pos& b) {
    if (redo_.empty()) return false;
    Edit e = std::move(redo_.back());
    redo_.pop_back();
    place(e.a, e.a + e.removedLen, e.inserted);
    a = e.a;
    b = e.a + e.insertedLen;
    undo_.push_back(std::move(e));
    mergeOpen_ = false;
    return true;
}

// ---------------------------------------------------------------------------------------------
// line numbers

bool Doc::linesReady() const {
    for (const Piece& p : pieces_)
        if (!p.src->indexDone()) return false;
    return true;
}

double Doc::linesProgress() const {
    for (const Piece& p : pieces_)
        if (!p.src->indexDone()) return p.src->indexProgress();
    return 1.0;
}

Pos Doc::pieceInner(const Piece& pc) const {
    if (pc.inner < 0) pc.inner = pc.len >= 2 ? pc.src->rank(pc.start + pc.len - 1) - pc.src->rank(pc.start) : 0;
    return pc.inner;
}

int Doc::pieceBoundary(size_t i) const {
    const Piece& pc = pieces_[i];
    uint16_t u = pc.src->unit(pc.start + pc.len - 1);
    if (u == '\n') return 1;
    if (u != '\r') return 0;
    if (i + 1 == pieces_.size()) return 1;
    const Piece& nx = pieces_[i + 1];
    return nx.src->unit(nx.start) == '\n' ? 0 : 1;
}

Pos Doc::lineOf(Pos p) const {
    if (!linesReady()) return -1;
    p = std::min(p, length());
    Pos acc = 0;
    for (size_t i = 0; i < pieces_.size(); i++) {
        Pos ds = starts_[i], de = starts_[i + 1];
        if (de <= p) {
            acc += pieceInner(pieces_[i]) + pieceBoundary(i);
            continue;
        }
        if (p > ds) {
            const Piece& pc = pieces_[i];
            acc += pc.src->rank(pc.start + (p - ds)) - pc.src->rank(pc.start);
        }
        break;
    }
    return acc;
}

Pos Doc::lineStartOf(Pos line) const {
    if (line <= 0) return 0;
    if (!linesReady()) return -1;
    Pos acc = 0;
    for (size_t i = 0; i < pieces_.size(); i++) {
        const Piece& pc = pieces_[i];
        Pos c = pieceInner(pc);
        if (acc + c >= line) {
            Pos q = pc.src->select(pc.src->rank(pc.start) + (line - acc));
            return starts_[i] + (q - pc.start);
        }
        acc += c;
        int bnd = pieceBoundary(i);
        if (bnd && acc + 1 == line) return starts_[i + 1];
        acc += bnd;
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------
// search

static bool isWordChar(wchar_t c) { return c == L'_' || IsCharAlphaNumericW(c); }

// lower case by UTF-16 unit, the same mapping CharLowerBuffW applies
static const uint16_t* lowerTable() {
    static std::vector<uint16_t> table;
    static std::once_flag once;
    std::call_once(once, [] {
        std::vector<wchar_t> w(65536);
        for (size_t i = 0; i < w.size(); i++) w[i] = static_cast<wchar_t>(i);
        CharLowerBuffW(w.data(), 0xD800);  // surrogates and above the BMP stay as they are
        CharLowerBuffW(w.data() + 0xE000, 0x2000);
        table.assign(w.begin(), w.end());
    });
    return table.data();
}

static const uint16_t* asciiLowerTable() {
    static uint16_t table[65536];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i < 65536; i++) table[i] = static_cast<uint16_t>(i >= 'A' && i <= 'Z' ? i + 32 : i);
    });
    return table;
}

// Finds a needle in arrays of 16-bit units. SSE2 compares the first and last needle unit at eight
// positions at once, against every unit that folds to them, and verifies only those candidates.
struct Doc::Searcher {
    bool units = false;          // search document units directly; otherwise decoded UTF-16 text
    std::vector<uint16_t> pat;   // the folded needle, in document units or UTF-16
    const uint16_t* fold = nullptr;
    std::vector<uint16_t> firstSet, lastSet;  // every unit that folds to the first / last needle unit
    bool wholeWord = false;

    Searcher(const Doc& d, const FindOpts& o) : wholeWord(o.wholeWord) {
        const std::wstring& n = o.needle;
        bool ascii = std::all_of(n.begin(), n.end(), [](wchar_t c) { return c < 0x80; });
        // UTF-8 bytes can be folded only for ASCII; other case-insensitive needles search decoded text
        units = o.matchCase || d.wide() || ascii;
        if (!o.matchCase) fold = units && !d.wide() ? asciiLowerTable() : lowerTable();
        if (units) pat = d.encode(n);
        else pat.assign(n.begin(), n.end());
        if (fold) for (uint16_t& u : pat) u = fold[u];
        auto foldsTo = [&](uint16_t v) {
            std::vector<uint16_t> s;
            if (!fold) s.push_back(v);
            else for (int u = 0; u < 65536; u++) if (fold[u] == v) s.push_back(static_cast<uint16_t>(u));
            return s;
        };
        firstSet = foldsTo(pat.front());
        lastSet = foldsTo(pat.back());
    }
    bool verify(const uint16_t* p) const {
        for (size_t k = 0; k < pat.size(); k++)
            if ((fold ? fold[p[k]] : p[k]) != pat[k]) return false;
        return true;
    }
    // calls fn(i) for every match start in t[0..n), in order, until fn returns false
    template <class Fn> void each(const uint16_t* t, size_t n, Fn fn) const {
        size_t m = pat.size(), i = 0;
        if (!m || n < m) return;
        if (firstSet.size() <= 4 && lastSet.size() <= 4) {
            __m128i fs[4], ls[4];
            for (int k = 0; k < 4; k++) {
                fs[k] = _mm_set1_epi16(static_cast<short>(firstSet[std::min<size_t>(k, firstSet.size() - 1)]));
                ls[k] = _mm_set1_epi16(static_cast<short>(lastSet[std::min<size_t>(k, lastSet.size() - 1)]));
            }
            for (; i + m - 1 + 8 <= n; i += 8) {
                __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t + i));
                __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t + i + m - 1));
                __m128i ea = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi16(a, fs[0]), _mm_cmpeq_epi16(a, fs[1])),
                                          _mm_or_si128(_mm_cmpeq_epi16(a, fs[2]), _mm_cmpeq_epi16(a, fs[3])));
                __m128i eb = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi16(b, ls[0]), _mm_cmpeq_epi16(b, ls[1])),
                                          _mm_or_si128(_mm_cmpeq_epi16(b, ls[2]), _mm_cmpeq_epi16(b, ls[3])));
                unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_and_si128(ea, eb)));
                while (mask) {
                    unsigned long bit;
                    _BitScanForward(&bit, mask);
                    mask &= ~(3u << bit);
                    size_t j = i + bit / 2;
                    if (verify(t + j) && !fn(j)) return;
                }
            }
        }
        for (; i + m <= n; i++)
            if (verify(t + i) && !fn(i)) return;
    }
};

bool Doc::wholeWordAt(Pos a, Pos b) const {
    if (a > 0) {
        std::wstring l = text(prevChar(a), a);
        if (!l.empty() && isWordChar(l.back())) return false;
    }
    if (b < length()) {
        std::wstring r = text(b, nextChar(b));
        if (!r.empty() && isWordChar(r[0])) return false;
    }
    return true;
}

// Matches that start in [cs, ce) and end by hi; the first, the last, or all of them
bool Doc::scanWindow(const Searcher& sr, Pos cs, Pos ce, Pos hi, bool last, Pos& a, Pos& b,
                     std::vector<std::pair<Pos, Pos>>* all) const {
    bool found = false;
    auto hit = [&](Pos ms, Pos me) {
        a = ms;
        b = me;
        found = true;
        if (all) all->push_back({ms, me});
        return all || last;
    };
    thread_local std::vector<uint16_t> buf;
    if (sr.units) {
        Pos m = static_cast<Pos>(sr.pat.size()), we = std::min(length(), ce + m - 1);
        if (we - cs < m) return false;
        buf.resize(static_cast<size_t>(we - cs));
        read(cs, we - cs, buf.data());
        sr.each(buf.data(), buf.size(), [&](size_t i) {
            Pos ms = cs + static_cast<Pos>(i), me = ms + m;
            if (ms >= ce || me > hi) return false;
            if (sr.wholeWord && !wholeWordAt(ms, me)) return true;
            return hit(ms, me);
        });
        return found;
    }
    // decoded text of a UTF-8 window, a little wider than [cs, ce) so matches and word edges fit
    size_t m = sr.pat.size();
    Pos ws = alignBack(std::max<Pos>(0, cs - 8)), we = std::min(length(), ce + static_cast<Pos>(m) * 3 + 8);
    if (we < length()) we = alignBack(we);
    buf.resize(static_cast<size_t>(we - ws));
    read(ws, we - ws, buf.data());
    thread_local std::string bytes;
    bytes.resize(buf.size());
    for (size_t i = 0; i < buf.size(); i++) bytes[i] = static_cast<char>(buf[i]);
    thread_local std::vector<uint16_t> t;
    std::vector<Pos> map;
    t.resize(bytes.size());
    int n = bytes.empty() ? 0
                          : MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()),
                                                reinterpret_cast<wchar_t*>(t.data()), static_cast<int>(t.size()));
    if (n > 0) {
        t.resize(static_cast<size_t>(n));
    } else {  // invalid bytes: our own decoder, which also maps every unit to its position
        std::wstring s = text(ws, we, &map);
        t.assign(s.begin(), s.end());
    }
    // position of UTF-16 index i, walking the valid UTF-8 forward from the last answer
    size_t walkIdx = 0;
    Pos walkPos = ws;
    auto posOf = [&](size_t i) {
        if (!map.empty()) return map[i];
        if (i < walkIdx) { walkIdx = 0; walkPos = ws; }
        while (walkIdx < i) {
            uint8_t c = static_cast<uint8_t>(bytes[static_cast<size_t>(walkPos - ws)]);
            int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            walkIdx += len == 4 ? 2 : 1;
            walkPos += len;
        }
        return walkPos;
    };
    std::vector<uint16_t> folded(t.size());
    for (size_t i = 0; i < t.size(); i++) folded[i] = sr.fold[t[i]];
    sr.each(folded.data(), folded.size(), [&](size_t s) {
        Pos ms = posOf(s);
        if (ms < cs) return true;
        if (ms >= ce) return false;
        Pos me = posOf(s + m);
        if (me > hi) return false;
        if (sr.wholeWord && ((s > 0 && isWordChar(t[s - 1])) || (s + m < t.size() && isWordChar(t[s + m])))) return true;
        return hit(ms, me);
    });
    return found;
}

bool Doc::find(const FindOpts& o, Pos lo, Pos hi, bool last, Pos& a, Pos& b, const Progress& cb) const {
    if (o.needle.empty()) return false;
    Searcher sr(*this, o);
    hi = std::min(hi, length());
    double span = static_cast<double>(std::max<Pos>(1, hi - lo));
    if (!last) {
        for (Pos cs = lo; cs < hi; cs += kWindow) {
            if (scanWindow(sr, cs, std::min(hi, cs + kWindow), hi, false, a, b)) return true;
            if (cb && !cb(static_cast<double>(cs + kWindow - lo) / span)) return false;
        }
    } else {
        for (Pos ce = hi; ce > lo;) {
            Pos cs = std::max(lo, ce - kWindow);
            if (scanWindow(sr, cs, ce, hi, true, a, b)) return true;
            if (cb && !cb(static_cast<double>(hi - cs) / span)) return false;
            ce = cs;
        }
    }
    return false;
}

// output for replace-all: memory for modest sizes, a delete-on-close temp file beyond that
namespace {
struct Output {
    Raw raw;
    std::shared_ptr<Source> mem;
    HANDLE file = INVALID_HANDLE_VALUE;
    std::vector<uint8_t> buf;
    Pos units = 0;
    bool ok = true;

    Output(Raw r, bool toFile) : raw(r) {
        if (!toFile) { mem = Source::memory(r); return; }
        wchar_t dir[MAX_PATH], name[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        GetTempFileNameW(dir, L"ant", 0, name);
        file = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        ok = file != INVALID_HANDLE_VALUE;
    }
    ~Output() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); }
    void flush() {
        DWORD put;
        if (ok && !buf.empty() && !WriteFile(file, buf.data(), static_cast<DWORD>(buf.size()), &put, nullptr)) ok = false;
        buf.clear();
    }
    void put(const uint16_t* u, size_t n) {
        units += static_cast<Pos>(n);
        if (mem) { ok = ok && mem->append(u, n, false); return; }
        size_t at = buf.size();
        if (raw == Raw::U16LE) {
            buf.resize(at + n * 2);
            memcpy(buf.data() + at, u, n * 2);
        } else {
            buf.resize(at + n);
            for (size_t k = 0; k < n; k++) buf[at + k] = static_cast<uint8_t>(u[k]);
        }
        if (buf.size() >= (4u << 20)) flush();
    }
    std::shared_ptr<Source> finish() {
        if (mem) {
            if (ok) mem->indexAll();
            return ok ? mem : nullptr;
        }
        flush();
        std::wstring err;
        HANDLE f = file;
        file = INVALID_HANDLE_VALUE;
        auto s = ok ? Source::mapFile(f, units * (raw == Raw::U16LE ? 2 : 1), raw, 0, err) : nullptr;
        if (!s) { CloseHandle(f); return nullptr; }
        s->startIndexing();
        return s;
    }
};
}  // namespace

Pos Doc::replaceAll(const FindOpts& o, const std::wstring& with, const Progress& cb) {
    if (o.needle.empty()) return 0;
    Searcher sr(*this, o);
    Pos len = length();
    Output out(wide_ ? Raw::U16LE : Raw::Utf8, len > (32 << 20));
    if (!out.ok) return -1;
    std::vector<uint16_t> repl = encode(with), buf;
    auto copy = [&](Pos from, Pos to) {
        while (from < to) {
            Pos n = std::min<Pos>(to - from, kWindow);
            buf.resize(static_cast<size_t>(n));
            read(from, n, buf.data());
            out.put(buf.data(), buf.size());
            from += n;
        }
    };
    Pos count = 0, done = 0, a, b;
    std::vector<std::pair<Pos, Pos>> hits;
    for (Pos cs = 0; cs < len; cs += kWindow) {
        Pos ce = std::min(len, cs + kWindow);
        // every match starting in this window, left to right, never overlapping the previous one
        hits.clear();
        scanWindow(sr, cs, ce, len, true, a, b, &hits);
        for (auto& h : hits) {
            if (h.first < done) continue;
            copy(done, h.first);
            out.put(repl.data(), repl.size());
            done = h.second;
            count++;
        }
        if (cb && !cb(static_cast<double>(ce) / static_cast<double>(len))) return -1;
        if (!out.ok) return -1;
    }
    if (!count) return 0;
    copy(done, len);
    auto src = out.finish();
    if (!src) return -1;
    std::vector<Piece> removed = pieces_, inserted;
    if (src->len) inserted.push_back({src, 0, src->len});
    place(0, len, inserted);
    redo_.clear();
    Edit e;
    e.a = 0;
    e.removed = std::move(removed);
    e.inserted = std::move(inserted);
    e.removedLen = len;
    e.insertedLen = src->len;
    e.id = nextId_++;
    undo_.push_back(std::move(e));
    mergeOpen_ = false;
    return count;
}

// ---------------------------------------------------------------------------------------------
// saving

bool Doc::save(const std::wstring& path, Enc enc, Eol eol, bool normalize, bool& lossy, std::wstring& err,
               const Progress& cb) const {
    lossy = false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    auto fail = [&](DWORD e) {
        wchar_t* buf = nullptr;
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                       e, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
        err = buf ? buf : L"The file could not be written.";
        LocalFree(buf);
        return false;
    };
    if (f == INVALID_HANDLE_VALUE) return fail(GetLastError());
    bool ok = true;
    DWORD e = 0;
    auto write = [&](const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        while (ok && n) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(n, 1u << 30)), put = 0;
            if (!WriteFile(f, b, chunk, &put, nullptr)) { ok = false; e = GetLastError(); }
            b += put;
            n -= put;
        }
    };
    if (enc == Enc::Utf8Bom) write("\xEF\xBB\xBF", 3);
    else if (enc == Enc::Utf16Le) write("\xFF\xFE", 2);
    else if (enc == Enc::Utf16Be) write("\xFE\xFF", 2);

    Pos len = length();
    bool raw = !normalize;
    for (const Piece& p : pieces_) raw = raw && p.src->raw == rawFor(enc);
    if (raw) {
        // unchanged encoding and line endings: copy the stored bytes as they are
        Pos doneUnits = 0;
        for (const Piece& p : pieces_) {
            int ub = p.src->unitBytes();
            for (Pos at = 0; ok && at < p.len; at += kWindow * 16) {
                Pos n = std::min(p.len - at, kWindow * 16);
                write(p.src->data + (p.start + at) * ub, static_cast<size_t>(n * ub));
                p.src->release(p.start + at, n);
                doneUnits += n;
                if (cb && !cb(static_cast<double>(doneUnits) / static_cast<double>(len))) ok = false;
            }
        }
    } else {
        const std::wstring eolText = eol == Eol::Crlf ? L"\r\n" : eol == Eol::Lf ? L"\n" : L"\r";
        bool afterCr = false;
        std::wstring t2;
        std::string bytes;
        for (Pos p = 0; ok && p < len;) {
            Pos q = std::min(len, p + kWindow);
            if (q < len) q = alignBack(q);
            if (q <= p) q = nextChar(p);
            std::wstring t = text(p, q);
            const std::wstring* src = &t;
            if (normalize) {
                t2.clear();
                t2.reserve(t.size() + t.size() / 8);
                for (wchar_t c : t) {
                    if (c == L'\n' && afterCr) { afterCr = false; continue; }
                    afterCr = c == L'\r';
                    if (c == L'\r' || c == L'\n') t2 += eolText;
                    else t2 += c;
                }
                src = &t2;
            }
            const std::wstring& s = *src;
            if (enc == Enc::Utf16Le) write(s.data(), s.size() * 2);
            else if (enc == Enc::Utf16Be) {
                bytes.resize(s.size() * 2);
                for (size_t i = 0; i < s.size(); i++) {
                    bytes[2 * i] = static_cast<char>(s[i] >> 8);
                    bytes[2 * i + 1] = static_cast<char>(s[i] & 0xFF);
                }
                write(bytes.data(), bytes.size());
            } else {
                bool ansi = enc == Enc::Ansi;
                UINT cp = ansi ? CP_ACP : CP_UTF8;
                BOOL usedDefault = FALSE;
                int n = WideCharToMultiByte(cp, ansi ? WC_NO_BEST_FIT_CHARS : 0, s.data(), static_cast<int>(s.size()), nullptr, 0,
                                            nullptr, ansi ? &usedDefault : nullptr);
                bytes.resize(static_cast<size_t>(n));
                WideCharToMultiByte(cp, ansi ? WC_NO_BEST_FIT_CHARS : 0, s.data(), static_cast<int>(s.size()), bytes.data(), n,
                                    nullptr, ansi ? &usedDefault : nullptr);
                if (usedDefault) lossy = true;
                write(bytes.data(), bytes.size());
            }
            p = q;
            if (cb && !cb(static_cast<double>(p) / static_cast<double>(len))) ok = false;
        }
    }
    if (ok && !FlushFileBuffers(f)) { ok = false; e = GetLastError(); }
    CloseHandle(f);
    if (!ok) {
        DeleteFileW(path.c_str());
        return e ? fail(e) : false;
    }
    return true;
}