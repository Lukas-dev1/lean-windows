// rtf.cpp - the bridge between the document model and the RichEdit editing surface.
// docToRtf writes RTF the RichEdit control understands; rtfToDoc reads what it writes back
// (and RTF in general: Word's clipboard output, .rtf files).
#include "doc.h"
#include <windows.h>
#include <algorithm>
#include <cstring>

// ======================= writing =======================
namespace {

bool symbolFont(const std::wstring &f) {
    static const wchar_t *sym[] = {L"Symbol", L"Wingdings", L"Wingdings 2", L"Wingdings 3", L"Webdings", L"Marlett", L"MT Extra"};
    for (auto s : sym)
        if (!_wcsicmp(f.c_str(), s)) return true;
    return false;
}

struct RtfOut {
    const Doc &d;
    std::string o;
    std::vector<std::wstring> fonts;
    std::vector<uint32_t> colors;
    std::string lastChar;   // last character-format string emitted

    explicit RtfOut(const Doc &doc) : d(doc) {}

    int font(const std::wstring &f) {
        for (size_t i = 0; i < fonts.size(); i++)
            if (fonts[i] == f) return (int)i;
        fonts.push_back(f);
        return (int)fonts.size() - 1;
    }
    int color(uint32_t c) {
        if (c == AUTO) return 0;
        for (size_t i = 0; i < colors.size(); i++)
            if (colors[i] == c) return (int)i + 1;
        colors.push_back(c);
        return (int)colors.size();
    }
    static std::string N(int v) { return std::to_string(v); }

    std::string charFmt(const CharFmt &f) {
        std::string s = "\\plain\\f" + N(font(f.font)) + "\\fs" + N(f.hps);
        if (f.b) s += "\\b";
        if (f.i) s += "\\i";
        static const char *ul[] = {"", "\\ul", "\\uldb", "\\ulth", "\\uld", "\\uldash", "\\ulwave", "\\ulw"};
        if (f.u > 0 && f.u < 8) s += ul[f.u];
        if (f.strike) s += "\\strike";
        if (f.dstrike) s += "\\striked1";
        if (f.caps) s += "\\caps";
        if (f.smallCaps) s += "\\scaps";
        if (f.hidden) s += "\\v";
        if (f.color != AUTO) s += "\\cf" + N(color(f.color));
        if (f.highlight != AUTO) s += "\\highlight" + N(color(f.highlight));
        if (f.va == 1) s += "\\super";
        else if (f.va == 2) s += "\\sub";
        if (f.spacing) s += "\\expndtw" + N(f.spacing);
        return s;
    }
    void setChar(const CharFmt &f) {
        std::string s = charFmt(f);
        if (s == lastChar) return;
        o += s + " ";
        lastChar = s;
    }
    void text(const std::wstring &t) { o += esc(t); }
    static std::string esc(const std::wstring &t) {
        std::string o;
        for (wchar_t c : t) {
            switch (c) {
            case L'\\': o += "\\\\"; break;
            case L'{': o += "\\{"; break;
            case L'}': o += "\\}"; break;
            case L'\t': o += "\\tab "; break;
            case L'\v': case L'\n': o += "\\line "; break;
            case L'\f': o += "\\page "; break;
            case L'\r': break;
            case 0x00A0: o += "\\~"; break;
            case 0x00AD: o += "\\-"; break;
            case 0x2011: o += "\\_"; break;
            default:
                if (c >= 0x20 && c < 0x80) o += (char)c;
                else if (c >= 0x20) o += "\\u" + N((short)c) + "?";
            }
        }
        return o;
    }
    void picture(const Image &im) {
        int pw = 0, ph = 0;
        bool meta = im.ext == "emf";
        if (!meta) imageSize(im.data, pw, ph);
        else { pw = im.cx * 2540 / 1440; ph = im.cy * 2540 / 1440; }
        o += std::string("{\\pict") + (im.ext == "png" ? "\\pngblip" : im.ext == "jpeg" ? "\\jpegblip" : "\\emfblip") +
             "\\picw" + N(pw) + "\\pich" + N(ph) + "\\picwgoal" + N(im.cx) + "\\pichgoal" + N(im.cy) + "\n";
        if (!im.alt.empty()) o += "{\\*\\picprop{\\sp{\\sn wzDescription}{\\sv " + esc(wide(im.alt)) + "}}}";
        static const char hx[] = "0123456789abcdef";
        for (size_t i = 0; i < im.data.size(); i++) {
            unsigned char b = (unsigned char)im.data[i];
            o += hx[b >> 4];
            o += hx[b & 15];
            if (i % 64 == 63) o += '\n';
        }
        o += "}";
    }
    static std::wstring listText(int kind, int n) {
        if (kind == L_DECIMAL) return std::to_wstring(n);
        if (kind == L_LOWERLETTER || kind == L_UPPERLETTER) {
            int k = std::max(1, n);
            wchar_t c = (wchar_t)((kind == L_LOWERLETTER ? L'a' : L'A') + (k - 1) % 26);
            return std::wstring((k - 1) / 26 + 1, c);
        }
        static const struct { int v; const wchar_t *s; } R[] = {{1000, L"m"}, {900, L"cm"}, {500, L"d"}, {400, L"cd"}, {100, L"c"}, {90, L"xc"}, {50, L"l"}, {40, L"xl"}, {10, L"x"}, {9, L"ix"}, {5, L"v"}, {4, L"iv"}, {1, L"i"}};
        std::wstring s;
        int k = std::clamp(n, 1, 3999);
        for (auto &r : R)
            while (k >= r.v) { s += r.s; k -= r.v; }
        if (kind == L_UPPERROMAN) for (auto &c : s) c = towupper(c);
        return s;
    }
    void paragraph(const Para &p, bool intbl, bool lastInCell, const Para *prev, int &runStart) {
        const ParaFmt &f = p.p;
        o += "\\pard";
        if (intbl) o += "\\intbl";
        const StyleDef &sd = d.styles[std::clamp(f.style, 0, (int)d.styles.size() - 1)];
        if (int hl = headingLevel(sd)) o += "\\s" + std::to_string(hl);
        static const char *q[] = {"\\ql", "\\qc", "\\qr", "\\qj"};
        o += q[f.align & 3];
        if (f.left) o += "\\li" + N(f.left);
        if (f.right) o += "\\ri" + N(f.right);
        if (f.first) o += "\\fi" + N(f.first);
        if (f.before) o += "\\sb" + N(f.before);
        if (f.after) o += "\\sa" + N(f.after);
        if (f.lineRule == 0) o += "\\sl" + N(f.line) + "\\slmult1";
        else o += "\\sl" + N(f.lineRule == 1 ? -f.line : f.line) + "\\slmult0";
        if (f.keepNext) o += "\\keepn";
        if (f.keepLines) o += "\\keep";
        if (f.pageBreakBefore) o += "\\pagebb";
        for (auto &t : f.tabs) {
            static const char *al[] = {"", "\\tqc", "\\tqr", "\\tqdec"}, *ld[] = {"", "\\tldot", "\\tlhyph", "\\tlul"};
            o += std::string(al[t.align & 3]) + ld[t.leader & 3] + "\\tx" + N(t.pos);
        }
        if (f.list != L_NONE) {
            const CharFmt &m = p.runs.empty() || p.runs[0].image >= 0 ? p.mark : p.runs[0].f;
            if (f.list == L_BULLET) {
                int sf = font(L"Symbol");
                o += "{\\pntext\\f" + N(sf) + "\\'B7\\tab}{\\*\\pn\\pnlvlblt\\pnf" + N(sf) + "\\pnindent0{\\pntxtb\\'B7}}";
            } else {
                // RichEdit counts consecutive paragraphs with identical numbering; start a new run
                // only where the number does not simply continue.
                bool cont = prev && prev->p.list == f.list && prev->p.listSuffix == f.listSuffix && prev->p.left == f.left &&
                            prev->p.first == f.first && f.listNum == prev->p.listNum + 1;
                if (!cont) runStart = f.listNum;
                static const char *kinds[] = {"", "", "\\pndec", "\\pnlcltr", "\\pnucltr", "\\pnlcrm", "\\pnucrm"};
                std::string before = f.listSuffix == LS_PARENS ? "(" : "";
                std::string after = f.listSuffix == LS_PAREN || f.listSuffix == LS_PARENS ? ")" : f.listSuffix == LS_PERIOD ? "." : "";
                int nf = font(m.font);
                o += "{\\pntext\\f" + N(nf) + " " + before;
                text(listText(f.list, f.listNum));
                o += after + "\\tab}{\\*\\pn\\pnlvlbody\\pnf" + N(nf) + "\\pnindent0\\pnstart" + N(runStart) + kinds[std::clamp(f.list, 0, 6)];
                if (!before.empty()) o += "{\\pntxtb " + before + "}";
                o += "{\\pntxta " + after + "}}";
            }
        }
        if (f.list == L_NONE) o += " ";
        lastChar.clear();
        size_t i = 0;
        while (i < p.runs.size()) {
            const std::wstring &link = p.runs[i].link;
            size_t j = i;
            while (j < p.runs.size() && p.runs[j].link == link) j++;
            if (!link.empty()) {
                std::wstring url;
                for (wchar_t c : link) {
                    if (c == L'"' || c == L'\\') url += L'\\';
                    url += c;
                }
                o += "{\\field{\\*\\fldinst{HYPERLINK \"";
                text(url);
                o += "\"}}{\\fldrslt{";
                lastChar.clear();
            }
            for (size_t k = i; k < j; k++) {
                const Run &r = p.runs[k];
                setChar(r.f);
                if (r.image >= 0 && r.image < (int)d.images.size()) picture(d.images[r.image]);
                else text(r.text);
            }
            if (!link.empty()) {
                o += "}}}";
                lastChar.clear();
            }
            i = j;
        }
        setChar(p.mark);
        o += lastInCell ? "\\cell\n" : "\\par\n";
    }
    void table(const Block &b) {
        for (auto &r : b.rows) {
            o += "\\trowd\\trgaph" + N(r.gap) + "\\trleft" + N(r.left);
            if (r.align == 1) o += "\\trqc";
            else if (r.align == 2) o += "\\trqr";
            if (r.height) o += "\\trrh" + N(r.height);
            if (r.header) o += "\\trhdr";
            o += "\\trpaddl" + N(r.gap) + "\\trpaddr" + N(r.gap) + "\\trpaddfl3\\trpaddfr3\n";
            for (auto &c : r.cells) {
                if (c.vmerge == 1) o += "\\clvmgf";
                else if (c.vmerge == 2) o += "\\clvmrg";
                if (c.valign == 1) o += "\\clvertalc";
                else if (c.valign == 2) o += "\\clvertalb";
                if (c.shade != AUTO) o += "\\clcbpat" + N(color(c.shade));
                static const char *side[] = {"\\clbrdrt", "\\clbrdrl", "\\clbrdrb", "\\clbrdrr"};
                for (int s = 0; s < 4; s++) {
                    const Border &bd = c.border[s];
                    if (bd.sz <= 0) continue;
                    o += std::string(side[s]) + "\\brdrs\\brdrw" + N(std::max(1, bd.sz * 5 / 2));
                    if (bd.color != AUTO) o += "\\brdrcf" + N(color(bd.color));
                }
                o += "\\cellx" + N(c.right) + "\n";
            }
            for (auto &c : r.cells) {
                if (c.paras.empty()) { o += "\\pard\\intbl\\cell\n"; continue; }
                const Para *prev = nullptr;
                int runStart = 1;
                for (size_t k = 0; k < c.paras.size(); k++) {
                    paragraph(c.paras[k], true, k + 1 == c.paras.size(), prev, runStart);
                    prev = &c.paras[k];
                }
            }
            o += "\\row\n";
        }
    }
    std::string build() {
        font(d.styles.empty() ? L"Calibri" : d.styles[0].c.font);
        const Para *prev = nullptr;
        int runStart = 1;
        for (auto &b : d.blocks) {
            if (b.isTable) {
                table(b);
                prev = nullptr;
            } else {
                paragraph(b.para, false, false, prev, runStart);
                prev = &b.para;
            }
        }
        std::string h = "{\\rtf1\\ansi\\ansicpg1252\\deff0\\deftab720\\uc1{\\fonttbl";
        for (size_t i = 0; i < fonts.size(); i++) {
            h += "{\\f" + N((int)i) + "\\fnil" + (symbolFont(fonts[i]) ? "\\fcharset2 " : "\\fcharset0 ");
            h += esc(fonts[i]) + ";}";
        }
        h += "}\n{\\colortbl ;";
        for (uint32_t c : colors) h += "\\red" + N((c >> 16) & 255) + "\\green" + N((c >> 8) & 255) + "\\blue" + N(c & 255) + ";";
        h += "}\n{\\stylesheet{Normal;}";
        for (int k = 1; k <= 9; k++) h += "{\\s" + N(k) + " heading " + N(k) + ";}";
        h += "}\n\\viewkind4\n";
        return h + o + "}";
    }
};

}   // namespace

std::string docToRtf(const Doc &d) {
    RtfOut w(d);
    return w.build();
}

// ======================= reading =======================
namespace {

enum Dest { D_TEXT, D_SKIP, D_FONTTBL, D_COLORTBL, D_STYLESHEET, D_PNTEXT, D_PN, D_PNTXTA, D_PNTXTB, D_FLDINST, D_PICT, D_PICPROP, D_SP, D_SN, D_SV };

struct State {
    Dest dest = D_TEXT;
    CharFmt f;
    std::wstring link;
    int uc = 1;
    int font = 0;
};

struct FontDef { std::wstring name; int cp = 1252; bool symbol = false; };

int charsetCodePage(int cs) {
    switch (cs) {
    case 2: return 42;
    case 77: return 10000;
    case 128: return 932;
    case 129: return 949;
    case 134: return 936;
    case 136: return 950;
    case 161: return 1253;
    case 162: return 1254;
    case 163: return 1258;
    case 177: return 1255;
    case 178: return 1256;
    case 186: return 1257;
    case 204: return 1251;
    case 222: return 874;
    case 238: return 1250;
    default: return 0;
    }
}

int parseListNumber(const std::wstring &t, int kind) {
    size_t a = 0;
    while (a < t.size() && !iswalnum(t[a])) a++;
    size_t b = a;
    while (b < t.size() && iswalnum(t[b])) b++;
    std::wstring s = t.substr(a, b - a);
    if (s.empty()) return 1;
    if (iswdigit(s[0])) return _wtoi(s.c_str());
    if (kind == L_LOWERROMAN || kind == L_UPPERROMAN) {
        int total = 0, prev = 0;
        for (auto it = s.rbegin(); it != s.rend(); ++it) {
            wchar_t c = (wchar_t)towlower(*it);
            int v = c == L'i' ? 1 : c == L'v' ? 5 : c == L'x' ? 10 : c == L'l' ? 50 : c == L'c' ? 100 : c == L'd' ? 500 : c == L'm' ? 1000 : 0;
            total += v < prev ? -v : v;
            prev = std::max(prev, v);
        }
        return std::max(1, total);
    }
    return (int)(s.size() - 1) * 26 + (towlower(s[0]) - L'a' + 1);
}

struct RtfIn {
    const std::string &s;
    Doc &d;
    size_t i = 0;
    std::vector<State> stack;
    State cur;
    std::map<int, FontDef> fonts;
    int deff = 0, ansiCp = 1252;
    std::vector<uint32_t> colors;
    std::map<int, std::wstring> styleNames;
    // font / color / style table parsing
    int tblFont = 0, tblCharset = 0, tblStyle = 0;
    std::wstring tblName;
    int cr = -1, cg = -1, cb = -1;
    // paragraph
    ParaFmt pf;
    bool intbl = false;
    Para para;
    TabStop pendingTab;
    int ucSkip = 0;
    std::string bytes;   // pending \'xx bytes
    int bytesCp = 1252;
    // lists
    std::wstring pntext, pnBefore, pnAfter;
    // fields
    std::wstring fldinst;
    // tables
    Row rowDef;
    Cell cellDef;
    std::vector<Cell> cellDefs;
    Border *border = nullptr;
    std::vector<std::vector<Para>> rowContent;
    std::vector<Para> cellParas;
    // pictures
    size_t pictDepth = 0;
    std::string pictHex, pictBin;
    int pictType = 0, picw = 0, pich = 0, goalw = 0, goalh = 0, scalex = 100, scaley = 100, wmfMode = 0;
    std::wstring pictAlt, spName, spValue;

    RtfIn(const std::string &src, Doc &doc) : s(src), d(doc) {}

    CharFmt plainFmt() {
        CharFmt f;
        f.font = fonts.count(deff) ? fonts[deff].name : L"Calibri";
        f.hps = 24;
        return f;
    }
    int codePage() {
        auto it = fonts.find(cur.font);
        return it != fonts.end() && it->second.cp ? it->second.cp : ansiCp;
    }
    void flushBytes() {
        if (bytes.empty()) return;
        std::wstring w;
        if (bytesCp == 42) {
            for (unsigned char b : bytes) w += (wchar_t)(0xF000 + b);
        } else {
            int n = MultiByteToWideChar(bytesCp, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
            if (n <= 0) { bytesCp = 1252; n = MultiByteToWideChar(1252, 0, bytes.data(), (int)bytes.size(), nullptr, 0); }
            w.resize(n);
            MultiByteToWideChar(bytesCp, 0, bytes.data(), (int)bytes.size(), &w[0], n);
        }
        bytes.clear();
        emit(w);
    }
    void emit(const std::wstring &t) {
        switch (cur.dest) {
        case D_TEXT: addText(t); break;
        case D_FONTTBL: case D_STYLESHEET: tblName += t; break;
        case D_PNTEXT: pntext += t; break;
        case D_PNTXTA: pnAfter += t; break;
        case D_PNTXTB: pnBefore += t; break;
        case D_FLDINST: fldinst += t; break;
        case D_SN: spName += t; break;
        case D_SV: spValue += t; break;
        default: break;
        }
    }
    void addText(const std::wstring &t) {
        if (t.empty()) return;
        if (!para.runs.empty() && para.runs.back().image < 0 && para.runs.back().f == cur.f && para.runs.back().link == cur.link) para.runs.back().text += t;
        else {
            Run r;
            r.text = t;
            r.f = cur.f;
            r.link = cur.link;
            para.runs.push_back(std::move(r));
        }
    }
    void endParagraph(bool cellEnd) {
        Para p = std::move(para);
        para = Para();
        p.p = pf;
        p.mark = cur.f;
        if (p.p.list != L_NONE) {
            p.p.listNum = p.p.list == L_BULLET ? 1 : parseListNumber(pntext, p.p.list);
            p.p.listLevel = std::clamp((p.p.left + 360) / 720 - 1, 0, 8);
            if (p.p.list != L_BULLET)
                p.p.listSuffix = pnBefore.find(L'(') != std::wstring::npos ? LS_PARENS : pnAfter.find(L')') != std::wstring::npos ? LS_PAREN
                                 : pnAfter.find(L'.') != std::wstring::npos ? LS_PERIOD : LS_PLAIN;
        }
        pntext.clear();
        if (intbl || cellEnd) {
            cellParas.push_back(std::move(p));
            if (cellEnd) {
                rowContent.push_back(std::move(cellParas));
                cellParas.clear();
            }
        } else {
            Block b;
            b.para = std::move(p);
            d.blocks.push_back(std::move(b));
            lastWasRow = false;
        }
    }
    void endRow() {
        if (!cellParas.empty()) { rowContent.push_back(std::move(cellParas)); cellParas.clear(); }
        Row r = rowDef;
        r.cells.clear();
        for (size_t k = 0; k < cellDefs.size(); k++) {
            Cell c = cellDefs[k];
            if (k < rowContent.size()) c.paras = std::move(rowContent[k]);
            if (c.vmerge == 3 && !r.cells.empty()) {   // horizontally merged into the previous cell
                r.cells.back().right = c.right;
                continue;
            }
            if (c.vmerge == 3) c.vmerge = 0;
            if (c.paras.empty()) {
                Para p;
                p.mark = cur.f;
                c.paras.push_back(p);
            }
            r.cells.push_back(std::move(c));
        }
        rowContent.clear();
        if (r.cells.empty()) return;
        if (d.blocks.empty() || !d.blocks.back().isTable || !lastWasRow) {
            Block b;
            b.isTable = true;
            d.blocks.push_back(std::move(b));
        }
        d.blocks.back().rows.push_back(std::move(r));
        lastWasRow = true;
    }
    bool lastWasRow = false;

    void finishPicture() {
        std::string data = pictBin;
        if (data.empty()) {
            data.reserve(pictHex.size() / 2);
            for (size_t k = 0; k + 1 < pictHex.size(); k += 2) {
                auto hv = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
                data += (char)(hv(pictHex[k]) * 16 + hv(pictHex[k + 1]));
            }
        }
        Image im;
        int pw = 0, ph = 0;
        bool meta = false;
        switch (pictType) {
        case 1: im.data = data; im.ext = "png"; break;
        case 2: im.data = data; im.ext = "jpeg"; break;
        case 3: im.data = data; im.ext = "emf"; meta = true; break;
        case 4: if (wmfToEmf(data, im.data, picw, pich)) { im.ext = "emf"; meta = true; } break;
        case 5: if (dibToPng(data, im.data, pw, ph)) im.ext = "png"; break;
        }
        if (im.ext.empty() || im.data.empty()) return;
        int cx = goalw, cy = goalh;
        if (cx <= 0 || cy <= 0) {
            if (meta) { cx = picw * 1440 / 2540; cy = pich * 1440 / 2540; }
            else {
                if (!pw) imageSize(im.data, pw, ph);
                cx = (pw ? pw : picw) * 15;
                cy = (ph ? ph : pich) * 15;
            }
        }
        im.alt = utf8(pictAlt);
        im.cx = std::max(1, cx * scalex / 100);
        im.cy = std::max(1, cy * scaley / 100);
        d.images.push_back(std::move(im));
        Run r;
        r.image = (int)d.images.size() - 1;
        r.f = stack.empty() ? cur.f : stack.back().f;
        r.link = stack.empty() ? cur.link : stack.back().link;
        para.runs.push_back(r);
    }

    static std::wstring linkFrom(const std::wstring &instr) {
        size_t k = instr.find(L"HYPERLINK");
        if (k == std::wstring::npos) return {};
        size_t q1 = instr.find(L'"', k);
        if (q1 == std::wstring::npos) return {};
        std::wstring url;
        for (size_t j = q1 + 1; j < instr.size(); j++) {
            if (instr[j] == L'\\' && j + 1 < instr.size()) { url += instr[++j]; continue; }
            if (instr[j] == L'"') break;
            url += instr[j];
        }
        size_t l = instr.find(L"\\l");
        if (l != std::wstring::npos && l < q1) return {};
        return url;
    }

    void destination(const std::string &w, bool starred) {
        if (w == "fonttbl") cur.dest = D_FONTTBL;
        else if (w == "colortbl") cur.dest = D_COLORTBL;
        else if (w == "stylesheet") cur.dest = D_STYLESHEET;
        else if (w == "pntext") { cur.dest = D_PNTEXT; pntext.clear(); }
        else if (w == "pn") { cur.dest = D_PN; pnBefore.clear(); pnAfter.clear(); pf.list = L_DECIMAL; }
        else if (w == "picprop") cur.dest = D_PICPROP;
        else if (w == "sp" && cur.dest == D_PICPROP) { cur.dest = D_SP; spName.clear(); spValue.clear(); }
        else if (w == "sn" && cur.dest == D_SP) cur.dest = D_SN;
        else if (w == "sv" && cur.dest == D_SP) cur.dest = D_SV;
        else if (w == "pntxta") cur.dest = D_PNTXTA;
        else if (w == "pntxtb") cur.dest = D_PNTXTB;
        else if (w == "fldinst") { cur.dest = D_FLDINST; fldinst.clear(); }
        else if (w == "fldrslt") { cur.dest = D_TEXT; std::wstring l = linkFrom(fldinst); if (!l.empty()) cur.link = l; }
        else if (w == "pict") {
            cur.dest = D_PICT;
            pictDepth = stack.size();
            pictHex.clear();
            pictBin.clear();
            pictType = picw = pich = goalw = goalh = 0;
            scalex = scaley = 100;
            pictAlt.clear();
        } else if (w == "field" || w == "shppict" || w == "result") {}
        else if (starred || w == "info" || w == "header" || w == "footer" || w == "headerl" || w == "headerr" || w == "headerf" ||
                 w == "footerl" || w == "footerr" || w == "footerf" || w == "footnote" || w == "annotation" || w == "nonshppict" ||
                 w == "object" || w == "xmlnstbl" || w == "listtable" || w == "listoverridetable" || w == "rsidtbl" || w == "themedata" ||
                 w == "colorschememapping" || w == "latentstyles" || w == "datastore" || w == "generator" || w == "bkmkstart" || w == "bkmkend" ||
                 w == "comment" || w == "atnid" || w == "atnauthor" || w == "txe" || w == "xe" || w == "tc" || w == "shpinst" || w == "sp")
            cur.dest = D_SKIP;
    }

    void word(const std::string &w, bool has, int v, bool afterBrace, bool starred) {
        if (cur.dest == D_SKIP) return;
        if (afterBrace || starred) {
            size_t before = (size_t)cur.dest;
            destination(w, starred);
            if ((size_t)cur.dest != before || w == "field" || w == "shppict" || w == "result") return;
        }
        if (cur.dest == D_PICT) {
            if (w == "pngblip") pictType = 1;
            else if (w == "jpegblip") pictType = 2;
            else if (w == "emfblip") pictType = 3;
            else if (w == "wmetafile") { pictType = 4; wmfMode = v; }
            else if (w == "dibitmap") pictType = 5;
            else if (w == "picw") picw = v;
            else if (w == "pich") pich = v;
            else if (w == "picwgoal") goalw = v;
            else if (w == "pichgoal") goalh = v;
            else if (w == "picscalex") scalex = v > 0 ? v : 100;
            else if (w == "picscaley") scaley = v > 0 ? v : 100;
            else if (w == "bin" && v > 0) {
                size_t n = std::min((size_t)v, s.size() - i);
                pictBin.assign(s, i, n);
                i += n;
            }
            return;
        }
        if (cur.dest == D_FONTTBL) {
            if (w == "f") { tblFont = v; tblName.clear(); tblCharset = 0; }
            else if (w == "fcharset") tblCharset = v;
            return;
        }
        if (cur.dest == D_COLORTBL) {
            if (w == "red") cr = v;
            else if (w == "green") cg = v;
            else if (w == "blue") cb = v;
            return;
        }
        if (cur.dest == D_STYLESHEET) {
            if (w == "s") tblStyle = v;
            return;
        }
        if (cur.dest == D_PN) {
            if (w == "pnlvlblt") pf.list = L_BULLET;
            else if (w == "pndec" || w == "pnlvlbody") { if (pf.list != L_BULLET) pf.list = L_DECIMAL; }
            else if (w == "pnlcltr") pf.list = L_LOWERLETTER;
            else if (w == "pnucltr") pf.list = L_UPPERLETTER;
            else if (w == "pnlcrm") pf.list = L_LOWERROMAN;
            else if (w == "pnucrm") pf.list = L_UPPERROMAN;
            return;
        }
        // ---- special characters ----
        static const struct { const char *w; wchar_t c; } chars[] = {
            {"tab", L'\t'}, {"line", L'\v'}, {"page", L'\f'}, {"sect", L'\f'}, {"emdash", 0x2014}, {"endash", 0x2013},
            {"bullet", 0x2022}, {"lquote", 0x2018}, {"rquote", 0x2019}, {"ldblquote", 0x201C}, {"rdblquote", 0x201D},
            {"emspace", 0x2003}, {"enspace", 0x2002}, {"qmspace", 0x2005}, {"zwj", 0x200D}, {"zwnj", 0x200C},
            {"ltrmark", 0x200E}, {"rtlmark", 0x200F}};
        for (auto &c : chars)
            if (w == c.w) {
                if (ucSkip > 0) { ucSkip--; return; }
                emit(std::wstring(1, c.c));
                return;
            }
        if (w == "u") {
            emit(std::wstring(1, (wchar_t)(v < 0 ? v + 65536 : v)));
            ucSkip = cur.uc;
            return;
        }
        if (w == "uc") { cur.uc = v; return; }
        if (cur.dest != D_TEXT) {
            if (w == "par" && cur.dest == D_PNTEXT) return;
            if (w == "f") cur.font = v;
            return;
        }
        // ---- structure ----
        if (w == "par") { endParagraph(false); return; }
        if (w == "cell" || w == "nestcell") { endParagraph(true); return; }
        if (w == "row" || w == "nestrow") { endRow(); return; }
        if (w == "ansicpg") { ansiCp = v; return; }
        if (w == "deff") { deff = v; return; }
        // ---- paragraph ----
        if (w == "pard") { pf = ParaFmt(); intbl = false; pendingTab = TabStop(); return; }
        if (w == "s") {
            auto it = styleNames.find(v);
            int k = it == styleNames.end() ? -1 : styleIndex(d, utf8(it->second));
            pf.style = k < 0 ? 0 : k;
            return;
        }
        if (w == "ql") { pf.align = 0; return; }
        if (w == "qc") { pf.align = 1; return; }
        if (w == "qr") { pf.align = 2; return; }
        if (w == "qj" || w == "qd") { pf.align = 3; return; }
        if (w == "li" || w == "lin") { pf.left = v; return; }
        if (w == "ri" || w == "rin") { pf.right = v; return; }
        if (w == "fi") { pf.first = v; return; }
        if (w == "sb") { pf.before = v; return; }
        if (w == "sa") { pf.after = v; return; }
        if (w == "sl") {
            if (v == 0) { pf.line = 240; pf.lineRule = 0; }
            else { pf.line = std::abs(v); pf.lineRule = v < 0 ? 1 : 2; }
            return;
        }
        if (w == "slmult") { if (v == 1) pf.lineRule = 0; return; }
        if (w == "keepn") { pf.keepNext = !has || v; return; }
        if (w == "keep") { pf.keepLines = !has || v; return; }
        if (w == "pagebb") { pf.pageBreakBefore = !has || v; return; }
        if (w == "tqc") { pendingTab.align = 1; return; }
        if (w == "tqr") { pendingTab.align = 2; return; }
        if (w == "tqdec") { pendingTab.align = 3; return; }
        if (w == "tldot" || w == "tlmdot") { pendingTab.leader = 1; return; }
        if (w == "tlhyph") { pendingTab.leader = 2; return; }
        if (w == "tlul" || w == "tlth" || w == "tleq") { pendingTab.leader = 3; return; }
        if (w == "tx") {
            pendingTab.pos = v;
            pf.tabs.push_back(pendingTab);
            pendingTab = TabStop();
            return;
        }
        if (w == "intbl") { intbl = true; return; }
        if (w == "itap") { intbl = v >= 1; return; }
        // ---- table ----
        if (w == "trowd") { rowDef = Row(); rowDef.gap = 108; cellDefs.clear(); cellDef = Cell(); border = nullptr; return; }
        if (w == "trgaph") { rowDef.gap = v; return; }
        if (w == "trleft") { rowDef.left = v; return; }
        if (w == "trqc") { rowDef.align = 1; return; }
        if (w == "trqr") { rowDef.align = 2; return; }
        if (w == "trql") { rowDef.align = 0; return; }
        if (w == "trrh") { rowDef.height = v; return; }
        if (w == "trhdr") { rowDef.header = true; return; }
        if (w == "clvmgf") { cellDef.vmerge = 1; return; }
        if (w == "clvmrg") { cellDef.vmerge = 2; return; }
        if (w == "clmrg") { cellDef.vmerge = 3; return; }
        if (w == "clvertalc") { cellDef.valign = 1; return; }
        if (w == "clvertalb") { cellDef.valign = 2; return; }
        if (w == "clvertalt") { cellDef.valign = 0; return; }
        if (w == "clcbpat") { cellDef.shade = v > 0 && v < (int)colors.size() ? colors[v] : AUTO; return; }
        if (w == "clbrdrt") { border = &cellDef.border[0]; *border = Border{4, AUTO}; return; }
        if (w == "clbrdrl") { border = &cellDef.border[1]; *border = Border{4, AUTO}; return; }
        if (w == "clbrdrb") { border = &cellDef.border[2]; *border = Border{4, AUTO}; return; }
        if (w == "clbrdrr") { border = &cellDef.border[3]; *border = Border{4, AUTO}; return; }
        if (w.rfind("brdr", 0) == 0 && border) {
            if (w == "brdrw") border->sz = std::max(1, v * 2 / 5);
            else if (w == "brdrcf") border->color = v > 0 && v < (int)colors.size() ? colors[v] : AUTO;
            else if (w == "brdrnone" || w == "brdrnil") border->sz = 0;
            return;
        }
        if (w == "cellx") {
            cellDef.right = v;
            cellDefs.push_back(cellDef);
            cellDef = Cell();
            border = nullptr;
            return;
        }
        // ---- character ----
        CharFmt &f = cur.f;
        bool onv = !has || v != 0;
        if (w == "plain") { f = plainFmt(); cur.font = deff; return; }
        if (w == "f") {
            cur.font = v;
            auto it = fonts.find(v);
            if (it != fonts.end()) f.font = it->second.name;
            return;
        }
        if (w == "fs") { f.hps = std::max(2, v); return; }
        if (w == "b") { f.b = onv; return; }
        if (w == "i") { f.i = onv; return; }
        if (w == "ul") { f.u = onv ? U_SINGLE : U_NONE; return; }
        if (w == "ulnone") { f.u = U_NONE; return; }
        if (w == "uldb") { f.u = U_DOUBLE; return; }
        if (w == "ulth") { f.u = U_THICK; return; }
        if (w == "uld" || w == "ulthd") { f.u = U_DOTTED; return; }
        if (w.rfind("uldash", 0) == 0 || w.rfind("ulthdash", 0) == 0) { f.u = U_DASH; return; }
        if (w == "ulwave" || w == "ulhwave" || w == "ululdbwave") { f.u = U_WAVE; return; }
        if (w == "ulw") { f.u = U_WORDS; return; }
        if (w == "strike") { f.strike = onv; return; }
        if (w == "striked") { f.dstrike = onv; return; }
        if (w == "caps") { f.caps = onv; return; }
        if (w == "scaps") { f.smallCaps = onv; return; }
        if (w == "v") { f.hidden = onv; return; }
        if (w == "cf") { f.color = v > 0 && v < (int)colors.size() ? colors[v] : AUTO; return; }
        if (w == "highlight" || w == "cb" || w == "chcbpat") { f.highlight = v > 0 && v < (int)colors.size() ? colors[v] : AUTO; return; }
        if (w == "super") { f.va = 1; return; }
        if (w == "sub") { f.va = 2; return; }
        if (w == "nosupersub") { f.va = 0; return; }
        if (w == "expndtw") { f.spacing = v; return; }
        if (w == "expnd") { f.spacing = v * 5; return; }
    }

    static std::wstring trimName(std::wstring n) {
        while (!n.empty() && (n.back() == L';' || n.back() == L' ')) n.pop_back();
        size_t a = n.find_first_not_of(L' ');
        return a == std::wstring::npos ? L"" : n.substr(a);
    }
    void parse() {
        cur.f = plainFmt();
        bool afterBrace = false, starred = false;
        while (i < s.size()) {
            char c = s[i];
            if (c != '\\' || (i + 1 < s.size() && s[i + 1] != '\'')) {
                if (!bytes.empty() && !(c == '\\' && i + 1 < s.size() && s[i + 1] == '\'')) flushBytes();
            }
            if (c == '{') {
                if (stack.size() > 2000) return;
                stack.push_back(cur);
                i++;
                afterBrace = true;
                starred = false;
                continue;
            }
            if (c == '}') {
                i++;
                if (cur.dest == D_SP && spName == L"wzDescription") pictAlt = spValue;
                if (cur.dest == D_PICT && stack.size() == pictDepth) {
                    finishPicture();
                    pictDepth = 0;
                }
                if (cur.dest == D_FONTTBL && !tblName.empty()) {
                    std::wstring n = trimName(tblName);
                    if (!n.empty()) {
                        FontDef fd;
                        fd.name = n;
                        fd.symbol = tblCharset == 2;
                        fd.cp = charsetCodePage(tblCharset);
                        fonts[tblFont] = fd;
                    }
                    tblName.clear();
                }
                if (cur.dest == D_STYLESHEET && !tblName.empty()) {
                    styleNames[tblStyle] = trimName(tblName);
                    tblName.clear();
                    tblStyle = 0;
                }
                if (stack.empty()) return;
                cur = stack.back();
                stack.pop_back();
                if (stack.empty()) return;   // end of the document group
                afterBrace = false;
                continue;
            }
            if (c == '\\') {
                i++;
                if (i >= s.size()) break;
                char n = s[i];
                if (isalpha((unsigned char)n)) {
                    size_t a = i;
                    while (i < s.size() && isalpha((unsigned char)s[i])) i++;
                    std::string w = s.substr(a, i - a);
                    bool has = false, neg = false;
                    int v = 0;
                    if (i < s.size() && s[i] == '-') { neg = true; i++; }
                    while (i < s.size() && isdigit((unsigned char)s[i])) { has = true; v = v * 10 + (s[i] - '0'); i++; }
                    if (neg) v = -v;
                    if (i < s.size() && s[i] == ' ') i++;
                    if (!bytes.empty()) flushBytes();
                    word(w, has, v, afterBrace, starred);
                    afterBrace = false;
                    starred = false;
                    continue;
                }
                i++;
                if (n == '*') { starred = true; continue; }
                afterBrace = false;
                if (n == '\'') {
                    if (i + 1 < s.size()) {
                        int hi = isdigit((unsigned char)s[i]) ? s[i] - '0' : (s[i] | 32) - 'a' + 10;
                        int lo = isdigit((unsigned char)s[i + 1]) ? s[i + 1] - '0' : (s[i + 1] | 32) - 'a' + 10;
                        i += 2;
                        if (ucSkip > 0) { ucSkip--; continue; }
                        if (cur.dest == D_SKIP || cur.dest == D_PICT || cur.dest == D_COLORTBL || cur.dest == D_PN) continue;
                        int cp = codePage();
                        if (!bytes.empty() && cp != bytesCp) flushBytes();
                        bytesCp = cp;
                        bytes += (char)(hi * 16 + lo);
                    }
                    continue;
                }
                if (cur.dest == D_SKIP) continue;
                if (n == '\\' || n == '{' || n == '}') { if (ucSkip > 0) ucSkip--; else emit(std::wstring(1, (wchar_t)n)); }
                else if (n == '~') emit(L"\x00A0");
                else if (n == '-') emit(L"\x00AD");
                else if (n == '_') emit(L"\x2011");
                else if (n == '\n' || n == '\r') { if (cur.dest == D_TEXT) endParagraph(false); }
                continue;
            }
            // plain characters
            i++;
            if (c == '\r' || c == '\n') continue;
            afterBrace = false;
            if (cur.dest == D_SKIP) continue;
            if (cur.dest == D_PICT) {
                if (isxdigit((unsigned char)c)) pictHex += c;
                continue;
            }
            if (cur.dest == D_COLORTBL) {
                if (c == ';') {
                    colors.push_back(cr < 0 ? AUTO : ((uint32_t)cr << 16) | ((uint32_t)std::max(cg, 0) << 8) | (uint32_t)std::max(cb, 0));
                    cr = cg = cb = -1;
                }
                continue;
            }
            if (ucSkip > 0) { ucSkip--; continue; }
            if (cur.dest == D_PN) continue;
            // collect a run of plain bytes in the current code page (UTF-8 never appears here)
            size_t a = i - 1;
            while (i < s.size() && s[i] != '\\' && s[i] != '{' && s[i] != '}' && s[i] != '\r' && s[i] != '\n') i++;
            std::string chunk = s.substr(a, i - a);
            int cp = codePage();
            if (cp == 42) {
                std::wstring w;
                for (unsigned char b : chunk) w += (wchar_t)(0xF000 + b);
                emit(w);
            } else {
                int n = MultiByteToWideChar(cp, 0, chunk.data(), (int)chunk.size(), nullptr, 0);
                std::wstring w(n > 0 ? n : 0, 0);
                if (n > 0) MultiByteToWideChar(cp, 0, chunk.data(), (int)chunk.size(), &w[0], n);
                emit(w);
            }
        }
        flushBytes();
    }
};

}   // namespace

void rtfToDoc(const std::string &rtf, Doc &d) {
    d.blocks.clear();
    d.images.clear();
    RtfIn in(rtf, d);
    in.parse();
    if (!in.para.runs.empty()) in.endParagraph(false);
    if (d.blocks.empty() || d.blocks.back().isTable) {
        Block b;
        b.para.mark = in.cur.f;
        d.blocks.push_back(b);
    }
    // tidy: adjacent runs with identical formatting
    auto tidy = [](Para &p) {
        std::vector<Run> out;
        for (auto &r : p.runs) {
            if (!out.empty() && r.image < 0 && out.back().image < 0 && out.back().f == r.f && out.back().link == r.link) out.back().text += r.text;
            else if (r.image >= 0 || !r.text.empty()) out.push_back(std::move(r));
        }
        p.runs = std::move(out);
    };
    for (auto &b : d.blocks) {
        tidy(b.para);
        for (auto &r : b.rows)
            for (auto &c : r.cells)
                for (auto &p : c.paras) tidy(p);
    }
}
