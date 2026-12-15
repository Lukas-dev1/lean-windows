// Pure helpers: number formatting, rate maths, table sorting/filtering, parsing.
#include "app.h"
#include <algorithm>
#include <unordered_set>

wchar_t g_dec = L'.';
wchar_t g_grp = L' ';

std::wstring fmtFixed(double v, int decimals) {
    wchar_t b[64];
    swprintf(b, 64, L"%.*f", decimals, v);
    std::wstring s = b;
    if (s[0] == L'-' && wcsspn(s.c_str() + 1, L"0.") == s.size() - 1) s.erase(0, 1);  // no "-0"
    for (auto& c : s) if (c == L'.') c = g_dec;
    return s;
}

std::wstring fmtGrouped(u64 v) {
    std::wstring d = std::to_wstring(v), out;
    for (size_t i = 0; i < d.size(); i++) {
        if (i && (d.size() - i) % 3 == 0) out += g_grp;
        out += d[i];
    }
    return out;
}

std::wstring fmtSize(double bytes, int decimals) {
    static const wchar_t* units[] = { L"B", L"KB", L"MB", L"GB", L"TB", L"PB" };
    int u = 0;
    while (bytes >= 1024 * 0.995 && u < 5) { bytes /= 1024; u++; }  // 1023,9 KB shows as 1,0 MB
    return fmtFixed(bytes, u ? decimals : 0) + L" " + units[u];
}

std::wstring fmtMB(double bytes) {
    std::wstring s = fmtFixed(bytes / 1048576.0, 1);  // "5214,2" -> "5 214,2"
    size_t dot = s.find(g_dec);
    std::wstring whole = s.substr(0, dot);
    return fmtGrouped(_wtoi64(whole.c_str())) + s.substr(dot) + L" MB";
}
std::wstring fmtK(double bytes) { return fmtGrouped((u64)(bytes / 1024 + 0.5)) + L" K"; }

std::wstring fmtDiskRate(double bps) {
    double mb = bps / 1048576.0;
    return (mb < 0.05 ? std::wstring(L"0") : fmtFixed(mb, 1)) + L" MB/s";
}

std::wstring fmtRate(double bps) {
    double kb = bps / 1024;
    if (kb < 1000) return fmtFixed(kb, kb < 10 && kb >= 0.05 ? 1 : 0) + L" KB/s";
    double mb = kb / 1024;
    if (mb < 1000) return fmtFixed(mb, mb < 100 ? 1 : 0) + L" MB/s";
    return fmtFixed(mb / 1024, 1) + L" GB/s";
}

std::wstring fmtBits(double v) {
    double k = v / 1000;
    if (k < 1000) return fmtFixed(k, k < 100 && k >= 0.05 ? 1 : 0) + L" Kbps";
    double m = k / 1000;
    if (m < 1000) return fmtFixed(m, m < 100 ? 1 : 0) + L" Mbps";
    return fmtFixed(m / 1000, 1) + L" Gbps";
}

std::wstring fmtPct(double p, int decimals) { return fmtFixed(p, decimals) + L"%"; }

std::wstring fmtUptime(u64 s) {
    wchar_t b[64];
    swprintf(b, 64, L"%llu:%02llu:%02llu:%02llu", s / 86400, s / 3600 % 24, s / 60 % 60, s % 60);
    return b;
}

std::wstring fmtCpuTime(u64 t) {
    u64 s = t / 10000000;
    wchar_t b[64];
    swprintf(b, 64, L"%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
    return b;
}

double cpuPercent(u64 busy, u64 wall, int ncpu) {
    if (!wall || ncpu < 1) return 0;
    double p = 100.0 * (double)busy / ((double)wall * ncpu);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

double systemCpuPercent(u64 idle, u64 kernel, u64 user) {
    u64 total = kernel + user;
    if (!total) return 0;
    double p = 100.0 * (double)(total - (std::min)(idle, total)) / (double)total;
    return p > 100 ? 100 : p;
}

double ratePerSec(u64 prev, u64 cur, double seconds) {
    if (cur < prev || seconds <= 0) return 0;  // counter reset or first sample
    return (double)(cur - prev) / seconds;
}

bool containsNoCase(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    return FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | LINGUISTIC_IGNORECASE,
                           hay.c_str(), (int)hay.size(), needle.c_str(), (int)needle.size(),
                           nullptr, nullptr, nullptr, 0) >= 0;
}

// ---- tables ---------------------------------------------------------------

static int cmpCol(const Row& a, const Row& b, int col) {
    double x = col < (int)a.num.size() ? a.num[col] : NAN;
    double y = col < (int)b.num.size() ? b.num[col] : NAN;
    if (!std::isnan(x) && !std::isnan(y)) return x < y ? -1 : x > y ? 1 : 0;
    static const std::wstring none;
    const std::wstring& s = col < (int)a.text.size() ? a.text[col] : none;
    const std::wstring& t = col < (int)b.text.size() ? b.text[col] : none;
    return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
                           s.c_str(), (int)s.size(), t.c_str(), (int)t.size(), nullptr, nullptr, 0) - 2;
}

void sortRows(std::vector<Row>& rows, int col, bool desc) {
    for (auto& r : rows) sortRows(r.kids, col, desc);
    if (rows.empty() || rows[0].kind == 0 || col < 0) return;  // sections keep their order
    std::stable_sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
        int c = cmpCol(a, b, col);
        if (c) return desc ? c > 0 : c < 0;
        c = cmpCol(a, b, 0);
        if (c) return c < 0;
        return a.key < b.key;
    });
}

bool filterRows(std::vector<Row>& rows, const std::wstring& q) {
    if (q.empty()) return !rows.empty();
    std::vector<Row> keep;
    for (auto& r : rows) {
        bool self = false;
        if (r.kind != 0) {
            for (auto& t : r.text) if (containsNoCase(t, q)) { self = true; break; }
            if (r.pid && std::to_wstring(r.pid) == q) self = true;
        }
        if (self || filterRows(r.kids, q)) keep.push_back(std::move(r));
    }
    rows.swap(keep);
    return !rows.empty();
}

std::vector<DWORD> descendants(const std::vector<PNode>& all, DWORD root, u64 rootCreate) {
    std::unordered_map<DWORD, std::vector<const PNode*>> kids;
    for (auto& n : all) if (n.pid != n.ppid) kids[n.ppid].push_back(&n);
    std::vector<DWORD> out;
    std::unordered_set<DWORD> seen{ root };
    std::function<void(DWORD, u64)> walk = [&](DWORD pid, u64 created) {
        auto it = kids.find(pid);
        if (it == kids.end()) return;
        for (auto* k : it->second) {
            if (k->create < created || !seen.insert(k->pid).second) continue;  // recycled parent id
            walk(k->pid, k->create);
            out.push_back(k->pid);
        }
    };
    walk(root, rootCreate);
    return out;
}

// ---- parsing --------------------------------------------------------------

static std::wstring trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t"), b = s.find_last_not_of(L" \t");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

std::wstring commandExe(const std::wstring& raw) {
    std::wstring c = trim(raw);
    if (c.empty()) return c;
    if (c[0] == L'"') {
        size_t e = c.find(L'"', 1);
        return c.substr(1, e == std::wstring::npos ? std::wstring::npos : e - 1);
    }
    std::wstring low = c;
    CharLowerBuffW(low.data(), (DWORD)low.size());
    for (size_t p = low.find(L".exe"); p != std::wstring::npos; p = low.find(L".exe", p + 1)) {
        size_t e = p + 4;
        if (e == c.size() || c[e] == L' ' || c[e] == L',') return c.substr(0, e);
    }
    return c.substr(0, c.find(L' '));
}

bool approvalDisabled(const BYTE* d, DWORD n) { return n >= 1 && (d[0] & 1); }

void makeApproval(bool enabled, FILETIME now, BYTE out[12]) {
    memset(out, 0, 12);
    out[0] = enabled ? 2 : 3;
    if (!enabled) memcpy(out + 4, &now, 8);  // Windows records when it was disabled
}

bool parseGpuInstance(const std::wstring& n, DWORD& pid, std::wstring& adapter, std::wstring& engtype) {
    if (n.compare(0, 4, L"pid_")) return false;
    pid = wcstoul(n.c_str() + 4, nullptr, 10);
    size_t l = n.find(L"_luid_"), e = n.find(L"_eng_"), t = n.find(L"_engtype_");
    if (l == std::wstring::npos || e == std::wstring::npos || t == std::wstring::npos || e < l) return false;
    adapter = n.substr(l + 6, e - l - 6);
    engtype = n.substr(t + 9);
    return true;
}

void splitRunCommand(const std::wstring& raw, const std::function<bool(const std::wstring&)>& exists,
                     std::wstring& file, std::wstring& args) {
    std::wstring c = trim(raw);
    file.clear(); args.clear();
    if (c.empty()) return;
    if (c[0] == L'"') {
        size_t e = c.find(L'"', 1);
        file = c.substr(1, e == std::wstring::npos ? std::wstring::npos : e - 1);
        if (e != std::wstring::npos) args = trim(c.substr(e + 1));
        return;
    }
    // Longest prefix that names something real wins, so unquoted paths with spaces work.
    for (size_t end = c.size(); end != std::wstring::npos && end > 0; end = c.rfind(L' ', end - 1)) {
        std::wstring cand = c.substr(0, end);
        if (exists(cand)) { file = cand; args = trim(c.substr(end)); return; }
    }
    size_t sp = c.find(L' ');
    file = c.substr(0, sp);
    if (sp != std::wstring::npos) args = trim(c.substr(sp));
}
