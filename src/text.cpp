// text.cpp - editing primitives on a DrawingML text body (paragraphs of formatted runs).
#include "model.h"
#include <algorithm>
#include <cwctype>

static bool sameProps(const RunProps &a, const RunProps &b) {
    return a.sz == b.sz && a.b == b.b && a.i == b.i && a.u == b.u && a.strike == b.strike && a.cap == b.cap &&
           a.baseline == b.baseline && a.color == b.color && a.latin == b.latin && a.raw == b.raw;
}

std::wstring TextBody::plain() const {
    std::wstring s;
    for (size_t i = 0; i < paras.size(); i++) {
        if (i) s += L'\n';
        s += paras[i].text();
    }
    return s;
}

TextPos textEnd(const TextBody &t) {
    if (t.paras.empty()) return {};
    return {(int)t.paras.size() - 1, (int)t.paras.back().text().size()};
}

// Merges neighbouring text runs that look the same, drops empty text runs.
void normalizeRuns(Para &p) {
    std::vector<Run> out;
    for (auto &r : p.runs) {
        if (r.kind == Run::Text && r.text.empty()) continue;
        if (!out.empty() && r.kind == Run::Text && out.back().kind == Run::Text && sameProps(out.back().rp, r.rp)) {
            out.back().text += r.text;
            continue;
        }
        out.push_back(r);
    }
    p.runs.swap(out);
}

// Splits the run that straddles `off`; returns the index of the first run starting at or after off.
static size_t splitAt(Para &p, int off) {
    int pos = 0;
    for (size_t i = 0; i < p.runs.size(); i++) {
        int len = (int)p.runs[i].text.size();
        if (off <= pos) return i;
        if (off < pos + len) {
            Run tail = p.runs[i];
            if (tail.kind == Run::Field) { p.runs[i].kind = tail.kind = Run::Text; }   // a split field is plain text now
            tail.text = p.runs[i].text.substr(off - pos);
            p.runs[i].text.resize(off - pos);
            p.runs.insert(p.runs.begin() + i + 1, tail);
            return i + 1;
        }
        pos += len;
    }
    return p.runs.size();
}

const RunProps &propsAt(const TextBody &t, TextPos p) {
    static const RunProps none;
    if (t.paras.empty()) return none;
    const Para &para = t.paras[std::clamp(p.para, 0, (int)t.paras.size() - 1)];
    const Run *before = nullptr, *after = nullptr;
    int pos = 0;
    for (auto &r : para.runs) {
        int len = (int)r.text.size();
        if (pos < p.off && p.off <= pos + len && r.kind != Run::Break) before = &r;
        if (!after && pos >= p.off && r.kind != Run::Break) after = &r;
        pos += len;
    }
    if (before) return before->rp;
    if (after) return after->rp;
    return para.endRp;
}

TextPos insertText(TextBody &t, TextPos p, const std::wstring &s, const RunProps *props) {
    if (t.paras.empty()) t.paras.emplace_back();
    p.para = std::clamp(p.para, 0, (int)t.paras.size() - 1);
    RunProps rp = props ? *props : propsAt(t, p);
    size_t start = 0;
    for (;;) {
        size_t nl = s.find(L'\n', start);
        std::wstring seg = s.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
        Para &para = t.paras[p.para];
        // a line break (U+2028) is its own run so it saves as <a:br/>
        size_t from = 0;
        while (from <= seg.size()) {
            size_t br = seg.find(L'\x2028', from);
            std::wstring piece = seg.substr(from, br == std::wstring::npos ? std::wstring::npos : br - from);
            if (!piece.empty()) {
                size_t at = splitAt(para, p.off);
                Run r;
                r.text = piece;
                r.rp = rp;
                para.runs.insert(para.runs.begin() + at, r);
                p.off += (int)piece.size();
            }
            if (br == std::wstring::npos) break;
            size_t at = splitAt(para, p.off);
            Run r;
            r.kind = Run::Break;
            r.text = L"\x2028";
            r.rp = rp;
            para.runs.insert(para.runs.begin() + at, r);
            p.off++;
            from = br + 1;
        }
        normalizeRuns(para);
        if (nl == std::wstring::npos) break;
        // split the paragraph
        size_t at = splitAt(para, p.off);
        Para next;
        next.pp = para.pp;
        next.endRp = para.endRp;
        next.runs.assign(para.runs.begin() + at, para.runs.end());
        para.runs.erase(para.runs.begin() + at, para.runs.end());
        if (para.runs.empty()) para.endRp = rp;
        t.paras.insert(t.paras.begin() + p.para + 1, next);
        p = {p.para + 1, 0};
        start = nl + 1;
    }
    return p;
}

TextPos eraseText(TextBody &t, TextPos a, TextPos b) {
    if (b < a) std::swap(a, b);
    if (t.paras.empty() || a == b) return a;
    if (a.para == b.para) {
        Para &p = t.paras[a.para];
        RunProps keep = propsAt(t, a);
        size_t e = splitAt(p, b.off), s = splitAt(p, a.off);
        p.runs.erase(p.runs.begin() + s, p.runs.begin() + e);
        if (p.runs.empty()) p.endRp = keep;
        normalizeRuns(p);
        return a;
    }
    Para &first = t.paras[a.para];
    Para &last = t.paras[b.para];
    size_t cut = splitAt(first, a.off);
    first.runs.erase(first.runs.begin() + cut, first.runs.end());
    cut = splitAt(last, b.off);
    last.runs.erase(last.runs.begin(), last.runs.begin() + cut);
    first.runs.insert(first.runs.end(), last.runs.begin(), last.runs.end());
    first.endRp = last.endRp;
    t.paras.erase(t.paras.begin() + a.para + 1, t.paras.begin() + b.para + 1);
    normalizeRuns(first);
    return a;
}

std::wstring textRange(const TextBody &t, TextPos a, TextPos b) {
    if (b < a) std::swap(a, b);
    std::wstring s;
    for (int i = a.para; i <= b.para && i < (int)t.paras.size(); i++) {
        std::wstring pt = t.paras[i].text();
        int from = i == a.para ? a.off : 0, to = i == b.para ? b.off : (int)pt.size();
        s += pt.substr(std::min(from, (int)pt.size()), std::max(0, to - from));
        if (i != b.para) s += L'\n';
    }
    return s;
}

void editRunProps(TextBody &t, TextPos a, TextPos b, const std::function<void(RunProps &)> &fn) {
    if (b < a) std::swap(a, b);
    for (int i = a.para; i <= b.para && i < (int)t.paras.size(); i++) {
        Para &p = t.paras[i];
        int len = (int)p.text().size();
        int from = i == a.para ? a.off : 0, to = i == b.para ? b.off : len;
        size_t e = splitAt(p, to), s = splitAt(p, from);
        for (size_t k = s; k < e; k++) fn(p.runs[k].rp);
        if (to >= len) fn(p.endRp);                  // so an empty last line keeps the new format too
        normalizeRuns(p);
    }
}

void setPlainText(TextBody &t, const std::wstring &s) {
    Para proto = t.paras.empty() ? Para{} : t.paras[0];
    RunProps rp = proto.runs.empty() ? proto.endRp : proto.runs[0].rp;
    proto.runs.clear();
    t.paras.assign(1, proto);
    insertText(t, {0, 0}, s, &rp);
}

int wordBoundary(const std::wstring &s, int off, int dir) {
    int n = (int)s.size();
    auto isWord = [](wchar_t c) { return std::iswalnum(c) || c == L'_' || c > 127 && !std::iswspace(c) && !std::iswpunct(c); };
    if (dir > 0) {
        if (off >= n) return n;
        if (isWord(s[off])) while (off < n && isWord(s[off])) off++;
        else if (!std::iswspace(s[off])) off++;
        while (off < n && std::iswspace(s[off]) && s[off] != L'\x2028') off++;
        return off;
    }
    if (off <= 0) return 0;
    while (off > 0 && std::iswspace(s[off - 1]) && s[off - 1] != L'\x2028') off--;
    if (off > 0 && isWord(s[off - 1])) while (off > 0 && isWord(s[off - 1])) off--;
    else if (off > 0) off--;
    return off;
}

int Slide::nextId() const {
    int m = 1;
    std::function<void(const std::vector<Shape> &)> walk = [&](const std::vector<Shape> &v) {
        for (auto &s : v) { m = std::max(m, s.id); walk(s.kids); }
    };
    walk(shapes);
    return m + 1;
}
