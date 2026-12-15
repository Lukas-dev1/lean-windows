// Hitta - index storage, lookup, ranks, persistence and the query engine.
#include "index.h"
#include <algorithm>
#include <cstring>
#include <execution>
#include <immintrin.h>
#include <thread>

// ---------------------------------------------------------------------------------------------
// text

std::string toUtf8(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring toWide(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string foldUtf8(std::string_view s) {
    bool ascii = true;
    for (unsigned char c : s) if (c >= 0x80) { ascii = false; break; }
    std::string r(s);
    if (ascii) {
        for (char& c : r) if (c >= 'A' && c <= 'Z') c += 32;
        return r;
    }
    std::wstring w = toWide(s);
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.data(), (int)w.size(), w.data(), (int)w.size(),
                  nullptr, nullptr, 0);
    return toUtf8(w);
}

// ---------------------------------------------------------------------------------------------
// lookup table: open addressing keyed by (parent, folded name)

static constexpr uint32_t TOMB = NONE - 1;

uint64_t Index::keyHash(uint32_t parent, std::string_view f) const {
    uint64_t h = 1469598103934665603ull ^ (parent * 0x9E3779B97F4A7C15ull);
    for (unsigned char c : f) { h ^= c; h *= 1099511628211ull; }
    return h ^ (h >> 29);
}

static size_t slot(uint64_t h, size_t n) { return (size_t)__umulh(h, n); }

void Index::tableGrow() {
    table.assign(alive + alive / 2 + 1024, NONE);
    tableUsed = 0;
    for (uint32_t id = 0; id < e.size(); id++) if (live(id)) tableInsert(id);
}

void Index::tableInsert(uint32_t id) {
    if ((tableUsed + 1) * 5 > table.size() * 4) tableGrow();
    size_t n = table.size(), i = slot(keyHash(e[id].parent, fold(id)), n);
    while (table[i] != NONE && table[i] != TOMB) i = i + 1 == n ? 0 : i + 1;
    if (table[i] == NONE) tableUsed++;
    table[i] = id;
}

void Index::tableErase(uint32_t id) {
    if (table.empty()) return;
    size_t n = table.size(), i = slot(keyHash(e[id].parent, fold(id)), n);
    for (; table[i] != NONE; i = i + 1 == n ? 0 : i + 1)
        if (table[i] == id) { table[i] = TOMB; return; }
}

uint32_t Index::find(uint32_t parent, std::string_view f) const {
    if (table.empty()) return NONE;
    size_t n = table.size(), i = slot(keyHash(parent, f), n);
    for (; table[i] != NONE; i = i + 1 == n ? 0 : i + 1) {
        uint32_t id = table[i];
        if (id != TOMB && e[id].parent == parent && fold(id) == f && live(id)) return id;
    }
    return NONE;
}

uint32_t Index::root(std::string_view drive) const { return find(NONE, foldUtf8(drive)); }

// ---------------------------------------------------------------------------------------------
// mutation

uint32_t Index::upsert(uint32_t parent, std::string_view nm, uint32_t flags, int64_t size, int64_t mtime) {
    std::string f = foldUtf8(nm);
    uint32_t id = find(parent, f);
    if (id != NONE) {
        Entry& x = e[id];
        if (name(id) != nm) {  // case-only rename
            bool shared = (x.fold & IN_NAMES) != 0;
            ranksStale |= id < ranked;
            x.name = (uint32_t)names.size(); names += nm;
            if (shared) { x.fold = (uint32_t)folds.size(); folds += f; }
        }
        x.flags = (uint16_t)((x.flags & F_ROOT) | flags);
        if (size >= 0 || (flags & F_DIR)) x.size = size;
        if (mtime) x.mtime = mtime;
        gen++;
        return id;
    }
    if (table.empty()) tableGrow();
    // grow by an eighth, not by doubling: a few million entries must not leave 100 MB of slack
    auto room = [](auto& v, size_t need) { if (need > v.capacity()) v.reserve(need + need / 8 + 4096); };
    room(e, e.size() + 1);
    room(names, names.size() + nm.size());
    room(folds, folds.size() + f.size());
    Entry x{};
    x.parent = parent;
    x.name = (uint32_t)names.size();
    x.nameLen = (uint16_t)nm.size();
    names += nm;
    if (f == nm) x.fold = x.name | IN_NAMES; else { x.fold = (uint32_t)folds.size(); folds += f; }
    x.foldLen = (uint16_t)f.size();
    x.flags = (uint16_t)flags;
    x.size = size;
    x.mtime = mtime;
    id = (uint32_t)e.size();
    e.push_back(x);
    alive++;
    tableInsert(id);
    gen++;
    return id;
}

void Index::rename(uint32_t id, uint32_t newParent, std::string_view nm) {
    tableErase(id);
    ranksStale |= id < ranked;
    Entry& x = e[id];
    std::string f = foldUtf8(nm);
    x.parent = newParent;
    x.name = (uint32_t)names.size(); x.nameLen = (uint16_t)nm.size(); names += nm;
    if (f == nm) x.fold = x.name | IN_NAMES; else { x.fold = (uint32_t)folds.size(); folds += f; }
    x.foldLen = (uint16_t)f.size();
    tableInsert(id);
    gen++;
}

void Index::removeMany(const std::vector<uint32_t>& ids) {
    bool anyDir = false;
    for (uint32_t id : ids) {
        if (id >= e.size() || !live(id)) continue;
        tableErase(id);
        e[id].flags |= F_DEL;
        alive--;
        anyDir |= (e[id].flags & F_DIR) != 0;
    }
    if (anyDir) {  // one pass: anything below a deleted folder goes too
        std::vector<uint8_t> st(e.size(), 0);  // 0 unknown, 1 alive chain, 2 dead
        std::vector<uint32_t> stack;
        for (uint32_t id = 0; id < e.size(); id++) {
            if (st[id]) continue;
            uint32_t c = id;
            while (c != NONE && !st[c] && !(e[c].flags & F_DEL)) { stack.push_back(c); c = e[c].parent; }
            uint8_t v = c == NONE ? 1 : st[c] ? st[c] : 2;
            for (uint32_t s : stack) {
                st[s] = v;
                if (v == 2) { tableErase(s); e[s].flags |= F_DEL; alive--; }
            }
            stack.clear();
            if (!st[id]) st[id] = 2;  // id itself was deleted
        }
    }
    gen++;
}

void Index::trim() {
    e.shrink_to_fit();
    names.shrink_to_fit();
    folds.shrink_to_fit();
}

void Index::clear() {
    e.clear(); names.clear(); folds.clear(); table.clear(); tableUsed = 0;
    rk = {}; ranked = 0; ranksStale = false; alive = 0; gen++;
}

// ---------------------------------------------------------------------------------------------
// paths

std::string Index::path(uint32_t id) const {
    uint32_t chain[512];
    int n = 0;
    for (uint32_t c = id; c != NONE && n < 512; c = e[c].parent) chain[n++] = c;
    std::string s(name(chain[n - 1]));
    if (n == 1) return s + "\\";
    for (int i = n - 2; i >= 0; i--) { s += '\\'; s += name(chain[i]); }
    return s;
}

std::string Index::dirOf(uint32_t id) const {
    return e[id].parent == NONE ? std::string() : path(e[id].parent);
}

// builds "c:\a\b" (no trailing separator) for every alive folder; off[id] indexes into buf
static void buildDirPaths(const Index& idx, bool folded, std::vector<uint32_t>& off, std::vector<uint16_t>& len,
                          std::string& buf) {
    off.assign(idx.e.size(), NONE);
    len.assign(idx.e.size(), 0);
    buf.clear();
    std::vector<uint32_t> stack;
    for (uint32_t id = 0; id < idx.e.size(); id++) {
        if (!(idx.e[id].flags & F_DIR) || !idx.live(id) || off[id] != NONE) continue;
        uint32_t c = id;
        while (c != NONE && off[c] == NONE) { stack.push_back(c); c = idx.e[c].parent; }
        while (!stack.empty()) {
            uint32_t s = stack.back(); stack.pop_back();
            uint32_t p = idx.e[s].parent;
            size_t start = buf.size();
            if (p != NONE) { buf.append(buf, off[p], len[p]); buf += '\\'; }
            buf += folded ? idx.fold(s) : idx.name(s);
            off[s] = (uint32_t)start;
            len[s] = (uint16_t)std::min<size_t>(buf.size() - start, 65535);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// ranks

Ranks Index::computeRanks() const {
    Ranks r;
    uint32_t n = (uint32_t)e.size();
    r.order.reserve(alive);
    for (uint32_t id = 0; id < n; id++) if (live(id)) r.order.push_back(id);
    std::sort(std::execution::par, r.order.begin(), r.order.end(), [&](uint32_t a, uint32_t b) {
        int c = fold(a).compare(fold(b));
        return c ? c < 0 : a < b;
    });
    r.nameRank.assign(n, NONE);
    for (uint32_t i = 0; i < r.order.size(); i++) r.nameRank[r.order[i]] = i;

    std::vector<uint32_t> off; std::vector<uint16_t> len; std::string buf;
    buildDirPaths(*this, true, off, len, buf);
    std::vector<uint32_t> dirs;
    for (uint32_t id = 0; id < n; id++) if (off[id] != NONE) dirs.push_back(id);
    std::sort(std::execution::par, dirs.begin(), dirs.end(), [&](uint32_t a, uint32_t b) {
        return std::string_view(buf.data() + off[a], len[a]) < std::string_view(buf.data() + off[b], len[b]);
    });
    r.pathRank.assign(n, NONE);
    for (uint32_t i = 0; i < dirs.size(); i++) r.pathRank[dirs[i]] = i;
    r.dirOrder = std::move(dirs);
    return r;
}

void Index::installRanks(Ranks&& r) {
    ranked = (uint32_t)r.nameRank.size();
    rk = std::move(r);
    ranksStale = false;
}

size_t Index::memoryBytes() const {
    return e.capacity() * sizeof(Entry) + names.capacity() + folds.capacity() + table.capacity() * 4 +
           (rk.order.capacity() + rk.nameRank.capacity() + rk.pathRank.capacity() + rk.dirOrder.capacity()) * 4;
}

// ---------------------------------------------------------------------------------------------
// persistence: header, entries, names, folds. Deleted entries are dropped on the way out.

struct FileHeader {
    char magic[4];
    uint32_t version, count, ranked;
    uint64_t namesBytes, foldsBytes;
    uint32_t orderLen, dirLen;
};

bool Index::save(const std::wstring& file) const {
    std::vector<uint32_t> map(e.size(), NONE);
    uint32_t n = 0;
    for (uint32_t id = 0; id < e.size(); id++) if (live(id)) map[id] = n++;
    std::vector<Entry> out;
    out.reserve(n);
    std::string nm, fd;
    nm.reserve(names.size()); fd.reserve(folds.size());
    for (uint32_t id = 0; id < e.size(); id++) {
        if (map[id] == NONE) continue;
        Entry x = e[id];
        x.parent = x.parent == NONE ? NONE : map[x.parent];
        x.name = (uint32_t)nm.size(); nm += name(id);
        if (fold(id) == name(id)) x.fold = NONE; else { x.fold = (uint32_t)fd.size(); fd += fold(id); }
        out.push_back(x);
    }
    // ranks survive compaction: dropping dead ids keeps the order of the rest
    std::vector<uint32_t> order, dirs;
    uint32_t rankedNew = 0;
    for (uint32_t id = 0; id < std::min<size_t>(ranked, e.size()); id++) if (map[id] != NONE) rankedNew++;
    for (uint32_t id : rk.order) if (id < map.size() && map[id] != NONE) order.push_back(map[id]);
    for (uint32_t id : rk.dirOrder) if (id < map.size() && map[id] != NONE) dirs.push_back(map[id]);
    if (ranksStale || order.size() != rankedNew) { order.clear(); dirs.clear(); rankedNew = 0; }
    FileHeader h{{'H', 'T', 'A', '1'}, 3, (uint32_t)out.size(), rankedNew, nm.size(), fd.size(), (uint32_t)order.size(), (uint32_t)dirs.size()};
    std::wstring tmp = file + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    auto put = [&](const void* p, size_t sz) {
        const char* c = (const char*)p;
        while (ok && sz) {
            DWORD chunk = (DWORD)std::min<size_t>(sz, 1u << 26), w = 0;
            ok = WriteFile(f, c, chunk, &w, nullptr) && w == chunk;
            c += chunk; sz -= chunk;
        }
    };
    put(&h, sizeof h);
    put(out.data(), out.size() * sizeof(Entry));
    put(nm.data(), nm.size());
    put(fd.data(), fd.size());
    put(order.data(), order.size() * 4);
    put(dirs.data(), dirs.size() * 4);
    CloseHandle(f);
    if (ok) ok = MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

bool Index::load(const std::wstring& file) {
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz{};
    GetFileSizeEx(f, &fsz);
    bool ok = true;
    auto get = [&](void* p, size_t sz) {
        char* c = (char*)p;
        while (ok && sz) {
            DWORD chunk = (DWORD)std::min<size_t>(sz, 1u << 26), r = 0;
            ok = ReadFile(f, c, chunk, &r, nullptr) && r == chunk;
            c += chunk; sz -= chunk;
        }
    };
    FileHeader h{};
    get(&h, sizeof h);
    ok = ok && !memcmp(h.magic, "HTA1", 4) && h.version == 3 &&
         sizeof h + (uint64_t)h.count * sizeof(Entry) + h.namesBytes + h.foldsBytes + ((uint64_t)h.orderLen + h.dirLen) * 4 ==
             (uint64_t)fsz.QuadPart &&
         h.namesBytes < 0x7FFFFFF0ull && h.foldsBytes < 0x7FFFFFF0ull && h.ranked <= h.count && h.orderLen <= h.count &&
         h.dirLen <= h.count;
    std::vector<Entry> ne;
    std::string nm, fd;
    Ranks r;
    if (ok) {
        ne.resize(h.count); nm.resize(h.namesBytes); fd.resize(h.foldsBytes);
        r.order.resize(h.orderLen); r.dirOrder.resize(h.dirLen);
        get(ne.data(), ne.size() * sizeof(Entry));
        get(nm.data(), nm.size());
        get(fd.data(), fd.size());
        get(r.order.data(), r.order.size() * 4);
        get(r.dirOrder.data(), r.dirOrder.size() * 4);
    }
    CloseHandle(f);
    if (!ok) return false;
    for (uint32_t i = 0; i < ne.size(); i++) {
        Entry& x = ne[i];
        if ((x.parent != NONE && x.parent >= ne.size()) || (uint64_t)x.name + x.nameLen > nm.size()) return false;
        if (x.parent == NONE && !(x.flags & F_ROOT)) return false;
        x.flags &= ~F_DEL;
        if (x.fold == NONE) { x.fold = x.name | IN_NAMES; x.foldLen = x.nameLen; }
        else if ((uint64_t)x.fold + x.foldLen > fd.size()) return false;
    }
    bool ranksOk = h.orderLen == h.ranked;
    for (uint32_t id : r.order) ranksOk &= id < h.ranked;
    for (uint32_t id : r.dirOrder) ranksOk &= id < h.ranked;
    clear();
    e = std::move(ne); names = std::move(nm); folds = std::move(fd);
    alive = e.size();
    tableGrow();
    if (ranksOk && h.ranked) {
        r.nameRank.assign(e.size(), NONE);
        r.pathRank.assign(e.size(), NONE);
        for (uint32_t i = 0; i < r.order.size(); i++) r.nameRank[r.order[i]] = i;
        for (uint32_t i = 0; i < r.dirOrder.size(); i++) r.pathRank[r.dirOrder[i]] = i;
        rk = std::move(r);
        ranked = h.ranked;
    }
    gen++;
    return true;
}
// ---------------------------------------------------------------------------------------------
// query parsing

static bool startsWithI(std::wstring_view s, std::wstring_view p) {
    return s.size() >= p.size() && CompareStringOrdinal(s.data(), (int)p.size(), p.data(), (int)p.size(), TRUE) == CSTR_EQUAL;
}

static std::vector<std::string> splitAlts(std::wstring_view v, wchar_t sep, bool fold) {
    std::vector<std::string> r;
    size_t s = 0;
    for (size_t i = 0; i <= v.size(); i++) {
        if (i == v.size() || v[i] == sep) {
            if (i > s) { std::string u = toUtf8(v.substr(s, i - s)); r.push_back(fold ? foldUtf8(u) : u); }
            s = i + 1;
        }
    }
    return r;
}

static bool parseSize(std::wstring_view v, int64_t& out) {
    if (v.empty()) return false;
    double num = 0;
    size_t i = 0;
    bool digits = false;
    for (; i < v.size() && iswdigit(v[i]); i++) { num = num * 10 + (v[i] - L'0'); digits = true; }
    if (i < v.size() && (v[i] == L'.' || v[i] == L',')) {
        double scale = 0.1;
        for (i++; i < v.size() && iswdigit(v[i]); i++) { num += (v[i] - L'0') * scale; scale /= 10; digits = true; }
    }
    if (!digits) return false;
    std::wstring unit(v.substr(i));
    for (auto& c : unit) c = towlower(c);
    double m = 1;
    if (unit.empty() || unit == L"b") m = 1;
    else if (unit == L"k" || unit == L"kb") m = 1024.0;
    else if (unit == L"m" || unit == L"mb") m = 1024.0 * 1024;
    else if (unit == L"g" || unit == L"gb") m = 1024.0 * 1024 * 1024;
    else if (unit == L"t" || unit == L"tb") m = 1024.0 * 1024 * 1024 * 1024;
    else return false;
    out = (int64_t)(num * m);
    return true;
}

static int64_t localToFiletime(int y, int mo, int d) {
    SYSTEMTIME lt{(WORD)y, (WORD)mo, 0, (WORD)d, 0, 0, 0, 0}, ut;
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &lt, &ut)) return 0;
    FILETIME ft;
    SystemTimeToFileTime(&ut, &ft);
    return ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

// date forms: yyyy | yyyy-mm | yyyy-mm-dd. Returns [lo, hi) in FILETIME ticks.
static bool parseDate(std::wstring_view v, int64_t& lo, int64_t& hi) {
    int y = 0, m = 0, d = 0;
    int n = swscanf_s(std::wstring(v).c_str(), L"%d-%d-%d", &y, &m, &d);
    if (n < 1 || y < 1601 || y > 30827 || (n >= 2 && (m < 1 || m > 12)) || (n == 3 && (d < 1 || d > 31))) return false;
    if (n == 1) { lo = localToFiletime(y, 1, 1); hi = localToFiletime(y + 1, 1, 1); }
    else if (n == 2) { lo = localToFiletime(y, m, 1); hi = m == 12 ? localToFiletime(y + 1, 1, 1) : localToFiletime(y, m + 1, 1); }
    else { lo = localToFiletime(y, m, d); hi = lo + 864000000000LL; }
    return lo != 0;
}

static int64_t todayStart() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return localToFiletime(st.wYear, st.wMonth, st.wDay);
}

static bool parseRange(std::wstring_view v, bool date, int64_t& lo, int64_t& hi, std::wstring& err) {
    auto one = [&](std::wstring_view s, int64_t& a, int64_t& b) {
        if (!date) { if (!parseSize(s, a)) return false; b = a + 1; return true; }
        return parseDate(s, a, b);
    };
    int64_t a, b;
    if (date) {
        std::wstring w(v);
        for (auto& c : w) c = towlower(c);
        const int64_t day = 864000000000LL;
        if (w == L"today") { lo = todayStart(); hi = INT64_MAX; return true; }
        if (w == L"yesterday") { hi = todayStart(); lo = hi - day; return true; }
        if (w.size() >= 2 && (w.back() == L'd' || w.back() == L'w') && iswdigit(w[0])) {
            int n = _wtoi(w.c_str());
            lo = todayStart() - (int64_t)(n - 1) * day * (w.back() == L'w' ? 7 : 1);
            hi = INT64_MAX;
            return true;
        }
    }
    if (v.size() > 1 && (v[0] == L'>' || v[0] == L'<')) {
        bool gt = v[0] == L'>', eq = v.size() > 2 && v[1] == L'=';
        if (!one(v.substr(eq ? 2 : 1), a, b)) { err = L"Can't read \"" + std::wstring(v) + L"\""; return false; }
        if (gt) { lo = eq ? a : b; hi = INT64_MAX; } else { lo = INT64_MIN; hi = eq ? b : a; }
        return true;
    }
    size_t dots = v.find(L"..");
    if (dots != std::wstring_view::npos) {
        int64_t a2, b2;
        if (!one(v.substr(0, dots), a, b) || !one(v.substr(dots + 2), a2, b2)) { err = L"Can't read range \"" + std::wstring(v) + L"\""; return false; }
        lo = a; hi = b2;
        return true;
    }
    if (!one(v, a, b)) { err = L"Can't read \"" + std::wstring(v) + L"\""; return false; }
    lo = a; hi = b;
    return true;
}

Query parseQuery(std::wstring_view text, bool matchCase, bool matchPath, bool regexMode) {
    Query q;
    q.matchCase = matchCase;
    std::vector<std::wstring> toks;
    std::wstring cur;
    bool inQ = false, any = false;
    for (wchar_t c : text) {
        if (c == L'"') { inQ = !inQ; any = true; continue; }
        if (!inQ && iswspace(c)) { if (any) toks.push_back(cur); cur.clear(); any = false; continue; }
        cur += c; any = true;
    }
    if (any) toks.push_back(cur);
    for (std::wstring_view t : toks) {
        Term term;
        if (t.size() > 1 && t[0] == L'!') { term.neg = true; t.remove_prefix(1); }
        bool fold = !matchCase;
        if (startsWithI(t, L"ext:")) {
            term.kind = K_EXT;
            std::wstring v(t.substr(4));
            for (auto& c : v) if (c == L';' || c == L',') c = L'|';
            term.alts = splitAlts(v, L'|', true);
            for (auto& a : term.alts) if (!a.empty() && a[0] == '.') a.erase(0, 1);
        } else if (startsWithI(t, L"path:")) {
            term.kind = K_PATH;
            term.alts = splitAlts(t.substr(5), L'|', fold);
        } else if (startsWithI(t, L"size:")) {
            term.kind = K_SIZE;
            if (!parseRange(t.substr(5), false, term.lo, term.hi, q.error)) return q;
        } else if (startsWithI(t, L"dm:")) {
            term.kind = K_DATE;
            if (!parseRange(t.substr(3), true, term.lo, term.hi, q.error)) return q;
        } else if (CompareStringOrdinal(t.data(), (int)t.size(), L"file:", 5, TRUE) == CSTR_EQUAL) {
            term.kind = K_FILE;
        } else if (CompareStringOrdinal(t.data(), (int)t.size(), L"folder:", 7, TRUE) == CSTR_EQUAL) {
            term.kind = K_FOLDER;
        } else if (regexMode || startsWithI(t, L"regex:")) {
            if (startsWithI(t, L"regex:")) t.remove_prefix(6);
            term.kind = K_REGEX;
            term.full = matchPath;
            try {
                auto fl = std::regex::ECMAScript | std::regex::optimize | (matchCase ? std::regex::flag_type{} : std::regex::icase);
                term.re = std::make_shared<std::regex>(toUtf8(t), fl);
            } catch (const std::regex_error&) {
                q.error = L"Invalid regular expression";
                return q;
            }
        } else {
            term.alts = splitAlts(t, L'|', fold);
            if (term.alts.empty()) continue;
            term.full = matchPath || t.find(L'\\') != std::wstring_view::npos;
            term.kind = t.find_first_of(L"*?") != std::wstring_view::npos ? K_WILD : K_SUB;
        }
        if ((term.kind == K_SUB || term.kind == K_WILD || term.kind == K_PATH || term.kind == K_EXT) && term.alts.empty()) continue;
        q.needPaths |= term.full || term.kind == K_PATH;
        q.terms.push_back(std::move(term));
    }
    return q;
}

// ---------------------------------------------------------------------------------------------
// matching

bool wildMatch(std::string_view p, std::string_view s) {
    size_t pi = 0, si = 0, starP = std::string_view::npos, starS = 0;
    auto cpLen = [](unsigned char c) { return c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4; };
    while (si < s.size()) {
        if (pi < p.size() && p[pi] == '*') { starP = pi++; starS = si; continue; }
        if (pi < p.size() && p[pi] == '?') { pi++; si += cpLen((unsigned char)s[si]); continue; }
        if (pi < p.size() && p[pi] == s[si]) { pi++; si++; continue; }
        if (starP == std::string_view::npos) return false;
        pi = starP + 1;
        si = ++starS;
    }
    while (pi < p.size() && p[pi] == '*') pi++;
    return pi == p.size();
}

struct PathCache {
    std::vector<uint32_t> off;
    std::vector<uint16_t> len;
    std::string buf;
    // per term, per folder: bit k = "folder path + \" contains alternative k,
    // bit 8+k = folder path ends with the part of alternative k before its last backslash
    std::vector<std::vector<uint16_t>> dirBits;
    std::vector<std::vector<std::string_view>> tails;  // per term, per alternative: part after the last backslash
};

static void prepareTerms(const Index& idx, const Query& q, PathCache& pc) {
    pc.dirBits.resize(q.terms.size());
    pc.tails.resize(q.terms.size());
    std::string tmp;
    for (size_t i = 0; i < q.terms.size(); i++) {
        const Term& t = q.terms[i];
        if (!((t.kind == K_SUB && t.full) || t.kind == K_PATH) || t.alts.size() > 8) continue;
        auto& bits = pc.dirBits[i];
        bits.assign(idx.e.size(), 0);
        for (auto& a : t.alts) {
            size_t p = a.rfind('\\');
            pc.tails[i].push_back(p == std::string::npos ? std::string_view() : std::string_view(a).substr(p + 1));
        }
        for (uint32_t d = 0; d < idx.e.size(); d++) {
            if (pc.off[d] == NONE) continue;
            std::string_view dp(pc.buf.data() + pc.off[d], pc.len[d]);
            tmp.assign(dp);
            tmp += '\\';
            uint16_t b = 0;
            for (size_t k = 0; k < t.alts.size(); k++) {
                const std::string& a = t.alts[k];
                if (tmp.find(a) != std::string::npos) b |= 1u << k;
                size_t p = a.rfind('\\');
                if (p != std::string::npos && dp.ends_with(std::string_view(a).substr(0, p))) b |= 1u << (8 + k);
            }
            bits[d] = b;
        }
    }
}

static bool matchOne(const Index& idx, const Query& q, const Term& t, size_t ti, uint32_t id, const PathCache* pc, std::string& tmp) {
    const Entry& x = idx.e[id];
    auto nameS = q.matchCase ? idx.name(id) : idx.fold(id);
    if (pc && ti < pc->dirBits.size() && !pc->dirBits[ti].empty() && x.parent != NONE) {
        uint16_t b = pc->dirBits[ti][x.parent];
        if (t.kind == K_PATH) return (b & 0xFF) != 0;
        for (size_t k = 0; k < t.alts.size(); k++) {
            if (b & (1u << k)) return true;  // entirely inside the folder path
            std::string_view tail = pc->tails[ti][k];
            if (t.alts[k].find('\\') == std::string::npos) { if (nameS.find(t.alts[k]) != std::string_view::npos) return true; }
            else if ((b & (1u << (8 + k))) && nameS.starts_with(tail)) return true;  // spans folder\name
        }
        return false;
    }
    auto fullS = [&]() -> std::string_view {
        if (x.parent == NONE) { tmp.assign(nameS); tmp += '\\'; return tmp; }
        tmp.assign(pc->buf, pc->off[x.parent], pc->len[x.parent]);
        tmp += '\\';
        tmp += nameS;
        return tmp;
    };
    switch (t.kind) {
    case K_SUB: {
        std::string_view s = t.full ? fullS() : nameS;
        for (auto& a : t.alts) if (s.find(a) != std::string_view::npos) return true;
        return false;
    }
    case K_WILD: {
        std::string_view s = t.full ? fullS() : nameS;
        for (auto& a : t.alts) if (wildMatch(a, s)) return true;
        return false;
    }
    case K_REGEX: {
        std::string_view s = t.full ? fullS() : nameS;
        return std::regex_search(s.begin(), s.end(), *t.re);
    }
    case K_EXT: {
        if (x.flags & F_DIR) return false;
        auto f = idx.fold(id);
        size_t dot = f.rfind('.');
        std::string_view ext = dot == std::string_view::npos ? std::string_view() : f.substr(dot + 1);
        for (auto& a : t.alts) if (ext == a) return true;
        return false;
    }
    case K_PATH: {
        if (x.parent == NONE) return false;
        tmp.assign(pc->buf, pc->off[x.parent], pc->len[x.parent]);
        tmp += '\\';
        for (auto& a : t.alts) if (tmp.find(a) != std::string::npos) return true;
        return false;
    }
    case K_SIZE: return !(x.flags & F_DIR) && x.size >= t.lo && x.size < t.hi;
    case K_DATE: return x.mtime && x.mtime >= t.lo && x.mtime < t.hi;
    case K_FILE: return !(x.flags & F_DIR);
    case K_FOLDER: return (x.flags & F_DIR) != 0;
    }
    return false;
}

bool search(const Index& idx, const Query& q, int sortCol, bool desc, std::vector<uint32_t>& out,
            const std::atomic<uint64_t>* cancel, uint64_t ticket) {
    out.clear();
    const uint32_t n = (uint32_t)idx.e.size();
    PathCache pc;
    if (q.needPaths) {
        buildDirPaths(idx, !q.matchCase, pc.off, pc.len, pc.buf);
        prepareTerms(idx, q, pc);
    }

    // pass 1: walk entries in storage order (cache friendly) and mark matches in a bitmap
    const size_t words = (n + 63) / 64;
    std::vector<uint64_t> bits(words, 0);
    unsigned threads = n > 200000 ? std::clamp(std::thread::hardware_concurrency(), 1u, 16u) : 1;
    std::vector<size_t> counts(threads, 0);
    std::atomic<bool> stop{false};
    auto work = [&](unsigned t) {
        size_t wa = words * t / threads, wb = words * (t + 1) / threads;
        std::string tmp;
        size_t cnt = 0;
        for (size_t w = wa; w < wb; w++) {
            if ((w & 255) == 0 && cancel && (stop || cancel->load(std::memory_order_relaxed) != ticket)) { stop = true; return; }
            uint64_t m = 0;
            uint32_t end = (uint32_t)std::min<size_t>(n, (w + 1) * 64);
            for (uint32_t id = (uint32_t)(w * 64); id < end; id++) {
                if (!idx.live(id)) continue;
                bool ok = true;
                for (size_t ti = 0; ti < q.terms.size(); ti++)
                    if (matchOne(idx, q, q.terms[ti], ti, id, &pc, tmp) == q.terms[ti].neg) { ok = false; break; }
                if (ok) { m |= 1ull << (id & 63); cnt++; }
            }
            bits[w] = m;
        }
        counts[t] = cnt;
    };
    if (threads == 1) work(0);
    else {
        std::vector<std::thread> th;
        for (unsigned t = 0; t < threads; t++) th.emplace_back(work, t);
        for (auto& t : th) t.join();
    }
    if (stop) return false;
    size_t total = 0;
    for (size_t c : counts) total += c;
    out.reserve(total);
    auto has = [&](uint32_t id) { return (bits[id >> 6] >> (id & 63)) & 1; };

    // pass 2: name order. Ranked ids come from the rank table, newer ones follow in id order.
    const uint32_t ranked = std::min(idx.ranked, n);
    if (total * 8 < (size_t)ranked) {
        for (size_t w = 0; w < words && w * 64 < ranked; w++)
            for (uint64_t m = bits[w]; m; m &= m - 1) {
                uint32_t id = (uint32_t)(w * 64 + _tzcnt_u64(m));
                if (id < ranked) out.push_back(id);
            }
        std::sort(std::execution::par, out.begin(), out.end(),
                  [&](uint32_t a, uint32_t b) { return idx.rk.nameRank[a] < idx.rk.nameRank[b]; });
    } else {
        for (uint32_t id : idx.rk.order) if (has(id)) out.push_back(id);
    }
    for (size_t w = ranked / 64; w < words; w++)
        for (uint64_t m = bits[w]; m; m &= m - 1) {
            uint32_t id = (uint32_t)(w * 64 + _tzcnt_u64(m));
            if (id >= ranked) out.push_back(id);
        }
    if (sortCol != S_NAME) {
        auto nr = [&](uint32_t id) { return id < idx.ranked ? idx.rk.nameRank[id] : NONE; };
        auto pr = [&](uint32_t id) { return id == NONE ? 0u : id < idx.ranked ? idx.rk.pathRank[id] : NONE; };
        struct K { int64_t a; uint32_t b, id; };
        std::vector<K> keys(out.size());
        for (size_t i = 0; i < out.size(); i++) {
            uint32_t id = out[i];
            const Entry& x = idx.e[id];
            int64_t a = sortCol == S_PATH ? (int64_t)pr(x.parent) : sortCol == S_SIZE ? ((x.flags & F_DIR) ? -1 : x.size) : x.mtime;
            keys[i] = {a, nr(id), id};
        }
        std::sort(std::execution::par, keys.begin(), keys.end(), [](const K& l, const K& r) {
            if (l.a != r.a) return l.a < r.a;
            if (l.b != r.b) return l.b < r.b;
            return l.id < r.id;
        });
        for (size_t i = 0; i < out.size(); i++) out[i] = keys[i].id;
    }
    if (desc) std::reverse(out.begin(), out.end());
    return true;
}
