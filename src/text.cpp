#include "text.h"
#include <windows.h>

static bool hasPrefix(const std::string& b, const char* p, size_t n) {
    return b.size() >= n && memcmp(b.data(), p, n) == 0;
}

static bool validUtf8(const std::string& b) {
    if (b.empty()) return true;
    // MultiByteToWideChar takes an int length; check huge files in chunks split on character starts
    size_t i = 0;
    while (i < b.size()) {
        size_t n = b.size() - i;
        if (n > (1u << 30)) {
            n = 1u << 30;
            while (n > 0 && (static_cast<unsigned char>(b[i + n]) & 0xC0) == 0x80) n--;
        }
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b.data() + i, static_cast<int>(n), nullptr, 0))
            return false;
        i += n;
    }
    return true;
}

// UTF-16 without a BOM: plain text in it has a NUL in almost every other byte.
static Enc guessUtf16(const std::string& b) {
    size_t n = b.size() & ~static_cast<size_t>(1);
    if (n < 4) return Enc::Ansi;
    if (n > 65536) n = 65536;
    size_t evenZero = 0, oddZero = 0;
    for (size_t i = 0; i < n; i += 2) {
        evenZero += b[i] == 0;
        oddZero += b[i + 1] == 0;
    }
    size_t pairs = n / 2;
    if (oddZero * 10 > pairs * 4 && evenZero * 20 < pairs) return Enc::Utf16Le;
    if (evenZero * 10 > pairs * 4 && oddZero * 20 < pairs) return Enc::Utf16Be;
    return Enc::Ansi;
}

Enc detectEncoding(const std::string& b) {
    if (hasPrefix(b, "\xEF\xBB\xBF", 3)) return Enc::Utf8Bom;
    if (hasPrefix(b, "\xFF\xFE", 2)) return Enc::Utf16Le;
    if (hasPrefix(b, "\xFE\xFF", 2)) return Enc::Utf16Be;
    Enc u16 = guessUtf16(b);
    if (u16 != Enc::Ansi) return u16;
    return validUtf8(b) ? Enc::Utf8 : Enc::Ansi;
}

static std::wstring widen(const char* p, size_t n, UINT cp) {
    std::wstring out;
    size_t i = 0;
    while (i < n) {
        size_t chunk = n - i;
        if (chunk > (1u << 30)) {
            chunk = 1u << 30;
            if (cp == CP_UTF8)
                while (chunk > 0 && (static_cast<unsigned char>(p[i + chunk]) & 0xC0) == 0x80) chunk--;
            else if (IsDBCSLeadByteEx(cp, static_cast<BYTE>(p[i + chunk - 1])))
                chunk--;
        }
        int len = MultiByteToWideChar(cp, 0, p + i, static_cast<int>(chunk), nullptr, 0);
        size_t at = out.size();
        out.resize(at + len);
        MultiByteToWideChar(cp, 0, p + i, static_cast<int>(chunk), out.data() + at, len);
        i += chunk;
    }
    return out;
}

std::wstring decodeAs(const std::string& b, Enc enc) {
    switch (enc) {
    case Enc::Utf8:
    case Enc::Utf8Bom: {
        size_t skip = hasPrefix(b, "\xEF\xBB\xBF", 3) ? 3 : 0;
        return widen(b.data() + skip, b.size() - skip, CP_UTF8);
    }
    case Enc::Utf16Le:
    case Enc::Utf16Be: {
        bool be = enc == Enc::Utf16Be;
        size_t skip = hasPrefix(b, be ? "\xFE\xFF" : "\xFF\xFE", 2) ? 2 : 0;
        size_t n = (b.size() - skip) / 2;
        std::wstring out(n, L'\0');
        const unsigned char* p = reinterpret_cast<const unsigned char*>(b.data()) + skip;
        for (size_t i = 0; i < n; i++)
            out[i] = be ? static_cast<wchar_t>(p[2 * i] << 8 | p[2 * i + 1])
                        : static_cast<wchar_t>(p[2 * i + 1] << 8 | p[2 * i]);
        // ponytail: an odd trailing byte is dropped, as Notepad does
        return out;
    }
    default:
        return widen(b.data(), b.size(), CP_ACP);
    }
}

Eol detectEol(const std::wstring& s) {
    size_t crlf = 0, lf = 0, cr = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == L'\r') {
            if (i + 1 < s.size() && s[i + 1] == L'\n') { crlf++; i++; }
            else cr++;
        } else if (s[i] == L'\n') lf++;
    }
    if (lf > crlf && lf >= cr) return Eol::Lf;
    if (cr > crlf && cr > lf) return Eol::Cr;
    return Eol::Crlf;
}

std::wstring toEditorForm(const std::wstring& s, bool* hadNul) {
    std::wstring out;
    out.reserve(s.size());
    bool nul = false;
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = s[i];
        if (c == L'\r') {
            if (i + 1 < s.size() && s[i + 1] == L'\n') i++;
            out += L'\r';
        } else if (c == L'\n') out += L'\r';
        else if (c == 0) { out += L' '; nul = true; }
        else out += c;
    }
    if (hadNul) *hadNul = nul;
    return out;
}

Decoded decodeFile(const std::string& bytes) {
    Decoded d;
    d.enc = detectEncoding(bytes);
    std::wstring raw = decodeAs(bytes, d.enc);
    d.eol = detectEol(raw);
    d.text = toEditorForm(raw, &d.hadNul);
    return d;
}

static std::string narrow(const std::wstring& s, UINT cp, bool* lossy) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        size_t chunk = s.size() - i;
        if (chunk > (1u << 28)) {
            chunk = 1u << 28;
            if (IS_HIGH_SURROGATE(s[i + chunk - 1])) chunk--;
        }
        BOOL usedDefault = FALSE;
        BOOL* ud = cp == CP_UTF8 ? nullptr : &usedDefault;
        DWORD flags = cp == CP_UTF8 ? 0 : WC_NO_BEST_FIT_CHARS;
        int len = WideCharToMultiByte(cp, flags, s.data() + i, static_cast<int>(chunk), nullptr, 0, nullptr, ud);
        size_t at = out.size();
        out.resize(at + len);
        WideCharToMultiByte(cp, flags, s.data() + i, static_cast<int>(chunk), out.data() + at, len, nullptr, ud);
        if (usedDefault && lossy) *lossy = true;
        i += chunk;
    }
    return out;
}

std::string encodeFile(const std::wstring& text, Enc enc, Eol eol, bool* lossy) {
    if (lossy) *lossy = false;
    std::wstring s;
    s.reserve(text.size() + text.size() / 16);
    for (wchar_t c : text) {
        if (c == L'\r') {
            if (eol == Eol::Crlf) s += L"\r\n";
            else s += eol == Eol::Lf ? L'\n' : L'\r';
        } else s += c;
    }
    switch (enc) {
    case Enc::Utf8: return narrow(s, CP_UTF8, nullptr);
    case Enc::Utf8Bom: return "\xEF\xBB\xBF" + narrow(s, CP_UTF8, nullptr);
    case Enc::Utf16Le:
    case Enc::Utf16Be: {
        bool be = enc == Enc::Utf16Be;
        std::string out(2 + 2 * s.size(), '\0');
        out[0] = be ? '\xFE' : '\xFF';
        out[1] = be ? '\xFF' : '\xFE';
        for (size_t i = 0; i < s.size(); i++) {
            char hi = static_cast<char>(s[i] >> 8), lo = static_cast<char>(s[i] & 0xFF);
            out[2 + 2 * i] = be ? hi : lo;
            out[3 + 2 * i] = be ? lo : hi;
        }
        return out;
    }
    default: return narrow(s, CP_ACP, lossy);
    }
}

const wchar_t* encName(Enc e) {
    switch (e) {
    case Enc::Utf8: return L"UTF-8";
    case Enc::Utf8Bom: return L"UTF-8 with BOM";
    case Enc::Utf16Le: return L"UTF-16 LE";
    case Enc::Utf16Be: return L"UTF-16 BE";
    default: return L"ANSI";
    }
}

const wchar_t* eolName(Eol e) {
    switch (e) {
    case Eol::Lf: return L"Unix (LF)";
    case Eol::Cr: return L"Macintosh (CR)";
    default: return L"Windows (CRLF)";
    }
}
