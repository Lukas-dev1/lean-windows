// io.cpp - .xlsx (Office Open XML) and .csv reading and writing.
#include "model.h"
#include "../vendor/miniz.h"
#include "../vendor/pugixml.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <windows.h>

// ======================= helpers =======================
static bool readFile(const std::wstring &path, std::string &out) {
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? (size_t)n : 0);
    size_t got = n > 0 ? fread(&out[0], 1, (size_t)n, f) : 0;
    fclose(f);
    return got == out.size();
}

// Writes to a temp file first so a failed save never destroys the existing file.
static bool writeFile(const std::wstring &path, const void *data, size_t n, std::string &err) {
    std::wstring tmp = path + L".tmp";
    FILE *f = _wfopen(tmp.c_str(), L"wb");
    if (!f) { err = "Cannot write the file (is it open in another program?)"; return false; }
    bool ok = fwrite(data, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        err = "Cannot write the file (is it open in another program?)";
        return false;
    }
    return true;
}

static std::string narrow(const std::wstring &w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

// OOXML escapes characters XML can't hold as _xHHHH_.
static std::string decodeX(const std::string &s) {
    if (s.find("_x") == std::string::npos) return s;
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '_' && i + 6 < s.size() && s[i + 1] == 'x' && s[i + 6] == '_') {
            unsigned v;
            if (sscanf(s.substr(i + 2, 4).c_str(), "%4x", &v) == 1) {
                if (v < 0x80) o += (char)v;
                else if (v < 0x800) { o += char(0xC0 | (v >> 6)); o += char(0x80 | (v & 63)); }
                else { o += char(0xE0 | (v >> 12)); o += char(0x80 | ((v >> 6) & 63)); o += char(0x80 | (v & 63)); }
                i += 6;
                continue;
            }
        }
        o += s[i];
    }
    return o;
}
static std::string encodeX(const std::string &s) {
    std::string o;
    for (unsigned char ch : s) {
        if ((ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r')) {
            char b[8];
            snprintf(b, sizeof b, "_x%04X_", ch);
            o += b;
        } else o += (char)ch;
    }
    return o;
}

// ======================= colors =======================
static const uint32_t INDEXED[66] = {
    0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF,
    0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF,
    0x800000, 0x008000, 0x000080, 0x808000, 0x800080, 0x008080, 0xC0C0C0, 0x808080,
    0x9999FF, 0x993366, 0xFFFFCC, 0xCCFFFF, 0x660066, 0xFF8080, 0x0066CC, 0xCCCCFF,
    0x000080, 0xFF00FF, 0xFFFF00, 0x00FFFF, 0x800080, 0x800000, 0x008080, 0x0000FF,
    0x00CCFF, 0xCCFFFF, 0xCCFFCC, 0xFFFF99, 0x99CCFF, 0xFF99CC, 0xCC99FF, 0xFFCC99,
    0x3366FF, 0x33CCCC, 0x99CC00, 0xFFCC00, 0xFF9900, 0xFF6600, 0x666699, 0x969696,
    0x003366, 0x339966, 0x003300, 0x333300, 0x993300, 0x993366, 0x333399, 0x333333,
    0x000000, 0xFFFFFF};

static uint32_t applyTint(uint32_t rgb, double tint) {
    if (tint == 0) return rgb;
    double r = ((rgb >> 16) & 255) / 255.0, g = ((rgb >> 8) & 255) / 255.0, b = (rgb & 255) / 255.0;
    double mx = std::max({r, g, b}), mn = std::min({r, g, b}), l = (mx + mn) / 2, h = 0, s = 0;
    if (mx != mn) {
        double d = mx - mn;
        s = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
        h = mx == r ? (g - b) / d + (g < b ? 6 : 0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
        h /= 6;
    }
    l = tint < 0 ? l * (1 + tint) : l * (1 - tint) + tint;
    auto hue = [](double p, double q, double t) {
        if (t < 0) t += 1;
        if (t > 1) t -= 1;
        if (t < 1.0 / 6) return p + (q - p) * 6 * t;
        if (t < 0.5) return q;
        if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
        return p;
    };
    if (s == 0) r = g = b = l;
    else {
        double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
        r = hue(p, q, h + 1.0 / 3); g = hue(p, q, h); b = hue(p, q, h - 1.0 / 3);
    }
    auto c = [](double x) { return (uint32_t)std::clamp((int)lround(x * 255), 0, 255); };
    return (c(r) << 16) | (c(g) << 8) | c(b);
}

// Returns 0x01RRGGBB for a defined color, 0 for none/auto.
static uint32_t readColor(pugi::xml_node n, const std::vector<uint32_t> &theme) {
    if (!n) return 0;
    uint32_t rgb;
    if (auto a = n.attribute("rgb")) {
        std::string s = a.value();
        rgb = (uint32_t)strtoul(s.size() > 6 ? s.c_str() + s.size() - 6 : s.c_str(), nullptr, 16);
    } else if (auto t = n.attribute("theme")) {
        unsigned i = t.as_uint();
        if (i >= theme.size()) return 0;
        rgb = theme[i];
    } else if (auto ix = n.attribute("indexed")) {
        unsigned i = ix.as_uint();
        if (i >= 66) return 0;
        rgb = INDEXED[i];
    } else return 0;
    return 0x01000000 | applyTint(rgb, n.attribute("tint").as_double());
}

static std::string builtinFormat(int id) {
    switch (id) {
    case 0: return "General";
    case 1: return "0";
    case 2: return "0.00";
    case 3: return "#,##0";
    case 4: return "#,##0.00";
    case 5: return "$#,##0_);($#,##0)";
    case 6: return "$#,##0_);[Red]($#,##0)";
    case 7: return "$#,##0.00_);($#,##0.00)";
    case 8: return "$#,##0.00_);[Red]($#,##0.00)";
    case 9: return "0%";
    case 10: return "0.00%";
    case 11: return "0.00E+00";
    case 12: return "# ?/?";
    case 13: return "# ??/??";
    case 14: return "yyyy-mm-dd";
    case 15: return "d-mmm-yy";
    case 16: return "d-mmm";
    case 17: return "mmm-yy";
    case 18: return "h:mm AM/PM";
    case 19: return "h:mm:ss AM/PM";
    case 20: return "h:mm";
    case 21: return "h:mm:ss";
    case 22: return "yyyy-mm-dd h:mm";
    case 37: return "#,##0 ;(#,##0)";
    case 38: return "#,##0 ;[Red](#,##0)";
    case 39: return "#,##0.00;(#,##0.00)";
    case 40: return "#,##0.00;[Red](#,##0.00)";
    case 44: return "_(\"$\"* #,##0.00_);_(\"$\"* \\(#,##0.00\\);_(\"$\"* \"-\"??_);_(@_)";
    case 45: return "mm:ss";
    case 46: return "[h]:mm:ss";
    case 47: return "mmss.0";
    case 48: return "##0.0E+0";
    case 49: return "@";
    }
    return "General";
}

// ======================= xlsx read =======================
struct Zip {
    mz_zip_archive z{};
    bool open = false;
    ~Zip() { if (open) mz_zip_reader_end(&z); }
    bool has(const std::string &name) { return mz_zip_reader_locate_file(&z, name.c_str(), nullptr, 0) >= 0; }
    std::string read(const std::string &name) {
        size_t n = 0;
        void *p = mz_zip_reader_extract_file_to_heap(&z, name.c_str(), &n, 0);
        if (!p) return "";
        std::string s((char *)p, n);
        mz_free(p);
        return s;
    }
    bool xml(const std::string &name, pugi::xml_document &doc) {
        std::string s = read(name);
        return !s.empty() && doc.load_buffer(s.data(), s.size());
    }
};

static std::string resolve(const std::string &base, const std::string &target) {
    if (!target.empty() && target[0] == '/') return target.substr(1);
    std::string dir = base.substr(0, base.rfind('/') + 1), t = target;
    while (t.rfind("../", 0) == 0) {
        t = t.substr(3);
        if (!dir.empty()) dir = dir.substr(0, dir.rfind('/', dir.size() - 2) + 1);
    }
    return dir + t;
}

static std::map<std::string, std::string> rels(Zip &zip, const std::string &part) {
    std::map<std::string, std::string> m;
    size_t slash = part.rfind('/');
    std::string relPath = part.substr(0, slash + 1) + "_rels/" + part.substr(slash + 1) + ".rels";
    pugi::xml_document d;
    if (!zip.xml(relPath, d)) return m;
    for (auto r : d.child("Relationships").children("Relationship")) {
        if (std::string(r.attribute("TargetMode").value()) == "External") continue;
        m[r.attribute("Id").value()] = resolve(part, r.attribute("Target").value());
    }
    return m;
}

static std::string nodeText(pugi::xml_node si) {   // shared/inline string, rich text runs concatenated
    std::string s;
    for (auto ch : si.children()) {
        std::string n = ch.name();
        if (n == "t") s += ch.text().get();
        else if (n == "r") s += ch.child("t").text().get();
    }
    return decodeX(s);
}

bool loadXlsx(const std::wstring &path, Workbook &wb, std::string &err) {
    std::string bytes;
    if (!readFile(path, bytes)) { err = "Cannot open the file."; return false; }
    Zip zip;
    if (!mz_zip_reader_init_mem(&zip.z, bytes.data(), bytes.size(), 0)) { err = "This is not a valid .xlsx file."; return false; }
    zip.open = true;

    std::string wbPath = "xl/workbook.xml";
    {
        pugi::xml_document d;
        if (zip.xml("_rels/.rels", d))
            for (auto r : d.child("Relationships").children("Relationship")) {
                // match the type's last segment exactly: ".../officeDocument/2006/relationships/extended-properties" also contains "/officeDocument"
                std::string type = r.attribute("Type").value();
                if (type.size() >= 15 && type.compare(type.size() - 15, 15, "/officeDocument") == 0) {
                    wbPath = resolve("", r.attribute("Target").value());
                    break;
                }
            }
    }
    pugi::xml_document wdoc;
    if (!zip.xml(wbPath, wdoc)) {
        err = zip.has("xl/vbaProject.bin") || zip.has("EncryptedPackage") ? "This file is encrypted or not supported." : "This is not a valid .xlsx file.";
        return false;
    }
    auto wrels = rels(zip, wbPath);
    std::string ssPath, stylePath, themePath;
    {
        pugi::xml_document d;
        size_t slash = wbPath.rfind('/');
        zip.xml(wbPath.substr(0, slash + 1) + "_rels/" + wbPath.substr(slash + 1) + ".rels", d);
        for (auto r : d.child("Relationships").children("Relationship")) {
            std::string type = r.attribute("Type").value(), target = resolve(wbPath, r.attribute("Target").value());
            if (type.find("/sharedStrings") != std::string::npos) ssPath = target;
            else if (type.find("/styles") != std::string::npos) stylePath = target;
            else if (type.find("/theme") != std::string::npos) themePath = target;
        }
    }
    bool date1904 = wdoc.child("workbook").child("workbookPr").attribute("date1904").as_bool();

    // shared strings
    std::vector<std::string> sst;
    {
        pugi::xml_document d;
        if (!ssPath.empty() && zip.xml(ssPath, d))
            for (auto si : d.child("sst").children("si")) sst.push_back(nodeText(si));
    }
    // theme palette: index order lt1, dk1, lt2, dk2, accent1..6, hlink, folHlink
    std::vector<uint32_t> theme = {0xFFFFFF, 0x000000, 0xE7E6E6, 0x44546A, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72};
    {
        pugi::xml_document d;
        if (!themePath.empty() && zip.xml(themePath, d)) {
            auto cs = d.select_node("//*[local-name()='clrScheme']").node();
            std::vector<uint32_t> t;
            for (auto c : cs.children()) {
                auto x = c.first_child();
                std::string v = std::string(x.name()).find("sysClr") != std::string::npos ? x.attribute("lastClr").value() : x.attribute("val").value();
                t.push_back((uint32_t)strtoul(v.c_str(), nullptr, 16));
            }
            if (t.size() >= 4) {
                std::swap(t[0], t[1]);
                std::swap(t[2], t[3]);
                for (size_t i = 0; i < t.size() && i < theme.size(); i++) theme[i] = t[i];
            }
        }
    }
    // styles -> our style ids, indexed by xf
    std::vector<int> xfMap;
    {
        pugi::xml_document d;
        if (!stylePath.empty() && zip.xml(stylePath, d)) {
            auto ss = d.child("styleSheet");
            std::map<int, std::string> fmts;
            for (auto f : ss.child("numFmts").children("numFmt")) fmts[f.attribute("numFmtId").as_int()] = f.attribute("formatCode").value();
            std::vector<pugi::xml_node> fonts, fills, borders;
            for (auto f : ss.child("fonts").children("font")) fonts.push_back(f);
            for (auto f : ss.child("fills").children("fill")) fills.push_back(f);
            for (auto f : ss.child("borders").children("border")) borders.push_back(f);
            for (auto xf : ss.child("cellXfs").children("xf")) {
                Style st;
                int nf = xf.attribute("numFmtId").as_int();
                st.fmt = fmts.count(nf) ? fmts[nf] : builtinFormat(nf);
                unsigned fi = xf.attribute("fontId").as_uint();
                if (fi < fonts.size()) {
                    auto f = fonts[fi];
                    auto flag = [&](const char *n) {
                        auto x = f.child(n);
                        return x && (!x.attribute("val") || x.attribute("val").as_bool() || std::string(x.attribute("val").value()) == "single" || std::string(x.attribute("val").value()) == "double");
                    };
                    st.bold = flag("b"); st.italic = flag("i"); st.underline = flag("u"); st.strike = flag("strike");
                    if (f.child("sz")) st.size = f.child("sz").attribute("val").as_double(11);
                    if (f.child("name")) st.font = f.child("name").attribute("val").value();
                    uint32_t c = readColor(f.child("color"), theme);
                    st.color = c ? c & 0xFFFFFF : 0;
                }
                unsigned fl = xf.attribute("fillId").as_uint();
                if (fl < fills.size()) {
                    auto pf = fills[fl].child("patternFill");
                    std::string pt = pf.attribute("patternType").value();
                    if (pf && pt != "none" && pt != "gray125" && !pt.empty()) st.fill = readColor(pf.child("fgColor"), theme);
                }
                unsigned bi = xf.attribute("borderId").as_uint();
                if (bi < borders.size()) {
                    auto b = borders[bi];
                    auto side = [&](const char *n) { return b.child(n) && *b.child(n).attribute("style").value(); };
                    st.border = (side("left") ? B_LEFT : 0) | (side("right") ? B_RIGHT : 0) | (side("top") ? B_TOP : 0) | (side("bottom") ? B_BOTTOM : 0);
                }
                if (auto al = xf.child("alignment")) {
                    std::string h = al.attribute("horizontal").value(), v = al.attribute("vertical").value();
                    st.halign = (uint8_t)(h == "left" ? H_LEFT : h == "center" || h == "centerContinuous" ? H_CENTER : h == "right" ? H_RIGHT : H_GENERAL);
                    st.valign = (uint8_t)(v == "top" ? V_TOP : v == "center" ? V_CENTER : V_BOTTOM);
                    st.wrap = al.attribute("wrapText").as_bool();
                }
                xfMap.push_back(wb.styleId(st));
            }
        }
    }

    // sheets
    std::set<std::string> lost;
    if (wdoc.child("workbook").child("definedNames")) lost.insert("named ranges");
    for (auto s : wdoc.child("workbook").child("sheets").children("sheet")) {
        std::string rid = s.attribute("r:id").value();
        if (rid.empty())
            for (auto a : s.attributes())
                if (std::string(a.name()).size() > 3 && std::string(a.name()).substr(std::string(a.name()).size() - 3) == ":id") rid = a.value();
        if (!wrels.count(rid)) continue;
        std::string part = wrels[rid];
        pugi::xml_document d;
        if (!zip.xml(part, d)) { lost.insert("chart sheets"); continue; }
        auto ws = d.child("worksheet");
        if (!ws) { lost.insert("chart sheets"); continue; }
        wb.sheets.emplace_back();
        Sheet &sh = wb.sheets.back();
        sh.name = s.attribute("name").value();

        if (auto fp = ws.child("sheetFormatPr")) {
            if (fp.attribute("defaultColWidth")) sh.defColW = std::round(fp.attribute("defaultColWidth").as_double() * 7);
            else if (fp.attribute("baseColWidth")) sh.defColW = std::ceil((fp.attribute("baseColWidth").as_double() * 7 + 5) / 8) * 8;
            if (fp.attribute("defaultRowHeight")) sh.defRowH = std::round(fp.attribute("defaultRowHeight").as_double() * 4 / 3);
        }
        for (auto col : ws.child("cols").children("col")) {
            int mn = col.attribute("min").as_int() - 1, mx = col.attribute("max").as_int() - 1;
            double px = col.attribute("hidden").as_bool() ? 0 : std::round(col.attribute("width").as_double(sh.defColW / 7) * 7);
            if (mn < 0 || mx < mn) continue;
            if (mx - mn > 1000) { if (px > 0) sh.defColW = px; continue; }   // "all remaining columns"
            for (int c = mn; c <= mx && c < MAXCOLS; c++) sh.colW[c] = px;
        }
        if (auto pane = ws.child("sheetViews").child("sheetView").child("pane")) {
            std::string state = pane.attribute("state").value();
            if (state == "frozen" || state == "frozenSplit") {
                sh.freezeC = (int)pane.attribute("xSplit").as_double();
                sh.freezeR = (int)pane.attribute("ySplit").as_double();
            }
        }
        std::map<int, std::pair<std::string, std::pair<int, int>>> shared;   // si -> formula at (r,c)
        int nextRow = 0;
        for (auto row : ws.child("sheetData").children("row")) {
            int r = row.attribute("r") ? row.attribute("r").as_int() - 1 : nextRow;
            nextRow = r + 1;
            if (r < 0 || r >= MAXROWS) continue;
            if (row.attribute("hidden").as_bool()) sh.rowH[r] = 0;
            else if (row.attribute("customHeight").as_bool() || row.attribute("ht")) {
                double px = std::round(row.attribute("ht").as_double() * 4 / 3);
                if (px > 0 && std::fabs(px - sh.defRowH) > 0.5) sh.rowH[r] = px;
            }
            int nextCol = 0;
            for (auto c : row.children("c")) {
                int rr = r, cc = nextCol;
                if (c.attribute("r")) parseCellName(c.attribute("r").value(), rr, cc);
                nextCol = cc + 1;
                unsigned si = c.attribute("s").as_uint();
                int style = si < xfMap.size() ? xfMap[si] : 0;
                std::string t = c.attribute("t").value(), v = c.child("v").text().get();
                auto fnode = c.child("f");
                std::string f = fnode.text().get();
                if (fnode) {
                    std::string ft = fnode.attribute("t").value();
                    if (ft == "shared") {
                        int id = fnode.attribute("si").as_int();
                        if (!f.empty()) shared[id] = {f, {rr, cc}};
                        else if (shared.count(id)) {
                            auto &m = shared[id];
                            f = shiftFormula(m.first, rr - m.second.first, cc - m.second.second);
                        }
                    } else if (ft == "dataTable") f.clear();
                }
                bool hasValue = c.child("v") || c.child("is") || !f.empty();
                if (!hasValue && style == 0) continue;
                Cell &cl = sh.at(rr, cc);
                cl.style = style;
                if (t == "s") { unsigned i = (unsigned)atoi(v.c_str()); cl.v = Value::str(i < sst.size() ? sst[i] : ""); }
                else if (t == "inlineStr") cl.v = Value::str(nodeText(c.child("is")));
                else if (t == "str") cl.v = Value::str(decodeX(v));
                else if (t == "b") cl.v = Value::boolean(v == "1");
                else if (t == "e") {
                    cl.v = Value::err("#N/A");
                    for (int k = 0; g_valueErrors[k]; k++) if (v == g_valueErrors[k]) cl.v = Value::err(g_valueErrors[k]);
                } else if (!v.empty()) {
                    double x = strtod(v.c_str(), nullptr);
                    if (date1904 && isDateFormat(wb.styles[style].fmt)) x += 1462;   // store everything in the 1900 system
                    cl.v = Value::num(x);
                }
                if (!f.empty()) { cl.f = formulaFromFile(f); cl.calc = 2; }
            }
        }
        for (auto m : ws.child("mergeCells").children("mergeCell")) {
            Rect rc;
            if (parseRangeName(m.attribute("ref").value(), rc) && !(rc.r1 == rc.r2 && rc.c1 == rc.c2)) sh.merges.push_back(rc);
        }
        if (ws.child("conditionalFormatting")) lost.insert("conditional formatting");
        if (ws.child("dataValidations")) lost.insert("data validation");
        if (ws.child("drawing")) lost.insert("charts or pictures");
        if (ws.child("legacyDrawing")) lost.insert("comments");
        if (ws.child("tableParts")) lost.insert("table styles");
        if (ws.child("hyperlinks")) lost.insert("hyperlinks");
        if (ws.child("autoFilter")) lost.insert("filters");
    }
    if (zip.has("xl/vbaProject.bin")) lost.insert("macros");
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip.z); i++) {
        char name[512];
        mz_zip_reader_get_filename(&zip.z, i, name, sizeof name);
        if (strstr(name, "pivotTable")) { lost.insert("pivot tables"); break; }
    }
    wb.lostFeatures.assign(lost.begin(), lost.end());
    if (wb.sheets.empty()) { err = "The workbook has no worksheets."; return false; }
    return true;
}

// ======================= xlsx write =======================
struct StringWriter : pugi::xml_writer {
    std::string s;
    void write(const void *data, size_t size) override { s.append((const char *)data, size); }
};
static std::string xmlString(pugi::xml_document &d) {
    StringWriter w;
    d.save(w, "", pugi::format_raw);
    return w.s;
}
static pugi::xml_document newDoc() {
    pugi::xml_document d;
    auto decl = d.append_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";
    decl.append_attribute("standalone") = "yes";
    return d;
}
static const char *NS_MAIN = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
static const char *NS_REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
static const char *NS_PKG = "http://schemas.openxmlformats.org/package/2006/relationships";

static std::string hex8(uint32_t rgb) {
    char b[16];
    snprintf(b, sizeof b, "FF%06X", rgb & 0xFFFFFF);
    return b;
}
static std::string num17(double d) {
    char b[40];
    snprintf(b, sizeof b, "%.17g", d);
    // prefer the shortest exact form
    for (int p = 1; p <= 17; p++) {
        char t[40];
        snprintf(t, sizeof t, "%.*g", p, d);
        if (strtod(t, nullptr) == d) return t;
    }
    return b;
}

static std::string stylesXml(const Workbook &wb) {
    auto d = newDoc();
    auto ss = d.append_child("styleSheet");
    ss.append_attribute("xmlns") = NS_MAIN;
    std::map<std::string, int> fmtIds;
    std::vector<std::pair<int, std::string>> custom;
    for (auto &s : wb.styles) {
        if (fmtIds.count(s.fmt)) continue;
        int id = -1;
        for (int b = 0; b <= 49; b++)
            if (builtinFormat(b) == s.fmt && (b == 0 || s.fmt != "General")) { id = b; break; }
        if (id < 0) { id = 164 + (int)custom.size(); custom.push_back({id, s.fmt}); }
        fmtIds[s.fmt] = id;
    }
    if (!custom.empty()) {
        auto nf = ss.append_child("numFmts");
        nf.append_attribute("count") = (unsigned)custom.size();
        for (auto &c : custom) {
            auto f = nf.append_child("numFmt");
            f.append_attribute("numFmtId") = c.first;
            f.append_attribute("formatCode") = c.second.c_str();
        }
    }
    auto fonts = ss.append_child("fonts"), fills = ss.append_child("fills"), borders = ss.append_child("borders");
    fonts.append_attribute("count") = (unsigned)wb.styles.size();
    fills.append_attribute("count") = (unsigned)wb.styles.size() + 2;
    borders.append_attribute("count") = (unsigned)wb.styles.size();
    for (const char *pt : {"none", "gray125"})
        fills.append_child("fill").append_child("patternFill").append_attribute("patternType") = pt;
    auto csx = ss.append_child("cellStyleXfs");
    csx.append_attribute("count") = 1;
    auto x0 = csx.append_child("xf");
    x0.append_attribute("numFmtId") = 0; x0.append_attribute("fontId") = 0; x0.append_attribute("fillId") = 0; x0.append_attribute("borderId") = 0;
    auto xfs = ss.append_child("cellXfs");
    xfs.append_attribute("count") = (unsigned)wb.styles.size();
    for (size_t i = 0; i < wb.styles.size(); i++) {
        const Style &s = wb.styles[i];
        auto f = fonts.append_child("font");
        if (s.bold) f.append_child("b");
        if (s.italic) f.append_child("i");
        if (s.strike) f.append_child("strike");
        if (s.underline) f.append_child("u");
        f.append_child("sz").append_attribute("val") = s.size;
        if (s.color) f.append_child("color").append_attribute("rgb") = hex8(s.color).c_str();
        else f.append_child("color").append_attribute("theme") = 1;
        f.append_child("name").append_attribute("val") = s.font.c_str();
        f.append_child("family").append_attribute("val") = 2;
        auto fl = fills.append_child("fill").append_child("patternFill");
        if (s.fill) {
            fl.append_attribute("patternType") = "solid";
            fl.append_child("fgColor").append_attribute("rgb") = hex8(s.fill).c_str();
            fl.append_child("bgColor").append_attribute("indexed") = 64;
        } else fl.append_attribute("patternType") = "none";
        auto b = borders.append_child("border");
        for (auto [name, bit] : {std::pair{"left", B_LEFT}, {"right", B_RIGHT}, {"top", B_TOP}, {"bottom", B_BOTTOM}}) {
            auto e = b.append_child(name);
            if (s.border & bit) { e.append_attribute("style") = "thin"; e.append_child("color").append_attribute("auto") = 1; }
        }
        b.append_child("diagonal");
        auto x = xfs.append_child("xf");
        x.append_attribute("numFmtId") = fmtIds[s.fmt];
        x.append_attribute("fontId") = (unsigned)i;
        x.append_attribute("fillId") = s.fill ? (unsigned)i + 2 : 0u;
        x.append_attribute("borderId") = (unsigned)i;
        x.append_attribute("xfId") = 0;
        if (s.fmt != "General") x.append_attribute("applyNumberFormat") = 1;
        x.append_attribute("applyFont") = 1;
        if (s.fill) x.append_attribute("applyFill") = 1;
        if (s.border) x.append_attribute("applyBorder") = 1;
        if (s.halign != H_GENERAL || s.valign != V_BOTTOM || s.wrap) {
            x.append_attribute("applyAlignment") = 1;
            auto al = x.append_child("alignment");
            if (s.halign != H_GENERAL) al.append_attribute("horizontal") = s.halign == H_LEFT ? "left" : s.halign == H_CENTER ? "center" : "right";
            if (s.valign != V_BOTTOM) al.append_attribute("vertical") = s.valign == V_TOP ? "top" : "center";
            if (s.wrap) al.append_attribute("wrapText") = 1;
        }
    }
    // fill ids: style i uses fill i+2 (unused fills are harmless)
    auto cs = ss.append_child("cellStyles");
    cs.append_attribute("count") = 1;
    auto n = cs.append_child("cellStyle");
    n.append_attribute("name") = "Normal"; n.append_attribute("xfId") = 0; n.append_attribute("builtinId") = 0;
    return xmlString(d);
}

static std::string sheetXml(const Sheet &sh, bool selected, std::vector<std::string> &sst,
                            std::unordered_map<std::string, int> &sstIndex) {
    auto d = newDoc();
    auto ws = d.append_child("worksheet");
    ws.append_attribute("xmlns") = NS_MAIN;
    ws.append_attribute("xmlns:r") = NS_REL;
    std::vector<uint64_t> keys;
    keys.reserve(sh.cells.size());
    for (auto &kv : sh.cells) keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end());
    std::string dim = "A1";
    if (!keys.empty()) {
        int maxR = 0, maxC = 0, minC = MAXCOLS;
        for (auto k : keys) { maxR = std::max(maxR, krow(k)); maxC = std::max(maxC, kcol(k)); minC = std::min(minC, kcol(k)); }
        dim = cellName(krow(keys.front()), minC) + ":" + cellName(maxR, maxC);
    }
    ws.append_child("dimension").append_attribute("ref") = dim.c_str();
    auto sv = ws.append_child("sheetViews").append_child("sheetView");
    if (selected) sv.append_attribute("tabSelected") = 1;
    sv.append_attribute("workbookViewId") = 0;
    if (sh.freezeR || sh.freezeC) {
        auto p = sv.append_child("pane");
        if (sh.freezeC) p.append_attribute("xSplit") = sh.freezeC;
        if (sh.freezeR) p.append_attribute("ySplit") = sh.freezeR;
        p.append_attribute("topLeftCell") = cellName(sh.freezeR, sh.freezeC).c_str();
        p.append_attribute("activePane") = sh.freezeR && sh.freezeC ? "bottomRight" : sh.freezeR ? "bottomLeft" : "topRight";
        p.append_attribute("state") = "frozen";
    }
    auto fp = ws.append_child("sheetFormatPr");
    fp.append_attribute("defaultRowHeight") = sh.defRowH * 0.75;
    if (std::fabs(sh.defColW - 64) > 0.5) fp.append_attribute("defaultColWidth") = sh.defColW / 7;
    if (!sh.colW.empty()) {
        auto cols = ws.append_child("cols");
        for (auto it = sh.colW.begin(); it != sh.colW.end();) {
            int first = it->first, last = first;
            double w = it->second;
            auto jt = std::next(it);
            while (jt != sh.colW.end() && jt->first == last + 1 && jt->second == w) { last++; jt++; }
            auto c = cols.append_child("col");
            c.append_attribute("min") = first + 1;
            c.append_attribute("max") = last + 1;
            c.append_attribute("width") = w > 0 ? w / 7 : sh.defColW / 7;
            if (w <= 0) c.append_attribute("hidden") = 1;
            c.append_attribute("customWidth") = 1;
            it = jt;
        }
    }
    auto data = ws.append_child("sheetData");
    std::set<int> rowSet;
    for (auto k : keys) rowSet.insert(krow(k));
    for (auto &kv : sh.rowH) rowSet.insert(kv.first);
    size_t ki = 0;
    for (int r : rowSet) {
        auto row = data.append_child("row");
        row.append_attribute("r") = r + 1;
        auto h = sh.rowH.find(r);
        if (h != sh.rowH.end()) {
            if (h->second <= 0) row.append_attribute("hidden") = 1;
            else { row.append_attribute("ht") = h->second * 0.75; row.append_attribute("customHeight") = 1; }
        }
        while (ki < keys.size() && krow(keys[ki]) < r) ki++;
        for (; ki < keys.size() && krow(keys[ki]) == r; ki++) {
            const Cell &cl = sh.cells.at(keys[ki]);
            auto c = row.append_child("c");
            c.append_attribute("r") = cellName(r, kcol(keys[ki])).c_str();
            if (cl.style) c.append_attribute("s") = cl.style;
            const Value &v = cl.v;
            if (!cl.f.empty()) {
                if (v.t == VT::Str) c.append_attribute("t") = "str";
                else if (v.t == VT::Bool) c.append_attribute("t") = "b";
                else if (v.t == VT::Err) c.append_attribute("t") = "e";
                c.append_child("f").text() = encodeX(formulaForFile(cl.f)).c_str();
                if (v.t == VT::Num || v.t == VT::Bool) c.append_child("v").text() = num17(v.n).c_str();
                else if (v.t != VT::Empty) c.append_child("v").text() = encodeX(v.s).c_str();
                continue;
            }
            switch (v.t) {
            case VT::Num: c.append_child("v").text() = num17(v.n).c_str(); break;
            case VT::Bool: c.append_attribute("t") = "b"; c.append_child("v").text() = v.n ? "1" : "0"; break;
            case VT::Err: c.append_attribute("t") = "e"; c.append_child("v").text() = v.s.c_str(); break;
            case VT::Str: {
                auto it = sstIndex.find(v.s);
                int idx;
                if (it == sstIndex.end()) { idx = (int)sst.size(); sstIndex[v.s] = idx; sst.push_back(v.s); }
                else idx = it->second;
                c.append_attribute("t") = "s";
                c.append_child("v").text() = idx;
                break;
            }
            default: break;
            }
        }
    }
    if (!sh.merges.empty()) {
        auto mc = ws.append_child("mergeCells");
        mc.append_attribute("count") = (unsigned)sh.merges.size();
        for (auto &m : sh.merges)
            mc.append_child("mergeCell").append_attribute("ref") = (cellName(m.r1, m.c1) + ":" + cellName(m.r2, m.c2)).c_str();
    }
    auto pm = ws.append_child("pageMargins");
    for (auto [k, v] : {std::pair{"left", 0.7}, {"right", 0.7}, {"top", 0.75}, {"bottom", 0.75}, {"header", 0.3}, {"footer", 0.3}})
        pm.append_attribute(k) = v;
    return xmlString(d);
}

bool saveXlsx(const std::wstring &path, Workbook &wb, std::string &err) {
    std::vector<std::pair<std::string, std::string>> parts;
    std::vector<std::string> sst;
    std::unordered_map<std::string, int> sstIndex;
    size_t n = wb.sheets.size();
    for (size_t i = 0; i < n; i++)
        parts.push_back({"xl/worksheets/sheet" + std::to_string(i + 1) + ".xml", sheetXml(wb.sheets[i], i == 0, sst, sstIndex)});
    {
        auto d = newDoc();
        auto s = d.append_child("sst");
        s.append_attribute("xmlns") = NS_MAIN;
        s.append_attribute("count") = (unsigned)sst.size();
        s.append_attribute("uniqueCount") = (unsigned)sst.size();
        for (auto &x : sst) {
            auto t = s.append_child("si").append_child("t");
            t.append_attribute("xml:space") = "preserve";
            t.text() = encodeX(x).c_str();
        }
        parts.push_back({"xl/sharedStrings.xml", xmlString(d)});
    }
    parts.push_back({"xl/styles.xml", stylesXml(wb)});
    {
        auto d = newDoc();
        auto w = d.append_child("workbook");
        w.append_attribute("xmlns") = NS_MAIN;
        w.append_attribute("xmlns:r") = NS_REL;
        w.append_child("bookViews").append_child("workbookView");
        auto sheets = w.append_child("sheets");
        for (size_t i = 0; i < n; i++) {
            auto s = sheets.append_child("sheet");
            s.append_attribute("name") = wb.sheets[i].name.c_str();
            s.append_attribute("sheetId") = (unsigned)i + 1;
            s.append_attribute("r:id") = ("rId" + std::to_string(i + 1)).c_str();
        }
        auto cp = w.append_child("calcPr");
        cp.append_attribute("calcId") = 191029;
        cp.append_attribute("fullCalcOnLoad") = 1;
        parts.push_back({"xl/workbook.xml", xmlString(d)});
    }
    {
        auto d = newDoc();
        auto r = d.append_child("Relationships");
        r.append_attribute("xmlns") = NS_PKG;
        auto add = [&](const std::string &id, const char *type, const std::string &target) {
            auto x = r.append_child("Relationship");
            x.append_attribute("Id") = id.c_str();
            x.append_attribute("Type") = (std::string("http://schemas.openxmlformats.org/officeDocument/2006/relationships/") + type).c_str();
            x.append_attribute("Target") = target.c_str();
        };
        for (size_t i = 0; i < n; i++) add("rId" + std::to_string(i + 1), "worksheet", "worksheets/sheet" + std::to_string(i + 1) + ".xml");
        add("rId" + std::to_string(n + 1), "styles", "styles.xml");
        add("rId" + std::to_string(n + 2), "sharedStrings", "sharedStrings.xml");
        parts.push_back({"xl/_rels/workbook.xml.rels", xmlString(d)});
    }
    {
        auto d = newDoc();
        auto r = d.append_child("Relationships");
        r.append_attribute("xmlns") = NS_PKG;
        auto x = r.append_child("Relationship");
        x.append_attribute("Id") = "rId1";
        x.append_attribute("Type") = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument";
        x.append_attribute("Target") = "xl/workbook.xml";
        parts.insert(parts.begin(), {"_rels/.rels", xmlString(d)});
    }
    {
        auto d = newDoc();
        auto t = d.append_child("Types");
        t.append_attribute("xmlns") = "http://schemas.openxmlformats.org/package/2006/content-types";
        auto def = [&](const char *ext, const char *ct) {
            auto x = t.append_child("Default");
            x.append_attribute("Extension") = ext;
            x.append_attribute("ContentType") = ct;
        };
        def("rels", "application/vnd.openxmlformats-package.relationships+xml");
        def("xml", "application/xml");
        auto ov = [&](const std::string &part, const char *ct) {
            auto x = t.append_child("Override");
            x.append_attribute("PartName") = ("/" + part).c_str();
            x.append_attribute("ContentType") = ct;
        };
        ov("xl/workbook.xml", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml");
        for (size_t i = 0; i < n; i++)
            ov("xl/worksheets/sheet" + std::to_string(i + 1) + ".xml", "application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml");
        ov("xl/styles.xml", "application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml");
        ov("xl/sharedStrings.xml", "application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml");
        parts.insert(parts.begin(), {"[Content_Types].xml", xmlString(d)});
    }

    mz_zip_archive z{};
    if (!mz_zip_writer_init_heap(&z, 0, 64 * 1024)) { err = "Out of memory."; return false; }
    bool ok = true;
    for (auto &p : parts)
        ok = ok && mz_zip_writer_add_mem(&z, p.first.c_str(), p.second.data(), p.second.size(), (mz_uint)MZ_DEFAULT_COMPRESSION);
    void *buf = nullptr;
    size_t size = 0;
    ok = ok && mz_zip_writer_finalize_heap_archive(&z, &buf, &size);
    ok = ok && writeFile(path, buf, size, err);
    mz_zip_writer_end(&z);
    if (!ok && err.empty()) err = "Could not create the file.";
    return ok;
}

// ======================= csv =======================
static bool validUtf8(const std::string &s) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0) > 0 || s.empty();
}
static std::string toUtf8(const std::string &s, UINT cp) {
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), &w[0], n);
    return narrow(w);
}

bool loadCsv(const std::wstring &path, Workbook &wb, std::string &err, char *delimOut) {
    std::string raw;
    if (!readFile(path, raw)) { err = "Cannot open the file."; return false; }
    std::string s;
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) s = raw.substr(3);
    else if (raw.size() >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE)
        s = narrow(std::wstring((const wchar_t *)(raw.data() + 2), (raw.size() - 2) / 2));
    else s = validUtf8(raw) ? raw : toUtf8(raw, CP_ACP);

    // delimiter: the candidate that appears most on the first line (outside quotes)
    char delim = ',';
    {
        int best = 0;
        for (char d : {',', ';', '\t', '|'}) {
            int n = 0;
            bool q = false;
            for (char ch : s) {
                if (ch == '"') q = !q;
                else if (!q && (ch == '\n' || ch == '\r')) break;
                else if (!q && ch == d) n++;
            }
            if (n > best) { best = n; delim = d; }
        }
    }
    if (delimOut) *delimOut = delim;
    std::wstring file = path.substr(path.find_last_of(L"\\/") + 1);
    file = file.substr(0, file.rfind(L'.'));
    wb.sheets.emplace_back();
    Sheet &sh = wb.sheets.back();
    sh.name = narrow(file.substr(0, 31));
    if (sh.name.empty()) sh.name = "Sheet1";

    int r = 0, c = 0;
    std::string field;
    bool quoted = false;
    auto flush = [&]() {
        if (!field.empty() && r < MAXROWS && c < MAXCOLS) setCellInput(wb, (int)wb.sheets.size() - 1, r, c, field);
        field.clear();
    };
    for (size_t i = 0; i < s.size(); i++) {
        char ch = s[i];
        if (quoted) {
            if (ch == '"') {
                if (i + 1 < s.size() && s[i + 1] == '"') { field += '"'; i++; }
                else quoted = false;
            } else field += ch;
            continue;
        }
        if (ch == '"' && field.empty()) { quoted = true; continue; }
        if (ch == delim) { flush(); c++; continue; }
        if (ch == '\r' || ch == '\n') {
            flush();
            if (ch == '\r' && i + 1 < s.size() && s[i + 1] == '\n') i++;
            r++; c = 0;
            continue;
        }
        field += ch;
    }
    flush();
    return true;
}

bool saveCsv(const std::wstring &path, Workbook &wb, int sheet, char delim, std::string &err) {
    Sheet &sh = wb.sheets[sheet];
    sh.usedRange();
    std::string out = "\xEF\xBB\xBF";   // UTF-8 BOM, like Excel's "CSV UTF-8"
    for (int r = 0; r <= sh.maxR; r++) {
        for (int c = 0; c <= sh.maxC; c++) {
            if (c) out += delim;
            const Cell *cl = sh.get(r, c);
            if (!cl) continue;
            std::string t;
            const Style &st = wb.styles[cl->style];
            if (cl->v.t == VT::Num && (st.fmt == "General" || st.fmt.empty())) t = numberToText(cl->v.n);
            else t = formatValue(cl->v, st.fmt);
            if (t.find_first_of(std::string(1, delim) + "\"\r\n") != std::string::npos) {
                std::string q = "\"";
                for (char ch : t) { if (ch == '"') q += '"'; q += ch; }
                t = q + "\"";
            }
            out += t;
        }
        out += "\r\n";
    }
    return writeFile(path, out.data(), out.size(), err);
}
