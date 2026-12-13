// docx.cpp - Word (.docx, Office Open XML) reading and writing.
//
// Reading resolves styles, numbering and table styles into direct formatting, so the editor
// shows exactly what Word shows. Writing emits that formatting explicitly and keeps every
// package part Skrivark does not edit (styles, theme, settings, headers, footers...) verbatim.
#include "doc.h"
#include "../vendor/miniz.h"
#include "../vendor/pugixml.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>

using pugi::xml_attribute;
using pugi::xml_document;
using pugi::xml_node;

// ======================= text & files =======================
std::string utf8(const std::wstring &w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
std::wstring wide(const std::string &s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
bool readFile(const std::wstring &path, std::string &out) {
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}
// Writes a temp file and renames it over the target, so a failed save never destroys the old file.
bool writeFileAtomic(const std::wstring &path, const std::string &data) {
    std::wstring tmp = path + L".tmp";
    FILE *f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = fclose(f) == 0 && ok;
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

static std::string lower(std::string s) {
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// ======================= zip =======================
using Files = std::map<std::string, std::string>;

static bool unzip(const std::string &zip, Files &out) {
    mz_zip_archive z{};
    if (!mz_zip_reader_init_mem(&z, zip.data(), zip.size(), 0)) return false;
    bool ok = true;
    for (mz_uint i = 0; ok && i < mz_zip_reader_get_num_files(&z); i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory) continue;
        size_t n = 0;
        void *p = mz_zip_reader_extract_to_heap(&z, i, &n, 0);
        if (!p) { ok = false; break; }
        out[st.m_filename].assign((const char *)p, n);
        mz_free(p);
    }
    mz_zip_reader_end(&z);
    return ok;
}

// Part names are case-insensitive in OPC.
static const std::string *findPart(const Files &f, const std::string &name) {
    auto it = f.find(name);
    if (it != f.end()) return &it->second;
    std::string l = lower(name);
    for (auto &kv : f)
        if (lower(kv.first) == l) return &kv.second;
    return nullptr;
}

static std::string dirOf(const std::string &part) {
    size_t s = part.rfind('/');
    return s == std::string::npos ? "" : part.substr(0, s + 1);
}
static std::string relsPathOf(const std::string &part) {
    std::string d = dirOf(part);
    return d + "_rels/" + part.substr(d.size()) + ".rels";
}
static std::string resolvePath(const std::string &baseDir, const std::string &target) {
    std::string p = !target.empty() && target[0] == '/' ? target.substr(1) : baseDir + target;
    std::vector<std::string> segs;
    size_t i = 0;
    while (i <= p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        std::string s = p.substr(i, j - i);
        if (s == "..") { if (!segs.empty()) segs.pop_back(); }
        else if (!s.empty() && s != ".") segs.push_back(s);
        i = j + 1;
    }
    std::string r;
    for (auto &s : segs) r += (r.empty() ? "" : "/") + s;
    return r;
}

// ======================= XML =======================
// Documents from other producers may bind the WordprocessingML namespaces to other prefixes;
// rename everything to the conventional prefixes so the rest of the code can match on names.
static const char *canonicalPrefix(const std::string &uri) {
    static const std::pair<const char *, const char *> ns[] = {
        {"http://schemas.openxmlformats.org/wordprocessingml/2006/main", "w"},
        {"http://purl.oclc.org/ooxml/wordprocessingml/main", "w"},
        {"http://schemas.openxmlformats.org/officeDocument/2006/relationships", "r"},
        {"http://purl.oclc.org/ooxml/officeDocument/relationships", "r"},
        {"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing", "wp"},
        {"http://purl.oclc.org/ooxml/drawingml/wordprocessingDrawing", "wp"},
        {"http://schemas.openxmlformats.org/drawingml/2006/main", "a"},
        {"http://purl.oclc.org/ooxml/drawingml/main", "a"},
        {"http://schemas.openxmlformats.org/drawingml/2006/picture", "pic"},
        {"http://purl.oclc.org/ooxml/drawingml/picture", "pic"},
        {"http://schemas.openxmlformats.org/officeDocument/2006/math", "m"},
        {"http://schemas.openxmlformats.org/markup-compatibility/2006", "mc"},
        {"urn:schemas-microsoft-com:vml", "v"},
        {"http://schemas.openxmlformats.org/drawingml/2006/chart", "c"},
        {"http://schemas.microsoft.com/office/word/2010/wordprocessingShape", "wps"},
        {"http://schemas.openxmlformats.org/drawingml/2006/diagram", "dgm"},
    };
    for (auto &n : ns)
        if (uri == n.first) return n.second;
    return nullptr;
}

static void normalizeNs(xml_node n, const std::map<std::string, std::string> &outer) {
    const std::map<std::string, std::string> *map = &outer;
    std::map<std::string, std::string> local;
    for (xml_attribute a : n.attributes()) {
        const char *nm = a.name();
        if (strncmp(nm, "xmlns", 5) != 0 || (nm[5] && nm[5] != ':')) continue;
        if (map == &outer) { local = outer; map = &local; }
        std::string prefix = nm[5] ? nm + 6 : "";
        const char *c = canonicalPrefix(a.value());
        local[prefix] = c ? c : prefix;
    }
    auto fix = [&](const char *name, bool attr) -> std::string {
        const char *colon = strchr(name, ':');
        if (!colon && attr) return {};
        std::string prefix = colon ? std::string(name, colon) : "";
        if (prefix == "xmlns" || prefix == "xml") return {};
        auto it = map->find(prefix);
        if (it == map->end() || it->second == prefix) return {};
        return it->second + ":" + (colon ? colon + 1 : name);
    };
    std::string nn = fix(n.name(), false);
    if (!nn.empty()) n.set_name(nn.c_str());
    for (xml_attribute a : n.attributes()) {
        std::string an = fix(a.name(), true);
        if (!an.empty()) a.set_name(an.c_str());
    }
    for (xml_node c = n.first_child(); c; c = c.next_sibling())
        if (c.type() == pugi::node_element) normalizeNs(c, *map);
}

static bool parseXml(xml_document &x, const std::string &s) {
    if (!x.load_buffer(s.data(), s.size(), pugi::parse_default | pugi::parse_ws_pcdata_single)) return false;
    normalizeNs(x.document_element(), {});
    return true;
}

struct StrWriter : pugi::xml_writer {
    std::string s;
    void write(const void *data, size_t size) override { s.append((const char *)data, size); }
};
static std::string nodeXml(xml_node n) {
    StrWriter w;
    n.print(w, "", pugi::format_raw);
    return w.s;
}
static std::string docXml(xml_document &d) {
    StrWriter w;
    d.save(w, "", pugi::format_raw);
    return w.s;
}

struct RelInfo {
    std::string id, type, target, raw;   // target: resolved part name (or URL if external)
    bool external = false;
};
static std::string shortType(const std::string &t) {
    size_t s = t.rfind('/');
    return s == std::string::npos ? t : t.substr(s + 1);
}
static std::vector<RelInfo> readRels(const Files &f, const std::string &part) {
    std::vector<RelInfo> out;
    const std::string *s = findPart(f, part.empty() ? "_rels/.rels" : relsPathOf(part));
    xml_document x;
    if (!s || !x.load_buffer(s->data(), s->size())) return out;
    std::string base = dirOf(part);
    for (xml_node r : x.document_element().children("Relationship")) {
        RelInfo ri;
        ri.id = r.attribute("Id").value();
        ri.type = shortType(r.attribute("Type").value());
        ri.raw = r.attribute("Target").value();
        ri.external = !strcmp(r.attribute("TargetMode").value(), "External");
        ri.target = ri.external ? ri.raw : resolvePath(base, ri.raw);
        out.push_back(ri);
    }
    return out;
}

// ======================= values =======================
static int ival(xml_node n, const char *a, int def = 0) {
    xml_attribute at = n.attribute(a);
    if (!at) return def;
    return (int)lround(atof(at.value()));
}
static bool on(xml_node n) {
    xml_attribute a = n.attribute("w:val");
    if (!a) return true;
    std::string v = a.value();
    return !(v == "0" || v == "false" || v == "off");
}
static uint32_t hexColor(const char *s) {
    if (!s || !*s || !strcmp(s, "auto")) return AUTO;
    return (uint32_t)strtoul(s, nullptr, 16) & 0xFFFFFF;
}
static std::string hex6(uint32_t c) {
    char b[8];
    snprintf(b, sizeof b, "%06X", c & 0xFFFFFF);
    return b;
}

static const struct { const char *name; uint32_t rgb; } HIGHLIGHTS[] = {
    {"yellow", 0xFFFF00}, {"green", 0x00FF00}, {"cyan", 0x00FFFF}, {"magenta", 0xFF00FF},
    {"blue", 0x0000FF}, {"red", 0xFF0000}, {"darkBlue", 0x000080}, {"darkCyan", 0x008080},
    {"darkGreen", 0x008000}, {"darkMagenta", 0x800080}, {"darkRed", 0x800000}, {"darkYellow", 0x808000},
    {"darkGray", 0x808080}, {"lightGray", 0xC0C0C0}, {"black", 0x000000}, {"white", 0xFFFFFF},
};

// ======================= built-in styles =======================
// The look of a new document in Word for Microsoft 365 (Office theme: Calibri / Calibri Light).
std::vector<StyleDef> builtinStyles() {
    CharFmt c;
    c.font = L"Calibri";
    c.hps = 22;
    ParaFmt p;
    p.after = 160;
    p.line = 259;
    auto mk = [&](const char *id, const char *name) {
        StyleDef s;
        s.id = id;
        s.name = name;
        s.p = p;
        s.c = c;
        return s;
    };
    std::vector<StyleDef> v;
    v.push_back(mk("Normal", "Normal"));
    struct H { int before, after, hps; const wchar_t *font; bool italic; uint32_t color; };
    static const H hs[9] = {
        {360, 80, 40, L"Calibri Light", false, 0x2F5496}, {160, 80, 32, L"Calibri Light", false, 0x2F5496},
        {160, 80, 28, L"Calibri", false, 0x2F5496}, {80, 40, 22, L"Calibri", true, 0x2F5496},
        {80, 40, 22, L"Calibri", false, 0x2F5496}, {40, 0, 22, L"Calibri", true, 0x595959},
        {40, 0, 22, L"Calibri", false, 0x595959}, {0, 0, 22, L"Calibri", true, 0x272727},
        {0, 0, 22, L"Calibri", false, 0x272727},
    };
    for (int k = 0; k < 9; k++) {
        StyleDef s = mk(("Heading" + std::to_string(k + 1)).c_str(), ("heading " + std::to_string(k + 1)).c_str());
        s.p.keepNext = s.p.keepLines = true;
        s.p.before = hs[k].before;
        s.p.after = hs[k].after;
        s.c.hps = hs[k].hps;
        s.c.font = hs[k].font;
        s.c.i = hs[k].italic;
        s.c.color = hs[k].color;
        v.push_back(s);
    }
    StyleDef t = mk("Title", "Title");
    t.p.after = 80;
    t.p.line = 240;
    t.c.font = L"Calibri Light";
    t.c.hps = 56;
    t.c.spacing = -10;
    v.push_back(t);
    StyleDef st = mk("Subtitle", "Subtitle");
    st.c.hps = 28;
    st.c.color = 0x595959;
    st.c.spacing = 15;
    v.push_back(st);
    StyleDef q = mk("Quote", "Quote");
    q.p.before = 160;
    q.p.align = 1;
    q.c.i = true;
    q.c.color = 0x404040;
    v.push_back(q);
    StyleDef iq = mk("IntenseQuote", "Intense Quote");
    iq.p.before = iq.p.after = 360;
    iq.p.left = iq.p.right = 864;
    iq.p.align = 1;
    iq.c.i = true;
    iq.c.color = 0x2F5496;
    v.push_back(iq);
    StyleDef lp = mk("ListParagraph", "List Paragraph");
    lp.p.left = 720;
    lp.next = (int)v.size();
    v.push_back(lp);
    StyleDef ns = mk("NoSpacing", "No Spacing");
    ns.p.after = 0;
    ns.p.line = 240;
    ns.next = (int)v.size();
    v.push_back(ns);
    return v;
}

int styleIndex(const Doc &d, const std::string &name) {
    std::string l = lower(name);
    for (int i = 0; i < (int)d.styles.size(); i++)
        if (lower(d.styles[i].name) == l) return i;
    return -1;
}

// ======================= reader =======================
namespace {

struct Lvl {
    int kind = L_DECIMAL, start = 1, suffix = LS_PERIOD;
    bool none = false;
    xml_node pPr;
};
struct AbsNum { Lvl lv[9]; };
struct NumDef {
    std::string abs;
    std::map<int, int> startOv;
    std::map<int, Lvl> lvlOv;
};
struct XStyle {
    std::string id, name, type, basedOn, next;
    xml_node node, pPr, rPr, tblPr, tcPr;
};
struct MathText : pugi::xml_tree_walker {
    std::wstring t;
    bool for_each(xml_node &n) override {
        if (n.type() == pugi::node_pcdata && !strcmp(n.parent().name(), "m:t")) t += wide(n.value());
        return true;
    }
};
struct Field {
    std::wstring instr, link;
    bool result = false;
};
// Paragraph and run properties a table (style, conditional formatting) contributes to its cells.
struct TblCtx {
    std::vector<xml_node> pPr, rPr;
};

static Lvl parseLvl(xml_node l) {
    Lvl v;
    v.start = ival(l.child("w:start"), "w:val", 1);
    std::string fmt = l.child("w:numFmt").attribute("w:val").value();
    if (fmt == "bullet") v.kind = L_BULLET;
    else if (fmt == "lowerLetter") v.kind = L_LOWERLETTER;
    else if (fmt == "upperLetter") v.kind = L_UPPERLETTER;
    else if (fmt == "lowerRoman") v.kind = L_LOWERROMAN;
    else if (fmt == "upperRoman") v.kind = L_UPPERROMAN;
    else if (fmt == "none") v.none = true;
    else v.kind = L_DECIMAL;
    std::string t = l.child("w:lvlText").attribute("w:val").value();
    size_t pct = t.rfind('%');
    if (pct != std::string::npos && pct + 2 <= t.size()) {
        char after = pct + 2 < t.size() ? t[pct + 2] : 0;
        if (!t.empty() && t[0] == '(') v.suffix = LS_PARENS;
        else if (after == ')') v.suffix = LS_PAREN;
        else if (after == '.') v.suffix = LS_PERIOD;
        else v.suffix = LS_PLAIN;
    }
    v.pPr = l.child("w:pPr");
    return v;
}

struct Loader {
    Doc &d;
    const Files &files;
    std::string docPath;
    std::vector<RelInfo> rels;
    xml_document stylesX, numX, docX;
    std::wstring major = L"Calibri Light", minor = L"Calibri";
    std::map<std::string, XStyle> st;
    std::string defPara, defTable;
    CharFmt defC;
    ParaFmt defP;
    std::map<std::string, int> styleIdx;
    std::map<std::string, AbsNum> abs;
    std::map<std::string, NumDef> nums;
    struct Counter { int v[9] = {}; bool set[9] = {}; };
    std::map<std::string, Counter> ctr;
    std::set<std::string> seenNum;
    std::vector<Field> fields;
    std::map<std::string, int> imageByKey;
    std::set<std::wstring> lostSet;
    bool breakBeforeNext = false;

    Loader(Doc &doc, const Files &f) : d(doc), files(f) {}

    void lost(const std::wstring &what) {
        if (lostSet.insert(what).second) d.lost.push_back(what);
    }
    const RelInfo *rel(const std::string &id) {
        for (auto &r : rels)
            if (r.id == id) return &r;
        return nullptr;
    }

    // ---------- properties ----------
    std::wstring themeFont(const std::string &t) {
        return t.rfind("major", 0) == 0 ? major : minor;
    }
    void applyRPr(CharFmt &f, xml_node rPr) {
        if (!rPr) return;
        bool sawHighlight = false;
        for (xml_node c : rPr.children()) {
            std::string n = c.name();
            if (n == "w:rFonts") {
                const char *a = c.attribute("w:ascii").value();
                if (!*a) a = c.attribute("w:hAnsi").value();
                if (*a) f.font = wide(a);
                else {
                    std::string t = c.attribute("w:asciiTheme").value();
                    if (t.empty()) t = c.attribute("w:hAnsiTheme").value();
                    if (!t.empty()) f.font = themeFont(t);
                }
            } else if (n == "w:b") f.b = on(c);
            else if (n == "w:i") f.i = on(c);
            else if (n == "w:caps") f.caps = on(c);
            else if (n == "w:smallCaps") f.smallCaps = on(c);
            else if (n == "w:strike") f.strike = on(c);
            else if (n == "w:dstrike") f.dstrike = on(c);
            else if (n == "w:vanish") f.hidden = on(c);
            else if (n == "w:color") f.color = hexColor(c.attribute("w:val").value());
            else if (n == "w:sz") f.hps = std::max(2, ival(c, "w:val", f.hps));
            else if (n == "w:spacing") f.spacing = ival(c, "w:val");
            else if (n == "w:vertAlign") {
                std::string v = c.attribute("w:val").value();
                f.va = v == "superscript" ? 1 : v == "subscript" ? 2 : 0;
            } else if (n == "w:u") {
                std::string v = c.attribute("w:val").value();
                if (v.empty() || v == "single") f.u = U_SINGLE;
                else if (v == "none") f.u = U_NONE;
                else if (v == "double") f.u = U_DOUBLE;
                else if (v == "thick") f.u = U_THICK;
                else if (v == "words") f.u = U_WORDS;
                else if (v.find("wav") != std::string::npos) f.u = U_WAVE;
                else if (v.find("dotted") == 0 || v == "dottedHeavy") f.u = U_DOTTED;
                else f.u = U_DASH;
            } else if (n == "w:highlight") {
                std::string v = c.attribute("w:val").value();
                f.highlight = AUTO;
                for (auto &h : HIGHLIGHTS)
                    if (v == h.name) f.highlight = h.rgb;
                sawHighlight = true;
            } else if (n == "w:shd" && !sawHighlight) {
                uint32_t fill = hexColor(c.attribute("w:fill").value());
                if (fill != AUTO) f.highlight = fill;
            }
        }
    }
    void applyPPr(ParaFmt &p, xml_node pPr, bool *contextual) {
        if (!pPr) return;
        for (xml_node c : pPr.children()) {
            std::string n = c.name();
            if (n == "w:jc") {
                std::string v = c.attribute("w:val").value();
                p.align = v == "center" ? 1 : v == "right" || v == "end" ? 2 : v == "both" || v == "distribute" || v.find("Kashida") != std::string::npos ? 3 : 0;
            } else if (n == "w:ind") {
                if (c.attribute("w:left")) p.left = ival(c, "w:left");
                if (c.attribute("w:start")) p.left = ival(c, "w:start");
                if (c.attribute("w:right")) p.right = ival(c, "w:right");
                if (c.attribute("w:end")) p.right = ival(c, "w:end");
                if (c.attribute("w:firstLine")) p.first = ival(c, "w:firstLine");
                if (c.attribute("w:hanging")) p.first = -ival(c, "w:hanging");
            } else if (n == "w:spacing") {
                if (c.attribute("w:before")) p.before = ival(c, "w:before");
                if (c.attribute("w:after")) p.after = ival(c, "w:after");
                if (!strcmp(c.attribute("w:beforeAutospacing").value(), "1") || !strcmp(c.attribute("w:beforeAutospacing").value(), "true")) p.before = 280;
                if (!strcmp(c.attribute("w:afterAutospacing").value(), "1") || !strcmp(c.attribute("w:afterAutospacing").value(), "true")) p.after = 280;
                if (c.attribute("w:line")) {
                    p.line = ival(c, "w:line");
                    std::string r = c.attribute("w:lineRule").value();
                    p.lineRule = r == "exact" ? 1 : r == "atLeast" ? 2 : 0;
                }
            } else if (n == "w:keepNext") p.keepNext = on(c);
            else if (n == "w:keepLines") p.keepLines = on(c);
            else if (n == "w:pageBreakBefore") p.pageBreakBefore = on(c);
            else if (n == "w:contextualSpacing") { if (contextual) *contextual = on(c); }
            else if (n == "w:tabs") {
                for (xml_node t : c.children("w:tab")) {
                    std::string v = t.attribute("w:val").value();
                    int pos = ival(t, "w:pos");
                    p.tabs.erase(std::remove_if(p.tabs.begin(), p.tabs.end(), [&](const TabStop &x) { return x.pos == pos; }), p.tabs.end());
                    if (v == "clear" || v == "bar") continue;
                    TabStop ts;
                    ts.pos = pos;
                    ts.align = v == "center" ? 1 : v == "right" || v == "end" ? 2 : v == "decimal" ? 3 : 0;
                    std::string ld = t.attribute("w:leader").value();
                    ts.leader = ld == "dot" || ld == "middleDot" ? 1 : ld == "hyphen" ? 2 : ld == "underscore" || ld == "heavy" ? 3 : 0;
                    p.tabs.push_back(ts);
                }
                std::sort(p.tabs.begin(), p.tabs.end(), [](const TabStop &a, const TabStop &b) { return a.pos < b.pos; });
            }
        }
    }
    static void readNumPr(xml_node pPr, std::string &numId, int &ilvl, bool &haveNum, bool &haveLvl) {
        xml_node np = pPr.child("w:numPr");
        if (!np) return;
        if (np.child("w:numId")) { numId = np.child("w:numId").attribute("w:val").value(); haveNum = true; }
        if (np.child("w:ilvl")) { ilvl = ival(np.child("w:ilvl"), "w:val"); haveLvl = true; }
    }

    // Applies a paragraph style chain (base first) onto p/c.
    void paraStyle(const std::string &id, ParaFmt &p, CharFmt &c, bool *ctx, std::string *numId, int *ilvl, int depth = 0) {
        auto it = st.find(id);
        if (it == st.end() || depth > 30) return;
        const XStyle &s = it->second;
        if (!s.basedOn.empty() && s.basedOn != id) paraStyle(s.basedOn, p, c, ctx, numId, ilvl, depth + 1);
        applyPPr(p, s.pPr, ctx);
        applyRPr(c, s.rPr);
        if (numId) {
            bool hn = false, hl = false;
            std::string n;
            int l = 0;
            readNumPr(s.pPr, n, l, hn, hl);
            if (hn) *numId = n;
            if (hl) *ilvl = l;
        }
    }
    void charStyle(const std::string &id, CharFmt &c, int depth = 0) {
        auto it = st.find(id);
        if (it == st.end() || depth > 30) return;
        if (!it->second.basedOn.empty() && it->second.basedOn != id) charStyle(it->second.basedOn, c, depth + 1);
        applyRPr(c, it->second.rPr);
    }
    std::vector<const XStyle *> chain(const std::string &id) {
        std::vector<const XStyle *> v;
        std::string cur = id;
        while (!cur.empty() && v.size() < 30) {
            auto it = st.find(cur);
            if (it == st.end()) break;
            v.insert(v.begin(), &it->second);
            if (it->second.basedOn == cur) break;
            cur = it->second.basedOn;
        }
        return v;
    }

    // ---------- parts ----------
    void loadTheme() {
        for (auto &r : rels) {
            if (r.type != "theme") continue;
            const std::string *s = findPart(files, r.target);
            xml_document x;
            if (!s || !parseXml(x, *s)) return;
            xml_node fs = x.document_element().child("a:themeElements").child("a:fontScheme");
            std::string mj = fs.child("a:majorFont").child("a:latin").attribute("typeface").value();
            std::string mn = fs.child("a:minorFont").child("a:latin").attribute("typeface").value();
            if (!mj.empty()) major = wide(mj);
            if (!mn.empty()) minor = wide(mn);
        }
    }
    void loadStyles() {
        defC = CharFmt();
        defC.font = L"Times New Roman";
        defC.hps = 20;
        defP = ParaFmt();
        defP.after = 0;
        const std::string *s = nullptr;
        for (auto &r : rels)
            if (r.type == "styles") s = findPart(files, r.target);
        if (s && parseXml(stylesX, *s)) {
            d.keep.styles = *s;
            xml_node root = stylesX.document_element();
            xml_node dd = root.child("w:docDefaults");
            applyRPr(defC, dd.child("w:rPrDefault").child("w:rPr"));
            applyPPr(defP, dd.child("w:pPrDefault").child("w:pPr"), nullptr);
            for (xml_node n : root.children("w:style")) {
                XStyle x;
                x.id = n.attribute("w:styleId").value();
                x.type = n.attribute("w:type").value();
                x.name = n.child("w:name").attribute("w:val").value();
                x.basedOn = n.child("w:basedOn").attribute("w:val").value();
                x.next = n.child("w:next").attribute("w:val").value();
                x.node = n;
                x.pPr = n.child("w:pPr");
                x.rPr = n.child("w:rPr");
                x.tblPr = n.child("w:tblPr");
                x.tcPr = n.child("w:tcPr");
                const char *dv = n.attribute("w:default").value();
                bool def = !strcmp(dv, "1") || !strcmp(dv, "true") || !strcmp(dv, "on");
                if (def && x.type == "paragraph") defPara = x.id;
                if (def && x.type == "table") defTable = x.id;
                st[x.id] = x;
            }
        }
        // paragraph styles -> StyleDefs (built-ins first, so the style picker stays familiar)
        d.styles = builtinStyles();
        std::vector<std::string> nextNames(d.styles.size());
        std::vector<bool> defined(d.styles.size(), false);
        for (auto &kv : st) {
            const XStyle &x = kv.second;
            if (x.type != "paragraph") continue;
            ParaFmt p = defP;
            CharFmt c = defC;
            std::string numId;
            int ilvl = 0;
            paraStyle(x.id, p, c, nullptr, &numId, &ilvl);
            d.keep.styleHasNumbering[x.id] = !numId.empty() && numId != "0";
            int idx = x.id == defPara ? 0 : styleIndex(d, x.name.empty() ? x.id : x.name);
            if (idx < 0) {
                StyleDef sd;
                sd.name = x.name.empty() ? x.id : x.name;
                sd.next = (int)d.styles.size();
                d.styles.push_back(sd);
                nextNames.push_back("");
                idx = (int)d.styles.size() - 1;
            }
            d.styles[idx].id = x.id;
            if (x.id == defPara && !x.name.empty()) d.styles[idx].name = "Normal";
            d.styles[idx].p = p;
            d.styles[idx].c = c;
            nextNames[idx] = x.next;
            if (idx < (int)defined.size()) defined[idx] = true;
        }
        // built-in styles the file does not define follow its Normal style's font and spacing
        {
            std::vector<StyleDef> base = builtinStyles();
            const StyleDef &bn = base[0];
            StyleDef &n = d.styles[0];
            for (size_t i = 1; i < base.size(); i++) {
                if (defined[i]) continue;
                StyleDef &sd = d.styles[i];
                if (sd.c.font == bn.c.font) sd.c.font = n.c.font;
                if (sd.c.hps == bn.c.hps) sd.c.hps = n.c.hps;
                if (sd.p.line == bn.p.line) sd.p.line = n.p.line;
                if (sd.p.after == bn.p.after) sd.p.after = n.p.after;
            }
        }
        if (defPara.empty()) defPara = d.styles[0].id;
        for (int i = 0; i < (int)d.styles.size(); i++) styleIdx[d.styles[i].id] = i;
        for (int i = 0; i < (int)d.styles.size(); i++) {
            auto it = styleIdx.find(nextNames[i]);
            if (it != styleIdx.end()) d.styles[i].next = it->second;
        }
    }
    void loadNumbering() {
        const std::string *s = nullptr;
        for (auto &r : rels)
            if (r.type == "numbering") s = findPart(files, r.target);
        if (!s || !parseXml(numX, *s)) return;
        d.keep.numbering = *s;
        xml_node root = numX.document_element();
        for (xml_node a : root.children("w:abstractNum")) {
            AbsNum an;
            for (xml_node l : a.children("w:lvl")) {
                int i = ival(l, "w:ilvl");
                if (i >= 0 && i < 9) an.lv[i] = parseLvl(l);
            }
            abs[a.attribute("w:abstractNumId").value()] = an;
        }
        for (xml_node n : root.children("w:num")) {
            NumDef nd;
            nd.abs = n.child("w:abstractNumId").attribute("w:val").value();
            for (xml_node o : n.children("w:lvlOverride")) {
                int i = ival(o, "w:ilvl");
                if (o.child("w:startOverride")) nd.startOv[i] = ival(o.child("w:startOverride"), "w:val", 1);
                if (o.child("w:lvl")) nd.lvlOv[i] = parseLvl(o.child("w:lvl"));
            }
            nums[n.attribute("w:numId").value()] = nd;
        }
    }
    const Lvl *level(const std::string &numId, int ilvl) {
        auto n = nums.find(numId);
        if (n == nums.end() || ilvl < 0 || ilvl > 8) return nullptr;
        auto o = n->second.lvlOv.find(ilvl);
        if (o != n->second.lvlOv.end()) return &o->second;
        auto a = abs.find(n->second.abs);
        return a == abs.end() ? nullptr : &a->second.lv[ilvl];
    }
    int nextNumber(const std::string &numId, int ilvl, const Lvl &lv) {
        NumDef &nd = nums[numId];
        Counter &c = ctr[nd.abs];
        int start = lv.start;
        auto so = nd.startOv.find(ilvl);
        if (so != nd.startOv.end()) start = so->second;
        if (seenNum.insert(numId).second && !nd.startOv.empty())
            for (auto &kv : nd.startOv) c.set[kv.first] = false;
        if (!c.set[ilvl]) { c.v[ilvl] = start; c.set[ilvl] = true; }
        else c.v[ilvl]++;
        for (int k = ilvl + 1; k < 9; k++) c.set[k] = false;
        return c.v[ilvl];
    }

    // ---------- images ----------
    int image(const std::string &relId, int cx, int cy, const std::string &alt = "") {
        const RelInfo *r = rel(relId);
        if (!r || r->external) { lost(L"Linked pictures"); return -1; }
        std::string key = r->target + "|" + std::to_string(cx) + "x" + std::to_string(cy) + "|" + alt;
        auto it = imageByKey.find(key);
        if (it != imageByKey.end()) return it->second;
        const std::string *bytes = findPart(files, r->target);
        if (!bytes) return -1;
        std::string ext = lower(r->target.substr(r->target.rfind('.') + 1));
        Image im;
        int pw = 0, ph = 0;
        if (ext == "png") { im.data = *bytes; im.ext = "png"; }
        else if (ext == "jpg" || ext == "jpeg" || ext == "jpe" || ext == "jfif") { im.data = *bytes; im.ext = "jpeg"; }
        else if (ext == "emf") { im.data = *bytes; im.ext = "emf"; }
        else if (ext == "wmf") { if (wmfToEmf(*bytes, im.data)) im.ext = "emf"; }
        else if (toPng(*bytes, im.data, pw, ph)) im.ext = "png";
        if (im.ext.empty()) { lost(L"Pictures in unsupported formats"); return -1; }
        if (cx <= 0 || cy <= 0) {
            if (!pw && im.ext != "emf") imageSize(im.data, pw, ph);
            cx = pw ? pw * 15 : 1440;
            cy = ph ? ph * 15 : 1440;
        }
        im.alt = alt;
        im.cx = cx;
        im.cy = cy;
        d.images.push_back(std::move(im));
        imageByKey[key] = (int)d.images.size() - 1;
        return (int)d.images.size() - 1;
    }
    static bool named(xml_node n, const char *name) { return !strcmp(n.name(), name); }
    static xml_node findDesc(xml_node n, const char *name) {
        return n.find_node([name](xml_node x) { return !strcmp(x.name(), name); });
    }

    // ---------- runs ----------
    std::wstring currentLink(const std::wstring &outer) {
        for (auto it = fields.rbegin(); it != fields.rend(); ++it)
            if (it->result && !it->link.empty()) return it->link;
        return outer;
    }
    bool inFieldCode() {
        for (auto &f : fields)
            if (!f.result) return true;
        return false;
    }
    static std::wstring hyperlinkTarget(const std::wstring &instr) {
        size_t k = instr.find(L"HYPERLINK");
        if (k == std::wstring::npos) return {};
        std::wstring rest = instr.substr(k + 9);
        if (rest.find(L"\\l") != std::wstring::npos && rest.find(L'"') == rest.rfind(L'"')) return {};
        size_t q1 = rest.find(L'"');
        if (q1 != std::wstring::npos) {
            size_t q2 = rest.find(L'"', q1 + 1);
            if (q2 != std::wstring::npos) {
                // "\l" before the first quoted string means an internal bookmark link
                size_t l = rest.find(L"\\l");
                if (l != std::wstring::npos && l < q1) return {};
                return rest.substr(q1 + 1, q2 - q1 - 1);
            }
        }
        size_t a = rest.find_first_not_of(L' ');
        if (a == std::wstring::npos) return {};
        size_t b = rest.find(L' ', a);
        return rest.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
    }
    static void addText(Para &p, const std::wstring &t, const CharFmt &f, const std::wstring &link) {
        if (t.empty()) return;
        if (!p.runs.empty() && p.runs.back().image < 0 && p.runs.back().f == f && p.runs.back().link == link) p.runs.back().text += t;
        else {
            Run r;
            r.text = t;
            r.f = f;
            r.link = link;
            p.runs.push_back(std::move(r));
        }
    }
    void drawing(xml_node dr, Para &p, const CharFmt &f, const std::wstring &link) {
        xml_node blip = findDesc(dr, "a:blip");
        xml_node holder = dr.child("wp:inline");
        if (!holder) {
            holder = dr.child("wp:anchor");
            if (holder && blip) lost(L"Text wrapping around pictures (pictures are placed in line with text)");
        }
        if (!blip) {
            if (findDesc(dr, "c:chart")) lost(L"Charts");
            else if (findDesc(dr, "dgm:relIds")) lost(L"SmartArt");
            else lost(L"Text boxes and shapes");
            return;
        }
        xml_node ext = holder.child("wp:extent");
        int cx = (int)(atof(ext.attribute("cx").value()) / 635), cy = (int)(atof(ext.attribute("cy").value()) / 635);
        int idx = image(blip.attribute("r:embed").value(), cx, cy, holder.child("wp:docPr").attribute("descr").value());
        if (idx < 0) return;
        Run r;
        r.image = idx;
        r.f = f;
        r.link = link;
        p.runs.push_back(r);
    }
    static int cssLength(const std::string &style, const char *prop) {
        size_t k = style.find(prop);
        if (k == std::string::npos) return 0;
        k = style.find(':', k);
        if (k == std::string::npos) return 0;
        double v = atof(style.c_str() + k + 1);
        size_t u = style.find_first_not_of("0123456789.- ", k + 1);
        std::string unit = u == std::string::npos ? "" : style.substr(u, 2);
        if (unit == "pt") return (int)(v * 20);
        if (unit == "in") return (int)(v * 1440);
        if (unit == "cm") return (int)(v * 1440 / 2.54);
        if (unit == "mm") return (int)(v * 144 / 2.54);
        if (unit == "px") return (int)(v * 15);
        return (int)(v / 635);   // EMU
    }
    void vml(xml_node pict, Para &p, const CharFmt &f, const std::wstring &link) {
        xml_node im = findDesc(pict, "v:imagedata");
        if (!im) {
            if (findDesc(pict, "v:textbox")) lost(L"Text boxes and shapes");
            else if (!findDesc(pict, "o:OLEObject")) lost(L"Text boxes and shapes");
            return;
        }
        xml_node shape = findDesc(pict, "v:shape");
        std::string style = shape.attribute("style").value();
        int idx = image(im.attribute("r:id").value(), cssLength(style, "width"), cssLength(style, "height"));
        if (idx < 0) return;
        Run r;
        r.image = idx;
        r.f = f;
        r.link = link;
        p.runs.push_back(r);
    }
    void run(xml_node r, Para &p, const CharFmt &base, const std::wstring &outerLink) {
        CharFmt f = base;
        xml_node rPr = r.child("w:rPr");
        if (rPr.child("w:rStyle")) charStyle(rPr.child("w:rStyle").attribute("w:val").value(), f);
        applyRPr(f, rPr);
        for (xml_node c : r.children()) {
            std::string n = c.name();
            if (n == "w:fldChar") {
                std::string t = c.attribute("w:fldCharType").value();
                if (t == "begin") fields.push_back({});
                else if (t == "separate" && !fields.empty()) {
                    fields.back().result = true;
                    fields.back().link = hyperlinkTarget(fields.back().instr);
                    std::wstring ins = fields.back().instr;
                    size_t a = ins.find_first_not_of(L' ');
                    std::wstring kw = a == std::wstring::npos ? L"" : ins.substr(a, ins.find(L' ', a) - a);
                    if (kw != L"HYPERLINK") lost(L"Fields such as page numbers and tables of contents (their current text is kept)");
                } else if (t == "end" && !fields.empty()) fields.pop_back();
                continue;
            }
            if (n == "w:instrText") {
                if (!fields.empty() && !fields.back().result) fields.back().instr += wide(c.text().get());
                continue;
            }
            if (inFieldCode()) continue;
            std::wstring link = currentLink(outerLink);
            if (n == "w:t") addText(p, wide(c.text().get()), f, link);
            else if (n == "w:tab" || n == "w:ptab") addText(p, L"\t", f, link);
            else if (n == "w:br") {
                std::string t = c.attribute("w:type").value();
                addText(p, t == "page" ? L"\f" : L"\v", f, link);
            } else if (n == "w:cr") addText(p, L"\v", f, link);
            else if (n == "w:noBreakHyphen") addText(p, L"\x2011", f, link);
            else if (n == "w:softHyphen") addText(p, L"\x00AD", f, link);
            else if (n == "w:sym") {
                CharFmt sf = f;
                std::string font = c.attribute("w:font").value();
                if (!font.empty()) sf.font = wide(font);
                wchar_t ch = (wchar_t)strtoul(c.attribute("w:char").value(), nullptr, 16);
                if (ch) addText(p, std::wstring(1, ch), sf, link);
            } else if (n == "w:drawing") drawing(c, p, f, link);
            else if (n == "w:pict" || n == "w:object") {
                if (n == "w:object") lost(L"Embedded objects (shown as pictures)");
                vml(c, p, f, link);
            } else if (n == "mc:AlternateContent") {
                xml_node ch = c.child("mc:Choice");
                xml_node use = ch && findDesc(ch, "a:blip") ? ch : c.child("mc:Fallback");
                if (!use) use = ch;
                for (xml_node k : use.children()) {
                    if (named(k, "w:drawing")) drawing(k, p, f, link);
                    else if (named(k, "w:pict")) vml(k, p, f, link);
                }
            } else if (n == "w:footnoteReference" || n == "w:endnoteReference") lost(L"Footnotes and endnotes");
            else if (n == "w:commentReference") lost(L"Comments");
        }
    }
    void inlines(xml_node parent, Para &p, const CharFmt &base, const std::wstring &link) {
        for (xml_node c : parent.children()) {
            std::string n = c.name();
            if (n == "w:r") run(c, p, base, link);
            else if (n == "w:hyperlink") {
                std::wstring l;
                const char *id = c.attribute("r:id").value();
                if (*id) {
                    const RelInfo *r = rel(id);
                    if (r && r->external) l = wide(r->target);
                }
                inlines(c, p, base, l.empty() ? link : l);
            } else if (n == "w:ins" || n == "w:moveTo") {
                lost(L"Tracked changes (they are accepted)");
                inlines(c, p, base, link);
            } else if (n == "w:del" || n == "w:moveFrom") lost(L"Tracked changes (they are accepted)");
            else if (n == "w:smartTag" || n == "w:customXml" || n == "w:dir" || n == "w:bdo") inlines(c, p, base, link);
            else if (n == "w:sdt") inlines(c.child("w:sdtContent"), p, base, link);
            else if (n == "w:fldSimple") {
                std::wstring ins = wide(c.attribute("w:instr").value());
                std::wstring l = hyperlinkTarget(ins);
                if (l.empty() && ins.find(L"HYPERLINK") == std::wstring::npos) lost(L"Fields such as page numbers and tables of contents (their current text is kept)");
                inlines(c, p, base, l.empty() ? link : l);
            } else if (n == "m:oMath" || n == "m:oMathPara") {
                lost(L"Equations (shown as plain text)");
                MathText mt;
                c.traverse(mt);
                addText(p, mt.t, base, link);
            } else if (n == "w:commentRangeStart") lost(L"Comments");
        }
    }

    // ---------- paragraphs ----------
    Para para(xml_node p, const TblCtx *tc, bool &contextual) {
        Para out;
        xml_node pPr = p.child("w:pPr");
        std::string sid = pPr.child("w:pStyle").attribute("w:val").value();
        if (sid.empty() || !st.count(sid)) sid = defPara;
        ParaFmt pf = defP;
        CharFmt cf = defC;
        std::string numId;
        int ilvl = 0;
        contextual = false;
        auto table = [&] {
            if (!tc) return;
            for (xml_node n : tc->pPr) applyPPr(pf, n, &contextual);
            for (xml_node n : tc->rPr) applyRPr(cf, n);
        };
        // Inside tables the table style beats Normal but not other paragraph styles.
        if (tc && sid == defPara) { paraStyle(sid, pf, cf, &contextual, &numId, &ilvl); table(); }
        else { table(); paraStyle(sid, pf, cf, &contextual, &numId, &ilvl); }
        bool hn = false, hl = false;
        readNumPr(pPr, numId, ilvl, hn, hl);
        if (!numId.empty() && numId != "0") {
            if (const Lvl *lv = level(numId, ilvl)) {
                applyPPr(pf, lv->pPr, nullptr);
                if (!lv->none) {
                    pf.list = lv->kind;
                    pf.listLevel = ilvl;
                    pf.listSuffix = lv->suffix;
                    int num = nextNumber(numId, ilvl, *lv);
                    pf.listNum = lv->kind == L_BULLET ? 1 : num;
                }
            }
        }
        applyPPr(pf, pPr, &contextual);
        if (pPr.child("w:pBdr") || pPr.child("w:shd")) lost(L"Paragraph borders and shading");
        auto si = styleIdx.find(sid);
        pf.style = si == styleIdx.end() ? 0 : si->second;
        if (breakBeforeNext) { pf.pageBreakBefore = true; breakBeforeNext = false; }
        out.p = pf;
        out.mark = cf;
        applyRPr(out.mark, pPr.child("w:rPr"));
        inlines(p, out, cf, L"");
        if (xml_node sp = pPr.child("w:sectPr")) {
            std::string t = sp.child("w:type").attribute("w:val").value();
            if (t != "continuous") breakBeforeNext = true;
            lost(L"Section breaks (they become page breaks)");
        }
        return out;
    }

    // Word ignores space between paragraphs of the same style when they ask for contextual spacing.
    static void contextualPass(std::vector<Block> &out, size_t from, const std::vector<std::pair<size_t, bool>> &ctx) {
        for (size_t k = 1; k < ctx.size(); k++) {
            size_t a = ctx[k - 1].first, b = ctx[k].first;
            if (a < from || b != a + 1 || out[a].isTable || out[b].isTable) continue;
            Para &x = out[a].para, &y = out[b].para;
            if (x.p.style != y.p.style) continue;
            if (ctx[k - 1].second) x.p.after = 0;
            if (ctx[k].second) y.p.before = 0;
        }
    }

    // ---------- tables ----------
    void readBorders(xml_node b, Border *arr) {   // top, left, bottom, right, insideH, insideV
        static const char *names[6][2] = {{"w:top", nullptr}, {"w:left", "w:start"}, {"w:bottom", nullptr}, {"w:right", "w:end"}, {"w:insideH", nullptr}, {"w:insideV", nullptr}};
        if (!b) return;
        for (int i = 0; i < 6; i++) {
            xml_node e = b.child(names[i][0]);
            if (!e && names[i][1]) e = b.child(names[i][1]);
            if (!e) continue;
            std::string v = e.attribute("w:val").value();
            Border x;
            if (v != "nil" && v != "none" && !v.empty()) {
                x.sz = std::max(2, ival(e, "w:sz", 4));
                x.color = hexColor(e.attribute("w:color").value());
            }
            arr[i] = x;
        }
    }
    void table(xml_node tbl, std::vector<Block> &out, int depth) {
        if (depth > 0) {   // nested table: keep its text as paragraphs of the outer cell
            lost(L"Tables inside tables (their text is kept)");
            for (xml_node tr : tbl.children("w:tr"))
                for (xml_node tc : tr.children("w:tc")) body(tc, out, depth + 1, nullptr);
            return;
        }
        xml_node tblPr = tbl.child("w:tblPr");
        std::string sid = tblPr.child("w:tblStyle").attribute("w:val").value();
        if (sid.empty()) sid = defTable;
        auto ch = chain(sid);
        Border tb[6];
        int gap = 108, ind = 0, jc = 0, rowBand = 1, colBand = 1;
        auto readTblPr = [&](xml_node t) {
            if (!t) return;
            readBorders(t.child("w:tblBorders"), tb);
            xml_node m = t.child("w:tblCellMar");
            xml_node ml = m.child("w:left") ? m.child("w:left") : m.child("w:start");
            if (ml) gap = ival(ml, "w:w", gap);
            if (t.child("w:tblInd")) ind = ival(t.child("w:tblInd"), "w:w");
            if (t.child("w:jc")) {
                std::string v = t.child("w:jc").attribute("w:val").value();
                jc = v == "center" ? 1 : v == "right" || v == "end" ? 2 : 0;
            }
            if (t.child("w:tblStyleRowBandSize")) rowBand = std::max(1, ival(t.child("w:tblStyleRowBandSize"), "w:val", 1));
            if (t.child("w:tblStyleColBandSize")) colBand = std::max(1, ival(t.child("w:tblStyleColBandSize"), "w:val", 1));
        };
        for (auto *s : ch) readTblPr(s->tblPr);
        readTblPr(tblPr);
        // which conditional formats apply (tblLook)
        xml_node look = tblPr.child("w:tblLook");
        bool firstRow = true, lastRow = false, firstCol = true, lastCol = false, hBand = true, vBand = false;
        if (look) {
            if (look.attribute("w:val")) {
                unsigned v = (unsigned)strtoul(look.attribute("w:val").value(), nullptr, 16);
                firstRow = v & 0x20; lastRow = v & 0x40; firstCol = v & 0x80; lastCol = v & 0x100;
                hBand = !(v & 0x200); vBand = !(v & 0x400);
            }
            auto flag = [&](const char *a, bool &f) { if (look.attribute(a)) f = look.attribute(a).as_bool() || !strcmp(look.attribute(a).value(), "1"); };
            flag("w:firstRow", firstRow); flag("w:lastRow", lastRow); flag("w:firstColumn", firstCol); flag("w:lastColumn", lastCol);
            bool noH = !hBand, noV = !vBand;
            flag("w:noHBand", noH); flag("w:noVBand", noV);
            hBand = !noH; vBand = !noV;
        }
        std::vector<int> grid;
        for (xml_node g : tbl.child("w:tblGrid").children("w:gridCol")) grid.push_back(std::max(0, ival(g, "w:w")));
        std::vector<xml_node> trs;
        for (xml_node c : tbl.children()) {
            if (named(c, "w:tr")) trs.push_back(c);
            else if (named(c, "w:sdt"))
                for (xml_node t : c.child("w:sdtContent").children("w:tr")) trs.push_back(t);
        }
        // grid fallback: widths from the first row's cells
        int ncols = (int)grid.size();
        if (!trs.empty()) {
            int n = 0;
            for (xml_node tc : trs[0].children("w:tc")) n += std::max(1, ival(tc.child("w:tcPr").child("w:gridSpan"), "w:val", 1));
            if (ncols < n || std::all_of(grid.begin(), grid.end(), [](int w) { return w == 0; })) {
                grid.assign(std::max(n, 1), 0);
                int k = 0;
                for (xml_node tc : trs[0].children("w:tc")) {
                    int span = std::max(1, ival(tc.child("w:tcPr").child("w:gridSpan"), "w:val", 1));
                    int w = ival(tc.child("w:tcPr").child("w:tcW"), "w:w");
                    for (int s = 0; s < span && k < (int)grid.size(); s++, k++) grid[k] = w > 0 ? w / span : 0;
                }
                int text = d.sect.w - d.sect.left - d.sect.right;
                for (auto &w : grid) if (w <= 0) w = text / (int)grid.size();
            }
            ncols = (int)grid.size();
        }
        std::vector<int> cum(1, 0);
        for (int w : grid) cum.push_back(cum.back() + w);
        Block blk;
        blk.isTable = true;
        int left = d.keep.compat15 ? ind : ind - gap;
        int nrows = (int)trs.size(), headerRows = firstRow ? 1 : 0;
        for (int r = 0; r < nrows; r++) {
            xml_node tr = trs[r];
            xml_node trPr = tr.child("w:trPr");
            Row row;
            row.gap = gap;
            row.align = jc;
            row.left = left;
            if (xml_node h = trPr.child("w:trHeight")) {
                int v = ival(h, "w:val");
                row.height = !strcmp(h.attribute("w:hRule").value(), "exact") ? -v : v;
            }
            row.header = trPr.child("w:tblHeader") && on(trPr.child("w:tblHeader"));
            int col = ival(trPr.child("w:gridBefore"), "w:val");
            col = std::min(col, ncols);
            row.left = left + cum[col];
            std::vector<xml_node> tcs;
            for (xml_node c : tr.children()) {
                if (named(c, "w:tc")) tcs.push_back(c);
                else if (named(c, "w:sdt"))
                    for (xml_node t : c.child("w:sdtContent").children("w:tc")) tcs.push_back(t);
            }
            for (xml_node tc : tcs) {
                xml_node tcPr = tc.child("w:tcPr");
                int span = std::max(1, ival(tcPr.child("w:gridSpan"), "w:val", 1));
                int c0 = col, c1 = std::min(ncols, col + span);
                if (c1 <= c0) c1 = c0 + 1;
                col = c1;
                Cell cell;
                cell.right = left + (c1 < (int)cum.size() ? cum[c1] : cum.back() + 1440);
                if (xml_node vm = tcPr.child("w:vMerge")) cell.vmerge = !strcmp(vm.attribute("w:val").value(), "restart") ? 1 : 2;
                std::string va = tcPr.child("w:vAlign").attribute("w:val").value();
                cell.valign = va == "center" ? 1 : va == "bottom" ? 2 : 0;
                // borders from the table, by position
                cell.border[0] = r == 0 ? tb[0] : tb[4];
                cell.border[2] = r == nrows - 1 ? tb[2] : tb[4];
                cell.border[1] = c0 == 0 ? tb[1] : tb[5];
                cell.border[3] = c1 >= ncols ? tb[3] : tb[5];
                // conditional formatting, lowest priority first
                std::vector<std::string> conds;
                if (vBand && !(firstCol && c0 == 0) && !(lastCol && c1 >= ncols)) conds.push_back(((c0 - (firstCol ? 1 : 0)) / colBand) % 2 == 0 ? "band1Vert" : "band2Vert");
                if (hBand && r >= headerRows && !(lastRow && r == nrows - 1)) conds.push_back(((r - headerRows) / rowBand) % 2 == 0 ? "band1Horz" : "band2Horz");
                if (firstCol && c0 == 0) conds.push_back("firstCol");
                if (lastCol && c1 >= ncols) conds.push_back("lastCol");
                if (firstRow && r == 0) conds.push_back("firstRow");
                if (lastRow && r == nrows - 1) conds.push_back("lastRow");
                TblCtx ctx;
                auto cellPr = [&](xml_node tcp) {
                    if (!tcp) return;
                    uint32_t fill = hexColor(tcp.child("w:shd").attribute("w:fill").value());
                    if (tcp.child("w:shd")) cell.shade = fill;
                    Border cb[6] = {cell.border[0], cell.border[1], cell.border[2], cell.border[3], {}, {}};
                    readBorders(tcp.child("w:tcBorders"), cb);
                    for (int i = 0; i < 4; i++) cell.border[i] = cb[i];
                };
                for (auto *s : ch) {
                    if (s->pPr) ctx.pPr.push_back(s->pPr);
                    if (s->rPr) ctx.rPr.push_back(s->rPr);
                    cellPr(s->tcPr);
                }
                for (auto &cond : conds)
                    for (auto *s : ch)
                        for (xml_node sp : s->node.children("w:tblStylePr")) {
                            if (cond != sp.attribute("w:type").value()) continue;
                            if (sp.child("w:pPr")) ctx.pPr.push_back(sp.child("w:pPr"));
                            if (sp.child("w:rPr")) ctx.rPr.push_back(sp.child("w:rPr"));
                            cellPr(sp.child("w:tcPr"));
                        }
                cellPr(tcPr);
                std::vector<Block> content;
                body(tc, content, depth + 1, &ctx);
                for (auto &b : content)
                    if (!b.isTable) cell.paras.push_back(std::move(b.para));
                if (cell.paras.empty()) {
                    Para p;
                    p.p = defP;
                    p.mark = defC;
                    cell.paras.push_back(p);
                }
                row.cells.push_back(std::move(cell));
            }
            if (!row.cells.empty()) blk.rows.push_back(std::move(row));
        }
        if (!blk.rows.empty()) out.push_back(std::move(blk));
    }

    // ---------- body ----------
    void body(xml_node container, std::vector<Block> &out, int depth, const TblCtx *tc) {
        size_t from = out.size();
        std::vector<std::pair<size_t, bool>> ctx;
        for (xml_node c : container.children()) {
            std::string n = c.name();
            if (n == "w:p") {
                Block b;
                bool contextual = false;
                b.para = para(c, tc, contextual);
                ctx.push_back({out.size(), contextual});
                out.push_back(std::move(b));
            } else if (n == "w:tbl") table(c, out, depth);
            else if (n == "w:sdt") body(c.child("w:sdtContent"), out, depth, tc);
            else if (n == "w:customXml") body(c, out, depth, tc);
            else if (n == "w:altChunk") lost(L"Embedded documents");
        }
        contextualPass(out, from, ctx);
    }
    void section(xml_node s) {
        xml_node sz = s.child("w:pgSz"), m = s.child("w:pgMar");
        if (sz) {
            d.sect.w = ival(sz, "w:w", d.sect.w);
            d.sect.h = ival(sz, "w:h", d.sect.h);
            d.sect.landscape = !strcmp(sz.attribute("w:orient").value(), "landscape");
        }
        if (m) {
            d.sect.top = std::abs(ival(m, "w:top", d.sect.top));
            d.sect.bottom = std::abs(ival(m, "w:bottom", d.sect.bottom));
            d.sect.left = ival(m, "w:left", ival(m, "w:start", d.sect.left));
            d.sect.right = ival(m, "w:right", ival(m, "w:end", d.sect.right));
            d.sect.header = ival(m, "w:header", d.sect.header);
            d.sect.footer = ival(m, "w:footer", d.sect.footer);
            d.sect.gutter = ival(m, "w:gutter", d.sect.gutter);
        }
        if (ival(s.child("w:cols"), "w:num", 1) > 1) lost(L"Multiple text columns");
        if (s.child("w:headerReference") || s.child("w:footerReference")) d.kept.push_back(L"Headers and footers");
        d.keep.sectPr = nodeXml(s);
    }

    // ---------- package parts kept verbatim ----------
    void keepParts() {
        static const std::set<std::string> drop = {
            "image", "hyperlink", "chart", "diagramData", "diagramLayout", "diagramQuickStyle", "diagramColors",
            "diagramDrawing", "oleObject", "package", "comments", "commentsExtended", "commentsIds", "commentsExtensible",
            "numbering", "styles", "video", "audio", "media", "vbaProject", "control", "keyMapCustomizations",
            "attachedToolbars", "aFChunk", "people"};
        std::set<std::string> own = {lower(docPath)};
        std::function<void(const std::string &)> keep = [&](const std::string &part) {
            if (own.count(lower(part)) || d.keep.parts.count(part)) return;
            const std::string *b = findPart(files, part);
            if (!b) return;
            d.keep.parts[part] = *b;
            std::string rp = relsPathOf(part);
            if (const std::string *rb = findPart(files, rp)) {
                d.keep.parts[rp] = *rb;
                for (auto &r : readRels(files, part))
                    if (!r.external) keep(r.target);
            }
        };
        for (auto &r : rels) {
            if (drop.count(r.type)) {
                if (r.type == "vbaProject") lost(L"Macros");
                continue;
            }
            DocxKeep::Rel k{r.id, "", r.raw, r.external};
            d.keep.rels.push_back(k);
            if (!r.external) keep(r.target);
        }
        // remember full type URIs of kept relationships
        if (const std::string *s = findPart(files, relsPathOf(docPath))) {
            xml_document x;
            if (x.load_buffer(s->data(), s->size()))
                for (xml_node r : x.document_element().children("Relationship"))
                    for (auto &k : d.keep.rels)
                        if (k.id == r.attribute("Id").value()) k.type = r.attribute("Type").value();
        }
        if (const std::string *s = findPart(files, "_rels/.rels")) {
            d.keep.parts["_rels/.rels"] = *s;
            for (auto &r : readRels(files, ""))
                if (!r.external && r.type != "officeDocument") keep(r.target);
        }
        if (const std::string *s = findPart(files, "[Content_Types].xml")) {
            xml_document x;
            if (x.load_buffer(s->data(), s->size())) {
                for (xml_node n : x.document_element().children("Default")) d.keep.defaults.push_back(nodeXml(n));
                for (xml_node n : x.document_element().children("Override")) {
                    std::string pn = n.attribute("PartName").value();
                    if (!pn.empty() && pn[0] == '/') pn = pn.substr(1);
                    for (auto &kv : d.keep.parts)
                        if (lower(kv.first) == lower(pn)) { d.keep.overrides.push_back(nodeXml(n)); break; }
                }
            }
        }
    }

    bool load(std::wstring &err) {
        for (auto &r : readRels(files, ""))
            if (r.type == "officeDocument") docPath = r.target;
        if (docPath.empty()) docPath = "word/document.xml";
        const std::string *s = findPart(files, docPath);
        if (!s || !parseXml(docX, *s)) { err = L"This file is not a Word document, or it is damaged."; return false; }
        d.keep = DocxKeep();
        d.keep.active = true;
        d.keep.docPath = docPath;
        rels = readRels(files, docPath);
        for (auto &r : rels)
            if (r.type == "settings")
                if (const std::string *ss = findPart(files, r.target)) {
                    xml_document sx;
                    if (parseXml(sx, *ss)) {
                        int mode = 12;
                        for (xml_node c : sx.document_element().child("w:compat").children("w:compatSetting"))
                            if (!strcmp(c.attribute("w:name").value(), "compatibilityMode")) mode = ival(c, "w:val", 12);
                        d.keep.compat15 = mode >= 15;
                    }
                }
        loadTheme();
        loadStyles();
        loadNumbering();
        xml_node bodyNode = docX.document_element().child("w:body");
        if (xml_node sp = bodyNode.child("w:sectPr")) section(sp);   // page size first: tables need it
        body(bodyNode, d.blocks, 0, nullptr);
        if (d.blocks.empty() || d.blocks.back().isTable) {
            Block b;
            b.para.p = d.styles[0].p;
            b.para.mark = d.styles[0].c;
            d.blocks.push_back(b);
        }
        keepParts();
        return true;
    }
};

}   // namespace

bool readDocxBytes(const std::string &zip, Doc &d, std::wstring &err) {
    Files f;
    if (!unzip(zip, f)) { err = L"This file is not a Word document, or it is damaged."; return false; }
    d = Doc();
    Loader L(d, f);
    return L.load(err);
}

bool loadDocx(const std::wstring &path, Doc &d, std::wstring &err) {
    std::string bytes;
    if (!readFile(path, bytes)) { err = L"The file could not be opened."; return false; }
    return readDocxBytes(bytes, d, err);
}

// ======================= writer =======================
namespace {

static std::string esc(const std::wstring &w) {
    std::string s = utf8(w), o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        default:
            if ((unsigned char)c < 0x20 && c != '\t' && c != '\n' && c != '\r') break;
            o += c;
        }
    }
    return o;
}
static std::string escA(const std::string &s) { return esc(wide(s)); }
static std::string I(int v) { return std::to_string(v); }

static const char *W_NS =
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"";

struct ListInst {
    int id = 0;
    bool bullet = false;
    int kind[9] = {}, start[9] = {}, count[9] = {}, suffix[9] = {};
    bool used[9] = {}, set[9] = {};
};

struct Writer {
    const Doc &d;
    std::string body;
    std::vector<std::string> rels;     // <Relationship .../> elements we add
    std::vector<std::pair<std::string, std::string>> media;   // part name, bytes
    std::map<int, std::string> imageRel;
    std::map<std::wstring, std::string> linkRel;
    std::vector<ListInst> lists;
    int curNum = -1, curBul = -1, relN = 0, picN = 0;
    int absBase = 0, numBase = 1;

    explicit Writer(const Doc &doc) : d(doc) {}

    std::string addRel(const std::string &type, const std::string &target, bool external) {
        std::string id = "rSk" + I(++relN);
        rels.push_back("<Relationship Id=\"" + id + "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/" + type +
                       "\" Target=\"" + escA(target) + "\"" + (external ? " TargetMode=\"External\"" : "") + "/>");
        return id;
    }

    // ---------- runs ----------
    std::string rPr(const CharFmt &f, const CharFmt &s) {
        std::string o = "<w:rPr>";
        std::string fn = esc(f.font);
        o += "<w:rFonts w:ascii=\"" + fn + "\" w:hAnsi=\"" + fn + "\" w:cs=\"" + fn + "\"/>";
        auto tog = [&](const char *tag, bool v, bool sv) {
            if (v) o += std::string("<w:") + tag + "/>";
            else if (sv) o += std::string("<w:") + tag + " w:val=\"0\"/>";
        };
        tog("b", f.b, s.b);
        tog("i", f.i, s.i);
        tog("caps", f.caps, s.caps);
        tog("smallCaps", f.smallCaps, s.smallCaps);
        tog("strike", f.strike, s.strike);
        tog("dstrike", f.dstrike, s.dstrike);
        tog("vanish", f.hidden, s.hidden);
        if (f.color != AUTO) o += "<w:color w:val=\"" + hex6(f.color) + "\"/>";
        else if (s.color != AUTO) o += "<w:color w:val=\"auto\"/>";
        if (f.spacing || s.spacing) o += "<w:spacing w:val=\"" + I(f.spacing) + "\"/>";
        o += "<w:sz w:val=\"" + I(f.hps) + "\"/><w:szCs w:val=\"" + I(f.hps) + "\"/>";
        const char *hl = nullptr;
        if (f.highlight != AUTO)
            for (auto &h : HIGHLIGHTS)
                if (h.rgb == f.highlight) hl = h.name;
        if (hl) o += std::string("<w:highlight w:val=\"") + hl + "\"/>";
        static const char *us[] = {"none", "single", "double", "thick", "dotted", "dash", "wave", "words"};
        if (f.u != U_NONE || s.u != U_NONE) o += std::string("<w:u w:val=\"") + us[f.u] + "\"/>";
        if (f.highlight != AUTO && !hl) o += "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"" + hex6(f.highlight) + "\"/>";
        if (f.va) o += std::string("<w:vertAlign w:val=\"") + (f.va == 1 ? "superscript" : "subscript") + "\"/>";
        return o + "</w:rPr>";
    }
    std::string textRun(const std::wstring &t, const std::string &props) {
        std::string o = "<w:r>" + props;
        std::wstring seg;
        auto flush = [&] {
            if (seg.empty()) return;
            o += "<w:t xml:space=\"preserve\">" + esc(seg) + "</w:t>";
            seg.clear();
        };
        for (wchar_t c : t) {
            const char *tag = nullptr;
            switch (c) {
            case L'\t': tag = "<w:tab/>"; break;
            case L'\v': case L'\n': case L'\r': tag = "<w:br/>"; break;
            case L'\f': tag = "<w:br w:type=\"page\"/>"; break;
            case 0x2011: tag = "<w:noBreakHyphen/>"; break;
            case 0x00AD: tag = "<w:softHyphen/>"; break;
            }
            if (tag) { flush(); o += tag; }
            else seg += c;
        }
        flush();
        return o + "</w:r>";
    }
    std::string imageRun(int idx, const std::string &props) {
        const Image &im = d.images[idx];
        auto it = imageRel.find(idx);
        if (it == imageRel.end()) {
            std::string name = "media/skimage" + I((int)media.size() + 1) + "." + im.ext;
            media.push_back({"word/" + name, im.data});
            it = imageRel.emplace(idx, addRel("image", name, false)).first;
        }
        long long cx = (long long)im.cx * 635, cy = (long long)im.cy * 635;
        std::string id = I(++picN), ext = "cx=\"" + std::to_string(cx) + "\" cy=\"" + std::to_string(cy) + "\"";
        return "<w:r>" + props + "<w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\" "
               "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">"
               "<wp:extent " + ext + "/><wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/>"
               "<wp:docPr id=\"" + id + "\" name=\"Picture " + id + "\"" + (im.alt.empty() ? "" : " descr=\"" + escA(im.alt) + "\"") + "/>"
               "<wp:cNvGraphicFramePr><a:graphicFrameLocks xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
               "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
               "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
               "<pic:pic xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
               "<pic:nvPicPr><pic:cNvPr id=\"" + id + "\" name=\"Picture " + id + "\"/><pic:cNvPicPr/></pic:nvPicPr>"
               "<pic:blipFill><a:blip r:embed=\"" + it->second + "\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
               "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext " + ext + "/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
               "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>";
    }

    // ---------- lists ----------
    int listFor(const ParaFmt &p) {
        int L = std::clamp(p.listLevel, 0, 8);
        if (p.list == L_BULLET) {
            if (curBul < 0) {
                ListInst li;
                li.id = (int)lists.size();
                li.bullet = true;
                lists.push_back(li);
                curBul = li.id;
            }
            return curBul;
        }
        bool ok = false;
        if (curNum >= 0) {
            ListInst &li = lists[curNum];
            if (!li.used[L]) ok = true;
            else if (li.kind[L] == p.list && li.suffix[L] == p.listSuffix)
                ok = li.set[L] ? p.listNum == li.count[L] + 1 : p.listNum == li.start[L];
        }
        if (!ok) {
            ListInst li;
            li.id = (int)lists.size();
            lists.push_back(li);
            curNum = li.id;
        }
        ListInst &li = lists[curNum];
        if (!li.used[L]) {
            li.used[L] = true;
            li.kind[L] = p.list;
            li.suffix[L] = p.listSuffix;
            li.start[L] = p.listNum;
        }
        li.count[L] = p.listNum;
        li.set[L] = true;
        for (int k = L + 1; k < 9; k++) li.set[k] = false;
        return curNum;
    }
    std::string numberingXml() {
        std::string abstracts, nums;
        for (auto &li : lists) {
            int aid = absBase + li.id, nid = numBase + li.id;
            std::string a = "<w:abstractNum w:abstractNumId=\"" + I(aid) + "\"><w:multiLevelType w:val=\"hybridMultilevel\"/>";
            for (int L = 0; L < 9; L++) {
                a += "<w:lvl w:ilvl=\"" + I(L) + "\">";
                if (li.bullet) {
                    static const char *chars[3] = {"\xEF\x82\xB7", "o", "\xEF\x82\xA7"};
                    static const char *fonts[3] = {"Symbol", "Courier New", "Wingdings"};
                    a += "<w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"" + std::string(chars[L % 3]) + "\"/><w:lvlJc w:val=\"left\"/>"
                         "<w:pPr><w:ind w:left=\"" + I(720 * (L + 1)) + "\" w:hanging=\"360\"/></w:pPr>"
                         "<w:rPr><w:rFonts w:ascii=\"" + fonts[L % 3] + "\" w:hAnsi=\"" + fonts[L % 3] + "\" w:hint=\"default\"/></w:rPr>";
                } else {
                    static const int defaults[3] = {L_DECIMAL, L_LOWERLETTER, L_LOWERROMAN};
                    int kind = li.used[L] ? li.kind[L] : defaults[L % 3];
                    static const char *fmts[] = {"none", "bullet", "decimal", "lowerLetter", "upperLetter", "lowerRoman", "upperRoman"};
                    std::string n = "%" + I(L + 1);
                    int sfx = li.used[L] ? li.suffix[L] : LS_PERIOD;
                    std::string text = sfx == LS_PAREN ? n + ")" : sfx == LS_PARENS ? "(" + n + ")" : sfx == LS_PLAIN ? n : n + ".";
                    a += "<w:start w:val=\"" + I(li.used[L] ? std::max(0, li.start[L]) : 1) + "\"/><w:numFmt w:val=\"" + fmts[kind] + "\"/>"
                         "<w:lvlText w:val=\"" + text + "\"/><w:lvlJc w:val=\"" + (kind == L_LOWERROMAN || kind == L_UPPERROMAN ? "right" : "left") + "\"/>"
                         "<w:pPr><w:ind w:left=\"" + I(720 * (L + 1)) + "\" w:hanging=\"360\"/></w:pPr>";
                }
                a += "</w:lvl>";
            }
            abstracts += a + "</w:abstractNum>";
            nums += "<w:num w:numId=\"" + I(nid) + "\"><w:abstractNumId w:val=\"" + I(aid) + "\"/></w:num>";
        }
        if (!d.keep.numbering.empty()) {
            xml_document x;
            if (parseXml(x, d.keep.numbering)) {
                xml_node root = x.document_element();
                xml_document frag;
                std::string wrapped = std::string("<x ") + W_NS + ">" + abstracts + nums + "</x>";
                frag.load_buffer(wrapped.data(), wrapped.size());
                xml_node firstNum = root.child("w:num"), cleanup = root.child("w:numIdMacAtCleanup");
                for (xml_node n : frag.document_element().children()) {
                    if (!strcmp(n.name(), "w:abstractNum")) {
                        if (firstNum) root.insert_copy_before(n, firstNum);
                        else if (cleanup) root.insert_copy_before(n, cleanup);
                        else root.append_copy(n);
                    } else {
                        if (cleanup) root.insert_copy_before(n, cleanup);
                        else root.append_copy(n);
                    }
                }
                return docXml(x);
            }
        }
        return std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:numbering ") + W_NS + ">" + abstracts + nums + "</w:numbering>";
    }
    void computeIdBases() {
        if (d.keep.numbering.empty()) return;
        xml_document x;
        if (!parseXml(x, d.keep.numbering)) return;
        for (xml_node a : x.document_element().children("w:abstractNum")) absBase = std::max(absBase, ival(a, "w:abstractNumId") + 1);
        for (xml_node n : x.document_element().children("w:num")) numBase = std::max(numBase, ival(n, "w:numId") + 1);
    }

    // ---------- paragraphs ----------
    std::string pPr(const Para &p) {
        const StyleDef &sd = d.styles[std::clamp(p.p.style, 0, (int)d.styles.size() - 1)];
        const ParaFmt &f = p.p;
        std::string o = "<w:pPr>";
        if (p.p.style > 0) o += "<w:pStyle w:val=\"" + escA(sd.id) + "\"/>";
        auto tog = [&](const char *tag, bool v, bool sv) {
            if (v) o += std::string("<w:") + tag + "/>";
            else if (sv) o += std::string("<w:") + tag + " w:val=\"0\"/>";
        };
        tog("keepNext", f.keepNext, sd.p.keepNext);
        tog("keepLines", f.keepLines, sd.p.keepLines);
        tog("pageBreakBefore", f.pageBreakBefore, sd.p.pageBreakBefore);
        if (f.list != L_NONE) {
            int li = listFor(f);
            o += "<w:numPr><w:ilvl w:val=\"" + I(std::clamp(f.listLevel, 0, 8)) + "\"/><w:numId w:val=\"" + I(numBase + li) + "\"/></w:numPr>";
        } else {
            auto it = d.keep.styleHasNumbering.find(sd.id);
            if (it != d.keep.styleHasNumbering.end() && it->second) o += "<w:numPr><w:numId w:val=\"0\"/></w:numPr>";
        }
        if (!f.tabs.empty() || !sd.p.tabs.empty()) {
            o += "<w:tabs>";
            static const char *al[] = {"left", "center", "right", "decimal"}, *ld[] = {"none", "dot", "hyphen", "underscore"};
            for (auto &t : sd.p.tabs)
                if (std::none_of(f.tabs.begin(), f.tabs.end(), [&](const TabStop &x) { return x.pos == t.pos; }))
                    o += "<w:tab w:val=\"clear\" w:pos=\"" + I(t.pos) + "\"/>";
            for (auto &t : f.tabs) {
                o += std::string("<w:tab w:val=\"") + al[t.align & 3] + "\"";
                if (t.leader) o += std::string(" w:leader=\"") + ld[t.leader & 3] + "\"";
                o += " w:pos=\"" + I(t.pos) + "\"/>";
            }
            o += "</w:tabs>";
        }
        static const char *rules[] = {"auto", "exact", "atLeast"};
        o += "<w:spacing w:before=\"" + I(f.before) + "\" w:after=\"" + I(f.after) + "\" w:line=\"" + I(std::max(1, f.line)) + "\" w:lineRule=\"" + rules[f.lineRule % 3] + "\"/>";
        o += "<w:ind w:left=\"" + I(f.left) + "\" w:right=\"" + I(f.right) + "\" " + (f.first < 0 ? "w:hanging=\"" + I(-f.first) : "w:firstLine=\"" + I(f.first)) + "\"/>";
        static const char *jc[] = {"left", "center", "right", "both"};
        o += std::string("<w:jc w:val=\"") + jc[f.align & 3] + "\"/>";
        o += rPr(p.mark, sd.c);
        return o + "</w:pPr>";
    }
    void para(const Para &p) {
        const CharFmt &sc = d.styles[std::clamp(p.p.style, 0, (int)d.styles.size() - 1)].c;
        body += "<w:p>" + pPr(p);
        size_t i = 0;
        while (i < p.runs.size()) {
            const std::wstring &link = p.runs[i].link;
            size_t j = i;
            while (j < p.runs.size() && p.runs[j].link == link) j++;
            std::string inner;
            for (size_t k = i; k < j; k++) {
                const Run &r = p.runs[k];
                std::string props = rPr(r.f, sc);
                inner += r.image >= 0 && r.image < (int)d.images.size() ? imageRun(r.image, props) : textRun(r.text, props);
            }
            if (!link.empty()) {
                auto it = linkRel.find(link);
                if (it == linkRel.end()) it = linkRel.emplace(link, addRel("hyperlink", utf8(link), true)).first;
                body += "<w:hyperlink r:id=\"" + it->second + "\" w:history=\"1\">" + inner + "</w:hyperlink>";
            } else body += inner;
            i = j;
        }
        body += "</w:p>";
    }
    static std::string borderXml(const char *side, const Border &b) {
        if (b.sz <= 0) return std::string("<w:") + side + " w:val=\"nil\"/>";
        return std::string("<w:") + side + " w:val=\"single\" w:sz=\"" + I(b.sz) + "\" w:space=\"0\" w:color=\"" + (b.color == AUTO ? "auto" : hex6(b.color)) + "\"/>";
    }
    void table(const Block &b) {
        // grid: every distinct cell edge across all rows
        std::vector<int> edges;
        for (auto &r : b.rows) {
            edges.push_back(r.left);
            for (auto &c : r.cells) edges.push_back(c.right);
        }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        auto edgeIndex = [&](int x) { return (int)(std::lower_bound(edges.begin(), edges.end(), x) - edges.begin()); };
        const Row &r0 = b.rows[0];
        int gap = r0.gap, left = edges.empty() ? 0 : edges[0];
        int ind = d.keep.compat15 ? left : left + gap;
        body += "<w:tbl><w:tblPr><w:tblW w:w=\"0\" w:type=\"auto\"/>";
        if (r0.align) body += std::string("<w:jc w:val=\"") + (r0.align == 1 ? "center" : "right") + "\"/>";
        body += "<w:tblInd w:w=\"" + I(ind) + "\" w:type=\"dxa\"/><w:tblLayout w:type=\"fixed\"/>"
                "<w:tblCellMar><w:left w:w=\"" + I(gap) + "\" w:type=\"dxa\"/><w:right w:w=\"" + I(gap) + "\" w:type=\"dxa\"/></w:tblCellMar>"
                "<w:tblLook w:val=\"04A0\" w:firstRow=\"1\" w:lastRow=\"0\" w:firstColumn=\"1\" w:lastColumn=\"0\" w:noHBand=\"0\" w:noVBand=\"1\"/></w:tblPr><w:tblGrid>";
        for (size_t k = 1; k < edges.size(); k++) body += "<w:gridCol w:w=\"" + I(edges[k] - edges[k - 1]) + "\"/>";
        body += "</w:tblGrid>";
        for (auto &r : b.rows) {
            body += "<w:tr>";
            int before = edgeIndex(r.left);
            std::string trPr;
            if (before > 0) trPr += "<w:gridBefore w:val=\"" + I(before) + "\"/>";
            if (r.height) trPr += "<w:trHeight w:val=\"" + I(std::abs(r.height)) + "\"" + (r.height < 0 ? " w:hRule=\"exact\"" : "") + "/>";
            if (r.header) trPr += "<w:tblHeader/>";
            if (r.align) trPr += std::string("<w:jc w:val=\"") + (r.align == 1 ? "center" : "right") + "\"/>";
            if (!trPr.empty()) body += "<w:trPr>" + trPr + "</w:trPr>";
            int x = r.left;
            for (auto &c : r.cells) {
                int a = edgeIndex(x), z = edgeIndex(c.right);
                body += "<w:tc><w:tcPr><w:tcW w:w=\"" + I(std::max(0, c.right - x)) + "\" w:type=\"dxa\"/>";
                if (z - a > 1) body += "<w:gridSpan w:val=\"" + I(z - a) + "\"/>";
                if (c.vmerge == 1) body += "<w:vMerge w:val=\"restart\"/>";
                else if (c.vmerge == 2) body += "<w:vMerge/>";
                body += "<w:tcBorders>" + borderXml("top", c.border[0]) + borderXml("left", c.border[1]) + borderXml("bottom", c.border[2]) + borderXml("right", c.border[3]) + "</w:tcBorders>";
                if (c.shade != AUTO) body += "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"" + hex6(c.shade) + "\"/>";
                if (c.valign) body += std::string("<w:vAlign w:val=\"") + (c.valign == 1 ? "center" : "bottom") + "\"/>";
                body += "</w:tcPr>";
                if (c.paras.empty()) body += "<w:p/>";
                for (auto &p : c.paras) para(p);
                body += "</w:tc>";
                x = c.right;
            }
            body += "</w:tr>";
        }
        body += "</w:tbl>";
    }

    // ---------- section ----------
    std::string sectPr() {
        const Section &s = d.sect;
        std::string sz = "<w:pgSz w:w=\"" + I(s.w) + "\" w:h=\"" + I(s.h) + "\"" + (s.landscape ? " w:orient=\"landscape\"" : "") + "/>";
        std::string mar = "<w:pgMar w:top=\"" + I(s.top) + "\" w:right=\"" + I(s.right) + "\" w:bottom=\"" + I(s.bottom) + "\" w:left=\"" + I(s.left) +
                          "\" w:header=\"" + I(s.header) + "\" w:footer=\"" + I(s.footer) + "\" w:gutter=\"" + I(s.gutter) + "\"/>";
        if (!d.keep.sectPr.empty()) {
            xml_document x;
            std::string wrapped = std::string("<x ") + W_NS + ">" + d.keep.sectPr + "</x>";
            if (x.load_buffer(wrapped.data(), wrapped.size())) {
                xml_node sp = x.document_element().first_child();
                sp.remove_child("w:pgSz");
                sp.remove_child("w:pgMar");
                xml_document frag;
                std::string f = std::string("<x ") + W_NS + ">" + sz + mar + "</x>";
                frag.load_buffer(f.data(), f.size());
                static const std::set<std::string> before = {"w:headerReference", "w:footerReference", "w:footnotePr", "w:endnotePr", "w:type"};
                xml_node at;
                for (xml_node c : sp.children())
                    if (!before.count(c.name())) { at = c; break; }
                for (xml_node n : frag.document_element().children()) {
                    if (at) sp.insert_copy_before(n, at);
                    else sp.append_copy(n);
                }
                std::string out = nodeXml(sp);
                // the fragment carried xmlns attributes from our wrapper; drop them
                for (const char *ns : {" xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"", " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""}) {
                    size_t k;
                    while ((k = out.find(ns)) != std::string::npos) out.erase(k, strlen(ns));
                }
                return out;
            }
        }
        return "<w:sectPr>" + sz + mar + "<w:cols w:space=\"708\"/><w:docGrid w:linePitch=\"360\"/></w:sectPr>";
    }

    std::string document() {
        computeIdBases();
        for (auto &b : d.blocks) {
            if (b.isTable && !b.rows.empty()) table(b);
            else if (!b.isTable) para(b.para);
        }
        return std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:document ") + W_NS +
               " xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\""
               " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
               " xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><w:body>" +
               body + sectPr() + "</w:body></w:document>";
    }

    // ---------- styles ----------
    static std::string styleXml(const StyleDef &s, bool isDefault, const StyleDef &normal) {
        bool heading = headingLevel(s) > 0;
        std::string o = std::string("<w:style w:type=\"paragraph\"") + (isDefault ? " w:default=\"1\"" : "") + " w:styleId=\"" + escA(s.id) + "\">";
        o += "<w:name w:val=\"" + escA(s.name) + "\"/>";
        if (!isDefault) o += "<w:basedOn w:val=\"" + escA(normal.id) + "\"/><w:next w:val=\"" + escA(normal.id) + "\"/>";
        o += "<w:uiPriority w:val=\"" + std::string(isDefault ? "0" : heading ? "9" : "10") + "\"/><w:qFormat/>";
        if (!isDefault) {
            o += "<w:pPr>";
            if (s.p.keepNext) o += "<w:keepNext/>";
            if (s.p.keepLines) o += "<w:keepLines/>";
            static const char *rules[] = {"auto", "exact", "atLeast"};
            o += "<w:spacing w:before=\"" + I(s.p.before) + "\" w:after=\"" + I(s.p.after) + "\" w:line=\"" + I(s.p.line) + "\" w:lineRule=\"" + rules[s.p.lineRule % 3] + "\"/>";
            if (s.p.left || s.p.right || s.p.first)
                o += "<w:ind w:left=\"" + I(s.p.left) + "\" w:right=\"" + I(s.p.right) + "\" " + (s.p.first < 0 ? "w:hanging=\"" + I(-s.p.first) : "w:firstLine=\"" + I(s.p.first)) + "\"/>";
            static const char *jc[] = {"left", "center", "right", "both"};
            if (s.p.align) o += std::string("<w:jc w:val=\"") + jc[s.p.align & 3] + "\"/>";
            if (heading) o += "<w:outlineLvl w:val=\"" + I(headingLevel(s) - 1) + "\"/>";
            o += "</w:pPr><w:rPr>";
            std::string fn = esc(s.c.font);
            o += "<w:rFonts w:ascii=\"" + fn + "\" w:hAnsi=\"" + fn + "\" w:cs=\"" + fn + "\"/>";
            if (s.c.b) o += "<w:b/>";
            if (s.c.i) o += "<w:i/>";
            if (s.c.color != AUTO) o += "<w:color w:val=\"" + hex6(s.c.color) + "\"/>";
            if (s.c.spacing) o += "<w:spacing w:val=\"" + I(s.c.spacing) + "\"/>";
            o += "<w:sz w:val=\"" + I(s.c.hps) + "\"/><w:szCs w:val=\"" + I(s.c.hps) + "\"/></w:rPr>";
        }
        return o + "</w:style>";
    }
    std::string stylesXml() {
        std::set<int> used = {0};
        auto mark = [&](const Para &p) { used.insert(std::clamp(p.p.style, 0, (int)d.styles.size() - 1)); };
        for (auto &b : d.blocks) {
            if (!b.isTable) mark(b.para);
            for (auto &r : b.rows)
                for (auto &c : r.cells)
                    for (auto &p : c.paras) mark(p);
        }
        if (!d.keep.styles.empty()) {
            xml_document x;
            if (parseXml(x, d.keep.styles)) {
                xml_node root = x.document_element();
                std::set<std::string> have;
                for (xml_node s : root.children("w:style")) have.insert(s.attribute("w:styleId").value());
                std::string add;
                for (int i : used)
                    if (!have.count(d.styles[i].id)) add += styleXml(d.styles[i], false, d.styles[0]);
                if (!add.empty()) {
                    xml_document frag;
                    std::string f = std::string("<x ") + W_NS + ">" + add + "</x>";
                    frag.load_buffer(f.data(), f.size());
                    for (xml_node n : frag.document_element().children()) root.append_copy(n);
                }
                return docXml(x);
            }
        }
        const StyleDef &n = d.styles[0];
        static const char *rules[] = {"auto", "exact", "atLeast"};
        std::string fn = esc(n.c.font);
        std::string o = std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:styles ") + W_NS + ">"
                        "<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"" + fn + "\" w:eastAsia=\"" + fn + "\" w:hAnsi=\"" + fn + "\" w:cs=\"" + fn + "\"/>"
                        "<w:sz w:val=\"" + I(n.c.hps) + "\"/><w:szCs w:val=\"" + I(n.c.hps) + "\"/><w:lang w:val=\"en-US\" w:eastAsia=\"en-US\" w:bidi=\"ar-SA\"/></w:rPr></w:rPrDefault>"
                        "<w:pPrDefault><w:pPr><w:spacing w:after=\"" + I(n.p.after) + "\" w:line=\"" + I(n.p.line) + "\" w:lineRule=\"" + rules[n.p.lineRule % 3] + "\"/></w:pPr></w:pPrDefault></w:docDefaults>";
        o += styleXml(n, true, n);
        for (int i = 1; i < (int)d.styles.size(); i++) o += styleXml(d.styles[i], false, n);
        o += "<w:style w:type=\"character\" w:default=\"1\" w:styleId=\"DefaultParagraphFont\"><w:name w:val=\"Default Paragraph Font\"/><w:uiPriority w:val=\"1\"/><w:semiHidden/><w:unhideWhenUsed/></w:style>"
             "<w:style w:type=\"table\" w:default=\"1\" w:styleId=\"TableNormal\"><w:name w:val=\"Normal Table\"/><w:uiPriority w:val=\"99\"/><w:semiHidden/><w:unhideWhenUsed/>"
             "<w:tblPr><w:tblInd w:w=\"0\" w:type=\"dxa\"/><w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"108\" w:type=\"dxa\"/><w:bottom w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"108\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr></w:style>"
             "<w:style w:type=\"numbering\" w:default=\"1\" w:styleId=\"NoList\"><w:name w:val=\"No List\"/><w:uiPriority w:val=\"99\"/><w:semiHidden/><w:unhideWhenUsed/></w:style>";
        return o + "</w:styles>";
    }
};

}   // namespace

bool writeDocxBytes(const Doc &d, std::string &zip, std::wstring &err) {
    Writer w(d);
    std::vector<std::pair<std::string, std::string>> parts;
    std::string document = w.document();
    std::string styles = w.stylesXml();
    bool numbering = !w.lists.empty() || !d.keep.numbering.empty();
    std::string numXml = numbering ? w.numberingXml() : "";
    const DocxKeep &k = d.keep;
    std::string docPath = k.active ? k.docPath : "word/document.xml";
    std::string docDir = dirOf(docPath);
    bool keptSettings = false;
    for (auto &r : k.rels)
        if (shortType(r.type) == "settings") keptSettings = true;

    // relationships of the main document
    std::string rels = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    for (auto &r : k.rels)
        rels += "<Relationship Id=\"" + escA(r.id) + "\" Type=\"" + escA(r.type) + "\" Target=\"" + escA(r.target) + "\"" + (r.external ? " TargetMode=\"External\"" : "") + "/>";
    w.addRel("styles", "styles.xml", false);
    if (numbering) w.addRel("numbering", "numbering.xml", false);
    if (!keptSettings) w.addRel("settings", "settings.xml", false);
    for (auto &r : w.rels) rels += r;
    rels += "</Relationships>";

    // content types
    std::string ct = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">";
    std::set<std::string> exts;
    auto def = [&](const std::string &ext, const std::string &type) {
        if (exts.insert(lower(ext)).second) ct += "<Default Extension=\"" + ext + "\" ContentType=\"" + type + "\"/>";
    };
    def("rels", "application/vnd.openxmlformats-package.relationships+xml");
    def("xml", "application/xml");
    def("png", "image/png");
    def("jpeg", "image/jpeg");
    def("emf", "image/x-emf");
    for (auto &x : k.defaults) {
        xml_document dx;
        if (dx.load_string(x.c_str())) def(dx.first_child().attribute("Extension").value(), dx.first_child().attribute("ContentType").value());
    }
    auto ov = [&](const std::string &part, const std::string &type) {
        ct += "<Override PartName=\"/" + part + "\" ContentType=\"" + type + "\"/>";
    };
    const std::string WML = "application/vnd.openxmlformats-officedocument.wordprocessingml.";
    ov(docPath, WML + "document.main+xml");
    ov(docDir + "styles.xml", WML + "styles+xml");
    if (numbering) ov(docDir + "numbering.xml", WML + "numbering+xml");
    if (!keptSettings) ov(docDir + "settings.xml", WML + "settings+xml");
    std::set<std::string> ours = {lower("/" + docPath), lower("/" + docDir + "styles.xml"), lower("/" + docDir + "numbering.xml")};
    if (!keptSettings) ours.insert(lower("/" + docDir + "settings.xml"));
    for (auto &x : k.overrides) {
        xml_document dx;
        if (!dx.load_string(x.c_str())) continue;
        if (ours.count(lower(dx.first_child().attribute("PartName").value()))) continue;
        ct += x;
    }
    if (!k.active) {
        ov("docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
        ov("docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");
    }
    ct += "</Types>";

    parts.push_back({"[Content_Types].xml", ct});
    if (!k.active) {
        parts.push_back({"_rels/.rels",
                         "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                         "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
                         "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
                         "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties\" Target=\"docProps/app.xml\"/>"
                         "</Relationships>"});
        SYSTEMTIME t;
        GetSystemTime(&t);
        char now[32];
        snprintf(now, sizeof now, "%04d-%02d-%02dT%02d:%02d:%02dZ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        parts.push_back({"docProps/core.xml",
                         std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
                                     "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">"
                                     "<dcterms:created xsi:type=\"dcterms:W3CDTF\">") + now + "</dcterms:created><dcterms:modified xsi:type=\"dcterms:W3CDTF\">" + now + "</dcterms:modified></cp:coreProperties>"});
        parts.push_back({"docProps/app.xml",
                         "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"><Application>Skrivark</Application></Properties>"});
    }
    parts.push_back({docPath, document});
    parts.push_back({relsPathOf(docPath), rels});
    parts.push_back({docDir + "styles.xml", styles});
    if (numbering) parts.push_back({docDir + "numbering.xml", numXml});
    if (!keptSettings)
        parts.push_back({docDir + "settings.xml",
                         std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:settings ") + W_NS + "><w:defaultTabStop w:val=\"720\"/>"
                         "<w:characterSpacingControl w:val=\"doNotCompress\"/><w:compat><w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\"/></w:compat></w:settings>"});
    for (auto &m : w.media) parts.push_back({docDir + m.first.substr(5), m.second});
    std::set<std::string> written;
    for (auto &p : parts) written.insert(lower(p.first));
    for (auto &kv : k.parts)
        if (!written.count(lower(kv.first))) parts.push_back(kv);

    mz_zip_archive z{};
    if (!mz_zip_writer_init_heap(&z, 0, 256 * 1024)) { err = L"Out of memory."; return false; }
    bool ok = true;
    for (auto &p : parts) ok = ok && mz_zip_writer_add_mem(&z, p.first.c_str(), p.second.data(), p.second.size(), (mz_uint)MZ_DEFAULT_COMPRESSION);
    void *buf = nullptr;
    size_t size = 0;
    ok = ok && mz_zip_writer_finalize_heap_archive(&z, &buf, &size);
    if (ok) zip.assign((const char *)buf, size);
    mz_zip_writer_end(&z);
    if (!ok) err = L"Could not create the document.";
    return ok;
}

bool saveDocx(const std::wstring &path, const Doc &d, std::wstring &err) {
    std::string zip;
    if (!writeDocxBytes(d, zip, err)) return false;
    if (!writeFileAtomic(path, zip)) { err = L"The file could not be saved. Is it open in another program?"; return false; }
    return true;
}
