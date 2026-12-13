// pptx.cpp - reading and writing PowerPoint .pptx packages.
//
// Every part of the package is kept as loaded. On save only the parts Bildspel edits are regenerated
// (slides, their notes, presentation.xml and the relationship/content-type bookkeeping); each shape is
// written by patching its original XML, so anything not modelled here (effects, animations, charts,
// SmartArt, custom XML) survives a round trip. Parts no longer reachable from the root are dropped.
#include "model.h"
#include "../vendor/miniz.h"
#include "../vendor/pugixml.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <set>
#include <sstream>

using namespace pugi;

#define RT "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
const char *const REL_IMAGE = RT "image", *const REL_SLIDE = RT "slide", *const REL_LAYOUT = RT "slideLayout",
                  *const REL_MASTER = RT "slideMaster", *const REL_THEME = RT "theme", *const REL_NOTES = RT "notesSlide",
                  *const REL_NOTESMASTER = RT "notesMaster";
static const char *const REL_OFFICEDOC = RT "officeDocument";
#undef RT
static const char *const CT = "application/vnd.openxmlformats-officedocument.presentationml.";
static const char *const NS = "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
                              "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
                              "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
static const char *const DECL = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n";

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

// ---------------- XML helpers (element names are matched without their namespace prefix) ----------------
static const char *ln(xml_node n) {
    const char *s = n.name(), *c = strchr(s, ':');
    return c ? c + 1 : s;
}
static bool is(xml_node n, const char *local) { return n && !strcmp(ln(n), local); }
static xml_node kid(xml_node n, const char *local) {
    for (xml_node c = n.first_child(); c; c = c.next_sibling())
        if (c.type() == node_element && !strcmp(ln(c), local)) return c;
    return {};
}
static xml_node path(xml_node n, std::initializer_list<const char *> names) {
    for (auto nm : names) n = kid(n, nm);
    return n;
}
static long long attrI(xml_node n, const char *a, long long def) {
    xml_attribute at = n.attribute(a);
    return at ? at.as_llong(def) : def;
}
static bool attrB(xml_node n, const char *a, bool def) {
    xml_attribute at = n.attribute(a);
    if (!at) return def;
    std::string v = at.value();
    return v == "1" || v == "true" || v == "on";
}
static std::string str(xml_node n) {
    std::ostringstream os;
    n.print(os, "", format_raw);
    return os.str();
}
static bool parse(xml_document &d, const std::string &s) {
    return d.load_buffer(s.data(), s.size(), parse_default | parse_ws_pcdata_single, encoding_utf8);
}
static std::string docString(xml_document &d) {
    for (xml_node c = d.first_child(); c;) {
        xml_node n = c.next_sibling();
        if (c.type() == node_declaration) d.remove_child(c);
        c = n;
    }
    std::ostringstream os;
    d.save(os, "", format_raw | format_no_declaration, encoding_utf8);
    return DECL + os.str();
}
static void setA(xml_node n, const char *a, const std::string &v) {
    xml_attribute at = n.attribute(a);
    if (!at) at = n.append_attribute(a);
    at.set_value(v.c_str());
}
static void setA(xml_node n, const char *a, long long v) { setA(n, a, std::to_string(v)); }
static void delA(xml_node n, const char *a) { n.remove_attribute(a); }
static void removeKids(xml_node n, std::initializer_list<const char *> names) {
    for (xml_node c = n.first_child(); c;) {
        xml_node next = c.next_sibling();
        for (auto nm : names)
            if (is(c, nm)) { n.remove_child(c); break; }
        c = next;
    }
}
// Inserts a new child named `qname` at its schema position, given the parent's child order (local names).
static xml_node insertOrdered(xml_node parent, const char *qname, std::initializer_list<const char *> order) {
    const char *local = strchr(qname, ':') ? strchr(qname, ':') + 1 : qname;
    int mine = -1, i = 0;
    for (auto o : order) { if (!strcmp(o, local)) mine = i; i++; }
    for (xml_node c = parent.first_child(); c; c = c.next_sibling()) {
        if (c.type() != node_element) continue;
        int pos = -1;
        i = 0;
        for (auto o : order) { if (!strcmp(o, ln(c))) pos = i; i++; }
        if (pos > mine) return parent.insert_child_before(qname, c);
    }
    return parent.append_child(qname);
}
static xml_node ensureOrdered(xml_node parent, const char *qname, std::initializer_list<const char *> order) {
    const char *local = strchr(qname, ':') ? strchr(qname, ':') + 1 : qname;
    if (xml_node c = kid(parent, local)) return c;
    return insertOrdered(parent, qname, order);
}
static xml_node appendRaw(xml_node parent, const std::string &raw, const char *name) {
    if (!raw.empty()) {
        xml_document d;
        if (parse(d, raw) && d.first_child()) {
            xml_node n = parent.append_copy(d.first_child());
            n.set_name(name);
            return n;
        }
    }
    return parent.append_child(name);
}
static bool relIs(const std::string &type, const char *what) {
    size_t n = strlen(what);
    return type.size() > n && type[type.size() - n - 1] == '/' && !type.compare(type.size() - n, n, what);
}

#define FILLS "noFill", "solidFill", "gradFill", "blipFill", "pattFill", "grpFill"
#define SPPR_ORDER {"xfrm", "custGeom", "prstGeom", FILLS, "ln", "effectLst", "effectDag", "scene3d", "sp3d", "extLst"}
#define RPR_ORDER {"ln", FILLS, "effectLst", "effectDag", "highlight", "uLnTx", "uLn", "uFillTx", "uFill", "latin", "ea", "cs", "sym", "hlinkClick", "hlinkMouseOver", "rtl", "extLst"}
#define PPR_ORDER {"lnSpc", "spcBef", "spcAft", "buClrTx", "buClr", "buSzTx", "buSzPct", "buSzPts", "buFontTx", "buFont", "buNone", "buAutoNum", "buChar", "buBlip", "tabLst", "defRPr", "extLst"}
#define LN_ORDER {FILLS, "prstDash", "custDash", "round", "bevel", "miter", "headEnd", "tailEnd", "extLst"}
#define BODY_ORDER {"prstTxWarp", "noAutofit", "normAutofit", "spAutoFit", "scene3d", "sp3d", "flatTx", "extLst"}
#define SP_ORDER {"nvSpPr", "spPr", "style", "txBody", "extLst"}

// ---------------- package paths ----------------
static std::string dirOf(const std::string &part) {
    size_t s = part.rfind('/');
    return s == std::string::npos ? "" : part.substr(0, s);
}
std::string resolveTarget(const std::string &fromPart, const std::string &target) {
    std::string t = target;
    if (size_t h = t.find('#'); h != std::string::npos) t.resize(h);
    std::vector<std::string> segs;
    std::string base = t.size() && t[0] == '/' ? "" : dirOf(fromPart);
    std::string all = base + "/" + t;
    std::stringstream ss(all);
    std::string seg;
    while (std::getline(ss, seg, '/')) {
        if (seg.empty() || seg == ".") continue;
        if (seg == "..") { if (!segs.empty()) segs.pop_back(); continue; }
        segs.push_back(seg);   // part names stay percent-encoded, exactly as the zip stores them
    }
    std::string out;
    for (auto &s : segs) out += (out.empty() ? "" : "/") + s;
    return out;
}
std::string relativeTarget(const std::string &fromPart, const std::string &toPart) {
    std::string from = dirOf(fromPart);
    std::vector<std::string> a, b;
    std::stringstream sa(from), sb(toPart);
    std::string seg;
    while (std::getline(sa, seg, '/')) if (!seg.empty()) a.push_back(seg);
    while (std::getline(sb, seg, '/')) if (!seg.empty()) b.push_back(seg);
    size_t common = 0;
    while (common < a.size() && common + 1 < b.size() && a[common] == b[common]) common++;
    std::string out;
    for (size_t i = common; i < a.size(); i++) out += "../";
    for (size_t i = common; i < b.size(); i++) out += b[i] + (i + 1 < b.size() ? "/" : "");
    return out;
}
static std::string relsPartOf(const std::string &part) {
    std::string d = dirOf(part), f = part.substr(d.empty() ? 0 : d.size() + 1);
    return (d.empty() ? "" : d + "/") + "_rels/" + f + ".rels";
}
static std::string partText(const Deck &d, const std::string &part) {
    auto it = d.parts.find(part);
    return it == d.parts.end() ? std::string() : std::string(it->second.begin(), it->second.end());
}
static std::map<std::string, Rel> readRels(const Deck &d, const std::string &part) {
    std::map<std::string, Rel> rels;
    xml_document doc;
    if (!parse(doc, partText(d, relsPartOf(part)))) return rels;
    for (xml_node r : doc.first_child().children()) {
        if (!is(r, "Relationship")) continue;
        Rel rel;
        rel.type = r.attribute("Type").value();
        rel.external = !strcmp(r.attribute("TargetMode").value(), "External");
        rel.target = rel.external ? r.attribute("Target").value() : resolveTarget(part, r.attribute("Target").value());
        rels[r.attribute("Id").value()] = rel;
    }
    return rels;
}
static std::string relsXml(const std::string &part, const std::map<std::string, Rel> &rels) {
    xml_document d;
    xml_node root = d.append_child("Relationships");
    root.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/relationships";
    // keep rId1, rId2, rId10 in numeric order
    std::vector<std::pair<std::string, const Rel *>> v;
    for (auto &kv : rels) v.push_back({kv.first, &kv.second});
    std::sort(v.begin(), v.end(), [](auto &a, auto &b) {
        auto num = [](const std::string &s) { size_t i = s.find_first_of("0123456789"); return i == std::string::npos ? -1LL : atoll(s.c_str() + i); };
        long long x = num(a.first), y = num(b.first);
        return x != y ? x < y : a.first < b.first;
    });
    for (auto &kv : v) {
        xml_node r = root.append_child("Relationship");
        r.append_attribute("Id") = kv.first.c_str();
        r.append_attribute("Type") = kv.second->type.c_str();
        r.append_attribute("Target") = (kv.second->external ? kv.second->target : relativeTarget(part, kv.second->target)).c_str();
        if (kv.second->external) r.append_attribute("TargetMode") = "External";
    }
    return docString(d);
}
static std::string findRel(const std::map<std::string, Rel> &rels, const char *type) {
    for (auto &kv : rels) if (relIs(kv.second.type, type)) return kv.second.target;
    return {};
}

// Hands out relationship ids for one part, keeping the preferred (original) id whenever it is free.
struct RelWriter {
    std::map<std::string, Rel> rels;
    std::string add(const std::string &want, const Rel &r) {
        auto same = [&](const Rel &x) { return x.type == r.type && x.target == r.target && x.external == r.external; };
        if (!want.empty()) {
            auto it = rels.find(want);
            if (it == rels.end()) { rels[want] = r; return want; }
            if (same(it->second)) return want;
        }
        for (auto &kv : rels) if (same(kv.second)) return kv.first;
        for (int i = 1;; i++) {
            std::string id = "rId" + std::to_string(i);
            if (!rels.count(id)) { rels[id] = r; return id; }
        }
    }
};

// ---------------- DrawingML parsing ----------------
static uint32_t hexRgb(const char *s) { return (uint32_t)strtoul(s, nullptr, 16) & 0xFFFFFF; }
static bool isColor(xml_node n) {
    const char *l = ln(n);
    return !strcmp(l, "srgbClr") || !strcmp(l, "schemeClr") || !strcmp(l, "sysClr") || !strcmp(l, "prstClr") || !strcmp(l, "scrgbClr") || !strcmp(l, "hslClr");
}
static uint32_t hslToRgb(double h, double s, double l) {
    auto f = [&](double t) {
        double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
        if (t < 0) t += 1;
        if (t > 1) t -= 1;
        double v = t < 1.0 / 6 ? p + (q - p) * 6 * t : t < 0.5 ? q : t < 2.0 / 3 ? p + (q - p) * (2.0 / 3 - t) * 6 : p;
        return (uint32_t)std::clamp((int)lround(v * 255), 0, 255);
    };
    return f(h + 1.0 / 3) << 16 | f(h) << 8 | f(h - 1.0 / 3);
}
static ColorSpec parseColor(xml_node c) {
    ColorSpec s;
    std::string l = ln(c);
    if (l == "schemeClr") s = ColorSpec::fromScheme(c.attribute("val").value());
    else if (l == "srgbClr") s = ColorSpec::fromRgb(hexRgb(c.attribute("val").value()));
    else if (l == "sysClr") s = ColorSpec::fromRgb(c.attribute("lastClr") ? hexRgb(c.attribute("lastClr").value()) : !strcmp(c.attribute("val").value(), "window") ? 0xFFFFFF : 0);
    else if (l == "scrgbClr") {
        auto g = [&](const char *a) { double v = attrI(c, a, 0) / 100000.0; v = v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1 / 2.4) - 0.055; return (uint32_t)std::clamp((int)lround(v * 255), 0, 255); };
        s = ColorSpec::fromRgb(g("r") << 16 | g("g") << 8 | g("b"));
    } else if (l == "hslClr") s = ColorSpec::fromRgb(hslToRgb(attrI(c, "hue", 0) / 21600000.0, attrI(c, "sat", 0) / 100000.0, attrI(c, "lum", 0) / 100000.0));
    else if (l == "prstClr") {
        static const std::pair<const char *, uint32_t> names[] = {{"black", 0}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF},
            {"yellow", 0xFFFF00}, {"gray", 0x808080}, {"grey", 0x808080}, {"orange", 0xFFA500}, {"purple", 0x800080}, {"darkGray", 0xA9A9A9}, {"ltGray", 0xD3D3D3}};
        s = ColorSpec::fromRgb(0);
        for (auto &n : names) if (!strcmp(n.first, c.attribute("val").value())) s.rgb = n.second;
    }
    for (xml_node m : c.children())
        if (m.type() == node_element && m.attribute("val")) s.mods.push_back({ln(m), (int)attrI(m, "val", 0)});
    return s;
}
static ColorSpec findColor(xml_node parent) {
    for (xml_node c : parent.children()) if (isColor(c)) return parseColor(c);
    return {};
}
static Fill parseFillNode(xml_node f) {
    Fill out;
    std::string l = ln(f);
    if (l == "noFill") out.kind = Fill::None;
    else if (l == "solidFill") { out.kind = Fill::Solid; out.color = findColor(f); }
    else if (l == "gradFill") {
        out.kind = Fill::Grad;
        for (xml_node g : kid(f, "gsLst").children())
            if (is(g, "gs")) out.stops.push_back({(int)attrI(g, "pos", 0), findColor(g)});
        if (xml_node lin = kid(f, "lin")) out.angle = (int)attrI(lin, "ang", 0);
        out.path = (bool)kid(f, "path");
        if (!out.stops.empty()) out.color = out.stops[0].second;
    } else if (l == "blipFill") {
        out.kind = Fill::Blip;
        xml_node b = kid(f, "blip");
        out.blipRel = b.attribute("r:embed").value();
        if (xml_node d = kid(b, "duotone"))
            for (xml_node c : d.children()) if (isColor(c)) out.duotone.push_back(parseColor(c));
        if (xml_node a = kid(b, "alphaModFix")) out.alpha = (int)attrI(a, "amt", 100000);
        if (xml_node t = kid(f, "tile")) { out.tile = true; out.tileSx = (int)attrI(t, "sx", 100000); out.tileSy = (int)attrI(t, "sy", 100000); }
    } else if (l == "pattFill") { out.kind = Fill::Pattern; out.color = findColor(kid(f, "fgClr")); }
    else if (l == "grpFill") out.kind = Fill::Group;
    return out;
}
static Fill parseFill(xml_node parent) {
    for (xml_node c : parent.children()) {
        const char *l = ln(c);
        if (!strcmp(l, "noFill") || !strcmp(l, "solidFill") || !strcmp(l, "gradFill") || !strcmp(l, "blipFill") || !strcmp(l, "pattFill") || !strcmp(l, "grpFill"))
            return parseFillNode(c);
    }
    return {};
}
static LineSpec parseLine(xml_node l) {
    LineSpec s;
    if (!l) return s;
    s.present = true;
    s.w = (int)attrI(l, "w", -1);
    s.fill = parseFill(l);
    if (xml_node d = kid(l, "prstDash")) s.dash = d.attribute("val").value();
    auto end = [&](const char *n) { std::string t = kid(l, n).attribute("type").value(); return t == "none" ? std::string() : t; };
    s.head = end("headEnd");
    s.tail = end("tailEnd");
    return s;
}
static RunProps parseRunProps(xml_node r) {
    RunProps p;
    if (!r) return p;
    p.sz = (int)attrI(r, "sz", 0);
    if (r.attribute("b")) p.b = attrB(r, "b", false);
    if (r.attribute("i")) p.i = attrB(r, "i", false);
    p.u = r.attribute("u").value();
    p.strike = r.attribute("strike").value();
    p.cap = r.attribute("cap").value();
    p.baseline = (int)attrI(r, "baseline", 0);
    if (xml_node f = kid(r, "solidFill")) p.color = findColor(f);
    p.latin = kid(r, "latin").attribute("typeface").value();
    p.raw = str(r);
    return p;
}
static int spacingPts(xml_node n, int &pct) {
    if (xml_node p = kid(n, "spcPts")) return (int)attrI(p, "val", 0);
    if (xml_node p = kid(n, "spcPct")) pct = (int)attrI(p, "val", 0);
    return -1;
}
static ParaProps parsePara(xml_node n) {
    ParaProps p;
    if (!n) return p;
    p.lvl = (int)attrI(n, "lvl", 0);
    p.algn = n.attribute("algn").value();
    p.marL = (int)attrI(n, "marL", -1);
    p.indent = n.attribute("indent") ? (int)attrI(n, "indent", 0) : INT32_MIN;
    if (kid(n, "buNone")) p.bu = ParaProps::BuNone;
    if (xml_node c = kid(n, "buChar")) { p.bu = ParaProps::BuChar; p.buChar = wide(c.attribute("char").value()); }
    if (xml_node c = kid(n, "buAutoNum")) { p.bu = ParaProps::BuAuto; p.buAuto = c.attribute("type").value(); p.buStart = (int)attrI(c, "startAt", 1); }
    p.buFont = kid(n, "buFont").attribute("typeface").value();
    if (xml_node c = kid(n, "buClr")) p.buClr = findColor(c);
    if (xml_node c = kid(n, "buSzPct")) p.buSzPct = (int)attrI(c, "val", 0);
    if (xml_node c = kid(n, "lnSpc")) {
        int pct = 0;
        int pts = spacingPts(c, pct);
        if (pts >= 0) p.lnSpcPts = pts; else p.lnSpcPct = pct;
    }
    if (xml_node c = kid(n, "spcBef")) p.spcBefPts = spacingPts(c, p.spcBefPct);
    if (xml_node c = kid(n, "spcAft")) p.spcAftPts = spacingPts(c, p.spcAftPct);
    if (xml_node d = kid(n, "defRPr")) { p.defRPr = parseRunProps(d); p.hasDefRPr = true; }
    p.raw = str(n);
    return p;
}
static BodyProps parseBody(xml_node n) {
    BodyProps b;
    if (!n) return b;
    b.anchor = n.attribute("anchor").value();
    b.lIns = (int)attrI(n, "lIns", -1);
    b.tIns = (int)attrI(n, "tIns", -1);
    b.rIns = (int)attrI(n, "rIns", -1);
    b.bIns = (int)attrI(n, "bIns", -1);
    b.wrap = n.attribute("wrap").value();
    b.rot = (int)attrI(n, "rot", 0);
    b.vert = n.attribute("vert").value();
    b.anchorCtr = attrB(n, "anchorCtr", false);
    if (kid(n, "noAutofit")) b.fit = BodyProps::FitNone;
    if (xml_node f = kid(n, "normAutofit")) {
        b.fit = BodyProps::FitNorm;
        b.fontScale = (int)attrI(f, "fontScale", 100000);
        b.lnReduce = (int)attrI(f, "lnSpcReduction", 0);
    }
    if (kid(n, "spAutoFit")) b.fit = BodyProps::FitShape;
    b.raw = str(n);
    return b;
}
static void parseListStyle(xml_node n, ListStyle &ls) {
    if (!n) return;
    for (int i = 0; i < 9; i++) {
        char nm[16];
        sprintf_s(nm, "lvl%dpPr", i + 1);
        if (xml_node l = kid(n, nm)) { ls.lvl[i] = parsePara(l); ls.has[i] = true; }
    }
}
static std::wstring nodeText(xml_node t) { return wide(t.child_value()); }
static TextBody parseTextBody(xml_node tx) {
    TextBody t;
    t.bp = parseBody(kid(tx, "bodyPr"));
    parseListStyle(kid(tx, "lstStyle"), t.lst);
    for (xml_node p : tx.children()) {
        if (!is(p, "p")) continue;
        Para para;
        para.pp = parsePara(kid(p, "pPr"));
        for (xml_node r : p.children()) {
            Run run;
            if (is(r, "r")) { run.text = nodeText(kid(r, "t")); run.rp = parseRunProps(kid(r, "rPr")); }
            else if (is(r, "br")) { run.kind = Run::Break; run.text = L"\x2028"; run.rp = parseRunProps(kid(r, "rPr")); }
            else if (is(r, "fld")) {
                run.kind = Run::Field;
                run.text = nodeText(kid(r, "t"));
                run.rp = parseRunProps(kid(r, "rPr"));
                run.fldId = r.attribute("id").value();
                run.fldType = r.attribute("type").value();
            } else if (is(r, "endParaRPr")) { para.endRp = parseRunProps(r); continue; }
            else continue;
            for (auto &ch : run.text) if (ch == L'\v' || ch == L'\r' || ch == L'\n') ch = L' ';
            if (run.kind == Run::Break) run.text = L"\x2028";
            para.runs.push_back(run);
        }
        t.paras.push_back(para);
    }
    if (t.paras.empty()) t.paras.emplace_back();
    return t;
}
static Xfrm parseXfrm(xml_node x) {
    Xfrm f;
    if (!x) return f;
    f.set = true;
    f.rot = (int)attrI(x, "rot", 0);
    f.flipH = attrB(x, "flipH", false);
    f.flipV = attrB(x, "flipV", false);
    xml_node o = kid(x, "off"), e = kid(x, "ext"), co = kid(x, "chOff"), ce = kid(x, "chExt");
    f.x = attrI(o, "x", 0); f.y = attrI(o, "y", 0);
    f.cx = attrI(e, "cx", 0); f.cy = attrI(e, "cy", 0);
    f.chx = attrI(co, "x", 0); f.chy = attrI(co, "y", 0);
    f.chcx = attrI(ce, "cx", f.cx); f.chcy = attrI(ce, "cy", f.cy);
    return f;
}
static void parseStyleRefs(xml_node st, Shape &s) {
    if (!st) return;
    if (xml_node r = kid(st, "lnRef")) { s.lnRef = (int)attrI(r, "idx", 0); s.lnRefClr = findColor(r); }
    if (xml_node r = kid(st, "fillRef")) { s.fillRef = (int)attrI(r, "idx", 0); s.fillRefClr = findColor(r); }
    if (xml_node r = kid(st, "fontRef")) { s.fontRef = r.attribute("idx").value(); s.fontRefClr = findColor(r); }
}
static void collectRels(xml_node n, const std::map<std::string, Rel> &rels, std::map<std::string, Rel> &out) {
    for (xml_attribute a : n.attributes())
        if (!strncmp(a.name(), "r:", 2)) {
            auto it = rels.find(a.value());
            if (it != rels.end()) out[a.value()] = it->second;
        }
    for (xml_node c : n.children()) if (c.type() == node_element) collectRels(c, rels, out);
}
static void parseSpPr(xml_node spPr, Shape &s) {
    s.xf = parseXfrm(kid(spPr, "xfrm"));
    if (xml_node g = kid(spPr, "prstGeom")) {
        s.geom = g.attribute("prst").value();
        for (xml_node gd : kid(g, "avLst").children()) {
            std::string f = gd.attribute("fmla").value();
            if (f.rfind("val ", 0) == 0) s.adj.push_back({gd.attribute("name").value(), atoi(f.c_str() + 4)});
        }
    }
    if (xml_node g = kid(spPr, "custGeom")) { s.custGeom = str(g); s.geom = "rect"; }
    s.fill = parseFill(spPr);
    s.line = parseLine(kid(spPr, "ln"));
}
static void parsePh(xml_node nvPr, Shape &s) {
    if (xml_node ph = kid(nvPr, "ph")) {
        s.ph = true;
        s.phType = ph.attribute("type").value();
        s.phIdx = ph.attribute("idx") ? (int)attrI(ph, "idx", 0) : -1;
    }
}
static std::shared_ptr<Table> parseTable(xml_node tbl) {
    auto t = std::make_shared<Table>();
    xml_node pr = kid(tbl, "tblPr");
    t->firstRow = attrB(pr, "firstRow", false);
    t->bandRow = attrB(pr, "bandRow", false);
    t->styleId = kid(pr, "tableStyleId").child_value();
    for (xml_node c : kid(tbl, "tblGrid").children()) if (is(c, "gridCol")) t->cols.push_back(attrI(c, "w", 0));
    for (xml_node tr : tbl.children()) {
        if (!is(tr, "tr")) continue;
        t->rowH.push_back(attrI(tr, "h", 0));
        std::vector<TableCell> row;
        for (xml_node tc : tr.children()) {
            if (!is(tc, "tc")) continue;
            TableCell c;
            c.gridSpan = (int)attrI(tc, "gridSpan", 1);
            c.rowSpan = (int)attrI(tc, "rowSpan", 1);
            c.hMerge = attrB(tc, "hMerge", false);
            c.vMerge = attrB(tc, "vMerge", false);
            if (xml_node tx = kid(tc, "txBody")) c.tx = parseTextBody(tx);
            else c.tx.paras.emplace_back();
            if (xml_node p = kid(tc, "tcPr")) {
                c.fill = parseFill(p);
                const char *b[4] = {"lnL", "lnT", "lnR", "lnB"};
                for (int i = 0; i < 4; i++) c.border[i] = parseLine(kid(p, b[i]));
                c.marL = (int)attrI(p, "marL", 91440);
                c.marR = (int)attrI(p, "marR", 91440);
                c.marT = (int)attrI(p, "marT", 45720);
                c.marB = (int)attrI(p, "marB", 45720);
                c.anchor = p.attribute("anchor").value();
            }
            row.push_back(c);
        }
        t->rows.push_back(row);
    }
    return t;
}

static void parseTree(xml_node tree, const std::map<std::string, Rel> &rels, const Deck *deck, const std::string &part, std::vector<Shape> &out);

static bool parseShape(xml_node n, const std::map<std::string, Rel> &rels, const Deck *deck, const std::string &part, Shape &s) {
    std::string l = ln(n);
    s.raw = str(n);
    collectRels(n, rels, s.rels);
    xml_node nv = n.first_child();
    xml_node c = kid(nv, "cNvPr");
    s.id = (int)attrI(c, "id", 0);
    s.name = c.attribute("name").value();
    if (l == "sp") {
        s.kind = Shape::Sp;
        s.txBox = attrB(kid(nv, "cNvSpPr"), "txBox", false);
        parsePh(kid(nv, "nvPr"), s);
        parseSpPr(kid(n, "spPr"), s);
        parseStyleRefs(kid(n, "style"), s);
        if (xml_node tx = kid(n, "txBody")) { s.hasText = true; s.text = parseTextBody(tx); }
    } else if (l == "pic") {
        s.kind = Shape::Pic;
        parsePh(kid(nv, "nvPr"), s);
        xml_node bf = kid(n, "blipFill");
        s.blip = parseFillNode(bf);
        s.imgRel = s.blip.blipRel;
        if (xml_node sr = kid(bf, "srcRect")) {
            s.crop[0] = (int)attrI(sr, "l", 0); s.crop[1] = (int)attrI(sr, "t", 0);
            s.crop[2] = (int)attrI(sr, "r", 0); s.crop[3] = (int)attrI(sr, "b", 0);
        }
        parseSpPr(kid(n, "spPr"), s);
        parseStyleRefs(kid(n, "style"), s);
    } else if (l == "cxnSp") {
        s.kind = Shape::Cxn;
        parseSpPr(kid(n, "spPr"), s);
        parseStyleRefs(kid(n, "style"), s);
    } else if (l == "grpSp") {
        s.kind = Shape::Group;
        xml_node gp = kid(n, "grpSpPr");
        s.xf = parseXfrm(kid(gp, "xfrm"));
        s.fill = parseFill(gp);
        parseTree(n, rels, deck, part, s.kids);
    } else if (l == "graphicFrame") {
        s.kind = Shape::Frame;
        parsePh(kid(nv, "nvPr"), s);
        s.xf = parseXfrm(kid(n, "xfrm"));
        xml_node gd = path(n, {"graphic", "graphicData"});
        std::string uri = gd.attribute("uri").value();
        if (xml_node tbl = kid(gd, "tbl")) { s.frameKind = "tbl"; s.table = parseTable(tbl); }
        else if (uri.find("/chart") != std::string::npos) s.frameKind = "chart";
        else if (uri.find("/diagram") != std::string::npos) {
            s.frameKind = "dgm";
            // SmartArt: the data part names (via the slide's rels) the drawing part with ready-made shapes
            auto dm = rels.find(kid(gd, "relIds").attribute("r:dm").value());
            if (deck && dm != rels.end()) {
                xml_document dd;
                if (parse(dd, partText(*deck, dm->second.target))) {
                    std::string relId;
                    for (xpath_node e : dd.select_nodes("//*[@relId]")) { relId = e.node().attribute("relId").value(); break; }
                    auto dr = rels.find(relId);
                    xml_document dw;
                    if (dr != rels.end() && parse(dw, partText(*deck, dr->second.target))) {
                        s.dgmDrawing = dr->second.target;
                        parseTree(kid(dw.first_child(), "spTree"), readRels(*deck, dr->second.target), deck, dr->second.target, s.kids);
                    }
                }
            }
        } else if (uri.find("/ole") != std::string::npos) s.frameKind = "ole";
        else s.frameKind = "other";
    } else if (l == "AlternateContent") {
        s.kind = Shape::Alt;
        xml_node fb = kid(n, "Fallback");
        if (!fb) fb = kid(n, "Choice");
        for (xml_node k : fb.children()) {
            Shape inner;
            if (k.type() == node_element && parseShape(k, rels, deck, part, inner)) {
                s.id = inner.id;
                s.name = inner.name;
                s.xf = inner.xf;
                s.kids.push_back(inner);
                break;
            }
        }
    } else return false;
    return true;
}
static void parseTree(xml_node tree, const std::map<std::string, Rel> &rels, const Deck *deck, const std::string &part, std::vector<Shape> &out) {
    for (xml_node c : tree.children()) {
        if (c.type() != node_element || is(c, "nvGrpSpPr") || is(c, "grpSpPr") || is(c, "extLst")) continue;
        Shape s;
        if (parseShape(c, rels, deck, part, s)) out.push_back(std::move(s));
        else if (is(c, "contentPart")) {      // ink: kept, not drawn
            s.kind = Shape::Alt;
            s.raw = str(c);
            collectRels(c, rels, s.rels);
            out.push_back(std::move(s));
        }
    }
}
static void parseBg(xml_node cSld, Fill &fill, int &ref, ColorSpec &refClr, bool &has) {
    xml_node bg = kid(cSld, "bg");
    has = (bool)bg;
    if (!bg) return;
    if (xml_node pr = kid(bg, "bgPr")) fill = parseFill(pr);
    if (xml_node r = kid(bg, "bgRef")) { ref = (int)attrI(r, "idx", 0); refClr = findColor(r); }
}
static void parseClrMap(xml_node n, std::map<std::string, std::string> &m) {
    if (!n) return;
    for (xml_attribute a : n.attributes()) m[a.name()] = a.value();
}

// ---------------- loading ----------------
static void parseTheme(const Deck &deck, const std::string &part, Theme &t) {
    xml_document d;
    if (!parse(d, partText(deck, part))) return;
    t.rels = readRels(deck, part);
    xml_node el = kid(d.first_child(), "themeElements");
    static const char *slots[12] = {"dk1", "lt1", "dk2", "lt2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink"};
    xml_node cs = kid(el, "clrScheme");
    for (int i = 0; i < 12; i++)
        if (xml_node c = kid(cs, slots[i])) { ColorSpec s = findColor(c); if (s.kind == ColorSpec::Rgb) t.clr[i] = s.rgb; }
    xml_node fs = kid(el, "fontScheme");
    if (const char *f = path(fs, {"majorFont", "latin"}).attribute("typeface").value(); *f) t.major = f;
    if (const char *f = path(fs, {"minorFont", "latin"}).attribute("typeface").value(); *f) t.minor = f;
    xml_node fm = kid(el, "fmtScheme");
    for (xml_node f : kid(fm, "fillStyleLst").children()) if (f.type() == node_element) t.fills.push_back(parseFillNode(f));
    for (xml_node f : kid(fm, "bgFillStyleLst").children()) if (f.type() == node_element) t.bgFills.push_back(parseFillNode(f));
    for (xml_node f : kid(fm, "lnStyleLst").children()) if (is(f, "ln")) t.lines.push_back(parseLine(f));
}

static std::shared_ptr<Master> parseMaster(Deck &deck, const std::string &part, bool layout) {
    auto m = std::make_shared<Master>();
    m->part = part;
    m->rels = readRels(deck, part);
    xml_document d;
    parse(d, partText(deck, part));
    xml_node root = d.first_child();
    xml_node cSld = kid(root, "cSld");
    m->name = cSld.attribute("name").value();
    m->type = root.attribute("type").value();
    m->showMasterSp = attrB(root, "showMasterSp", true);
    bool has;
    parseBg(cSld, m->bg, m->bgRef, m->bgRefClr, has);
    parseTree(kid(cSld, "spTree"), m->rels, &deck, part, m->shapes);
    if (layout) {
        m->parent = findRel(m->rels, "slideMaster");
        parseClrMap(path(root, {"clrMapOvr", "overrideClrMapping"}), m->clrMap);
    } else {
        m->theme = findRel(m->rels, "theme");
        parseClrMap(kid(root, "clrMap"), m->clrMap);
        xml_node ts = kid(root, "txStyles");
        parseListStyle(kid(ts, "titleStyle"), m->titleStyle);
        parseListStyle(kid(ts, "bodyStyle"), m->bodyStyle);
        parseListStyle(kid(ts, "otherStyle"), m->otherStyle);
        for (xml_node l : kid(root, "sldLayoutIdLst").children()) {
            auto it = m->rels.find(l.attribute("r:id").value());
            if (it != m->rels.end()) m->layouts.push_back(it->second.target);
        }
        if (m->theme.size() && !deck.themes.count(m->theme)) parseTheme(deck, m->theme, deck.themes[m->theme]);
    }
    return m;
}

std::wstring notesFromXml(const std::string &xml) {
    xml_document d;
    if (!parse(d, xml)) return {};
    for (xml_node sp : path(d.first_child(), {"cSld", "spTree"}).children()) {
        if (!is(sp, "sp") || strcmp(path(sp, {"nvSpPr", "nvPr", "ph"}).attribute("type").value(), "body")) continue;
        TextBody t = parseTextBody(kid(sp, "txBody"));
        std::wstring s;
        for (size_t i = 0; i < t.paras.size(); i++) {
            if (i) s += L"\r\n";
            for (auto &r : t.paras[i].runs) s += r.kind == Run::Break ? L"\r\n" : r.text;
        }
        return s;
    }
    return {};
}

static void parseSlide(Deck &deck, const std::string &part, Slide &s) {
    s.part = part;
    s.raw = partText(deck, part);
    s.rels = readRels(deck, part);
    s.layout = findRel(s.rels, "slideLayout");
    s.notesPart = findRel(s.rels, "notesSlide");
    if (!s.notesPart.empty()) s.notes = s.notesOrig = notesFromXml(partText(deck, s.notesPart));
    xml_document d;
    parse(d, s.raw);
    xml_node root = d.first_child(), cSld = kid(root, "cSld");
    s.hidden = !attrB(root, "show", true);
    s.showMasterSp = attrB(root, "showMasterSp", true);
    parseClrMap(path(root, {"clrMapOvr", "overrideClrMapping"}), s.clrMapOvr);
    parseBg(cSld, s.bg, s.bgRef, s.bgRefClr, s.hasBg);
    parseTree(kid(cSld, "spTree"), s.rels, &deck, part, s.shapes);
}

static bool parsePackage(Deck &deck, std::string &err) {
    xml_document ct;
    bool fresh = !deck.parts.count("[Content_Types].xml") && !deck.ctOverride.empty();   // built by newDeck
    if (!fresh && !parse(ct, partText(deck, "[Content_Types].xml"))) { err = "The file is not a PowerPoint presentation (no content types)."; return false; }
    for (xml_node n : ct.first_child().children()) {
        if (is(n, "Default")) {
            std::string e = n.attribute("Extension").value();
            for (auto &ch : e) ch = (char)tolower((unsigned char)ch);
            deck.ctDefault[e] = n.attribute("ContentType").value();
        } else if (is(n, "Override")) deck.ctOverride[resolveTarget("", n.attribute("PartName").value())] = n.attribute("ContentType").value();
    }
    auto root = readRels(deck, "");
    deck.presPart = findRel(root, "officeDocument");
    if (deck.presPart.empty() || !deck.parts.count(deck.presPart)) { err = "The file is not a PowerPoint presentation."; return false; }
    xml_document pd;
    if (!parse(pd, partText(deck, deck.presPart))) { err = "presentation.xml could not be read."; return false; }
    xml_node pres = pd.first_child();
    if (!is(pres, "presentation")) { err = "The file is not a PowerPoint presentation."; return false; }
    auto prels = readRels(deck, deck.presPart);
    xml_node sz = kid(pres, "sldSz");
    deck.cx = attrI(sz, "cx", 12192000);
    deck.cy = attrI(sz, "cy", 6858000);
    parseListStyle(kid(pres, "defaultTextStyle"), deck.defaultText);
    for (xml_node m : kid(pres, "sldMasterIdLst").children()) {
        auto it = prels.find(m.attribute("r:id").value());
        if (it == prels.end() || !deck.parts.count(it->second.target)) continue;
        auto ms = parseMaster(deck, it->second.target, false);
        deck.masters[ms->part] = ms;
        deck.masterOrder.push_back(ms->part);
        for (auto &l : ms->layouts)
            if (deck.parts.count(l) && !deck.layouts.count(l)) deck.layouts[l] = parseMaster(deck, l, true);
    }
    if (deck.masters.empty()) { err = "The presentation has no slide master."; return false; }
    for (xml_node sl : kid(pres, "sldIdLst").children()) {
        std::string rid = sl.attribute("r:id").value();
        auto it = prels.find(rid);
        if (it == prels.end() || !deck.parts.count(it->second.target)) continue;
        auto s = std::make_shared<Slide>();
        s->sldId = (unsigned)attrI(sl, "id", 0);
        parseSlide(deck, it->second.target, *s);
        if (!deck.layouts.count(s->layout)) {          // layout not listed by its master: load it anyway
            if (!deck.parts.count(s->layout)) continue;
            deck.layouts[s->layout] = parseMaster(deck, s->layout, true);
            std::string mp = deck.layouts[s->layout]->parent;
            if (!deck.masters.count(mp) && deck.parts.count(mp)) { deck.masters[mp] = parseMaster(deck, mp, false); deck.masterOrder.push_back(mp); }
        }
        deck.presSlideRel[s->part] = rid;
        deck.slides.push_back(s);
    }
    return true;
}

bool loadPptxBytes(const std::vector<uint8_t> &bytes, Deck &deck, std::string &err) {
    deck = Deck();
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) {
        if (bytes.size() >= 8 && !memcmp(bytes.data(), "\xD0\xCF\x11\xE0", 4)) err = "This is an old-format PowerPoint (.ppt) or a password-protected file, which Bildspel cannot open.";
        else err = "The file is not a valid .pptx (not a zip package).";
        return false;
    }
    for (mz_uint i = 0, n = mz_zip_reader_get_num_files(&zip); i < n; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory) continue;
        size_t size = 0;
        void *p = mz_zip_reader_extract_to_heap(&zip, i, &size, 0);
        if (!p) continue;
        std::string name = st.m_filename;
        if (!name.empty() && name[0] == '/') name.erase(0, 1);
        deck.parts[name].assign((uint8_t *)p, (uint8_t *)p + size);
        mz_free(p);
    }
    mz_zip_reader_end(&zip);
    return parsePackage(deck, err);
}

static bool readFile(const std::wstring &path, std::vector<uint8_t> &out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    GetFileSizeEx(f, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    bool ok = sz.QuadPart < 0x7fffffff && ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    CloseHandle(f);
    return ok;
}

bool loadPptx(const std::wstring &path, Deck &deck, std::string &err) {
    std::vector<uint8_t> bytes;
    if (!readFile(path, bytes)) { err = "The file could not be read. It may be open in another program."; return false; }
    return loadPptxBytes(bytes, deck, err);
}

// ---------------- writing DrawingML ----------------
static std::string hex6(uint32_t c) {
    char b[8];
    sprintf_s(b, "%06X", c & 0xFFFFFF);
    return b;
}
static void writeColor(xml_node parent, const ColorSpec &c) {
    xml_node n = c.kind == ColorSpec::Scheme ? parent.append_child("a:schemeClr") : parent.append_child("a:srgbClr");
    n.append_attribute("val") = c.kind == ColorSpec::Scheme ? c.scheme.c_str() : hex6(c.rgb).c_str();
    for (auto &m : c.mods) n.append_child(("a:" + m.first).c_str()).append_attribute("val") = m.second;
}
// Replaces a solid/no fill; gradient, picture and pattern fills are left as they are in the file.
static void writeFill(xml_node parent, const Fill &f, std::initializer_list<const char *> order) {
    if (f.kind != Fill::None && f.kind != Fill::Solid) return;
    removeKids(parent, {FILLS});
    if (f.kind == Fill::None) insertOrdered(parent, "a:noFill", order);
    else writeColor(insertOrdered(parent, "a:solidFill", order), f.color);
}
static void writeLine(xml_node spPr, const LineSpec &l) {
    if (!l.present) return;
    xml_node n = ensureOrdered(spPr, "a:ln", SPPR_ORDER);
    if (l.w >= 0) setA(n, "w", (long long)l.w); else delA(n, "w");
    writeFill(n, l.fill, LN_ORDER);
    if (!l.dash.empty()) setA(ensureOrdered(n, "a:prstDash", LN_ORDER), "val", l.dash);
    auto end = [&](const char *q, const char *local, const std::string &t) {
        if (t.empty()) { removeKids(n, {local}); return; }
        setA(ensureOrdered(n, q, LN_ORDER), "type", t);
    };
    end("a:headEnd", "headEnd", l.head);
    end("a:tailEnd", "tailEnd", l.tail);
}
static void writeRunProps(xml_node r, const RunProps &p) {
    if (p.sz > 0) setA(r, "sz", (long long)p.sz); else delA(r, "sz");
    if (p.b >= 0) setA(r, "b", p.b ? "1" : "0"); else delA(r, "b");
    if (p.i >= 0) setA(r, "i", p.i ? "1" : "0"); else delA(r, "i");
    if (!p.u.empty()) setA(r, "u", p.u); else delA(r, "u");
    if (!p.strike.empty()) setA(r, "strike", p.strike); else delA(r, "strike");
    if (!p.cap.empty()) setA(r, "cap", p.cap); else delA(r, "cap");
    if (p.baseline) setA(r, "baseline", (long long)p.baseline); else delA(r, "baseline");
    if (p.color.set()) {
        removeKids(r, {FILLS});
        writeColor(insertOrdered(r, "a:solidFill", RPR_ORDER), p.color);
    }
    if (!p.latin.empty()) setA(ensureOrdered(r, "a:latin", RPR_ORDER), "typeface", p.latin);
}
static bool runPropsEmpty(xml_node r) { return !r.first_attribute() && !r.first_child(); }
static std::string xmlSafe(const std::wstring &w) {
    std::wstring s;
    for (wchar_t c : w) if (c >= 0x20 || c == L'\t') s += c;
    return utf8(s);
}
static void writePara(xml_node txBody, const Para &p) {
    xml_node pn = txBody.append_child("a:p");
    xml_node pPr = appendRaw(pn, p.pp.raw, "a:pPr");
    const ParaProps &pp = p.pp;
    if (pp.lvl > 0) setA(pPr, "lvl", (long long)pp.lvl); else delA(pPr, "lvl");
    if (!pp.algn.empty()) setA(pPr, "algn", pp.algn); else delA(pPr, "algn");
    if (pp.marL >= 0) setA(pPr, "marL", (long long)pp.marL); else delA(pPr, "marL");
    if (pp.indent != INT32_MIN) setA(pPr, "indent", (long long)pp.indent); else delA(pPr, "indent");
    if (pp.bu != ParaProps::BuInherit) {
        removeKids(pPr, {"buNone", "buAutoNum", "buChar", "buBlip"});
        if (pp.bu == ParaProps::BuNone) insertOrdered(pPr, "a:buNone", PPR_ORDER);
        else if (pp.bu == ParaProps::BuChar) {
            if (!pp.buFont.empty()) setA(ensureOrdered(pPr, "a:buFont", PPR_ORDER), "typeface", pp.buFont);
            setA(insertOrdered(pPr, "a:buChar", PPR_ORDER), "char", utf8(pp.buChar.empty() ? L"\x2022" : pp.buChar));
        } else {
            xml_node a = insertOrdered(pPr, "a:buAutoNum", PPR_ORDER);
            setA(a, "type", pp.buAuto.empty() ? "arabicPeriod" : pp.buAuto);
            if (pp.buStart != 1) setA(a, "startAt", (long long)pp.buStart);
        }
    }
    if (runPropsEmpty(pPr)) pn.remove_child(pPr);
    for (auto &r : p.runs) {
        xml_node rn = pn.append_child(r.kind == Run::Text ? "a:r" : r.kind == Run::Break ? "a:br" : "a:fld");
        if (r.kind == Run::Field) {
            rn.append_attribute("id") = r.fldId.c_str();
            if (!r.fldType.empty()) rn.append_attribute("type") = r.fldType.c_str();
        }
        xml_node rp = appendRaw(rn, r.rp.raw, "a:rPr");
        writeRunProps(rp, r.rp);
        if (runPropsEmpty(rp) && r.kind != Run::Field) rn.remove_child(rp);
        if (r.kind != Run::Break) rn.append_child("a:t").text().set(xmlSafe(r.text).c_str());
    }
    if (!p.endRp.raw.empty() || p.endRp.sz || p.endRp.color.set() || !p.endRp.latin.empty() || p.endRp.b >= 0 || p.endRp.i >= 0) {
        xml_node e = appendRaw(pn, p.endRp.raw, "a:endParaRPr");
        writeRunProps(e, p.endRp);
    }
}
static void writeTextBody(xml_node tx, const TextBody &t) {
    xml_node bp = kid(tx, "bodyPr");
    if (!bp) bp = tx.prepend_child("a:bodyPr");
    const BodyProps &b = t.bp;
    if (!b.anchor.empty()) setA(bp, "anchor", b.anchor); else delA(bp, "anchor");
    if (!b.wrap.empty()) setA(bp, "wrap", b.wrap); else delA(bp, "wrap");
    const char *ins[4] = {"lIns", "tIns", "rIns", "bIns"};
    int vals[4] = {b.lIns, b.tIns, b.rIns, b.bIns};
    for (int i = 0; i < 4; i++) if (vals[i] >= 0) setA(bp, ins[i], (long long)vals[i]); else delA(bp, ins[i]);
    if (b.fit != BodyProps::FitInherit) {
        removeKids(bp, {"noAutofit", "normAutofit", "spAutoFit"});
        if (b.fit == BodyProps::FitNone) insertOrdered(bp, "a:noAutofit", BODY_ORDER);
        else if (b.fit == BodyProps::FitShape) insertOrdered(bp, "a:spAutoFit", BODY_ORDER);
        else {
            xml_node n = insertOrdered(bp, "a:normAutofit", BODY_ORDER);
            if (b.fontScale != 100000) setA(n, "fontScale", (long long)b.fontScale);
            if (b.lnReduce) setA(n, "lnSpcReduction", (long long)b.lnReduce);
        }
    }
    if (!kid(tx, "lstStyle")) tx.insert_child_after("a:lstStyle", bp);
    removeKids(tx, {"p"});
    for (auto &p : t.paras) writePara(tx, p);
    if (t.paras.empty()) tx.append_child("a:p");
}
static void writeXfrm(xml_node parent, const char *qname, const Xfrm &x, bool group, std::initializer_list<const char *> order) {
    if (!x.set) { removeKids(parent, {"xfrm"}); return; }
    xml_node n = ensureOrdered(parent, qname, order);
    if (x.rot) setA(n, "rot", (long long)x.rot); else delA(n, "rot");
    if (x.flipH) setA(n, "flipH", "1"); else delA(n, "flipH");
    if (x.flipV) setA(n, "flipV", "1"); else delA(n, "flipV");
    while (n.first_child()) n.remove_child(n.first_child());
    xml_node o = n.append_child("a:off");
    o.append_attribute("x") = x.x;
    o.append_attribute("y") = x.y;
    xml_node e = n.append_child("a:ext");
    e.append_attribute("cx") = x.cx;
    e.append_attribute("cy") = x.cy;
    if (group) {
        xml_node co = n.append_child("a:chOff");
        co.append_attribute("x") = x.chx;
        co.append_attribute("y") = x.chy;
        xml_node ce = n.append_child("a:chExt");
        ce.append_attribute("cx") = x.chcx;
        ce.append_attribute("cy") = x.chcy;
    }
}
static void patchShape(xml_node n, const Shape &s) {
    xml_node nv = n.first_child();
    if (s.kind == Shape::Alt) {
        for (xpath_node c : n.select_nodes(".//*[local-name()='cNvPr']")) setA(c.node(), "id", (long long)s.id);
        return;
    }
    xml_node c = kid(nv, "cNvPr");
    setA(c, "id", (long long)s.id);
    setA(c, "name", s.name);
    if (s.kind == Shape::Sp || s.kind == Shape::Pic || s.kind == Shape::Cxn) {
        xml_node spPr = kid(n, "spPr");
        if (!spPr) spPr = s.kind == Shape::Pic ? n.insert_child_after("p:spPr", kid(n, "blipFill")) : n.insert_child_after("p:spPr", nv);
        writeXfrm(spPr, "a:xfrm", s.xf, false, SPPR_ORDER);
        // placeholders may leave their geometry to the layout
        if (s.custGeom.empty() && (!s.ph || kid(spPr, "prstGeom") || s.geom != "rect")) {
            xml_node g = ensureOrdered(spPr, "a:prstGeom", SPPR_ORDER);
            setA(g, "prst", s.geom);
            removeKids(g, {"avLst"});
            xml_node av = g.append_child("a:avLst");
            for (auto &a : s.adj) {
                xml_node gd = av.append_child("a:gd");
                gd.append_attribute("name") = a.first.c_str();
                gd.append_attribute("fmla") = ("val " + std::to_string(a.second)).c_str();
            }
        }
        writeFill(spPr, s.fill, SPPR_ORDER);
        writeLine(spPr, s.line);
        if (s.kind == Shape::Sp && s.hasText) writeTextBody(ensureOrdered(n, "p:txBody", SP_ORDER), s.text);
    } else if (s.kind == Shape::Group) {
        writeXfrm(kid(n, "grpSpPr"), "a:xfrm", s.xf, true, SPPR_ORDER);
        removeKids(n, {"sp", "grpSp", "graphicFrame", "cxnSp", "pic", "contentPart", "AlternateContent"});
        xml_node ext = kid(n, "extLst");
        for (auto &k : s.kids) {
            xml_document d;
            if (!parse(d, k.raw)) continue;
            patchShape(d.first_child(), k);
            if (ext) n.insert_copy_before(d.first_child(), ext); else n.append_copy(d.first_child());
        }
    } else if (s.kind == Shape::Frame) {
        writeXfrm(n, "p:xfrm", s.xf, false, {"nvGraphicFramePr", "xfrm", "graphic", "extLst"});
    }
}
// Rewrites r:* attributes through `map(oldId) -> newId`.
static void remapRels(xml_node n, const std::function<std::string(const std::string &)> &map) {
    for (xml_attribute a : n.attributes())
        if (!strncmp(a.name(), "r:", 2)) {
            std::string nid = map(a.value());
            if (!nid.empty()) a.set_value(nid.c_str());
        }
    for (xml_node c : n.children()) if (c.type() == node_element) remapRels(c, map);
}

// ---------------- templates for new content ----------------
static std::string spTreeHead() {
    return "<p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>"
           "<p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";
}
static Shape shapeFrom(const std::string &xml) {
    Shape s;
    xml_document d;
    parse(d, xml);
    parseShape(d.first_child(), {}, nullptr, "", s);
    return s;
}
Shape makeShape(const std::string &geom, EMU x, EMU y, EMU cx, EMU cy, int id) {
    bool line = geom == "line" || geom == "straightConnector1";
    Shape s = line ? shapeFrom("<p:cxnSp><p:nvCxnSpPr><p:cNvPr id=\"0\" name=\"\"/><p:cNvCxnSpPr/><p:nvPr/></p:nvCxnSpPr><p:spPr/>"
                               "<p:style><a:lnRef idx=\"1\"><a:schemeClr val=\"accent1\"/></a:lnRef><a:fillRef idx=\"0\"><a:schemeClr val=\"accent1\"/></a:fillRef>"
                               "<a:effectRef idx=\"0\"><a:schemeClr val=\"accent1\"/></a:effectRef><a:fontRef idx=\"minor\"><a:schemeClr val=\"tx1\"/></a:fontRef></p:style></p:cxnSp>")
                   : shapeFrom("<p:sp><p:nvSpPr><p:cNvPr id=\"0\" name=\"\"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr/>"
                               "<p:style><a:lnRef idx=\"2\"><a:schemeClr val=\"accent1\"><a:shade val=\"50000\"/></a:schemeClr></a:lnRef>"
                               "<a:fillRef idx=\"1\"><a:schemeClr val=\"accent1\"/></a:fillRef><a:effectRef idx=\"0\"><a:schemeClr val=\"accent1\"/></a:effectRef>"
                               "<a:fontRef idx=\"minor\"><a:schemeClr val=\"lt1\"/></a:fontRef></p:style>"
                               "<p:txBody><a:bodyPr rtlCol=\"0\" anchor=\"ctr\"/><a:lstStyle/><a:p><a:pPr algn=\"ctr\"/></a:p></p:txBody></p:sp>");
    s.geom = geom;
    s.id = id;
    s.xf.set = true;
    s.xf.x = x; s.xf.y = y; s.xf.cx = cx; s.xf.cy = cy;
    if (geom == "straightConnector1") { s.line.present = true; s.line.tail = "triangle"; }
    static const std::pair<const char *, const char *> names[] = {{"rect", "Rectangle"}, {"roundRect", "Rectangle: Rounded Corners"}, {"ellipse", "Oval"},
        {"triangle", "Isosceles Triangle"}, {"rightArrow", "Arrow: Right"}, {"line", "Straight Connector"}, {"straightConnector1", "Straight Arrow Connector"},
        {"star5", "Star: 5 Points"}, {"diamond", "Diamond"}, {"hexagon", "Hexagon"}, {"chevron", "Arrow: Chevron"}, {"wedgeRectCallout", "Speech Bubble: Rectangle"}};
    std::string base = "Shape";
    for (auto &n : names) if (geom == n.first) base = n.second;
    s.name = base + " " + std::to_string(id - 1);
    return s;
}
Shape makeTextBox(EMU x, EMU y, EMU cx, EMU cy, int id, bool wrap) {
    Shape s = shapeFrom(std::string("<p:sp><p:nvSpPr><p:cNvPr id=\"0\" name=\"\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/></p:nvSpPr><p:spPr>"
                                    "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:noFill/></p:spPr>"
                                    "<p:txBody><a:bodyPr wrap=\"") + (wrap ? "square" : "none") + "\" rtlCol=\"0\"><a:spAutoFit/></a:bodyPr><a:lstStyle/><a:p/></p:txBody></p:sp>");
    s.id = id;
    s.name = "TextBox " + std::to_string(id - 1);
    s.xf.set = true;
    s.xf.x = x; s.xf.y = y; s.xf.cx = cx; s.xf.cy = cy;
    return s;
}
Shape makePicture(const std::string &part, EMU x, EMU y, EMU cx, EMU cy, int id, const std::wstring &name) {
    Shape s = shapeFrom("<p:pic><p:nvPicPr><p:cNvPr id=\"0\" name=\"\"/><p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr>"
                        "<p:blipFill><a:blip r:embed=\"rIdImg\"/><a:stretch><a:fillRect/></a:stretch></p:blipFill>"
                        "<p:spPr><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
    s.rels["rIdImg"] = Rel{REL_IMAGE, part, false};
    s.imgRel = "rIdImg";
    s.id = id;
    s.name = name.empty() ? "Picture " + std::to_string(id - 1) : utf8(name);
    s.xf.set = true;
    s.xf.x = x; s.xf.y = y; s.xf.cx = cx; s.xf.cy = cy;
    return s;
}
static Shape makePlaceholder(const Shape &lay, int id) {
    std::string ph = "<p:ph";
    if (!lay.phType.empty()) ph += " type=\"" + lay.phType + "\"";
    if (lay.phIdx >= 0) ph += " idx=\"" + std::to_string(lay.phIdx) + "\"";
    {   // carry sz/orient so PowerPoint matches the same layout slot
        xml_document d;
        parse(d, lay.raw);
        xml_node p = path(d.first_child(), {"nvSpPr", "nvPr", "ph"});
        for (const char *a : {"orient", "sz"}) if (p.attribute(a)) ph += std::string(" ") + a + "=\"" + p.attribute(a).value() + "\"";
    }
    ph += "/>";
    static const std::pair<const char *, const char *> names[] = {{"title", "Title"}, {"ctrTitle", "Title"}, {"subTitle", "Subtitle"}, {"body", "Text Placeholder"},
        {"pic", "Picture Placeholder"}, {"chart", "Chart Placeholder"}, {"tbl", "Table Placeholder"}, {"dt", "Date Placeholder"}, {"ftr", "Footer Placeholder"}, {"sldNum", "Slide Number Placeholder"}};
    std::string nm = "Content Placeholder";
    for (auto &n : names) if (lay.phType == n.first) nm = n.second;
    Shape s = shapeFrom("<p:sp><p:nvSpPr><p:cNvPr id=\"0\" name=\"\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr>" + ph +
                        "</p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:lstStyle/><a:p/></p:txBody></p:sp>");
    s.id = id;
    s.name = nm + " " + std::to_string(id - 1);
    return s;
}

static bool phOnNewSlide(const std::string &t) { return t != "dt" && t != "ftr" && t != "sldNum" && t != "hdr"; }

std::shared_ptr<Slide> slideFromLayout(const Deck &deck, const std::string &layoutPart) {
    auto s = std::make_shared<Slide>();
    s->layout = layoutPart;
    s->raw = std::string(DECL) + "<p:sld " + NS + "><p:cSld><p:spTree>" + spTreeHead() + "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>";
    auto it = deck.layouts.find(layoutPart);
    if (it != deck.layouts.end())
        for (auto &l : it->second->shapes)
            if (l.ph && phOnNewSlide(l.phType)) s->shapes.push_back(makePlaceholder(l, s->nextId()));
    return s;
}

void applyLayout(const Deck &deck, Slide &s, const std::string &layoutPart) {
    auto it = deck.layouts.find(layoutPart);
    if (it == deck.layouts.end()) return;
    // placeholders with nothing to inherit from in the new layout keep their current position
    for (auto &sh : s.shapes)
        if (sh.ph && !findPh(it->second->shapes, sh, false)) sh.xf = effXfrm(deck, s, sh);
    s.layout = layoutPart;
    for (auto &l : it->second->shapes) {
        if (!l.ph || !phOnNewSlide(l.phType)) continue;
        bool have = false;
        for (auto &sh : s.shapes) if (sh.ph && findPh(it->second->shapes, sh, false) == &l) have = true;
        if (!have) s.shapes.push_back(makePlaceholder(l, s.nextId()));
    }
}

static std::string phClass(const std::string &t) {
    if (t == "title" || t == "ctrTitle") return "title";
    if (t == "dt" || t == "ftr" || t == "sldNum" || t == "hdr" || t == "sldImg") return t;
    return "body";
}
const Shape *findPh(const std::vector<Shape> &shapes, const Shape &s, bool inMaster) {
    if (!s.ph) return nullptr;
    if (!inMaster && s.phIdx >= 0)
        for (auto &x : shapes) if (x.ph && x.phIdx == s.phIdx) return &x;
    auto type = [](const Shape &x) { return x.phType.empty() ? std::string("obj") : x.phType; };
    for (auto &x : shapes) if (x.ph && type(x) == type(s)) return &x;
    for (auto &x : shapes) if (x.ph && phClass(type(x)) == phClass(type(s))) return &x;
    return nullptr;
}
Xfrm effXfrm(const Deck &deck, const Slide &slide, const Shape &s) {
    if (s.xf.set || !s.ph) return s.xf;
    const Master *lay = deck.layoutOf(slide), *mas = deck.masterOf(lay);
    if (lay) if (const Shape *p = findPh(lay->shapes, s, false); p && p->xf.set) return p->xf;
    if (mas) {
        const Shape *lp = lay ? findPh(lay->shapes, s, false) : nullptr;
        if (const Shape *p = findPh(mas->shapes, lp ? *lp : s, true); p && p->xf.set) return p->xf;
    }
    return s.xf;
}

const Master *Deck::layoutOf(const Slide &s) const {
    auto it = layouts.find(s.layout);
    return it == layouts.end() ? nullptr : it->second.get();
}
const Master *Deck::masterOf(const Master *layout) const {
    if (!layout) return masterOrder.empty() ? nullptr : masters.at(masterOrder[0]).get();
    auto it = masters.find(layout->parent);
    return it == masters.end() ? nullptr : it->second.get();
}
const Theme &Deck::themeOf(const Master *master) const {
    static const Theme def;
    if (!master) return def;
    auto it = themes.find(master->theme);
    return it == themes.end() ? def : it->second;
}
std::string Deck::addMedia(const std::vector<uint8_t> &bytes, const std::string &ext) {
    for (auto &kv : parts)          // the same picture twice is stored once
        if (kv.first.rfind("ppt/media/", 0) == 0 && kv.second == bytes) return kv.first;
    for (;;) {
        std::string p = "ppt/media/image" + std::to_string(++mediaCounter) + "." + ext;
        if (!parts.count(p)) {
            parts[p] = bytes;
            std::string e = ext;
            for (auto &ch : e) ch = (char)tolower((unsigned char)ch);
            if (!ctDefault.count(e)) ctDefault[e] = e == "jpg" || e == "jpeg" ? "image/jpeg" : e == "emf" ? "image/x-emf" : e == "wmf" ? "image/x-wmf" : e == "svg" ? "image/svg+xml" : "image/" + e;
            return p;
        }
    }
}
const std::string &layoutName(const Deck &deck, const std::string &part) {
    static const std::string none;
    auto it = deck.layouts.find(part);
    return it == deck.layouts.end() ? none : it->second->name;
}

// ---------------- the blank-presentation template ----------------
static std::string lvlXml(int lvl, int sz, const char *extra, const char *bullet, int marL, int indent, const char *font, const char *spcBef, const char *lnSpc) {
    char b[4096];
    sprintf_s(b, "<a:lvl%dpPr marL=\"%d\" indent=\"%d\" algn=\"l\" defTabSz=\"914400\" rtl=\"0\" eaLnBrk=\"1\" latinLnBrk=\"0\" hangingPunct=\"1\">%s%s%s"
                 "<a:defRPr sz=\"%d\" kern=\"1200\"%s><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill><a:latin typeface=\"%s\"/><a:ea typeface=\"%s\"/><a:cs typeface=\"%s\"/></a:defRPr></a:lvl%dpPr>",
              lvl, marL, indent, lnSpc, spcBef, bullet, sz, extra, font, strcmp(font, "+mj-lt") ? "+mn-ea" : "+mj-ea", strcmp(font, "+mj-lt") ? "+mn-cs" : "+mj-cs", lvl);
    return b;
}
static std::string phSp(int id, const std::string &name, const std::string &ph, EMU x, EMU y, EMU cx, EMU cy, const std::string &bodyPr, const std::string &lst, const std::string &paras) {
    std::string xf = cx ? "<a:xfrm><a:off x=\"" + std::to_string(x) + "\" y=\"" + std::to_string(y) + "\"/><a:ext cx=\"" + std::to_string(cx) + "\" cy=\"" + std::to_string(cy) + "\"/></a:xfrm>" : "";
    return "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"" + name + "\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr>" + ph +
           "</p:nvPr></p:nvSpPr><p:spPr>" + xf + (cx ? "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>" : "") + "</p:spPr><p:txBody>" + bodyPr + "<a:lstStyle>" + lst +
           "</a:lstStyle>" + paras + "</p:txBody></p:sp>";
}
static std::string para(const char *text, int lvl = 0) {
    std::string p = "<a:p>";
    if (lvl) p += "<a:pPr lvl=\"" + std::to_string(lvl) + "\"/>";
    return p + "<a:r><a:rPr lang=\"en-US\"/><a:t>" + text + "</a:t></a:r></a:p>";
}
static const char *const FOOTER_PARAS[3] = {
    "<a:p><a:fld id=\"{B3B0B6A6-4C2E-4E0F-9B2B-6B1B7C0D0001}\" type=\"datetimeFigureOut\"><a:rPr lang=\"en-US\"/><a:t>1/1/2026</a:t></a:fld><a:endParaRPr lang=\"en-US\"/></a:p>",
    "<a:p><a:endParaRPr lang=\"en-US\"/></a:p>",
    "<a:p><a:fld id=\"{B3B0B6A6-4C2E-4E0F-9B2B-6B1B7C0D0002}\" type=\"slidenum\"><a:rPr lang=\"en-US\"/><a:t>&#8249;#&#8250;</a:t></a:fld><a:endParaRPr lang=\"en-US\"/></a:p>"};

static std::string footers(int firstId, bool master) {
    const char *names[3] = {"Date Placeholder", "Footer Placeholder", "Slide Number Placeholder"};
    const char *types[3] = {"dt", "ftr", "sldNum"};
    const char *algn[3] = {"l", "ctr", "r"};
    EMU xs[3] = {838200, 4038600, 8610600}, ws[3] = {2743200, 4114800, 2743200};
    std::string s;
    for (int i = 0; i < 3; i++) {
        std::string ph = std::string("<p:ph type=\"") + types[i] + "\" sz=\"" + (i == 1 ? "quarter" : "half") + "\" idx=\"" + std::to_string(10 + i) + "\"/>";
        if (master) ph = std::string("<p:ph type=\"") + types[i] + "\" sz=\"" + (i == 1 ? "quarter" : "half") + "\" idx=\"" + std::to_string(2 + i) + "\"/>";
        std::string lst = master ? std::string("<a:lvl1pPr algn=\"") + algn[i] + "\"><a:defRPr sz=\"1200\"><a:solidFill><a:schemeClr val=\"tx1\"><a:tint val=\"75000\"/></a:schemeClr></a:solidFill></a:defRPr></a:lvl1pPr>" : "";
        s += phSp(firstId + i, std::string(names[i]) + " " + std::to_string(firstId + i - 1), ph, xs[i], 6356350, master ? ws[i] : 0, 365125,
                  master ? "<a:bodyPr vert=\"horz\" lIns=\"91440\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" rtlCol=\"0\" anchor=\"ctr\"/>" : "<a:bodyPr/>", lst, FOOTER_PARAS[i]);
    }
    return s;
}

static std::string themeXml(const char *name) {
    std::string fills = "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
                        "<a:solidFill><a:schemeClr val=\"phClr\"><a:tint val=\"50000\"/></a:schemeClr></a:solidFill>"
                        "<a:solidFill><a:schemeClr val=\"phClr\"><a:shade val=\"80000\"/></a:schemeClr></a:solidFill>";
    std::string lines;
    for (int w : {6350, 12700, 19050})
        lines += "<a:ln w=\"" + std::to_string(w) + "\" cap=\"flat\" cmpd=\"sng\" algn=\"ctr\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:prstDash val=\"solid\"/><a:miter lim=\"800000\"/></a:ln>";
    return std::string(DECL) + "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"" + name + "\"><a:themeElements>"
           "<a:clrScheme name=\"Bildspel\"><a:dk1><a:sysClr val=\"windowText\" lastClr=\"000000\"/></a:dk1><a:lt1><a:sysClr val=\"window\" lastClr=\"FFFFFF\"/></a:lt1>"
           "<a:dk2><a:srgbClr val=\"44546A\"/></a:dk2><a:lt2><a:srgbClr val=\"E7E6E6\"/></a:lt2><a:accent1><a:srgbClr val=\"4472C4\"/></a:accent1>"
           "<a:accent2><a:srgbClr val=\"ED7D31\"/></a:accent2><a:accent3><a:srgbClr val=\"A5A5A5\"/></a:accent3><a:accent4><a:srgbClr val=\"FFC000\"/></a:accent4>"
           "<a:accent5><a:srgbClr val=\"5B9BD5\"/></a:accent5><a:accent6><a:srgbClr val=\"70AD47\"/></a:accent6><a:hlink><a:srgbClr val=\"0563C1\"/></a:hlink>"
           "<a:folHlink><a:srgbClr val=\"954F72\"/></a:folHlink></a:clrScheme>"
           "<a:fontScheme name=\"Bildspel\"><a:majorFont><a:latin typeface=\"Calibri Light\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:majorFont>"
           "<a:minorFont><a:latin typeface=\"Calibri\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:minorFont></a:fontScheme>"
           "<a:fmtScheme name=\"Bildspel\"><a:fillStyleLst>" + fills + "</a:fillStyleLst><a:lnStyleLst>" + lines + "</a:lnStyleLst>"
           "<a:effectStyleLst><a:effectStyle><a:effectLst/></a:effectStyle><a:effectStyle><a:effectLst/></a:effectStyle><a:effectStyle><a:effectLst/></a:effectStyle></a:effectStyleLst>"
           "<a:bgFillStyleLst>" + fills + "</a:bgFillStyleLst></a:fmtScheme></a:themeElements><a:objectDefaults/><a:extraClrSchemeLst/></a:theme>";
}

static const char *const CLRMAP = "bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" "
                                  "accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"";

static void putPart(Deck &d, const std::string &name, const std::string &xml, const char *type) {
    d.parts[name].assign(xml.begin(), xml.end());
    if (type) d.ctOverride[name] = type;
}

static std::string notesMasterXml() {
    std::string lst;
    for (int l = 1; l <= 9; l++) lst += lvlXml(l, 1200, "", "", (l - 1) * 457200, 0, "+mn-lt", "", "");
    return std::string(DECL) + "<p:notesMaster " + NS + "><p:cSld><p:bg><p:bgRef idx=\"1001\"><a:schemeClr val=\"bg1\"/></p:bgRef></p:bg><p:spTree>" + spTreeHead() +
           "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
           "<p:nvPr><p:ph type=\"sldImg\" idx=\"2\"/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"685800\" y=\"1143000\"/><a:ext cx=\"5486400\" cy=\"3086100\"/></a:xfrm>"
           "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:noFill/><a:ln w=\"12700\"><a:solidFill><a:prstClr val=\"black\"/></a:solidFill></a:ln></p:spPr></p:sp>" +
           phSp(3, "Notes Placeholder 2", "<p:ph type=\"body\" sz=\"quarter\" idx=\"3\"/>", 685800, 4400550, 5486400, 3600450,
                "<a:bodyPr vert=\"horz\" lIns=\"91440\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" rtlCol=\"0\"/>", "", para("Click to edit Master text styles")) +
           "</p:spTree></p:cSld><p:clrMap " + CLRMAP + "/><p:notesStyle>" + lst + "</p:notesStyle></p:notesMaster>";
}

// Adds a notes master (with its own theme) to a deck that has none, so notes can be written.
static std::string ensureNotesMaster(Deck &d, std::map<std::string, Rel> &presRels) {
    std::string nm = findRel(presRels, "notesMaster");
    if (!nm.empty()) return nm;
    nm = "ppt/notesMasters/notesMaster1.xml";
    std::string theme;
    for (int i = 1;; i++) { theme = "ppt/theme/theme" + std::to_string(i) + ".xml"; if (!d.parts.count(theme)) break; }
    putPart(d, theme, themeXml("Bildspel Notes"), "application/vnd.openxmlformats-officedocument.theme+xml");
    putPart(d, nm, notesMasterXml(), (std::string(CT) + "notesMaster+xml").c_str());
    std::map<std::string, Rel> r{{"rId1", {REL_THEME, theme, false}}};
    putPart(d, relsPartOf(nm), relsXml(nm, r), nullptr);
    RelWriter w;
    w.rels = presRels;
    w.add("", {REL_NOTESMASTER, nm, false});
    presRels = w.rels;
    return nm;
}

void newDeck(Deck &deck) {
    deck = Deck();
    Deck &d = deck;
    d.ctDefault["rels"] = "application/vnd.openxmlformats-package.relationships+xml";
    d.ctDefault["xml"] = "application/xml";
    d.ctDefault["png"] = "image/png";
    d.ctDefault["jpeg"] = "image/jpeg";
    const std::string ct = CT;
    putPart(d, "_rels/.rels", relsXml("", {{"rId1", {"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument", "ppt/presentation.xml", false}}}), nullptr);

    // master: text styles
    std::string title = lvlXml(1, 4400, "", "<a:buNone/>", 0, 0, "+mj-lt", "<a:spcBef><a:spcPct val=\"0\"/></a:spcBef>", "<a:lnSpc><a:spcPct val=\"90000\"/></a:lnSpc>");
    std::string body, other;
    int sizes[9] = {2800, 2400, 2000, 1800, 1800, 1800, 1800, 1800, 1800};
    for (int l = 1; l <= 9; l++) {
        body += lvlXml(l, sizes[l - 1], "", "<a:buFont typeface=\"Arial\" panose=\"020B0604020202020204\" pitchFamily=\"34\" charset=\"0\"/><a:buChar char=\"&#8226;\"/>",
                       228600 + (l - 1) * 457200, -228600, "+mn-lt", l == 1 ? "<a:spcBef><a:spcPts val=\"1000\"/></a:spcBef>" : "<a:spcBef><a:spcPts val=\"500\"/></a:spcBef>",
                       "<a:lnSpc><a:spcPct val=\"90000\"/></a:lnSpc>");
        other += lvlXml(l, 1800, "", "", (l - 1) * 457200, 0, "+mn-lt", "", "");
    }
    std::string bodyParas = para("Click to edit Master text styles") + para("Second level", 1) + para("Third level", 2) + para("Fourth level", 3) + para("Fifth level", 4);
    std::string bodyPr = "<a:bodyPr vert=\"horz\" lIns=\"91440\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" rtlCol=\"0\">";
    std::string master = std::string(DECL) + "<p:sldMaster " + NS + "><p:cSld><p:bg><p:bgRef idx=\"1001\"><a:schemeClr val=\"bg1\"/></p:bgRef></p:bg><p:spTree>" + spTreeHead() +
                         phSp(2, "Title Placeholder 1", "<p:ph type=\"title\"/>", 838200, 365125, 10515600, 1325563, bodyPr + "<a:normAutofit/></a:bodyPr>", "", para("Click to edit Master title style")) +
                         phSp(3, "Text Placeholder 2", "<p:ph type=\"body\" idx=\"1\"/>", 838200, 1825625, 10515600, 4351338, bodyPr + "<a:normAutofit/></a:bodyPr>", "", bodyParas) +
                         footers(4, true) + "</p:spTree></p:cSld><p:clrMap " + CLRMAP + "/><p:sldLayoutIdLst>";
    struct L { const char *type, *name; std::string shapes; };
    std::string ttl = phSp(2, "Title 1", "<p:ph type=\"title\"/>", 0, 0, 0, 0, "<a:bodyPr/>", "", para("Click to edit Master title style"));
    std::vector<L> layouts = {
        {"title", "Title Slide",
         phSp(2, "Title 1", "<p:ph type=\"ctrTitle\"/>", 1524000, 1122363, 9144000, 2387600, "<a:bodyPr anchor=\"b\"/>",
              "<a:lvl1pPr algn=\"ctr\"><a:defRPr sz=\"6000\"/></a:lvl1pPr>", para("Click to edit Master title style")) +
             phSp(3, "Subtitle 2", "<p:ph type=\"subTitle\" idx=\"1\"/>", 1524000, 3602038, 9144000, 1655762, "<a:bodyPr/>",
                  "<a:lvl1pPr marL=\"0\" indent=\"0\" algn=\"ctr\"><a:buNone/><a:defRPr sz=\"2400\"/></a:lvl1pPr><a:lvl2pPr marL=\"457200\" indent=\"0\" algn=\"ctr\"><a:buNone/><a:defRPr sz=\"2000\"/></a:lvl2pPr>",
                  para("Click to edit Master subtitle style"))},
        {"obj", "Title and Content", ttl + phSp(3, "Content Placeholder 2", "<p:ph idx=\"1\"/>", 0, 0, 0, 0, "<a:bodyPr/>", "", bodyParas)},
        {"secHead", "Section Header",
         phSp(2, "Title 1", "<p:ph type=\"title\"/>", 831850, 1709738, 10515600, 2852737, "<a:bodyPr anchor=\"b\"/>", "<a:lvl1pPr><a:defRPr sz=\"6000\"/></a:lvl1pPr>", para("Click to edit Master title style")) +
             phSp(3, "Text Placeholder 2", "<p:ph type=\"body\" idx=\"1\"/>", 831850, 4589463, 10515600, 1500187, "<a:bodyPr/>",
                  "<a:lvl1pPr marL=\"0\" indent=\"0\"><a:buNone/><a:defRPr sz=\"2400\"><a:solidFill><a:schemeClr val=\"tx1\"><a:tint val=\"75000\"/></a:schemeClr></a:solidFill></a:defRPr></a:lvl1pPr>",
                  para("Click to edit Master text styles"))},
        {"twoObj", "Two Content",
         ttl + phSp(3, "Content Placeholder 2", "<p:ph sz=\"half\" idx=\"1\"/>", 838200, 1825625, 5181600, 4351338, "<a:bodyPr/>", "", bodyParas) +
             phSp(4, "Content Placeholder 3", "<p:ph sz=\"half\" idx=\"2\"/>", 6172200, 1825625, 5181600, 4351338, "<a:bodyPr/>", "", bodyParas)},
        {"titleOnly", "Title Only", ttl},
        {"blank", "Blank", ""},
    };
    std::map<std::string, Rel> mrels;
    for (size_t i = 0; i < layouts.size(); i++) {
        std::string part = "ppt/slideLayouts/slideLayout" + std::to_string(i + 1) + ".xml";
        std::string xml = std::string(DECL) + "<p:sldLayout " + NS + " type=\"" + layouts[i].type + "\" preserve=\"1\"><p:cSld name=\"" + layouts[i].name + "\"><p:spTree>" +
                          spTreeHead() + layouts[i].shapes + footers(10, false) + "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>";
        putPart(d, part, xml, (ct + "slideLayout+xml").c_str());
        putPart(d, relsPartOf(part), relsXml(part, {{"rId1", {REL_MASTER, "ppt/slideMasters/slideMaster1.xml", false}}}), nullptr);
        std::string rid = "rId" + std::to_string(i + 1);
        mrels[rid] = {REL_LAYOUT, part, false};
        master += "<p:sldLayoutId id=\"" + std::to_string(2147483649u + i) + "\" r:id=\"" + rid + "\"/>";
    }
    master += "</p:sldLayoutIdLst><p:txStyles><p:titleStyle>" + title + "</p:titleStyle><p:bodyStyle>" + body + "</p:bodyStyle><p:otherStyle>" + other +
              "</p:otherStyle></p:txStyles></p:sldMaster>";
    mrels["rId" + std::to_string(layouts.size() + 1)] = {REL_THEME, "ppt/theme/theme1.xml", false};
    putPart(d, "ppt/slideMasters/slideMaster1.xml", master, (ct + "slideMaster+xml").c_str());
    putPart(d, "ppt/slideMasters/_rels/slideMaster1.xml.rels", relsXml("ppt/slideMasters/slideMaster1.xml", mrels), nullptr);
    putPart(d, "ppt/theme/theme1.xml", themeXml("Bildspel"), "application/vnd.openxmlformats-officedocument.theme+xml");

    std::string deflt = "<a:defPPr><a:defRPr lang=\"en-US\"/></a:defPPr>";
    for (int l = 1; l <= 9; l++) deflt += lvlXml(l, 1800, "", "", (l - 1) * 457200, 0, "+mn-lt", "", "");
    putPart(d, "ppt/presentation.xml",
            std::string(DECL) + "<p:presentation " + NS + " saveSubsetFonts=\"1\"><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst>"
                                "<p:sldSz cx=\"12192000\" cy=\"6858000\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/><p:defaultTextStyle>" + deflt + "</p:defaultTextStyle></p:presentation>",
            (ct + "presentation.main+xml").c_str());
    putPart(d, "ppt/presProps.xml", std::string(DECL) + "<p:presentationPr " + NS + "/>", (ct + "presProps+xml").c_str());
    putPart(d, "ppt/viewProps.xml", std::string(DECL) + "<p:viewPr " + NS + "><p:normalViewPr><p:restoredLeft sz=\"15620\"/><p:restoredTop sz=\"94660\"/></p:normalViewPr><p:gridSpacing cx=\"76200\" cy=\"76200\"/></p:viewPr>",
            (ct + "viewProps+xml").c_str());
    putPart(d, "ppt/tableStyles.xml", std::string(DECL) + "<a:tblStyleLst xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" def=\"{5C22544A-7EE6-4342-B048-85BDC9FD1C3A}\"/>",
            (ct + "tableStyles+xml").c_str());
    putPart(d, "ppt/_rels/presentation.xml.rels",
            relsXml("ppt/presentation.xml", {{"rId1", {REL_MASTER, "ppt/slideMasters/slideMaster1.xml", false}},
                                             {"rId2", {"http://schemas.openxmlformats.org/officeDocument/2006/relationships/presProps", "ppt/presProps.xml", false}},
                                             {"rId3", {"http://schemas.openxmlformats.org/officeDocument/2006/relationships/viewProps", "ppt/viewProps.xml", false}},
                                             {"rId4", {REL_THEME, "ppt/theme/theme1.xml", false}},
                                             {"rId5", {"http://schemas.openxmlformats.org/officeDocument/2006/relationships/tableStyles", "ppt/tableStyles.xml", false}}}),
            nullptr);
    std::string err;
    parsePackage(d, err);
    std::string first = d.masters.begin()->second->layouts.front();
    d.slides.push_back(slideFromLayout(d, first));
}

// ---------------- saving ----------------
static std::string ctFor(const std::string &part, const Deck &d) {
    auto it = d.ctOverride.find(part);
    if (it != d.ctOverride.end()) return it->second;
    std::string e = part.substr(part.rfind('.') + 1);
    for (auto &ch : e) ch = (char)tolower((unsigned char)ch);
    auto dt = d.ctDefault.find(e);
    return dt == d.ctDefault.end() ? "" : dt->second;
}

static std::string notesXml(const std::wstring &text) {
    xml_document d;
    std::string base = std::string(DECL) + "<p:notes " + NS + "><p:cSld><p:spTree>" + spTreeHead() +
                       "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
                       "<p:nvPr><p:ph type=\"sldImg\"/></p:nvPr></p:nvSpPr><p:spPr/></p:sp>"
                       "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"body\" idx=\"1\"/></p:nvPr></p:nvSpPr>"
                       "<p:spPr/><p:txBody><a:bodyPr/><a:lstStyle/></p:txBody></p:sp></p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:notes>";
    parse(d, base);
    xml_node tx = d.select_node("//p:txBody").node();
    std::wstring line;
    auto flush = [&] {
        xml_node p = tx.append_child("a:p");
        if (!line.empty()) {
            xml_node r = p.append_child("a:r");
            r.append_child("a:rPr").append_attribute("lang") = "en-US";
            r.append_child("a:t").text().set(xmlSafe(line).c_str());
        }
        line.clear();
    };
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == L'\r') continue;
        if (text[i] == L'\n') { flush(); continue; }
        line += text[i];
    }
    flush();
    return docString(d);
}

static void collectIds(const std::vector<Shape> &v, std::set<int> &ids) {
    for (auto &s : v) { ids.insert(s.id); collectIds(s.kids, ids); }
}

static std::string slideXml(Slide &s, RelWriter &rw) {
    xml_document d;
    parse(d, s.raw);
    xml_node root = d.first_child(), cSld = kid(root, "cSld"), tree = kid(cSld, "spTree");
    // relationships the XML does not mention (comments, SmartArt drawings...) keep their ids
    std::string layoutId;
    for (auto &kv : s.rels) if (relIs(kv.second.type, "slideLayout")) layoutId = kv.first;
    rw.add(layoutId.empty() ? "rId1" : layoutId, {REL_LAYOUT, s.layout, false});
    for (auto &kv : s.rels) {
        if (relIs(kv.second.type, "slideLayout") || relIs(kv.second.type, "notesSlide")) continue;
        if (s.raw.find("\"" + kv.first + "\"") == std::string::npos) rw.add(kv.first, kv.second);
    }
    // background and other slide-level references
    if (s.bgChanged) {
        removeKids(cSld, {"bg"});
        if (s.hasBg) {
            xml_node bg = cSld.prepend_child("p:bg");
            xml_node pr = bg.append_child("p:bgPr");
            writeFill(pr, s.bg, {FILLS, "effectLst", "effectDag", "extLst"});
            pr.append_child("a:effectLst");
        }
    }
    auto slideRel = [&](const std::string &id) { auto it = s.rels.find(id); return it == s.rels.end() ? std::string() : rw.add(id, it->second); };
    for (xml_node c : root.children()) if (c != cSld) remapRels(c, slideRel);
    for (xml_node c : cSld.children()) if (c != tree) remapRels(c, slideRel);
    // shapes
    for (xml_node c = tree.first_child(); c;) {
        xml_node next = c.next_sibling();
        if (!is(c, "nvGrpSpPr") && !is(c, "grpSpPr")) tree.remove_child(c);
        c = next;
    }
    for (auto &sh : s.shapes) {
        xml_document sd;
        if (!parse(sd, sh.raw)) continue;
        xml_node n = sd.first_child();
        patchShape(n, sh);
        remapRels(n, [&](const std::string &id) { auto it = sh.rels.find(id); return it == sh.rels.end() ? std::string() : rw.add(id, it->second); });
        tree.append_copy(n);
    }
    // animations that point at deleted shapes would make PowerPoint repair the file
    if (xml_node timing = kid(root, "timing")) {
        std::set<int> ids;
        collectIds(s.shapes, ids);
        bool ok = true;
        for (xpath_node n : timing.select_nodes(".//*[@spid]")) if (!ids.count(atoi(n.node().attribute("spid").value()))) ok = false;
        if (!ok) root.remove_child(timing);
    }
    if (s.hidden) setA(root, "show", "0"); else delA(root, "show");
    return docString(d);
}

static void patchPresentation(xml_document &pd, Deck &deck, const std::map<std::string, std::string> &slideRid, bool addedNotesMaster, const std::string &nmRid) {
    xml_node pres = pd.first_child();
    static const std::initializer_list<const char *> ORDER = {"sldMasterIdLst", "notesMasterIdLst", "handoutMasterIdLst", "sldIdLst", "sldSz", "notesSz", "smartTags",
                                                              "embeddedFontLst", "custShowLst", "photoAlbum", "custDataLst", "kinsoku", "defaultTextStyle", "modifyVerifier", "extLst"};
    if (addedNotesMaster) {
        removeKids(pres, {"notesMasterIdLst"});
        insertOrdered(pres, "p:notesMasterIdLst", ORDER).append_child("p:notesMasterId").append_attribute("r:id") = nmRid.c_str();
    }
    removeKids(pres, {"sldIdLst"});
    if (!deck.slides.empty()) {
        xml_node lst = insertOrdered(pres, "p:sldIdLst", ORDER);
        unsigned maxId = 255;
        for (auto &s : deck.slides) maxId = std::max(maxId, s->sldId);
        std::set<unsigned> used;
        for (auto &s : deck.slides) {
            if (!s->sldId || used.count(s->sldId)) s->sldId = ++maxId;
            used.insert(s->sldId);
            xml_node n = lst.append_child("p:sldId");
            n.append_attribute("id") = s->sldId;
            n.append_attribute("r:id") = slideRid.at(s->part).c_str();
        }
    }
    // custom shows: drop slides that are gone
    std::set<std::string> rids;
    for (auto &kv : slideRid) rids.insert(kv.second);
    for (xpath_node n : pres.select_nodes(".//*[local-name()='custShow']/*[local-name()='sldLst']/*"))
        if (!rids.count(n.node().attribute("r:id").value())) n.node().parent().remove_child(n.node());
    // sections must list every slide exactly once, in order
    xpath_node_set secs = pres.select_nodes(".//*[local-name()='sectionLst']/*[local-name()='section']");
    if (secs.size()) {
        std::map<unsigned, size_t> secOf;
        for (size_t i = 0; i < secs.size(); i++)
            for (xpath_node n : secs[i].node().select_nodes(".//*[local-name()='sldId']")) secOf[(unsigned)atoll(n.node().attribute("id").value())] = i;
        std::vector<std::vector<unsigned>> lists(secs.size());
        size_t cur = 0;
        for (auto &s : deck.slides) {
            auto it = secOf.find(s->sldId);
            if (it != secOf.end() && it->second >= cur) cur = it->second;
            lists[cur].push_back(s->sldId);
        }
        for (size_t i = 0; i < secs.size(); i++) {
            xml_node sec = secs[i].node();
            xml_node lst = kid(sec, "sldIdLst");
            std::string prefix = std::string(sec.name()).substr(0, std::string(sec.name()).find(':') + 1);
            if (!lst) lst = sec.prepend_child((prefix + "sldIdLst").c_str());
            while (lst.first_child()) lst.remove_child(lst.first_child());
            for (unsigned id : lists[i]) lst.append_child((prefix + "sldId").c_str()).append_attribute("id") = id;
        }
    }
}

// A plain zip writer: sizes in every local header and no data descriptors, which PowerPoint insists on.
struct ZipWriter {
    std::vector<uint8_t> buf, dir;
    int count = 0;
    uint16_t time = 0, date = 0;
    ZipWriter() {
        SYSTEMTIME st;
        GetLocalTime(&st);
        time = (uint16_t)(st.wHour << 11 | st.wMinute << 5 | st.wSecond / 2);
        date = (uint16_t)((st.wYear - 1980) << 9 | st.wMonth << 5 | st.wDay);
    }
    static void put(std::vector<uint8_t> &v, uint32_t x, int n) { for (int i = 0; i < n; i++) v.push_back((uint8_t)(x >> (8 * i))); }
    void add(const std::string &name, const uint8_t *data, size_t size, bool deflate) {
        uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, data, size);
        size_t clen = 0;
        void *comp = deflate && size ? tdefl_compress_mem_to_heap(data, size, &clen, TDEFL_DEFAULT_MAX_PROBES) : nullptr;
        if (comp && clen >= size) { mz_free(comp); comp = nullptr; }
        const uint8_t *body = comp ? (const uint8_t *)comp : data;
        size_t blen = comp ? clen : size;
        uint16_t method = comp ? 8 : 0, flags = 0;
        for (char c : name) if ((unsigned char)c >= 0x80) flags = 1 << 11;   // UTF-8 name
        uint32_t offset = (uint32_t)buf.size();
        put(buf, 0x04034b50, 4); put(buf, 20, 2); put(buf, flags, 2); put(buf, method, 2); put(buf, time, 2); put(buf, date, 2);
        put(buf, crc, 4); put(buf, (uint32_t)blen, 4); put(buf, (uint32_t)size, 4); put(buf, (uint32_t)name.size(), 2); put(buf, 0, 2);
        buf.insert(buf.end(), name.begin(), name.end());
        buf.insert(buf.end(), body, body + blen);
        put(dir, 0x02014b50, 4); put(dir, 20, 2); put(dir, 20, 2); put(dir, flags, 2); put(dir, method, 2); put(dir, time, 2); put(dir, date, 2);
        put(dir, crc, 4); put(dir, (uint32_t)blen, 4); put(dir, (uint32_t)size, 4); put(dir, (uint32_t)name.size(), 2);
        put(dir, 0, 2); put(dir, 0, 2); put(dir, 0, 2); put(dir, 0, 2); put(dir, 0, 4); put(dir, offset, 4);
        dir.insert(dir.end(), name.begin(), name.end());
        count++;
        if (comp) mz_free(comp);
    }
    std::vector<uint8_t> finish() {
        uint32_t at = (uint32_t)buf.size();
        buf.insert(buf.end(), dir.begin(), dir.end());
        put(buf, 0x06054b50, 4); put(buf, 0, 2); put(buf, 0, 2); put(buf, count, 2); put(buf, count, 2);
        put(buf, (uint32_t)dir.size(), 4); put(buf, at, 4); put(buf, 0, 2);
        return std::move(buf);
    }
};

static std::string freePart(const Deck &d, const std::set<std::string> &taken, const char *dir, const char *base) {
    for (int i = 1;; i++) {
        std::string p = std::string(dir) + base + std::to_string(i) + ".xml";
        if (!d.parts.count(p) && !taken.count(p)) return p;
    }
}

bool savePptxBytes(Deck &deck, std::vector<uint8_t> &out, std::string &err) {
    (void)err;   // packing in memory cannot fail short of running out of memory
    const std::string ct = CT;
    std::map<std::string, std::string> written;               // part -> new content
    auto presRels = readRels(deck, deck.presPart);
    for (auto it = presRels.begin(); it != presRels.end();)  // slides are re-listed below; macros cannot live in a .pptx
        it = relIs(it->second.type, "slide") || relIs(it->second.type, "vbaProject") ? presRels.erase(it) : std::next(it);
    std::set<std::string> taken;
    for (auto &s : deck.slides) if (!s->part.empty()) taken.insert(s->part);
    // duplicated slides share a part name with their source until saved; give the copies new names
    std::set<std::string> seen;
    for (auto &s : deck.slides) {
        if (s->part.empty() || seen.count(s->part)) {
            s->part = freePart(deck, taken, "ppt/slides/", "slide");
            s->notesPart.clear();
            for (auto it = s->rels.begin(); it != s->rels.end();)   // comments belong to the original slide
                it = it->second.type.find("comment") != std::string::npos ? s->rels.erase(it) : std::next(it);
            taken.insert(s->part);
        }
        seen.insert(s->part);
    }
    std::string notesMaster;
    bool addedNM = false;
    std::map<std::string, std::string> slideRid;
    RelWriter prw;
    prw.rels = presRels;
    for (auto &s : deck.slides) {
        auto old = deck.presSlideRel.find(s->part);
        slideRid[s->part] = prw.add(old == deck.presSlideRel.end() ? "" : old->second, {REL_SLIDE, s->part, false});
    }
    std::set<std::string> notesTaken;
    for (auto &s : deck.slides) if (!s->notesPart.empty()) notesTaken.insert(s->notesPart);
    std::set<std::string> notesUsed;
    for (auto &s : deck.slides) {
        RelWriter rw;
        std::string xml = slideXml(*s, rw);
        // notes: keep the original part when its text is unchanged, otherwise write a plain one
        bool hasNotes = !s->notes.empty();
        if (hasNotes || !s->notesPart.empty()) {
            bool keep = !s->notesPart.empty() && deck.parts.count(s->notesPart) && !notesUsed.count(s->notesPart) &&
                        notesFromXml(partText(deck, s->notesPart)) == s->notes && findRel(readRels(deck, s->notesPart), "slide") == s->part;
            if (keep) {
                std::string rid;
                for (auto &kv : s->rels) if (relIs(kv.second.type, "notesSlide")) rid = kv.first;
                rw.add(rid, {REL_NOTES, s->notesPart, false});
                notesUsed.insert(s->notesPart);
            } else if (hasNotes) {
                if (notesMaster.empty()) {
                    size_t before = prw.rels.size();
                    notesMaster = ensureNotesMaster(deck, prw.rels);
                    addedNM = prw.rels.size() != before;
                }
                std::string np = !s->notesPart.empty() && !notesUsed.count(s->notesPart) ? s->notesPart : freePart(deck, notesTaken, "ppt/notesSlides/", "notesSlide");
                notesTaken.insert(np);
                notesUsed.insert(np);
                written[np] = notesXml(s->notes);
                deck.ctOverride[np] = ct + "notesSlide+xml";
                written[relsPartOf(np)] = relsXml(np, {{"rId1", {REL_NOTESMASTER, notesMaster, false}}, {"rId2", {REL_SLIDE, s->part, false}}});
                std::string rid;
                for (auto &kv : s->rels) if (relIs(kv.second.type, "notesSlide")) rid = kv.first;
                rw.add(rid, {REL_NOTES, np, false});
                s->notesPart = np;
            } else s->notesPart.clear();
        }
        written[s->part] = xml;
        written[relsPartOf(s->part)] = relsXml(s->part, rw.rels);
        deck.ctOverride[s->part] = ct + "slide+xml";
        s->raw = xml;
        s->rels = rw.rels;
        s->notesOrig = s->notes;
    }
    xml_document pd;
    parse(pd, partText(deck, deck.presPart));
    std::string nmRid;
    for (auto &kv : prw.rels) if (relIs(kv.second.type, "notesMaster")) nmRid = kv.first;
    patchPresentation(pd, deck, slideRid, addedNM, nmRid);
    written[deck.presPart] = docString(pd);
    written[relsPartOf(deck.presPart)] = relsXml(deck.presPart, prw.rels);
    deck.ctOverride[deck.presPart] = ct + "presentation.main+xml";
    for (auto &kv : written) deck.parts[kv.first].assign(kv.second.begin(), kv.second.end());
    deck.presSlideRel = slideRid;

    // keep only what is reachable from the package root
    std::set<std::string> keep;
    std::vector<std::string> todo{""};
    while (!todo.empty()) {
        std::string p = todo.back();
        todo.pop_back();
        std::string rp = relsPartOf(p);
        if (!deck.parts.count(rp)) continue;
        keep.insert(rp);
        for (auto &kv : readRels(deck, p)) {
            if (kv.second.external || !deck.parts.count(kv.second.target) || keep.count(kv.second.target)) continue;
            keep.insert(kv.second.target);
            todo.push_back(kv.second.target);
        }
    }
    // content types
    xml_document ctd;
    xml_node types = ctd.append_child("Types");
    types.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
    std::set<std::string> exts;
    for (auto &p : keep) {
        std::string e = p.substr(p.rfind('.') + 1);
        for (auto &ch : e) ch = (char)tolower((unsigned char)ch);
        exts.insert(e);
    }
    for (auto &kv : deck.ctDefault) {
        if (!exts.count(kv.first) && kv.first != "rels" && kv.first != "xml") continue;
        xml_node n = types.append_child("Default");
        n.append_attribute("Extension") = kv.first.c_str();
        n.append_attribute("ContentType") = kv.second.c_str();
    }
    for (auto &p : keep) {
        auto it = deck.ctOverride.find(p);
        if (it == deck.ctOverride.end()) {
            if (ctFor(p, deck).empty()) {   // unknown extension: declare it so the package stays valid
                xml_node n = types.append_child("Override");
                n.append_attribute("PartName") = ("/" + p).c_str();
                n.append_attribute("ContentType") = "application/octet-stream";
            }
            continue;
        }
        xml_node n = types.append_child("Override");
        n.append_attribute("PartName") = ("/" + p).c_str();
        n.append_attribute("ContentType") = it->second.c_str();
    }
    std::string ctx = docString(ctd);

    ZipWriter zw;
    zw.add("[Content_Types].xml", (const uint8_t *)ctx.data(), ctx.size(), true);
    for (auto &p : keep) {
        auto &b = deck.parts[p];
        std::string e = p.substr(p.rfind('.') + 1);
        bool packed = e == "png" || e == "jpg" || e == "jpeg" || e == "gif" || e == "mp4" || e == "m4a" || e == "mp3";
        zw.add(p, b.data(), b.size(), !packed);
    }
    out = zw.finish();
    return true;
}

bool savePptx(const std::wstring &path, Deck &deck, std::string &err) {
    std::vector<uint8_t> bytes;
    if (!savePptxBytes(deck, bytes, err)) return false;
    std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = "The file could not be written. Check that the folder exists and you have permission."; return false; }
    DWORD wrote = 0;
    bool ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &wrote, nullptr) && wrote == bytes.size();
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        err = "The file could not be saved. It may be open in another program.";
        return false;
    }
    return true;
}
