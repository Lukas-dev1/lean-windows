// editor.cpp - moving documents in and out of the RichEdit control.
//
// Content travels as RTF. Paragraph styles other than Normal and Heading 1-9 do not survive
// RichEdit's RTF writer, so each paragraph also carries its style in the control's own
// paragraph format (TOM style ids): Normal -1, Heading N -(N+1), any other style -(20 + index).
// Setting a heading id makes RichEdit apply its own heading look, so ids are set before formatting.
#include "editor.h"
#include <richedit.h>
#include <richole.h>
#include <tom.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>

HWND editorCreate(HWND parent, int id, DWORD style) {
    static bool loaded = LoadLibraryW(L"msftedit.dll") != nullptr;
    if (!loaded) return nullptr;
    HWND re = CreateWindowExW(0, MSFTEDIT_CLASS, L"", style | ES_MULTILINE | ES_NOHIDESEL | ES_SAVESEL, 0, 0, 100, 100, parent,
                              (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    if (!re) return nullptr;
    SendMessageW(re, EM_SETTEXTMODE, TM_RICHTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE, 0);
    SendMessageW(re, EM_EXLIMITTEXT, 0, 0x7FFFFFFE);
    SendMessageW(re, EM_SETUNDOLIMIT, 1000, 0);
    // keep the fonts the document asks for; GDI font linking still draws missing glyphs
    LRESULT lang = SendMessageW(re, EM_GETLANGOPTIONS, 0, 0);
    SendMessageW(re, EM_SETLANGOPTIONS, 0, lang & ~(IMF_AUTOFONT | IMF_DUALFONT | IMF_AUTOKEYBOARD));
    return re;
}

static DWORD CALLBACK outCb(DWORD_PTR c, LPBYTE b, LONG n, LONG *w) {
    ((std::string *)c)->append((const char *)b, n);
    *w = n;
    return 0;
}
struct InBuf { const std::string *s; size_t p; };
static DWORD CALLBACK inCb(DWORD_PTR c, LPBYTE b, LONG n, LONG *r) {
    InBuf *in = (InBuf *)c;
    size_t k = std::min((size_t)n, in->s->size() - in->p);
    memcpy(b, in->s->data() + in->p, k);
    in->p += k;
    *r = (LONG)k;
    return 0;
}

std::string editorStreamOut(HWND re, UINT format) {
    std::string out;
    EDITSTREAM es{(DWORD_PTR)&out, 0, outCb};
    SendMessageW(re, EM_STREAMOUT, format, (LPARAM)&es);
    return out;
}
void editorStreamIn(HWND re, const std::string &data, UINT format) {
    InBuf in{&data, 0};
    EDITSTREAM es{(DWORD_PTR)&in, 0, inCb};
    SendMessageW(re, EM_STREAMIN, format, (LPARAM)&es);
}

static ITextDocument *tom(HWND re) {
    IRichEditOle *ole = nullptr;
    if (!SendMessageW(re, EM_GETOLEINTERFACE, 0, (LPARAM)&ole) || !ole) return nullptr;
    ITextDocument *doc = nullptr;
    ole->QueryInterface(__uuidof(ITextDocument), (void **)&doc);
    ole->Release();
    return doc;
}
static long toTom(const Doc &d, int idx) {
    if (idx <= 0 || idx >= (int)d.styles.size()) return -1;   // RichEdit's Normal (tomStyleDefault is 0, which changes nothing)
    if (int h = headingLevel(d.styles[idx])) return -h - 1;
    return -(20 + idx);
}
static int fromTom(const Doc &d, long s) {
    if (s <= -2 && s >= -10) {
        for (int i = 0; i < (int)d.styles.size(); i++)
            if (headingLevel(d.styles[i]) == -s - 1) return i;
        return 0;
    }
    if (s <= -20 && -s - 20 < (long)d.styles.size()) return (int)(-s - 20);
    return 0;
}

std::wstring editorText(HWND re) {
    GETTEXTLENGTHEX gl{GTL_NUMCHARS | GTL_PRECISE, 1200};
    LONG n = (LONG)SendMessageW(re, EM_GETTEXTLENGTHEX, (WPARAM)&gl, 0);
    std::wstring t(n + 1, 0);
    GETTEXTEX gt{(DWORD)((n + 1) * sizeof(wchar_t)), GT_RAWTEXT, 1200, nullptr, nullptr};
    LONG got = (LONG)SendMessageW(re, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)&t[0]);
    t.resize(got > 0 ? got : 0);
    return t;
}

// Table rows sit between U+FFF9 (row start) and U+FFFB (row end); everything else is body text.
std::vector<long> editorParagraphs(HWND re) {
    std::wstring t = editorText(re);
    std::vector<long> out;
    int depth = 0;
    bool atStart = true;
    for (long i = 0; i < (long)t.size(); i++) {
        wchar_t c = t[i];
        if (atStart && depth == 0 && c != 0xFFF9) out.push_back(i);
        atStart = false;
        if (c == 0xFFF9) depth++;
        else if (c == 0xFFFB) depth = depth > 0 ? depth - 1 : 0;
        else if (c == L'\r') atStart = true;
    }
    if (atStart && depth == 0) out.push_back((long)t.size());   // the empty last paragraph has no characters
    return out;
}

int editorStyleAt(HWND re, const Doc &d, long cp) {
    ITextDocument *doc = tom(re);
    if (!doc) return 0;
    ITextRange *r = nullptr;
    long s = tomStyleDefault;
    if (SUCCEEDED(doc->Range(cp, cp, &r)) && r) {
        ITextPara *p = nullptr;
        if (SUCCEEDED(r->GetPara(&p)) && p) { p->GetStyle(&s); p->Release(); }
        r->Release();
    }
    doc->Release();
    return fromTom(d, s);
}

void editorSetStyleAt(HWND re, const Doc &d, long cp, int style) {
    ITextDocument *doc = tom(re);
    if (!doc) return;
    ITextRange *r = nullptr;
    if (SUCCEEDED(doc->Range(cp, cp, &r)) && r) {
        ITextPara *p = nullptr;
        if (SUCCEEDED(r->GetPara(&p)) && p) { p->SetStyle(toTom(d, style)); p->Release(); }
        r->Release();
    }
    doc->Release();
}

// RichEdit re-encodes every picture it holds (JPEGs lose quality each time), paints transparent
// pixels black and forgets alt text. So each picture goes in followed by a short hidden tag;
// reading the document back, the tag puts back the original bytes, format and alt text.
static const wchar_t TAG[] = L"\x2060skpic:";   // starts with an invisible WORD JOINER
static std::map<std::wstring, Image> &originals() {
    static std::map<std::wstring, Image> m;
    return m;
}
static std::wstring registerPicture(Image &im) {
    uint64_t h = 1469598103934665603ull;   // FNV-1a over bytes and alt text
    for (unsigned char c : im.data) h = (h ^ c) * 1099511628211ull;
    for (unsigned char c : im.alt) h = (h ^ c) * 1099511628211ull;
    wchar_t b[24];
    swprintf(b, 24, L"%016llx", (unsigned long long)h);
    std::wstring tag = std::wstring(TAG) + b;
    originals()[tag] = im;
    std::string flat;
    if (im.ext == "png" && flattenAlpha(im.data, flat)) im.data = std::move(flat);
    return tag;
}
void editorPrepareImages(Doc &d) {
    std::map<int, std::wstring> tags;   // a picture shared by several runs gets one tag
    auto para = [&](Para &p) {
        for (size_t i = 0; i < p.runs.size(); i++) {
            if (p.runs[i].image < 0 || p.runs[i].image >= (int)d.images.size()) continue;
            Run tag;
            tag.f = p.runs[i].f;
            tag.f.hidden = true;
            tag.link = p.runs[i].link;
            int idx = p.runs[i].image;
            if (!tags.count(idx)) tags[idx] = registerPicture(d.images[idx]);
            tag.text = tags[idx];
            p.runs.insert(p.runs.begin() + i + 1, tag);
            i++;
        }
    };
    for (auto &b : d.blocks) {
        if (!b.isTable) para(b.para);
        for (auto &r : b.rows)
            for (auto &c : r.cells)
                for (auto &p : c.paras) para(p);
    }
}
std::string editorPictureRtf(const Image &picture) {
    Doc d;
    d.styles = builtinStyles();
    d.images.push_back(picture);
    Block b;
    Run r;
    r.image = 0;
    r.f = d.styles[0].c;
    b.para.runs.push_back(r);
    d.blocks.push_back(b);
    editorPrepareImages(d);
    std::string rtf = docToRtf(d);
    // just the picture and its tag, not the paragraph around them
    size_t a = rtf.find("{\\pict"), e = rtf.rfind("\\par");
    return "{\\rtf1\\ansi " + rtf.substr(a, e - a) + "}";
}
static void restoreImages(Doc &d) {
    auto para = [&](Para &p) {
        int lastImage = -1;
        for (size_t i = 0; i < p.runs.size(); i++) {
            Run &r = p.runs[i];
            if (r.image >= 0) { lastImage = r.image; continue; }
            size_t k;
            while ((k = r.text.find(TAG)) != std::wstring::npos) {
                std::wstring tag = r.text.substr(k, wcslen(TAG) + 16);
                r.text.erase(k, tag.size());
                auto it = originals().find(tag);
                if (it != originals().end() && lastImage >= 0 && lastImage < (int)d.images.size()) {
                    Image &im = d.images[lastImage];
                    im.data = it->second.data;
                    im.ext = it->second.ext;
                    im.alt = it->second.alt;
                    lastImage = -1;
                }
            }
        }
        p.runs.erase(std::remove_if(p.runs.begin(), p.runs.end(), [](const Run &r) { return r.image < 0 && r.text.empty(); }), p.runs.end());
    };
    for (auto &b : d.blocks) {
        if (!b.isTable) para(b.para);
        for (auto &r : b.rows)
            for (auto &c : r.cells)
                for (auto &p : c.paras) para(p);
    }
    for (auto &im : d.images)
        if (im.alt == "Image") im.alt.clear();   // RichEdit's placeholder description
}

void editorSetDoc(HWND re, const Doc &doc) {
    Doc d = doc;
    editorPrepareImages(d);
    SendMessageW(re, WM_SETREDRAW, FALSE, 0);
    editorStreamIn(re, docToRtf(d), SF_RTF);
    std::vector<long> starts = editorParagraphs(re);
    size_t k = 0;
    for (auto &b : d.blocks) {
        if (b.isTable) continue;
        if (k >= starts.size()) break;
        long s = toTom(d, b.para.p.style);
        if (s <= -20) editorSetStyleAt(re, d, starts[k], b.para.p.style);
        k++;
    }
    SendMessageW(re, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(re, EM_SETMODIFY, FALSE, 0);
    SendMessageW(re, EM_SETSEL, 0, 0);
    SendMessageW(re, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(re, nullptr, TRUE);
}

// RichEdit keeps "multiple" line spacing in 1/20 lines (278 becomes 276); put back the
// style's exact value when the difference is only that rounding.
static void snapLine(const Doc &d, Para &p) {
    const StyleDef &s = d.styles[std::clamp(p.p.style, 0, (int)d.styles.size() - 1)];
    if (p.p.lineRule == 0 && s.p.lineRule == 0 && p.p.line != s.p.line && std::abs(p.p.line - s.p.line) < 12) p.p.line = s.p.line;
}

void editorGetDoc(HWND re, Doc &d) {
    rtfToDoc(editorStreamOut(re, SF_RTF), d);
    restoreImages(d);
    std::vector<long> starts = editorParagraphs(re);
    size_t k = 0;
    for (auto &b : d.blocks) {
        if (b.isTable) continue;
        if (k >= starts.size()) break;
        b.para.p.style = editorStyleAt(re, d, starts[k]);
        k++;
    }
    for (auto &b : d.blocks) {
        if (!b.isTable) snapLine(d, b.para);
        for (auto &r : b.rows)
            for (auto &c : r.cells)
                for (auto &p : c.paras) snapLine(d, p);
    }
}

std::wstring withoutPictureTags(const std::wstring &t) {
    std::wstring o;
    o.reserve(t.size());
    size_t n = wcslen(TAG);
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == TAG[0] && t.compare(i, n, TAG) == 0) { i += n + 15; continue; }
        o += t[i];
    }
    return o;
}
