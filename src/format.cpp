// format.cpp - Excel number formats, typed-input parsing and date serials.
#include "model.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

// ======================= dates =======================
// Days since 1970-01-01 (Howard Hinnant's civil calendar algorithms).
static long long daysFromCivil(long long y, unsigned m, unsigned d) {
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}
static void civilFromDays(long long z, int &y, int &m, int &d) {
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long yy = (long long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y = (int)(yy + (m <= 2));
}
static const long long EPOCH = daysFromCivil(1899, 12, 30);

// Excel serial: 1 = 1900-01-01, and 60 is the fictional 1900-02-29 (kept for compatibility).
double dateSerial(int y, int m, int d) {
    long long mm = (long long)y * 12 + (m - 1);
    long long yy = mm >= 0 ? mm / 12 : (mm - 11) / 12;
    int mo = (int)(mm - yy * 12) + 1;
    long long s = daysFromCivil(yy, mo, 1) + (d - 1) - EPOCH;
    if (s <= 60) s -= 1;
    return (double)s;
}
void serialToDate(double serial, int &y, int &m, int &d) {
    long long s = (long long)floor(serial);
    if (s == 60) { y = 1900; m = 2; d = 29; return; }
    if (s < 60) s += 1;
    civilFromDays(EPOCH + s, y, m, d);
}
double nowSerial() {
    time_t t = time(nullptr);
    tm lt;
    localtime_s(&lt, &t);
    return dateSerial(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) + (lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec) / 86400.0;
}

// ======================= numbers =======================
static double roundHalfAway(double x, int d) {
    double p = pow(10.0, d), y = fabs(x) * p;
    if (!std::isfinite(y) || y > 1e17) return x;
    double fl = floor(y), r = (y - fl) >= 0.5 - 1e-14 * std::max(1.0, y) ? fl + 1 : fl;   // float noise below .5 counts as .5
    return (x < 0 ? -r : r) / p;
}

std::string numberToText(double d) {
    if (d == 0) return "0";
    char b[40];
    snprintf(b, sizeof b, "%.15G", d);
    std::string s = b;
    size_t e = s.find('E');
    if (e != std::string::npos) {   // "1.5E+020" style -> "1.5E+20"
        std::string mant = s.substr(0, e), ex = s.substr(e + 2);
        while (ex.size() > 2 && ex[0] == '0') ex.erase(0, 1);
        s = mant + "E" + s[e + 1] + ex;
    }
    return s;
}

static std::string sci(double d, int digits) {
    char b[40];
    snprintf(b, sizeof b, "%.*E", digits, d);
    std::string s = b;
    size_t e = s.find('E');
    std::string mant = s.substr(0, e), ex = s.substr(e + 2);
    if (mant.find('.') != std::string::npos) {
        while (mant.back() == '0') mant.pop_back();
        if (mant.back() == '.') mant.pop_back();
    }
    while (ex.size() > 2 && ex[0] == '0') ex.erase(0, 1);
    return mant + "E" + s[e + 1] + ex;
}

std::string generalNumber(double d, int maxChars) {
    if (d == 0) return "0";
    std::string s = numberToText(d);
    if ((int)s.size() <= maxChars && s.find('E') == std::string::npos) return s;
    double a = fabs(d);
    if (a >= 1e11 || a < 1e-9 || s.find('E') != std::string::npos && a < 1e-4) {
        for (int p = 14; p >= 0; p--) {
            std::string t = sci(d, p);
            if ((int)t.size() <= maxChars) return t;
        }
        return sci(d, 0);
    }
    int intDigits = a < 1 ? 1 : (int)floor(log10(a)) + 1;
    int dec = maxChars - intDigits - 1 - (d < 0);
    if (dec < 0) dec = 0;
    char b[64];
    snprintf(b, sizeof b, "%.*f", dec, roundHalfAway(d, dec));
    std::string t = b;
    if (t.find('.') != std::string::npos) {
        while (t.back() == '0') t.pop_back();
        if (t.back() == '.') t.pop_back();
    }
    if (t == "-0") t = "0";
    if (t == "0" && d != 0) return sci(d, std::max(0, maxChars - 6));
    return t;
}

// ======================= format codes =======================
static std::vector<std::string> sections(const std::string &f) {
    std::vector<std::string> out(1);
    bool q = false;
    for (size_t i = 0; i < f.size(); i++) {
        char ch = f[i];
        if (ch == '"') q = !q;
        if (!q && ch == '\\' && i + 1 < f.size()) { out.back() += ch; out.back() += f[++i]; continue; }
        if (!q && ch == ';') { out.emplace_back(); continue; }
        out.back() += ch;
    }
    return out;
}

bool isDateFormat(const std::string &f) {
    bool q = false, br = false;
    for (size_t i = 0; i < f.size(); i++) {
        char ch = f[i];
        if (ch == '"') q = !q;
        if (q) continue;
        if (ch == '\\') { i++; continue; }
        if (ch == '[') { br = true; if (i + 1 < f.size() && strchr("hHmMsS", f[i + 1])) return true; continue; }
        if (ch == ']') { br = false; continue; }
        if (br) continue;
        if (ch == ';') break;
        if (strchr("yYdDhHsS", ch)) return true;
        if ((ch == 'm' || ch == 'M') && f.compare(0, 7, "General") != 0) return true;
    }
    return false;
}

static uint32_t namedColor(const std::string &n) {
    static const struct { const char *n; uint32_t c; } t[] = {
        {"black", 0x000000}, {"red", 0xFF0000}, {"green", 0x00A000}, {"blue", 0x0000FF},
        {"yellow", 0xFFFF00}, {"magenta", 0xFF00FF}, {"cyan", 0x00FFFF}, {"white", 0xFFFFFF}};
    for (auto &x : t) if (_stricmp(x.n, n.c_str()) == 0) return x.c;
    return 0x1000000;
}

// Strips [Color], [$sym-locale] and conditions; returns the remaining code.
static std::string cleanSection(const std::string &s, uint32_t *color) {
    std::string o;
    bool q = false;
    for (size_t i = 0; i < s.size(); i++) {
        char ch = s[i];
        if (ch == '"') q = !q;
        if (!q && ch == '[') {
            size_t e = s.find(']', i);
            if (e == std::string::npos) break;
            std::string in = s.substr(i + 1, e - i - 1);
            if (!in.empty() && in[0] == '$') {
                std::string sym = in.substr(1, in.find('-') == std::string::npos ? std::string::npos : in.find('-') - 1);
                if (!sym.empty()) o += "\"" + sym + "\"";
            } else if (!in.empty() && strchr("hHmMsS", in[0])) {
                o += s.substr(i, e - i + 1);   // elapsed time, keep
            } else {
                uint32_t c = namedColor(in);
                if (c != 0x1000000 && color) *color = c;
            }
            i = e;
            continue;
        }
        o += ch;
    }
    return o;
}

static const char *MONTHS[] = {"January", "February", "March", "April", "May", "June", "July",
                               "August", "September", "October", "November", "December"};
static const char *DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

static std::string formatDate(double v, const std::string &f) {
    // find fractional-second precision and whether seconds are shown
    int fracDigits = 0;
    for (size_t i = 0; i + 1 < f.size(); i++)
        if ((f[i] == 's' || f[i] == 'S') && f[i + 1] == '.') {
            size_t k = i + 2;
            while (k < f.size() && f[k] == '0') { fracDigits++; k++; }
        }
    double unit = 86400.0 * pow(10.0, fracDigits);
    double total = floor(v * unit + 0.5);                 // rounded to the shown precision
    double days = floor(total / unit);
    double rem = total - days * unit;
    int y, mo, d;
    serialToDate(days, y, mo, d);
    long long secs = (long long)(rem / pow(10.0, fracDigits));
    long long frac = (long long)(rem - secs * pow(10.0, fracDigits));
    int hh = int(secs / 3600), mi = int(secs / 60 % 60), ss = int(secs % 60);
    int wd = (int)(((long long)days + 6) % 7);
    bool ampm = false;
    {
        std::string u;
        for (char ch : f) u += (char)toupper((unsigned char)ch);
        ampm = u.find("AM/PM") != std::string::npos || u.find("A/P") != std::string::npos;
    }
    std::string o;
    bool q = false, lastWasHour = false;
    for (size_t i = 0; i < f.size();) {
        char ch = f[i];
        if (ch == '"') { q = !q; i++; continue; }
        if (q) { o += ch; i++; continue; }
        if (ch == '\\' && i + 1 < f.size()) { o += f[i + 1]; i += 2; continue; }
        if (ch == '_' && i + 1 < f.size()) { o += ' '; i += 2; continue; }
        if (ch == '*' && i + 1 < f.size()) { i += 2; continue; }
        char lc = (char)tolower((unsigned char)ch);
        size_t n = 1;
        while (i + n < f.size() && tolower((unsigned char)f[i + n]) == lc) n++;
        char b[32];
        if (ch == '[') {
            size_t e = f.find(']', i);
            std::string in = f.substr(i + 1, e - i - 1);
            char k = (char)tolower((unsigned char)in[0]);
            double tot = days * 86400 + secs;
            long long val = k == 'h' ? (long long)(tot / 3600) : k == 'm' ? (long long)(tot / 60) : (long long)tot;
            snprintf(b, sizeof b, "%0*lld", (int)in.size(), val);
            o += b;
            lastWasHour = k == 'h';
            i = e + 1;
            continue;
        }
        if (lc == 'y') {
            snprintf(b, sizeof b, n <= 2 ? "%02d" : "%04d", n <= 2 ? y % 100 : y);
            o += b;
        } else if (lc == 'm') {
            // minutes when right after hours or right before seconds
            size_t k = i + n;
            while (k < f.size() && (f[k] == ':' || f[k] == ' ')) k++;
            bool minute = lastWasHour || (k < f.size() && tolower((unsigned char)f[k]) == 's');
            if (minute && n <= 2) { snprintf(b, sizeof b, n == 2 ? "%02d" : "%d", mi); o += b; }
            else if (n == 1) o += std::to_string(mo);
            else if (n == 2) { snprintf(b, sizeof b, "%02d", mo); o += b; }
            else if (n == 3) o += std::string(MONTHS[mo - 1]).substr(0, 3);
            else if (n == 5) o += MONTHS[mo - 1][0];
            else o += MONTHS[mo - 1];
        } else if (lc == 'd') {
            if (n == 1) o += std::to_string(d);
            else if (n == 2) { snprintf(b, sizeof b, "%02d", d); o += b; }
            else if (n == 3) o += std::string(DAYS[wd]).substr(0, 3);
            else o += DAYS[wd];
        } else if (lc == 'h') {
            int h = ampm ? (hh % 12 == 0 ? 12 : hh % 12) : hh;
            snprintf(b, sizeof b, n >= 2 ? "%02d" : "%d", h);
            o += b;
            i += n;
            lastWasHour = true;
            continue;
        } else if (lc == 's') {
            snprintf(b, sizeof b, n >= 2 ? "%02d" : "%d", ss);
            o += b;
            if (fracDigits && i + n < f.size() && f[i + n] == '.') {
                snprintf(b, sizeof b, ".%0*lld", fracDigits, frac);
                o += b;
                n += 1 + fracDigits;
            }
        } else if (lc == 'a' && (f.compare(i, 5, "AM/PM") == 0 || f.compare(i, 5, "am/pm") == 0)) {
            o += hh < 12 ? "AM" : "PM";
            n = 5;
        } else if (lc == 'a' && (f.compare(i, 3, "A/P") == 0 || f.compare(i, 3, "a/p") == 0)) {
            o += hh < 12 ? "A" : "P";
            n = 3;
        } else if (ch == 'e' && lc == 'e') {
            o += std::to_string(y);
        } else {
            o += std::string(n, ch);
        }
        if (lc != ' ' && lc != ':' && lc != '/' && lc != '-' && lc != '.') lastWasHour = false;
        i += n;
    }
    return o;
}

static std::string groupThousands(const std::string &digits) {
    std::string o;
    int n = (int)digits.size();
    for (int i = 0; i < n; i++) {
        if (i && (n - i) % 3 == 0) o += ',';
        o += digits[i];
    }
    return o;
}

static std::string formatNumber(double v, const std::string &f, bool showMinus) {
    // pass 1: analyse placeholders
    int pct = 0, intZeros = 0, intPh = 0, decZeros = 0, decPh = 0, scale = 0, expDigits = 0;
    bool thousands = false, dot = false, expo = false, expPlus = false, text = false;
    std::string decPattern;
    bool q = false, seenPh = false;
    for (size_t i = 0; i < f.size(); i++) {
        char ch = f[i];
        if (ch == '"') { q = !q; continue; }
        if (q) continue;
        if (ch == '\\' || ch == '_' || ch == '*') { i++; continue; }
        if (ch == '%') pct++;
        else if (ch == '@') text = true;
        else if (expo) { if (ch == '0' || ch == '#') expDigits++; }
        else if ((ch == 'E' || ch == 'e') && seenPh && i + 1 < f.size() && (f[i + 1] == '+' || f[i + 1] == '-')) {
            expo = true; expPlus = f[i + 1] == '+'; i++;
        } else if (ch == '.') dot = true;
        else if (ch == '0' || ch == '#' || ch == '?') {
            seenPh = true;
            if (dot) { decPh++; decPattern += ch; if (ch == '0') decZeros = decPh; }
            else { intPh++; if (ch == '0') intZeros++; scale = 0; }
        } else if (ch == ',' && seenPh && !dot) {
            // comma followed by another placeholder = grouping; trailing commas = scale by 1000
            size_t k = i + 1;
            while (k < f.size() && f[k] == ',') k++;
            if (k < f.size() && (f[k] == '0' || f[k] == '#' || f[k] == '?')) thousands = true;
            else { scale += (int)(k - i); i = k - 1; }
        }
    }
    (void)text;
    double x = fabs(v) * pow(100.0, pct) / pow(1000.0, scale);
    std::string num;
    if (!seenPh) num = "";
    else if (expo) {
        int e = x == 0 ? 0 : (int)floor(log10(x));
        int step = std::max(intPh, 1);
        if (step > 1) e = (int)floor((double)e / step) * step;   // engineering style ##0.0E+0
        else e -= intPh - 1;
        double mant = x == 0 ? 0 : x / pow(10.0, e);
        mant = roundHalfAway(mant, decPh);
        if (mant >= pow(10.0, std::max(intPh, 1))) { mant /= 10; e++; }
        char b[64];
        snprintf(b, sizeof b, "%.*f", decPh, mant);
        num = b;
        if (decPh > decZeros) {   // optional decimals
            size_t keep = num.size() - (decPh - decZeros);
            while (num.size() > keep && num.back() == '0') num.pop_back();
            if (num.back() == '.') num.pop_back();
        }
        snprintf(b, sizeof b, "%0*d", std::max(expDigits, 1), std::abs(e));
        num += std::string("E") + (e < 0 ? "-" : expPlus ? "+" : "") + b;
    } else {
        x = roundHalfAway(x, decPh);
        char b[400];
        snprintf(b, sizeof b, "%.*f", decPh, x);
        std::string s = b, ip = s, dp;
        size_t p = s.find('.');
        if (p != std::string::npos) { ip = s.substr(0, p); dp = s.substr(p + 1); }
        if (ip == "0" && intZeros == 0) ip = "";
        while ((int)ip.size() < intZeros) ip = "0" + ip;
        if (thousands) ip = groupThousands(ip);
        // trailing optional decimals: '#' drops zeros, '?' turns them into spaces
        for (int k = (int)dp.size() - 1; k >= decZeros; k--) {
            if (dp[k] != '0') break;
            if (decPattern[k] == '?') dp[k] = ' ';
            else dp.pop_back();
        }
        num = ip;
        if (dot) num += "." + dp;
    }
    bool negative = v < 0 && showMinus && x != 0;
    // pass 2: emit literals around the number
    std::string o;
    bool emitted = false;
    q = false;
    for (size_t i = 0; i < f.size(); i++) {
        char ch = f[i];
        if (ch == '"') { q = !q; continue; }
        if (q) { o += ch; continue; }
        if (ch == '\\' && i + 1 < f.size()) { o += f[++i]; continue; }
        if (ch == '_' && i + 1 < f.size()) { o += ' '; i++; continue; }
        if (ch == '*' && i + 1 < f.size()) { i++; continue; }
        bool numeric = ch == '0' || ch == '#' || ch == '?' || ch == '.' || (ch == ',' && seenPh);
        if (expo && (ch == 'E' || ch == 'e') && i + 1 < f.size() && (f[i + 1] == '+' || f[i + 1] == '-')) {
            i++;
            while (i + 1 < f.size() && (f[i + 1] == '0' || f[i + 1] == '#')) i++;
            continue;
        }
        if (numeric) {
            if (!emitted) { if (negative) o += '-'; o += num; emitted = true; }
            continue;
        }
        o += ch;
    }
    if (!emitted && negative) o = "-" + o;
    return o;
}

std::string formatValue(const Value &v, const std::string &fmt, uint32_t *color) {
    switch (v.t) {
    case VT::Empty: return "";
    case VT::Bool: return v.n ? "TRUE" : "FALSE";
    case VT::Err: return v.s;
    case VT::Str: {
        auto sec = sections(fmt);
        if (sec.size() < 4 && !(sec.size() == 1 && sec[0].find('@') != std::string::npos)) return v.s;
        std::string f = cleanSection(sec.size() >= 4 ? sec[3] : sec[0], color), o;
        bool q = false;
        for (size_t i = 0; i < f.size(); i++) {
            if (f[i] == '"') { q = !q; continue; }
            if (!q && f[i] == '@') o += v.s;
            else if (!q && f[i] == '\\' && i + 1 < f.size()) o += f[++i];
            else o += f[i];
        }
        return o;
    }
    case VT::Num: break;
    }
    if (fmt.empty() || _stricmp(fmt.c_str(), "General") == 0) return generalNumber(v.n);
    auto sec = sections(fmt);
    std::string s;
    bool showMinus = true;
    if (sec.size() >= 3 && v.n == 0) s = sec[2], showMinus = false;
    else if (sec.size() >= 2 && v.n < 0) s = sec[1], showMinus = false;
    else s = sec[0];
    s = cleanSection(s, color);
    if (_stricmp(s.c_str(), "General") == 0) return (v.n < 0 && !showMinus ? "" : "") + generalNumber(showMinus ? v.n : fabs(v.n));
    if (isDateFormat(s)) {
        if (v.n < 0) return std::string(11, '#');
        return formatDate(v.n, s);
    }
    return formatNumber(v.n, s, showMinus);
}

// ======================= typed input =======================
static std::string trim(const std::string &s) {
    size_t b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

// Plain or grouped number ("1,234.5"), returns digits after the point in *dec.
static bool parseNumber(const std::string &s, double &out, int *dec, bool *grouped) {
    if (s.empty()) return false;
    std::string clean;
    size_t i = 0;
    if (s[i] == '+' || s[i] == '-') clean += s[i++];
    int digitsSinceComma = -1, decimals = -1;
    bool any = false, g = false;
    for (; i < s.size(); i++) {
        char ch = s[i];
        if (ch >= '0' && ch <= '9') { clean += ch; any = true; if (digitsSinceComma >= 0) digitsSinceComma++; if (decimals >= 0) decimals++; continue; }
        if (ch == ',' && decimals < 0 && any) {
            if (digitsSinceComma >= 0 && digitsSinceComma != 3) return false;
            digitsSinceComma = 0; g = true;
            continue;
        }
        if (ch == '.' && decimals < 0) {
            if (digitsSinceComma >= 0 && digitsSinceComma != 3) return false;
            digitsSinceComma = -1;
            decimals = 0; clean += ch; continue;
        }
        if ((ch == 'e' || ch == 'E') && any && !g) {
            clean += s.substr(i);
            char *end;
            out = strtod(clean.c_str(), &end);
            if (*end || !std::isfinite(out)) return false;
            if (dec) *dec = -2;   // marks scientific
            return true;
        }
        return false;
    }
    if (!any || (digitsSinceComma >= 0 && digitsSinceComma != 3)) return false;
    out = strtod(clean.c_str(), nullptr);
    if (dec) *dec = decimals < 0 ? 0 : decimals;
    if (grouped) *grouped = g;
    return std::isfinite(out);
}

static bool parseTime(const std::string &s, double &t, std::string &fmt) {
    int h, m, sec = -1;
    char ap[3] = {0};
    int n = 0;
    double fs = 0;
    if (sscanf(s.c_str(), "%d:%d:%lf%n", &h, &m, &fs, &n) == 3 && n > 0) sec = 1;
    else if (sscanf(s.c_str(), "%d:%d%n", &h, &m, &n) == 2) sec = 0;
    else return false;
    std::string rest = trim(s.substr(n));
    bool pm = false, am = false;
    if (!rest.empty()) {
        if (_stricmp(rest.c_str(), "PM") == 0 || _stricmp(rest.c_str(), "P") == 0) pm = true;
        else if (_stricmp(rest.c_str(), "AM") == 0 || _stricmp(rest.c_str(), "A") == 0) am = true;
        else return false;
        if (h < 1 || h > 12) return false;
        if (h == 12) h = 0;
        if (pm) h += 12;
    }
    (void)ap;
    if (h < 0 || m < 0 || m > 59 || (sec && (fs < 0 || fs >= 60))) return false;
    t = (h * 3600 + m * 60 + (sec ? fs : 0)) / 86400.0;
    fmt = std::string(sec ? "h:mm:ss" : "h:mm") + (am || pm ? " AM/PM" : "");
    return true;
}

static bool parseDate(const std::string &s, double &d, std::string &fmt) {
    int a, b, c, n = 0;
    char s1, s2;
    if (sscanf(s.c_str(), "%d%c%d%c%d%n", &a, &s1, &b, &s2, &c, &n) != 5 || s1 != s2) return false;
    if (s1 != '-' && s1 != '/' && s1 != '.') return false;
    int y, m, dd;
    if (a > 31) { y = a; m = b; dd = c; fmt = s1 == '-' ? "yyyy-mm-dd" : std::string("yyyy") + s1 + "mm" + s1 + "dd"; }
    else if (s1 == '.' || (s1 == '-' && c > 31)) { dd = a; m = b; y = c; fmt = std::string("dd") + s1 + "mm" + s1 + "yyyy"; }
    else { m = a; dd = b; y = c; fmt = "m/d/yyyy"; }   // US order for slashes
    if (y < 100) y += y < 30 ? 2000 : 1900;
    if (m < 1 || m > 12 || dd < 1 || dd > 31 || y < 1900 || y > 9999) return false;
    d = dateSerial(y, m, dd);
    int yy, mm, d2;
    serialToDate(d, yy, mm, d2);
    if (d2 != dd) return false;   // 31 Feb etc.
    std::string rest = trim(s.substr(n));
    if (!rest.empty()) {
        double t; std::string tf;
        if (!parseTime(rest, t, tf)) return false;
        d += t;
        fmt += " " + tf;
    }
    return true;
}

bool parseInput(const std::string &in, Value &v, std::string &fmt) {
    std::string s = trim(in);
    fmt.clear();
    if (s.empty()) return false;
    if (_stricmp(s.c_str(), "TRUE") == 0) { v = Value::boolean(true); return true; }
    if (_stricmp(s.c_str(), "FALSE") == 0) { v = Value::boolean(false); return true; }
    for (int i = 0; g_valueErrors[i]; i++)
        if (_stricmp(s.c_str(), g_valueErrors[i]) == 0) { v = Value::err(g_valueErrors[i]); return true; }
    bool neg = false;
    if (s.size() > 2 && s.front() == '(' && s.back() == ')') { neg = true; s = s.substr(1, s.size() - 2); }
    std::string cur;
    if (!s.empty() && (s[0] == '$' || (s.size() > 1 && (s[0] == '-' || s[0] == '+') && s[1] == '$'))) {
        size_t p = s.find('$');
        s.erase(p, 1);
        cur = "$";
    }
    if (s.size() > 3 && s.compare(s.size() - 3, 3, " kr") == 0) { s.resize(s.size() - 3); cur = "kr"; }
    else if (s.size() > 2 && s.compare(s.size() - 2, 2, "kr") == 0) { s.resize(s.size() - 2); cur = "kr"; }
    bool pct = !s.empty() && s.back() == '%';
    if (pct) s.pop_back();
    double d; int dec = 0; bool grouped = false;
    if (parseNumber(trim(s), d, &dec, &grouped)) {
        if (neg) d = -d;
        if (pct) d /= 100;
        v = Value::num(d);
        std::string decs = dec > 0 ? "." + std::string(std::min(dec, 2), '0') : "";
        if (pct) fmt = "0" + decs + "%";
        else if (cur == "$") fmt = "$#,##0" + std::string(dec > 0 ? ".00" : "");
        else if (cur == "kr") fmt = "#,##0" + std::string(dec > 0 ? ".00" : "") + " \"kr\"";
        else if (dec == -2) fmt = "0.00E+00";
        else if (grouped) fmt = "#,##0" + decs;
        return true;
    }
    if (neg || pct || !cur.empty()) return false;
    if (parseDate(s, d, fmt) || parseTime(s, d, fmt)) { v = Value::num(d); return true; }
    return false;
}
