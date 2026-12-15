#include "logic.h"
#include <windows.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwctype>

#pragma comment(lib, "shlwapi.lib")

std::wstring formatTime(double s, bool withHours) {
    if (!(s > 0)) s = 0;   // also catches NaN
    long long t = (long long)std::floor(s + 1e-6);
    long long h = t / 3600, m = (t / 60) % 60, sec = t % 60;
    wchar_t buf[48];
    if (h > 0 || withHours) swprintf_s(buf, L"%lld:%02lld:%02lld", h, m, sec);
    else swprintf_s(buf, L"%lld:%02lld", m, sec);
    return buf;
}

std::wstring decodeText(const std::string& b) {
    auto widen = [](const char* p, int n, UINT cp, DWORD flags) {
        std::wstring w;
        int len = MultiByteToWideChar(cp, flags, p, n, nullptr, 0);
        if (len <= 0) return w;
        w.resize(len);
        MultiByteToWideChar(cp, flags, p, n, w.data(), len);
        return w;
    };
    size_t n = b.size();
    if (n >= 2 && (unsigned char)b[0] == 0xFF && (unsigned char)b[1] == 0xFE) {
        std::wstring w((n - 2) / 2, L'\0');
        memcpy(w.data(), b.data() + 2, w.size() * 2);
        return w;
    }
    if (n >= 2 && (unsigned char)b[0] == 0xFE && (unsigned char)b[1] == 0xFF) {
        std::wstring w((n - 2) / 2, L'\0');
        for (size_t i = 0; i < w.size(); i++)
            w[i] = (wchar_t)(((unsigned char)b[2 + 2 * i] << 8) | (unsigned char)b[3 + 2 * i]);
        return w;
    }
    size_t skip = (n >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF) ? 3 : 0;
    if (n == skip) return L"";
    std::wstring w = widen(b.data() + skip, (int)(n - skip), CP_UTF8, MB_ERR_INVALID_CHARS);
    if (!w.empty()) return w;
    return widen(b.data() + skip, (int)(n - skip), CP_ACP, 0);
}

// Parses "hh:mm:ss,mmm" (also '.' and 1–3 digit hours) starting at p. Returns false when malformed.
static bool parseStamp(const std::wstring& s, size_t& p, double& out) {
    auto num = [&](int maxDigits, long& v) {
        int d = 0; v = 0;
        while (p < s.size() && iswdigit(s[p]) && d < maxDigits) { v = v * 10 + (s[p] - L'0'); p++; d++; }
        return d > 0;
    };
    while (p < s.size() && s[p] == L' ') p++;
    long h, m, sec, ms = 0;
    if (!num(3, h) || p >= s.size() || s[p] != L':') return false;
    p++;
    if (!num(2, m) || p >= s.size() || s[p] != L':') return false;
    p++;
    if (!num(2, sec)) return false;
    if (p < s.size() && (s[p] == L',' || s[p] == L'.')) {
        p++;
        size_t start = p;
        if (!num(3, ms)) return false;
        for (size_t d = p - start; d < 3; d++) ms *= 10;   // ",5" means 500 ms
    }
    out = h * 3600.0 + m * 60.0 + sec + ms / 1000.0;
    return true;
}

static bool parseTiming(const std::wstring& line, double& a, double& b) {
    size_t p = 0;
    if (!parseStamp(line, p, a)) return false;
    size_t arrow = line.find(L"-->", p);
    if (arrow == std::wstring::npos) return false;
    p = arrow + 3;
    return parseStamp(line, p, b);
}

// Removes <i>, </font ...> style tags and {\an8} style overrides.
static std::wstring stripTags(const std::wstring& s) {
    std::wstring o;
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = s[i];
        if (c == L'<' || c == L'{') {
            wchar_t close = c == L'<' ? L'>' : L'}';
            size_t e = s.find(close, i);
            bool tag = e != std::wstring::npos && (c == L'{' ? (e > i + 1 && s[i + 1] == L'\\')
                                                            : (e > i + 1 && (iswalpha(s[i + 1]) || s[i + 1] == L'/')));
            if (tag) { i = e; continue; }
        }
        o += c;
    }
    return o;
}

std::vector<Cue> parseSrt(const std::wstring& text) {
    std::vector<std::wstring> lines;
    std::wstring cur;
    for (size_t i = 0; i <= text.size(); i++) {
        wchar_t c = i < text.size() ? text[i] : L'\n';
        if (c == L'\r' || c == L'\n') {
            if (c == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') i++;
            lines.push_back(cur);
            cur.clear();
        } else if (c != 0xFEFF) cur += c;
    }
    auto blank = [](const std::wstring& l) { return l.find_first_not_of(L" \t") == std::wstring::npos; };
    std::vector<Cue> cues;
    size_t i = 0;
    while (i < lines.size()) {
        if (blank(lines[i])) { i++; continue; }
        double a, b;
        size_t t = i;
        if (!parseTiming(lines[t], a, b)) {
            t = i + 1;   // the usual numeric index line before the timing
            if (t >= lines.size() || !parseTiming(lines[t], a, b)) { i++; continue; }
        }
        Cue c{ a, b, L"" };
        size_t j = t + 1;
        for (; j < lines.size() && !blank(lines[j]); j++) {
            double x, y;
            // missing blank line between cues: a timing line, or an index line followed by one
            if (parseTiming(lines[j], x, y)) break;
            if (j + 1 < lines.size() && lines[j].find_first_not_of(L"0123456789 ") == std::wstring::npos &&
                parseTiming(lines[j + 1], x, y)) break;
            std::wstring l = stripTags(lines[j]);
            size_t e = l.find_last_not_of(L" \t");
            l = e == std::wstring::npos ? L"" : l.substr(0, e + 1);
            if (l.empty()) continue;
            if (!c.text.empty()) c.text += L'\n';
            c.text += l;
        }
        if (b > a && !c.text.empty()) cues.push_back(std::move(c));
        i = j;
    }
    std::stable_sort(cues.begin(), cues.end(), [](const Cue& x, const Cue& y) { return x.start < y.start; });
    return cues;
}

std::wstring subtitleAt(const std::vector<Cue>& cues, double t) {
    std::wstring out;
    // cues are sorted by start; everything after the first start > t can't be showing
    auto endIt = std::upper_bound(cues.begin(), cues.end(), t, [](double v, const Cue& c) { return v < c.start; });
    for (auto it = cues.begin(); it != endIt; ++it)
        if (t < it->end) {
            if (!out.empty()) out += L'\n';
            out += it->text;
        }
    return out;
}

static std::wstring extOf(const std::wstring& path) {
    const wchar_t* e = PathFindExtensionW(path.c_str());
    std::wstring s = e;
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static const wchar_t* kAudio[] = { L".mp3", L".m4a", L".aac", L".flac", L".wav", L".wma", L".ogg", L".oga", L".opus",
                                   L".alac", L".aif", L".aiff", L".ac3", L".ec3", L".amr", L".3ga", L".adts", L".mka" };
static const wchar_t* kVideo[] = { L".mp4", L".m4v", L".mkv", L".webm", L".avi", L".wmv", L".mov", L".mpg", L".mpeg",
                                   L".m2ts", L".mts", L".ts", L".3gp", L".3g2", L".asf", L".ogv", L".vob", L".divx" };

bool isAudioFile(const std::wstring& path) {
    std::wstring e = extOf(path);
    for (auto a : kAudio) if (e == a) return true;
    return false;
}
bool isMediaFile(const std::wstring& path) {
    if (isAudioFile(path)) return true;
    std::wstring e = extOf(path);
    for (auto v : kVideo) if (e == v) return true;
    return false;
}
bool isSubtitleFile(const std::wstring& path) { return extOf(path) == L".srt"; }

void sortLikeExplorer(std::vector<std::wstring>& names) {
    std::stable_sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
    });
}

static bool samePath(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

void ResumeStore::parse(const std::wstring& text) {
    entries.clear();
    size_t p = 0;
    while (p < text.size() && entries.size() < kMax) {
        size_t e = text.find(L'\n', p);
        std::wstring line = text.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
        p = e == std::wstring::npos ? text.size() : e + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t tab = line.find(L'\t');
        if (tab == std::wstring::npos || tab + 1 >= line.size()) continue;
        double pos = _wtof(line.substr(0, tab).c_str());
        std::wstring path = line.substr(tab + 1);
        if (pos > 0 && get(path) == 0) entries.push_back({ path, pos });
    }
}

std::wstring ResumeStore::serialize() const {
    std::wstring s;
    wchar_t buf[32];
    for (auto& e : entries) {
        swprintf_s(buf, L"%.3f\t", e.pos);
        s += buf;
        s += e.path;
        s += L"\r\n";
    }
    return s;
}

double ResumeStore::get(const std::wstring& path) const {
    for (auto& e : entries) if (samePath(e.path, path)) return e.pos;
    return 0;
}

void ResumeStore::set(const std::wstring& path, double pos, double duration) {
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Entry& e) { return samePath(e.path, path); }),
                  entries.end());
    if (!(duration >= 60) || !(pos >= 10) || pos > duration - 15) return;
    entries.insert(entries.begin(), { path, pos });
    if (entries.size() > kMax) entries.resize(kMax);
}

double stepRate(double rate, int dir) {
    static const double steps[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0 };
    const int n = (int)(sizeof steps / sizeof steps[0]);
    int ni = 0;
    for (int i = 1; i < n; i++)
        if (std::fabs(steps[i] - rate) < std::fabs(steps[ni] - rate)) ni = i;
    // a rate between steps moves to the neighbouring step in that direction, not past it
    if (dir > 0 && steps[ni] > rate + 1e-9) return steps[ni];
    if (dir < 0 && steps[ni] < rate - 1e-9) return steps[ni];
    int k = std::clamp(ni + (dir > 0 ? 1 : dir < 0 ? -1 : 0), 0, n - 1);
    return steps[k];
}

FitRect fitInside(double boxW, double boxH, double w, double h, double par) {
    if (boxW <= 0 || boxH <= 0 || w <= 0 || h <= 0) return { 0, 0, boxW > 0 ? boxW : 0, boxH > 0 ? boxH : 0 };
    double dispW = w * (par > 0 ? par : 1.0);
    double k = std::min(boxW / dispW, boxH / h);
    double fw = dispW * k, fh = h * k;
    return { (boxW - fw) / 2, (boxH - fh) / 2, fw, fh };
}
