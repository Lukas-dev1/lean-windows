// formula.cpp - tokenizer, parser, evaluator and worksheet functions.
#include "model.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <random>
#include <unordered_set>

const char *g_valueErrors[] = {"#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A",
                               "#GETTING_DATA", "#SPILL!", "#CALC!", nullptr};

// ======================= names =======================
std::string colName(int c) {
    std::string s;
    for (c++; c; c = (c - 1) / 26) s.insert(s.begin(), char('A' + (c - 1) % 26));
    return s;
}
std::string cellName(int r, int c) { return colName(c) + std::to_string(r + 1); }
static int up(int ch) { return ch >= 'a' && ch <= 'z' ? ch - 32 : ch; }
static bool isAlpha(int ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'); }
static bool isDigit(int ch) { return ch >= '0' && ch <= '9'; }
static bool isIdent(int ch) { return isAlpha(ch) || isDigit(ch) || ch == '_' || ch == '.' || (unsigned char)ch >= 0x80; }

static std::string lower(std::string s) {   // ASCII + Latin-1 letters in UTF-8 (å ä ö ...)
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char ch = s[i];
        if (ch >= 'A' && ch <= 'Z') s[i] = char(ch + 32);
        else if (ch == 0xC3 && i + 1 < s.size()) {
            unsigned char d = s[i + 1];
            if (d >= 0x80 && d <= 0x9E && d != 0x97) s[i + 1] = char(d + 0x20);
            i++;
        }
    }
    return s;
}
static std::string upper(std::string s) {
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char ch = s[i];
        if (ch >= 'a' && ch <= 'z') s[i] = char(ch - 32);
        else if (ch == 0xC3 && i + 1 < s.size()) {
            unsigned char d = s[i + 1];
            if (d >= 0xA0 && d <= 0xBE && d != 0xB7) s[i + 1] = char(d - 0x20);
            i++;
        }
    }
    return s;
}
static bool ieq(const std::string &a, const std::string &b) { return lower(a) == lower(b); }

int Workbook::sheetIndex(const std::string &name) const {
    for (size_t i = 0; i < sheets.size(); i++)
        if (ieq(sheets[i].name, name)) return (int)i;
    return -1;
}

int Workbook::styleId(const Style &s) {
    // ponytail: linear scan, workbooks rarely exceed a few hundred styles; hash it if that changes
    for (size_t i = 0; i < styles.size(); i++)
        if (styles[i] == s) return (int)i;
    styles.push_back(s);
    return (int)styles.size() - 1;
}

void Sheet::usedRange() {
    maxR = maxC = -1;
    for (auto &kv : cells) {
        maxR = std::max(maxR, krow(kv.first));
        maxC = std::max(maxC, kcol(kv.first));
    }
}

const Rect *Sheet::mergeAt(int r, int c) const {
    for (auto &m : merges)
        if (m.has(r, c)) return &m;
    return nullptr;
}

// ======================= tokenizer =======================
struct Tok {
    enum T { Num, Str, Err, Ref, Ident, Op, LP, RP, Comma, Semi, LB, RB, Space, End, Bad } t = End;
    std::string s;
    double n = 0;
    size_t b = 0, e = 0, refStart = 0;   // span in source; refStart = after sheet prefix
    std::string sheet;
    bool hasSheet = false;
    int kind = 0;                         // 0 cell, 1 area, 2 columns, 3 rows
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
    bool ar1 = false, ac1 = false, ar2 = false, ac2 = false;
};

static bool lexCol(const std::string &f, size_t &i, int &c, bool &abs) {
    size_t j = i;
    abs = j < f.size() && f[j] == '$';
    if (abs) j++;
    int n = 0, v = 0;
    while (j < f.size() && isAlpha(f[j]) && n < 4) { v = v * 26 + (up(f[j]) - 'A' + 1); j++; n++; }
    if (n == 0 || n > 3 || v > MAXCOLS) return false;
    c = v - 1; i = j;
    return true;
}
static bool lexRow(const std::string &f, size_t &i, int &r, bool &abs) {
    size_t j = i;
    abs = j < f.size() && f[j] == '$';
    if (abs) j++;
    long long v = 0; int n = 0;
    while (j < f.size() && isDigit(f[j]) && n < 8) { v = v * 10 + (f[j] - '0'); j++; n++; }
    if (n == 0 || v < 1 || v > MAXROWS) return false;
    r = (int)v - 1; i = j;
    return true;
}
static bool lexCell(const std::string &f, size_t &i, int &r, int &c, bool &ar, bool &ac) {
    size_t j = i;
    if (!lexCol(f, j, c, ac) || !lexRow(f, j, r, ar)) return false;
    if (j < f.size() && (isIdent(f[j]) || f[j] == '(')) return false;   // LOG10( or A1B
    i = j;
    return true;
}

// Reference at i (sheet prefix already consumed). Fills t, advances i.
static bool lexRef(const std::string &f, size_t &i, Tok &t) {
    size_t j = i;
    if (lexCell(f, j, t.r1, t.c1, t.ar1, t.ac1)) {
        size_t k = j;
        if (k < f.size() && f[k] == ':') {
            k++;
            if (lexCell(f, k, t.r2, t.c2, t.ar2, t.ac2)) { t.kind = 1; i = k; return true; }
        }
        t.kind = 0; t.r2 = t.r1; t.c2 = t.c1; i = j;
        return true;
    }
    j = i;
    if (lexCol(f, j, t.c1, t.ac1) && j < f.size() && f[j] == ':') {
        j++;
        if (lexCol(f, j, t.c2, t.ac2) && !(j < f.size() && (isIdent(f[j]) || f[j] == '('))) {
            t.kind = 2; i = j; return true;
        }
    }
    j = i;
    if (lexRow(f, j, t.r1, t.ar1) && j < f.size() && f[j] == ':') {
        j++;
        if (lexRow(f, j, t.r2, t.ar2) && !(j < f.size() && (isIdent(f[j]) || f[j] == '('))) {
            t.kind = 3; i = j; return true;
        }
    }
    return false;
}

static std::vector<Tok> tokenize(const std::string &f) {
    std::vector<Tok> out;
    size_t i = 0;
    while (i < f.size()) {
        Tok t;
        t.b = i;
        unsigned char ch = f[i];
        if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') {
            while (i < f.size() && (f[i] == ' ' || f[i] == '\n' || f[i] == '\r' || f[i] == '\t')) i++;
            t.t = Tok::Space;
        } else if (ch == '"') {
            i++;
            t.t = Tok::Str;
            for (;;) {
                if (i >= f.size()) { t.t = Tok::Bad; break; }
                if (f[i] == '"') {
                    if (i + 1 < f.size() && f[i + 1] == '"') { t.s += '"'; i += 2; continue; }
                    i++; break;
                }
                t.s += f[i++];
            }
        } else if (ch == '#') {
            t.t = Tok::Bad;
            for (int k = 0; g_valueErrors[k]; k++) {
                size_t n = strlen(g_valueErrors[k]);
                if (f.size() - i >= n && ieq(f.substr(i, n), g_valueErrors[k])) {
                    t.t = Tok::Err; t.s = g_valueErrors[k]; i += n; break;
                }
            }
            if (t.t == Tok::Bad) i++;
        } else if (isDigit(ch) || (ch == '.' && i + 1 < f.size() && isDigit(f[i + 1]))) {
            size_t j = i;
            if (lexRef(f, j, t) && t.kind == 3) { t.t = Tok::Ref; t.refStart = i; i = j; }
            else {
                char *end;
                t.n = strtod(f.c_str() + i, &end);
                i = end - f.c_str();
                t.t = Tok::Num;
            }
        } else if (isAlpha(ch) || ch == '$' || ch == '_' || ch == '\'' || ch >= 0x80) {
            size_t j = i;
            bool sheetOk = false;
            if (ch == '\'') {
                j++;
                std::string name;
                while (j < f.size()) {
                    if (f[j] == '\'') {
                        if (j + 1 < f.size() && f[j + 1] == '\'') { name += '\''; j += 2; continue; }
                        break;
                    }
                    name += f[j++];
                }
                if (j + 1 < f.size() && f[j] == '\'' && f[j + 1] == '!') { t.sheet = name; j += 2; sheetOk = true; }
            } else {
                size_t k = j;
                while (k < f.size() && isIdent(f[k])) k++;
                if (k < f.size() && f[k] == '!' && k > j) { t.sheet = f.substr(j, k - j); j = k + 1; sheetOk = true; }
            }
            if (sheetOk) {
                t.hasSheet = true;
                t.refStart = j;
                if (j + 5 <= f.size() && f.compare(j, 5, "#REF!") == 0) { t.t = Tok::Err; t.s = "#REF!"; i = j + 5; }
                else if (lexRef(f, j, t)) { t.t = Tok::Ref; i = j; }
                else { t.t = Tok::Bad; i = j; }
            } else if (ch == '\'') {
                t.t = Tok::Bad; i++;
            } else {
                j = i;
                if (lexRef(f, j, t)) { t.t = Tok::Ref; t.refStart = i; i = j; }
                else {
                    while (i < f.size() && isIdent(f[i])) i++;
                    if (i == t.b) i++;   // lone '$'
                    t.t = Tok::Ident;
                    t.s = upper(f.substr(t.b, i - t.b));
                }
            }
        } else {
            i++;
            switch (ch) {
            case '(': t.t = Tok::LP; break;
            case ')': t.t = Tok::RP; break;
            case ',': t.t = Tok::Comma; break;
            case ';': t.t = Tok::Semi; break;
            case '{': t.t = Tok::LB; break;
            case '}': t.t = Tok::RB; break;
            case '<':
                t.t = Tok::Op; t.s = "<";
                if (i < f.size() && (f[i] == '=' || f[i] == '>')) t.s += f[i++];
                break;
            case '>':
                t.t = Tok::Op; t.s = ">";
                if (i < f.size() && f[i] == '=') t.s += f[i++];
                break;
            case '+': case '-': case '*': case '/': case '^': case '&': case '=': case '%': case ':':
                t.t = Tok::Op; t.s = std::string(1, (char)ch); break;
            default: t.t = Tok::Bad;
            }
        }
        t.e = i;
        out.push_back(t);
    }
    Tok end;
    end.b = end.e = f.size();
    out.push_back(end);
    return out;
}

// ======================= AST =======================
struct Node {
    enum K { Num, Str, Bool, Err, Ref, Func, Neg, Pct, Bin, Arr } k = Num;
    double n = 0;
    std::string s;                 // string value, error code, function name or operator
    int sheet = -1;
    Rect ref;
    int rows = 0, cols = 0;        // array constant
    std::vector<std::shared_ptr<Node>> a;
};
using NodeP = std::shared_ptr<Node>;

struct Parser {
    std::vector<Tok> t;
    size_t p = 0;
    Workbook *wb;
    int sheet;
    bool ok = true;

    const Tok &peek() {
        while (t[p].t == Tok::Space) p++;
        return t[p];
    }
    Tok next() { peek(); return t[p++]; }
    bool isOp(const char *op) { const Tok &k = peek(); return k.t == Tok::Op && k.s == op; }

    NodeP mk(Node::K k) { auto n = std::make_shared<Node>(); n->k = k; return n; }
    NodeP bin(const std::string &op, NodeP a, NodeP b) {
        auto n = mk(Node::Bin); n->s = op; n->a = {a, b}; return n;
    }

    NodeP expr() {   // comparison
        NodeP l = concat();
        for (;;) {
            const Tok &k = peek();
            if (k.t == Tok::Op && (k.s == "=" || k.s == "<>" || k.s == "<" || k.s == ">" || k.s == "<=" || k.s == ">=")) {
                std::string op = next().s; l = bin(op, l, concat());
            } else return l;
        }
    }
    NodeP concat() {
        NodeP l = additive();
        while (isOp("&")) { next(); l = bin("&", l, additive()); }
        return l;
    }
    NodeP additive() {
        NodeP l = mult();
        while (isOp("+") || isOp("-")) { std::string op = next().s; l = bin(op, l, mult()); }
        return l;
    }
    NodeP mult() {
        NodeP l = power();
        while (isOp("*") || isOp("/")) { std::string op = next().s; l = bin(op, l, power()); }
        return l;
    }
    NodeP power() {
        NodeP l = unary();
        while (isOp("^")) { next(); l = bin("^", l, unary()); }
        return l;
    }
    NodeP unary() {
        if (isOp("-")) { next(); auto n = mk(Node::Neg); n->a = {unary()}; return n; }
        if (isOp("+")) { next(); return unary(); }
        NodeP n = primary();
        while (isOp("%")) { next(); auto q = mk(Node::Pct); q->a = {n}; n = q; }
        return n;
    }
    NodeP refNode(const Tok &k) {
        auto n = mk(Node::Ref);
        n->sheet = k.hasSheet ? wb->sheetIndex(k.sheet) : sheet;
        if (n->sheet < 0) { n->k = Node::Err; n->s = "#REF!"; return n; }
        switch (k.kind) {
        case 0: n->ref = {k.r1, k.c1, k.r1, k.c1}; break;
        case 1: n->ref = {std::min(k.r1, k.r2), std::min(k.c1, k.c2), std::max(k.r1, k.r2), std::max(k.c1, k.c2)}; break;
        case 2: n->ref = {0, std::min(k.c1, k.c2), MAXROWS - 1, std::max(k.c1, k.c2)}; break;
        case 3: n->ref = {std::min(k.r1, k.r2), 0, std::max(k.r1, k.r2), MAXCOLS - 1}; break;
        }
        return n;
    }
    NodeP primary() {
        Tok k = next();
        switch (k.t) {
        case Tok::Num: { auto n = mk(Node::Num); n->n = k.n; return n; }
        case Tok::Str: { auto n = mk(Node::Str); n->s = k.s; return n; }
        case Tok::Err: { auto n = mk(Node::Err); n->s = k.s; return n; }
        case Tok::Ref: return refNode(k);
        case Tok::LP: {
            NodeP n = expr();
            if (next().t != Tok::RP) ok = false;
            return n;
        }
        case Tok::LB: return array();
        case Tok::Ident: {
            std::string name = k.s;
            if (name.rfind("_XLFN.", 0) == 0) name = name.substr(6);
            if (name.rfind("_XLWS.", 0) == 0) name = name.substr(6);
            if (peek().t == Tok::LP) {
                next();
                auto n = mk(Node::Func);
                n->s = name;
                if (peek().t == Tok::RP) { next(); return n; }
                for (;;) {
                    const Tok &a = peek();
                    if (a.t == Tok::Comma || a.t == Tok::RP) {   // omitted argument
                        auto o = mk(Node::Str); o->n = -1; n->a.push_back(o);
                    } else n->a.push_back(expr());
                    Tok sep = next();
                    if (sep.t == Tok::RP) break;
                    if (sep.t != Tok::Comma) { ok = false; break; }
                }
                return n;
            }
            if (name == "TRUE" || name == "FALSE") { auto n = mk(Node::Bool); n->n = name == "TRUE"; return n; }
            auto n = mk(Node::Err); n->s = "#NAME?"; return n;
        }
        default:
            ok = false;
            return mk(Node::Num);
        }
    }
    NodeP array() {
        auto n = mk(Node::Arr);
        int cols = 0, c = 0;
        for (;;) {
            Tok k = next();
            NodeP v;
            bool neg = false;
            if (k.t == Tok::Op && k.s == "-") { neg = true; k = next(); }
            if (k.t == Tok::Num) { v = mk(Node::Num); v->n = neg ? -k.n : k.n; }
            else if (k.t == Tok::Str) { v = mk(Node::Str); v->s = k.s; }
            else if (k.t == Tok::Err) { v = mk(Node::Err); v->s = k.s; }
            else if (k.t == Tok::Ident && (k.s == "TRUE" || k.s == "FALSE")) { v = mk(Node::Bool); v->n = k.s == "TRUE"; }
            else { ok = false; return n; }
            n->a.push_back(v);
            c++;
            Tok sep = next();
            if (sep.t == Tok::Comma) continue;
            if (cols && c != cols) ok = false;
            cols = c; c = 0; n->rows++;
            if (sep.t == Tok::Semi) continue;
            if (sep.t != Tok::RB) ok = false;
            break;
        }
        n->cols = cols;
        return n;
    }
};

static NodeP parse(const std::string &f, Workbook &wb, int sheet, bool *okOut = nullptr) {
    Parser p;
    p.t = tokenize(f);
    p.wb = &wb;
    p.sheet = sheet;
    for (auto &k : p.t) if (k.t == Tok::Bad) p.ok = false;
    NodeP n = p.expr();
    if (p.peek().t != Tok::End) p.ok = false;
    if (okOut) *okOut = p.ok;
    return p.ok ? n : nullptr;
}

bool checkFormula(const std::string &f) {
    Workbook wb;
    wb.sheets.resize(1);
    bool ok;
    Parser p;
    p.t = tokenize(f);
    p.wb = &wb; p.sheet = 0;
    for (auto &k : p.t) if (k.t == Tok::Bad) return false;
    p.expr();
    ok = p.ok && p.peek().t == Tok::End;
    return ok;
}

// ======================= formula text rewriting =======================
static bool needsQuote(const std::string &s) {
    if (s.empty() || isDigit(s[0])) return true;
    for (unsigned char ch : s) if (!(isAlpha(ch) || isDigit(ch) || ch == '_' || ch == '.' || ch >= 0x80)) return true;
    size_t i = 0; Tok t;
    if (lexRef(s, i, t) && i == s.size()) return true;   // looks like a cell reference
    return false;
}
std::string quoteSheet(const std::string &s) {
    if (!needsQuote(s)) return s;
    std::string q = "'";
    for (char ch : s) { if (ch == '\'') q += '\''; q += ch; }
    return q + "'";
}

static std::string refText(const Tok &t) {
    auto cell = [](int r, int c, bool ar, bool ac) {
        return (ac ? "$" : "") + colName(c) + (ar ? "$" : "") + std::to_string(r + 1);
    };
    switch (t.kind) {
    case 0: return cell(t.r1, t.c1, t.ar1, t.ac1);
    case 1: return cell(t.r1, t.c1, t.ar1, t.ac1) + ":" + cell(t.r2, t.c2, t.ar2, t.ac2);
    case 2: return (t.ac1 ? "$" : "") + colName(t.c1) + ":" + (t.ac2 ? "$" : "") + colName(t.c2);
    default: return (t.ar1 ? "$" : "") + std::to_string(t.r1 + 1) + ":" + (t.ar2 ? "$" : "") + std::to_string(t.r2 + 1);
    }
}

// Rewrites every reference token through fn(tok) -> false means "#REF!".
static std::string rewrite(const std::string &f, const std::function<bool(Tok &)> &fn) {
    auto toks = tokenize(f);
    std::string out;
    for (auto &t : toks) {
        if (t.t == Tok::End) break;
        if (t.t != Tok::Ref) { out.append(f, t.b, t.e - t.b); continue; }
        Tok m = t;
        std::string prefix = f.substr(t.b, t.refStart - t.b);
        if (!fn(m)) { out += prefix + "#REF!"; continue; }
        if (m.sheet != t.sheet) prefix = quoteSheet(m.sheet) + "!";
        out += prefix + refText(m);
    }
    return out;
}

std::string shiftFormula(const std::string &f, int dr, int dc) {
    return rewrite(f, [&](Tok &t) {
        bool rowsOnly = t.kind == 3, colsOnly = t.kind == 2;
        if (!colsOnly) {
            if (!t.ar1) t.r1 += dr;
            if (!t.ar2) t.r2 += dr;
        }
        if (!rowsOnly) {
            if (!t.ac1) t.c1 += dc;
            if (!t.ac2) t.c2 += dc;
        }
        if (t.kind == 0) { t.r2 = t.r1; t.c2 = t.c1; }
        return t.r1 >= 0 && t.r2 >= 0 && t.c1 >= 0 && t.c2 >= 0 && t.r1 < MAXROWS && t.r2 < MAXROWS &&
               t.c1 < MAXCOLS && t.c2 < MAXCOLS;
    });
}

std::string adjustFormula(const std::string &f, const std::string &curSheet, const std::string &name,
                          bool rows, int at, int n) {
    return rewrite(f, [&](Tok &t) {
        if (!ieq(t.hasSheet ? t.sheet : curSheet, name)) return true;
        if (rows ? t.kind == 2 : t.kind == 3) return true;   // whole columns unaffected by row edits
        int &a = rows ? t.r1 : t.c1, &b = rows ? t.r2 : t.c2;
        int lo = std::min(a, b), hi = std::max(a, b);
        if (n > 0) {
            if (lo >= at) lo += n;
            if (hi >= at) hi += n;
            int lim = rows ? MAXROWS : MAXCOLS;
            if (hi >= lim) { if (lo >= lim) return false; hi = lim - 1; }
        } else {
            int cnt = -n, end = at + cnt - 1;
            if (lo >= at && hi <= end) return false;          // fully deleted
            if (lo > end) lo -= cnt;
            else if (lo >= at) lo = at;
            if (hi > end) hi -= cnt;
            else if (hi >= at) hi = at - 1;
        }
        a = lo; b = hi;
        return true;
    });
}

std::string renameInFormula(const std::string &f, const std::string &oldName, const std::string &newName) {
    return rewrite(f, [&](Tok &t) {
        if (t.hasSheet && ieq(t.sheet, oldName)) t.sheet = newName;
        return true;
    });
}

// Functions added after Excel 2007 must carry the _xlfn. prefix inside the file.
static const std::unordered_set<std::string> &futureFns() {
    static const std::unordered_set<std::string> s = {
        "XLOOKUP", "XMATCH", "IFS", "SWITCH", "CONCAT", "TEXTJOIN", "MAXIFS", "MINIFS", "STDEV.S", "STDEV.P",
        "VAR.S", "VAR.P", "MODE.SNGL", "RANK.EQ", "PERCENTILE.INC", "QUARTILE.INC", "DAYS", "IFNA", "XOR",
        "CEILING.MATH", "FLOOR.MATH", "UNICHAR", "UNICODE", "NUMBERVALUE", "ISOWEEKNUM"};
    return s;
}
std::string formulaForFile(const std::string &f) {
    auto toks = tokenize(f);
    std::string out;
    for (size_t i = 0; i + 1 < toks.size(); i++) {
        auto &t = toks[i];
        if (t.t == Tok::Ident && toks[i + 1].t == Tok::LP && futureFns().count(t.s)) out += "_xlfn.";
        out.append(f, t.b, t.e - t.b);
    }
    return out;
}
std::string formulaFromFile(const std::string &f) {
    std::string out = f;
    for (const char *p : {"_xlfn.", "_xlws."}) {
        size_t i;
        while ((i = out.find(p)) != std::string::npos) out.erase(i, 6);
    }
    return out;
}

bool parseCellName(const std::string &s, int &r, int &c) {
    size_t i = 0;
    bool ar, ac;
    return lexCell(s, i, r, c, ar, ac) && i == s.size();
}
bool parseRangeName(const std::string &s, Rect &out) {
    size_t i = 0;
    Tok t;
    std::string u = s;
    if (!lexRef(u, i, t) || i != u.size()) return false;
    Parser p;   // reuse the normaliser
    Workbook wb; wb.sheets.resize(1);
    p.wb = &wb; p.sheet = 0;
    out = p.refNode(t)->ref;
    return true;
}

// ======================= evaluation =======================
struct Arr {
    int rows = 0, cols = 0;
    std::vector<Value> v;
    Value &at(int r, int c) { return v[(size_t)r * cols + c]; }
};
using ArrP = std::shared_ptr<Arr>;

struct Res {
    Value v;
    bool isRef = false;
    int sheet = -1;
    Rect ref;
    ArrP arr;
    Res() = default;
    Res(Value x) : v(std::move(x)) {}
    static Res mkref(int s, Rect r) { Res x; x.isRef = true; x.sheet = s; x.ref = r; return x; }
};

struct Ctx {
    Workbook &wb;
    int sheet, row, col;
};

static Res ev(Node *n, Ctx &c);

static Value valueAt(Workbook &wb, int s, int r, int c) {
    const Cell *cl = wb.sheets[s].get(r, c);
    if (!cl) return {};
    if (cl->f.empty()) return cl->v;
    return evalCell(wb, s, r, c);
}

static Value scalar(const Res &x, Ctx &c) {
    if (x.arr) return x.arr->v.empty() ? Value() : x.arr->v[0];
    if (!x.isRef) return x.v;
    const Rect &r = x.ref;
    if (r.r1 == r.r2 && r.c1 == r.c2) return valueAt(c.wb, x.sheet, r.r1, r.c1);
    // implicit intersection with the formula's own row / column
    if (x.sheet == c.sheet && r.c1 == r.c2 && c.row >= r.r1 && c.row <= r.r2) return valueAt(c.wb, x.sheet, c.row, r.c1);
    if (x.sheet == c.sheet && r.r1 == r.r2 && c.col >= r.c1 && c.col <= r.c2) return valueAt(c.wb, x.sheet, r.r1, c.col);
    return Value::err("#VALUE!");
}

// A rectangular view over a reference, array or scalar, clamped to the sheet's used range.
struct Grid {
    Ctx *c = nullptr;
    int sheet = -1;
    Rect ref;
    ArrP arr;
    Value one;
    int rows = 1, cols = 1;
    int fullRows = 1, fullCols = 1;   // unclamped size

    Grid(const Res &x, Ctx &ctx) : c(&ctx) {
        if (x.arr) { arr = x.arr; rows = fullRows = arr->rows; cols = fullCols = arr->cols; }
        else if (x.isRef) {
            sheet = x.sheet; ref = x.ref;
            const Sheet &sh = ctx.wb.sheets[sheet];
            fullRows = ref.r2 - ref.r1 + 1; fullCols = ref.c2 - ref.c1 + 1;
            rows = std::max(0, std::min(ref.r2, sh.maxR) - ref.r1 + 1);
            cols = std::max(0, std::min(ref.c2, sh.maxC) - ref.c1 + 1);
        } else one = x.v;
    }
    Value at(int r, int cc) const {
        if (arr) return arr->at(r, cc);
        if (sheet >= 0) return (r < rows && cc < cols) ? valueAt(c->wb, sheet, ref.r1 + r, ref.c1 + cc) : Value();
        return one;
    }
    bool isRef() const { return sheet >= 0; }
    // Size used for element-wise maths: whole-column style refs are clamped to the used range.
    // ponytail: refs over 1M cells are clamped; exact for anything smaller
    bool huge() const { return isRef() && double(fullRows) * fullCols > 1e6; }
    int effRows() const { return huge() ? std::max(rows, 1) : fullRows; }
    int effCols() const { return huge() ? std::max(cols, 1) : fullCols; }
};

static double toNumber(const Value &v, Value &err) {
    switch (v.t) {
    case VT::Num: return v.n;
    case VT::Bool: return v.n;
    case VT::Empty: return 0;
    case VT::Err: err = v; return 0;
    case VT::Str: {
        Value p; std::string hint;
        if (parseInput(v.s, p, hint) && p.t == VT::Num) return p.n;
        err = Value::err("#VALUE!");
        return 0;
    }
    }
    return 0;
}
static std::string toText(const Value &v) {
    switch (v.t) {
    case VT::Num: return numberToText(v.n);
    case VT::Bool: return v.n ? "TRUE" : "FALSE";
    case VT::Str: case VT::Err: return v.s;
    default: return "";
    }
}
static bool toBool(const Value &v, Value &err) {
    switch (v.t) {
    case VT::Num: case VT::Bool: return v.n != 0;
    case VT::Empty: return false;
    case VT::Err: err = v; return false;
    case VT::Str:
        if (ieq(v.s, "TRUE")) return true;
        if (ieq(v.s, "FALSE")) return false;
        err = Value::err("#VALUE!");
        return false;
    }
    return false;
}

// Excel ordering: numbers < text < booleans; text compares case-insensitively.
static int compare(const Value &a0, const Value &b0) {
    Value a = a0, b = b0;
    if (a.t == VT::Empty) a = b.t == VT::Str ? Value::str("") : b.t == VT::Bool ? Value::boolean(false) : Value::num(0);
    if (b.t == VT::Empty) b = a.t == VT::Str ? Value::str("") : a.t == VT::Bool ? Value::boolean(false) : Value::num(0);
    auto rank = [](VT t) { return t == VT::Num ? 0 : t == VT::Str ? 1 : 2; };
    if (rank(a.t) != rank(b.t)) return rank(a.t) < rank(b.t) ? -1 : 1;
    if (a.t == VT::Str) {
        std::string x = lower(a.s), y = lower(b.s);
        return x < y ? -1 : x > y;
    }
    return a.n < b.n ? -1 : a.n > b.n;
}

static Value arith(const std::string &op, const Value &a, const Value &b) {
    if (a.t == VT::Err) return a;
    if (b.t == VT::Err) return b;
    if (op == "&") return Value::str(toText(a) + toText(b));
    if (op.size() && (op[0] == '=' || op[0] == '<' || op[0] == '>')) {
        int c = compare(a, b);
        bool r = op == "=" ? c == 0 : op == "<>" ? c != 0 : op == "<" ? c < 0 : op == ">" ? c > 0 : op == "<=" ? c <= 0 : c >= 0;
        return Value::boolean(r);
    }
    Value err;
    double x = toNumber(a, err), y = toNumber(b, err);
    if (err.t == VT::Err) return err;
    double r = 0;
    switch (op[0]) {
    case '+': r = x + y; break;
    case '-': r = x - y; break;
    case '*': r = x * y; break;
    case '/': if (y == 0) return Value::err("#DIV/0!"); r = x / y; break;
    case '^':
        if (x == 0 && y == 0) return Value::err("#NUM!");
        r = pow(x, y);
        break;
    }
    if (!std::isfinite(r)) return Value::err("#NUM!");
    return Value::num(r);
}

static bool isMulti(const Res &x) {
    return x.arr || (x.isRef && (x.ref.r1 != x.ref.r2 || x.ref.c1 != x.ref.c2));
}

// Element-wise op over arrays / ranges (broadcasting single rows, columns and scalars).
static Res elementwise(Ctx &c, const Res &a, const Res &b, const std::function<Value(const Value &, const Value &)> &f) {
    if (!isMulti(a) && !isMulti(b)) return f(scalar(a, c), scalar(b, c));
    Grid ga(a, c), gb(b, c);
    if (!isMulti(a)) ga = Grid(Res(scalar(a, c)), c);
    if (!isMulti(b)) gb = Grid(Res(scalar(b, c)), c);
    int ra = ga.effRows(), ca = ga.effCols(), rb = gb.effRows(), cb = gb.effCols();
    auto out = std::make_shared<Arr>();
    out->rows = std::max(ra, rb);
    out->cols = std::max(ca, cb);
    out->v.resize((size_t)out->rows * out->cols);
    for (int r = 0; r < out->rows; r++)
        for (int k = 0; k < out->cols; k++) {
            int ia = ra == 1 ? 0 : r, ja = ca == 1 ? 0 : k, ib = rb == 1 ? 0 : r, jb = cb == 1 ? 0 : k;
            Value va = (ia < ra && ja < ca) ? ga.at(ia, ja) : Value::err("#N/A");
            Value vb = (ib < rb && jb < cb) ? gb.at(ib, jb) : Value::err("#N/A");
            out->at(r, k) = f(va, vb);
        }
    Res x;
    x.arr = out;
    return x;
}

static Res unaryMap(Ctx &c, const Res &a, const std::function<Value(const Value &)> &f) {
    if (!isMulti(a)) return f(scalar(a, c));
    Grid g(a, c);
    auto out = std::make_shared<Arr>();
    out->rows = g.effRows(); out->cols = g.effCols();
    out->v.resize((size_t)out->rows * out->cols);
    for (int r = 0; r < out->rows; r++)
        for (int k = 0; k < out->cols; k++) out->at(r, k) = f(g.at(r, k));
    Res x;
    x.arr = out;
    return x;
}

// Visit every value of an argument in reading order. For references only non-empty cells are visited.
static void each(const Res &x, Ctx &c, const std::function<void(const Value &, bool fromRange)> &fn) {
    if (x.arr) { for (auto &v : x.arr->v) fn(v, true); return; }
    if (!x.isRef) { fn(x.v, false); return; }
    Sheet &sh = c.wb.sheets[x.sheet];
    Rect r = x.ref;
    r.r2 = std::min(r.r2, sh.maxR);
    r.c2 = std::min(r.c2, sh.maxC);
    if (r.r2 < r.r1 || r.c2 < r.c1) return;
    double area = double(r.r2 - r.r1 + 1) * (r.c2 - r.c1 + 1);
    if (area <= 4.0 * sh.cells.size() + 64) {
        for (int i = r.r1; i <= r.r2; i++)
            for (int k = r.c1; k <= r.c2; k++)
                if (sh.get(i, k)) fn(valueAt(c.wb, x.sheet, i, k), true);
    } else {
        std::vector<uint64_t> keys;
        for (auto &kv : sh.cells)
            if (r.has(krow(kv.first), kcol(kv.first))) keys.push_back(kv.first);
        std::sort(keys.begin(), keys.end());
        for (auto k : keys) fn(valueAt(c.wb, x.sheet, krow(k), kcol(k)), true);
    }
}

using Args = std::vector<NodeP>;
using Fn = std::function<Res(Args &, Ctx &)>;

static bool omitted(Args &a, size_t i) { return i >= a.size() || (a[i]->k == Node::Str && a[i]->n == -1); }
static Value val(Args &a, size_t i, Ctx &c) { return i < a.size() ? scalar(ev(a[i].get(), c), c) : Value(); }

#define TRY(v) do { if ((v).t == VT::Err) return (v); } while (0)

static Value numArg(Args &a, size_t i, Ctx &c, double &out, double def = 0) {
    if (omitted(a, i)) { out = def; return {}; }
    Value err, v = val(a, i, c);
    out = toNumber(v, err);
    return err;
}

// Numbers for SUM-like functions: ranges contribute numbers only, direct args are converted.
static Value nums(Args &a, Ctx &c, std::vector<double> &out, bool countBoolText = true) {
    Value err;
    for (auto &n : a) {
        if (n->k == Node::Str && n->n == -1) continue;
        Res x = ev(n.get(), c);
        each(x, c, [&](const Value &v, bool fromRange) {
            if (err.t == VT::Err) return;
            if (v.t == VT::Err) { err = v; return; }
            if (v.t == VT::Num) { out.push_back(v.n); return; }
            if (fromRange || !countBoolText) return;
            Value e;
            double d = toNumber(v, e);
            if (e.t == VT::Err) err = e;
            else out.push_back(d);
        });
        if (err.t == VT::Err) return err;
    }
    return {};
}

// ---------- criteria (COUNTIF etc.) ----------
static bool wildMatch(const char *p, const char *s) {   // * ? ~, case-insensitive (inputs already lowered)
    for (;; p++, s++) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return true;
            for (; *s; s++) if (wildMatch(p, s)) return true;
            return false;
        }
        if (*p == '~' && (p[1] == '*' || p[1] == '?' || p[1] == '~')) p++;
        else if (*p == '?' && *s) continue;
        if (*p != *s) return false;
        if (!*p) return true;
    }
}
static bool hasWild(const std::string &s) { return s.find_first_of("*?") != std::string::npos; }

struct Crit {
    std::string op = "=";
    Value v;
    std::string pat;
};
static Crit makeCrit(const Value &v) {
    Crit c;
    if (v.t != VT::Str) { c.v = v.t == VT::Empty ? Value::num(0) : v; return c; }
    std::string s = v.s;
    for (const char *op : {"<=", ">=", "<>", "=", "<", ">"}) {
        if (s.rfind(op, 0) == 0) { c.op = op; s = s.substr(strlen(op)); break; }
    }
    Value p; std::string hint;
    if (!s.empty() && parseInput(s, p, hint)) c.v = p;
    else c.v = s.empty() ? Value() : Value::str(s);
    if (c.v.t == VT::Str) c.pat = lower(s);
    return c;
}
static bool critMatch(const Crit &c, const Value &x) {
    if (c.v.t == VT::Empty) {   // "" or "=" matches blanks, "<>" matches non-blanks
        bool blank = x.t == VT::Empty || (x.t == VT::Str && x.s.empty());
        return c.op == "<>" ? !blank : blank;
    }
    if (c.v.t == VT::Str) {
        if (c.op == "=" || c.op == "<>") {
            bool m = x.t == VT::Str ? wildMatch(c.pat.c_str(), lower(x.s).c_str()) : false;
            return c.op == "=" ? m : !m;
        }
        if (x.t != VT::Str) return false;
    } else if (x.t != c.v.t) {
        return c.op == "<>";
    }
    int r = compare(x, c.v);
    return c.op == "=" ? r == 0 : c.op == "<>" ? r != 0 : c.op == "<" ? r < 0 : c.op == ">" ? r > 0 : c.op == "<=" ? r <= 0 : r >= 0;
}

// Runs fn(row, col) for every position where all (range, criteria) pairs starting at arg `first` match.
static Value matchIfs(Args &a, size_t first, Ctx &c, int &rows, int &cols, std::vector<std::pair<int, int>> &hits) {
    std::vector<Grid> grids;
    std::vector<Crit> crits;
    for (size_t i = first; i + 1 < a.size(); i += 2) {
        grids.emplace_back(ev(a[i].get(), c), c);
        Value cv = val(a, i + 1, c);
        TRY(cv);
        crits.push_back(makeCrit(cv));
    }
    if (grids.empty()) return Value::err("#VALUE!");
    rows = grids[0].fullRows; cols = grids[0].fullCols;
    int scanR = 0, scanC = 0;
    for (auto &g : grids) {
        if (g.fullRows != rows || g.fullCols != cols) return Value::err("#VALUE!");
        scanR = std::max(scanR, g.isRef() ? g.rows : g.fullRows);
        scanC = std::max(scanC, g.isRef() ? g.cols : g.fullCols);
    }
    // blank criteria can match beyond the used range; ponytail: we only scan the used range
    for (int r = 0; r < scanR; r++)
        for (int k = 0; k < scanC; k++) {
            bool ok = true;
            for (size_t i = 0; i < grids.size() && ok; i++) ok = critMatch(crits[i], grids[i].at(r, k));
            if (ok) hits.push_back({r, k});
        }
    return {};
}

// ---------- utf-8 helpers ----------
static std::u32string u32(const std::string &s) {
    std::u32string o;
    for (size_t i = 0; i < s.size();) {
        unsigned char ch = s[i];
        char32_t cp;
        int n;
        if (ch < 0x80) { cp = ch; n = 1; }
        else if ((ch >> 5) == 6) { cp = ch & 31; n = 2; }
        else if ((ch >> 4) == 14) { cp = ch & 15; n = 3; }
        else { cp = ch & 7; n = 4; }
        for (int k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | (s[i + k] & 63);
        o += cp;
        i += n;
    }
    return o;
}
static std::string u8(const std::u32string &s) {
    std::string o;
    for (char32_t cp : s) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 63)); o += char(0x80 | (cp & 63)); }
        else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 63)); o += char(0x80 | ((cp >> 6) & 63)); o += char(0x80 | (cp & 63)); }
    }
    return o;
}

// Rounds half away from zero at d decimals, treating values within float noise of .5 as .5 (ROUND(2.675,2)=2.68).
static double roundDec(double x, int d, int mode = 0) {   // mode 0 round, 1 up (away from 0), -1 down
    double p = pow(10.0, d), y = fabs(x) * p;
    if (!std::isfinite(y)) return x;
    double fl = floor(y), fr = y - fl, r;
    double eps = 1e-14 * std::max(1.0, y);   // ~50 ulps
    if (mode == 0) r = fr >= 0.5 - eps ? fl + 1 : fl;
    else if (mode > 0) r = fr > eps ? fl + 1 : fl;
    else r = fr > 1 - eps ? fl + 1 : fl;
    r /= p;
    return x < 0 ? -r : r;
}

static double stat(std::vector<double> &v, int kind) {   // 0 var.s 1 var.p
    double m = 0;
    for (double d : v) m += d;
    m /= v.size();
    double s = 0;
    for (double d : v) s += (d - m) * (d - m);
    return s / (v.size() - (kind == 0 ? 1 : 0));
}

static double percentile(std::vector<double> v, double k) {
    std::sort(v.begin(), v.end());
    double pos = k * (v.size() - 1);
    size_t i = (size_t)pos;
    if (i + 1 >= v.size()) return v.back();
    return v[i] + (pos - i) * (v[i + 1] - v[i]);
}

static int weekday(double serial) { return ((long long)floor(serial) + 6) % 7; }   // 0 = Sunday

static std::mt19937_64 &rng() { static std::mt19937_64 g{std::random_device{}()}; return g; }

// Lookup helper shared by VLOOKUP / HLOOKUP / MATCH / XLOOKUP.  mode: 0 exact (wildcards on text),
// 1 largest <= x (sorted ascending), -1 smallest >= x (sorted descending). Returns index or -1.
static int lookupIndex(const Grid &g, bool byRow, const Value &x, int mode, bool reverse = false, bool wild = true) {
    int n = byRow ? std::max(g.isRef() ? g.rows : g.fullRows, 0) : std::max(g.isRef() ? g.cols : g.fullCols, 0);
    auto at = [&](int i) { return byRow ? g.at(i, 0) : g.at(0, i); };
    std::string pat = x.t == VT::Str ? lower(x.s) : "";
    if (mode == 0) {
        for (int k = 0; k < n; k++) {
            int i = reverse ? n - 1 - k : k;
            Value v = at(i);
            if (x.t == VT::Str && v.t == VT::Str) {
                if (wild && hasWild(x.s) ? wildMatch(pat.c_str(), lower(v.s).c_str()) : lower(v.s) == pat) return i;
            } else if (v.t == x.t && compare(v, x) == 0) return i;
        }
        return -1;
    }
    int best = -1;
    for (int i = 0; i < n; i++) {
        Value v = at(i);
        if (v.t == VT::Empty) continue;
        bool sameKind = (v.t == VT::Str) == (x.t == VT::Str);
        if (!sameKind) continue;
        int c = compare(v, x);
        if (mode == 1) { if (c <= 0) best = i; else break; }
        else { if (c >= 0) best = i; else break; }
    }
    return best;
}

static Res sliceRes(const Grid &g, bool rowSlice, int i) {
    if (g.isRef()) {
        Rect r = g.ref;
        if (rowSlice) r.r1 = r.r2 = r.r1 + i;
        else r.c1 = r.c2 = r.c1 + i;
        return Res::mkref(g.sheet, r);
    }
    if (g.arr) {
        auto o = std::make_shared<Arr>();
        if (rowSlice) { o->rows = 1; o->cols = g.arr->cols; for (int k = 0; k < o->cols; k++) o->v.push_back(g.arr->at(i, k)); }
        else { o->rows = g.arr->rows; o->cols = 1; for (int k = 0; k < o->rows; k++) o->v.push_back(g.arr->at(k, i)); }
        Res x; x.arr = o;
        if (o->v.size() == 1) return o->v[0];
        return x;
    }
    return g.one;
}

static std::unordered_map<std::string, Fn> &fns() {
    static std::unordered_map<std::string, Fn> m;
    if (!m.empty()) return m;

    auto num1 = [](std::function<Value(double)> f) {
        return [f](Args &a, Ctx &c) -> Res {
            if (a.size() != 1) return Value::err("#VALUE!");
            return unaryMap(c, ev(a[0].get(), c), [&](const Value &v) {
                Value err; double x = toNumber(v, err);
                return err.t == VT::Err ? err : f(x);
            });
        };
    };
    auto numv = [](double d) { return std::isfinite(d) ? Value::num(d) : Value::err("#NUM!"); };

    // ---------------- math ----------------
    m["SUM"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        double s = 0; for (double d : v) s += d;
        return Value::num(s);
    };
    m["PRODUCT"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        double s = v.empty() ? 0 : 1; for (double d : v) s *= d;
        return Value::num(s);
    };
    m["SUMSQ"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        double s = 0; for (double d : v) s += d * d;
        return Value::num(s);
    };
    m["AVERAGE"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        if (v.empty()) return Value::err("#DIV/0!");
        double s = 0; for (double d : v) s += d;
        return Value::num(s / v.size());
    };
    m["MIN"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        return Value::num(v.empty() ? 0 : *std::min_element(v.begin(), v.end()));
    };
    m["MAX"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        return Value::num(v.empty() ? 0 : *std::max_element(v.begin(), v.end()));
    };
    m["MEDIAN"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        if (v.empty()) return Value::err("#NUM!");
        return Value::num(percentile(v, 0.5));
    };
    m["MODE"] = m["MODE.SNGL"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        int best = 0; double mv = 0;
        for (size_t i = 0; i < v.size(); i++) {
            int n = (int)std::count(v.begin(), v.end(), v[i]);
            if (n > best) { best = n; mv = v[i]; }
        }
        if (best < 2) return Value::err("#N/A");
        return Value::num(mv);
    };
    auto var = [](int kind, bool sq) {
        return [kind, sq](Args &a, Ctx &c) -> Res {
            std::vector<double> v; Value e = nums(a, c, v); TRY(e);
            if (v.size() < (kind == 0 ? 2u : 1u)) return Value::err("#DIV/0!");
            double r = stat(v, kind);
            return Value::num(sq ? sqrt(r) : r);
        };
    };
    m["STDEV"] = m["STDEV.S"] = var(0, true);
    m["STDEVP"] = m["STDEV.P"] = var(1, true);
    m["VAR"] = m["VAR.S"] = var(0, false);
    m["VARP"] = m["VAR.P"] = var(1, false);
    auto kth = [](bool large) {
        return [large](Args &a, Ctx &c) -> Res {
            if (a.size() != 2) return Value::err("#VALUE!");
            Args first{a[0]};
            std::vector<double> v; Value e = nums(first, c, v); TRY(e);
            double k; e = numArg(a, 1, c, k); TRY(e);
            if (k < 1 || k > v.size()) return Value::err("#NUM!");
            std::sort(v.begin(), v.end());
            return Value::num(large ? v[v.size() - (size_t)k] : v[(size_t)k - 1]);
        };
    };
    m["LARGE"] = kth(true);
    m["SMALL"] = kth(false);
    m["RANK"] = m["RANK.EQ"] = [](Args &a, Ctx &c) -> Res {
        double x, order; Value e = numArg(a, 0, c, x); TRY(e);
        e = numArg(a, 2, c, order, 0); TRY(e);
        Args rng{a.size() > 1 ? a[1] : a[0]};
        std::vector<double> v; e = nums(rng, c, v); TRY(e);
        if (std::find(v.begin(), v.end(), x) == v.end()) return Value::err("#N/A");
        int r = 1;
        for (double d : v) if (order == 0 ? d > x : d < x) r++;
        return Value::num(r);
    };
    m["PERCENTILE"] = m["PERCENTILE.INC"] = [](Args &a, Ctx &c) -> Res {
        Args first{a[0]};
        std::vector<double> v; Value e = nums(first, c, v); TRY(e);
        double k; e = numArg(a, 1, c, k); TRY(e);
        if (v.empty() || k < 0 || k > 1) return Value::err("#NUM!");
        return Value::num(percentile(v, k));
    };
    m["QUARTILE"] = m["QUARTILE.INC"] = [](Args &a, Ctx &c) -> Res {
        Args first{a[0]};
        std::vector<double> v; Value e = nums(first, c, v); TRY(e);
        double q; e = numArg(a, 1, c, q); TRY(e);
        q = floor(q);
        if (v.empty() || q < 0 || q > 4) return Value::err("#NUM!");
        return Value::num(percentile(v, q / 4));
    };
    m["COUNT"] = [](Args &a, Ctx &c) -> Res {
        double n = 0;
        for (auto &x : a) {
            if (x->k == Node::Str && x->n == -1) continue;
            each(ev(x.get(), c), c, [&](const Value &v, bool fromRange) {
                if (v.t == VT::Num) n++;
                else if (!fromRange && (v.t == VT::Bool || v.t == VT::Str)) {
                    Value e; toNumber(v, e); if (e.t != VT::Err) n++;
                }
            });
        }
        return Value::num(n);
    };
    m["COUNTA"] = [](Args &a, Ctx &c) -> Res {
        double n = 0;
        for (auto &x : a) {
            if (x->k == Node::Str && x->n == -1) continue;
            each(ev(x.get(), c), c, [&](const Value &v, bool) { if (v.t != VT::Empty) n++; });
        }
        return Value::num(n);
    };
    m["COUNTBLANK"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() != 1) return Value::err("#VALUE!");
        Res x = ev(a[0].get(), c);
        Grid g(x, c);
        double total = double(g.fullRows) * g.fullCols, filled = 0;
        each(x, c, [&](const Value &v, bool) { if (!(v.t == VT::Empty || (v.t == VT::Str && v.s.empty()))) filled++; });
        return Value::num(total - filled);
    };
    m["COUNTIF"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() != 2) return Value::err("#VALUE!");
        int rows, cols; std::vector<std::pair<int, int>> hits;
        Value e = matchIfs(a, 0, c, rows, cols, hits); TRY(e);
        Crit cr = makeCrit(val(a, 1, c));
        double n = (double)hits.size();
        if (critMatch(cr, Value())) {   // blank criteria also count cells beyond the used range
            Grid g(ev(a[0].get(), c), c);
            if (g.isRef()) n += double(g.fullRows) * g.fullCols - double(std::max(g.rows, 0)) * std::max(g.cols, 0);
        }
        return Value::num(n);
    };
    m["COUNTIFS"] = [](Args &a, Ctx &c) -> Res {
        int rows, cols; std::vector<std::pair<int, int>> hits;
        Value e = matchIfs(a, 0, c, rows, cols, hits); TRY(e);
        return Value::num((double)hits.size());
    };
    // SUMIF(range, crit, [sum]) / AVERAGEIF; SUMIFS(sum, range, crit, ...) / AVERAGEIFS / MAXIFS / MINIFS
    auto aggIf = [](int kind, bool multi) {   // kind 0 sum 1 avg 2 max 3 min
        return [kind, multi](Args &a, Ctx &c) -> Res {
            int rows, cols; std::vector<std::pair<int, int>> hits;
            Value e;
            size_t sumArg;
            if (multi) { e = matchIfs(a, 1, c, rows, cols, hits); sumArg = 0; }
            else {
                if (a.size() < 2) return Value::err("#VALUE!");
                Args pair{a[0], a[1]};
                e = matchIfs(pair, 0, c, rows, cols, hits);
                sumArg = a.size() > 2 ? 2 : 0;
            }
            TRY(e);
            Res sr = ev(a[sumArg].get(), c);
            if (!multi && sr.isRef) {   // sum range takes the criteria range's shape from its top-left
                sr.ref.r2 = sr.ref.r1 + rows - 1;
                sr.ref.c2 = sr.ref.c1 + cols - 1;
            }
            Grid g(sr, c);
            std::vector<double> v;
            for (auto &h : hits) {
                Value x = g.at(h.first, h.second);
                if (x.t == VT::Err) return x;
                if (x.t == VT::Num) v.push_back(x.n);
            }
            if (kind == 0) { double s = 0; for (double d : v) s += d; return Value::num(s); }
            if (v.empty()) return kind == 1 ? Value::err("#DIV/0!") : Value::num(0);
            if (kind == 1) { double s = 0; for (double d : v) s += d; return Value::num(s / v.size()); }
            return Value::num(kind == 2 ? *std::max_element(v.begin(), v.end()) : *std::min_element(v.begin(), v.end()));
        };
    };
    m["SUMIF"] = aggIf(0, false);
    m["AVERAGEIF"] = aggIf(1, false);
    m["SUMIFS"] = aggIf(0, true);
    m["AVERAGEIFS"] = aggIf(1, true);
    m["MAXIFS"] = aggIf(2, true);
    m["MINIFS"] = aggIf(3, true);
    m["SUMPRODUCT"] = [](Args &a, Ctx &c) -> Res {
        std::vector<Grid> gs;
        for (auto &x : a) gs.emplace_back(ev(x.get(), c), c);
        if (gs.empty()) return Value::err("#VALUE!");
        int sr = gs[0].effRows(), sc = gs[0].effCols();
        for (auto &g : gs)
            if (g.effRows() != sr || g.effCols() != sc) return Value::err("#VALUE!");
        double s = 0;
        for (int r = 0; r < sr; r++)
            for (int k = 0; k < sc; k++) {
                double p = 1;
                for (auto &g : gs) {
                    Value v = g.at(r, k);
                    if (v.t == VT::Err) return v;
                    p *= (v.t == VT::Num || (v.t == VT::Bool && !g.isRef())) ? v.n : 0;
                }
                s += p;
            }
        return Value::num(s);
    };
    m["ABS"] = num1([](double x) { return Value::num(fabs(x)); });
    m["SQRT"] = num1([](double x) { return x < 0 ? Value::err("#NUM!") : Value::num(sqrt(x)); });
    m["EXP"] = num1([numv](double x) { return numv(exp(x)); });
    m["LN"] = num1([](double x) { return x <= 0 ? Value::err("#NUM!") : Value::num(log(x)); });
    m["LOG10"] = num1([](double x) { return x <= 0 ? Value::err("#NUM!") : Value::num(log10(x)); });
    m["INT"] = num1([](double x) { return Value::num(floor(x)); });
    m["SIGN"] = num1([](double x) { return Value::num(x > 0 ? 1 : x < 0 ? -1 : 0); });
    m["EVEN"] = num1([](double x) { double r = ceil(fabs(x) / 2) * 2; return Value::num(x < 0 ? -r : r); });
    m["ODD"] = num1([](double x) { double r = ceil((fabs(x) + 1) / 2) * 2 - 1; return Value::num(x < 0 ? -r : r); });
    m["FACT"] = num1([](double x) {
        if (x < 0) return Value::err("#NUM!");
        double r = 1; for (int i = 2; i <= (int)x; i++) r *= i;
        return std::isfinite(r) ? Value::num(r) : Value::err("#NUM!");
    });
    m["SIN"] = num1([](double x) { return Value::num(sin(x)); });
    m["COS"] = num1([](double x) { return Value::num(cos(x)); });
    m["TAN"] = num1([](double x) { return Value::num(tan(x)); });
    m["ASIN"] = num1([](double x) { return fabs(x) > 1 ? Value::err("#NUM!") : Value::num(asin(x)); });
    m["ACOS"] = num1([](double x) { return fabs(x) > 1 ? Value::err("#NUM!") : Value::num(acos(x)); });
    m["ATAN"] = num1([](double x) { return Value::num(atan(x)); });
    m["DEGREES"] = num1([](double x) { return Value::num(x * 180 / 3.14159265358979323846); });
    m["RADIANS"] = num1([](double x) { return Value::num(x * 3.14159265358979323846 / 180); });
    m["PI"] = [](Args &, Ctx &) -> Res { return Value::num(3.14159265358979323846); };
    m["RAND"] = [](Args &, Ctx &) -> Res { return Value::num(std::uniform_real_distribution<double>(0, 1)(rng())); };
    m["RANDBETWEEN"] = [](Args &a, Ctx &c) -> Res {
        double lo, hi; Value e = numArg(a, 0, c, lo); TRY(e); e = numArg(a, 1, c, hi); TRY(e);
        lo = ceil(lo); hi = floor(hi);
        if (lo > hi) return Value::err("#NUM!");
        return Value::num((double)std::uniform_int_distribution<long long>((long long)lo, (long long)hi)(rng()));
    };
    m["ATAN2"] = [](Args &a, Ctx &c) -> Res {
        double x, y; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, y); TRY(e);
        if (x == 0 && y == 0) return Value::err("#DIV/0!");
        return Value::num(atan2(y, x));
    };
    m["POWER"] = [](Args &a, Ctx &c) -> Res { return arith("^", val(a, 0, c), val(a, 1, c)); };
    m["MOD"] = [](Args &a, Ctx &c) -> Res {
        double x, y; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, y); TRY(e);
        if (y == 0) return Value::err("#DIV/0!");
        double r = x - y * floor(x / y);
        if (fabs(r - y) < 1e-12 * fabs(y)) r = 0;
        return Value::num(r);
    };
    m["QUOTIENT"] = [](Args &a, Ctx &c) -> Res {
        double x, y; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, y); TRY(e);
        if (y == 0) return Value::err("#DIV/0!");
        return Value::num(trunc(x / y));
    };
    m["LOG"] = [](Args &a, Ctx &c) -> Res {
        double x, b; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, b, 10); TRY(e);
        if (x <= 0 || b <= 0 || b == 1) return Value::err("#NUM!");
        return Value::num(log(x) / log(b));
    };
    auto rnd = [](int mode) {
        return [mode](Args &a, Ctx &c) -> Res {
            double x, d; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, d, 0); TRY(e);
            return Value::num(roundDec(x, (int)trunc(d), mode));
        };
    };
    m["ROUND"] = rnd(0);
    m["ROUNDUP"] = rnd(1);
    m["ROUNDDOWN"] = rnd(-1);
    m["TRUNC"] = rnd(-1);
    m["MROUND"] = [](Args &a, Ctx &c) -> Res {
        double x, k; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, k); TRY(e);
        if (k == 0) return Value::num(0);
        if ((x < 0) != (k < 0)) return Value::err("#NUM!");
        return Value::num(roundDec(x / k, 0) * k);
    };
    auto ceilFloor = [](bool up) {
        return [up](Args &a, Ctx &c) -> Res {
            double x, k; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, k, x < 0 ? -1 : 1); TRY(e);
            if (k == 0) return Value::num(0);
            double q = x / k, r = up ? ceil(q - 1e-12) : floor(q + 1e-12);
            return Value::num(r * k);
        };
    };
    m["CEILING"] = m["CEILING.MATH"] = ceilFloor(true);
    m["FLOOR"] = m["FLOOR.MATH"] = ceilFloor(false);
    m["GCD"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        long long g = 0;
        for (double d : v) { if (d < 0) return Value::err("#NUM!"); long long x = (long long)d; while (x) { long long t = g % x; g = x; x = t; } }
        return Value::num((double)g);
    };
    m["LCM"] = [](Args &a, Ctx &c) -> Res {
        std::vector<double> v; Value e = nums(a, c, v); TRY(e);
        long long l = 1;
        for (double d : v) {
            long long x = (long long)d, g = l, y = x;
            if (x < 0) return Value::err("#NUM!");
            if (x == 0) return Value::num(0);
            while (y) { long long t = g % y; g = y; y = t; }
            l = l / g * x;
        }
        return Value::num((double)l);
    };

    // ---------------- logic ----------------
    m["IF"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() < 2 || a.size() > 3) return Value::err("#VALUE!");
        Value e, cond = val(a, 0, c);
        bool b = toBool(cond, e);
        TRY(e);
        if (b) return ev(a[1].get(), c);
        if (a.size() == 3) return ev(a[2].get(), c);
        return Value::boolean(false);
    };
    m["IFS"] = [](Args &a, Ctx &c) -> Res {
        for (size_t i = 0; i + 1 < a.size(); i += 2) {
            Value e; bool b = toBool(val(a, i, c), e); TRY(e);
            if (b) return ev(a[i + 1].get(), c);
        }
        return Value::err("#N/A");
    };
    m["SWITCH"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() < 3) return Value::err("#VALUE!");
        Value x = val(a, 0, c); TRY(x);
        size_t i = 1;
        for (; i + 1 < a.size(); i += 2)
            if (compare(x, val(a, i, c)) == 0 && x.t == val(a, i, c).t) return ev(a[i + 1].get(), c);
        if (i < a.size()) return ev(a[i].get(), c);
        return Value::err("#N/A");
    };
    auto logic = [](int kind) {   // 0 and 1 or 2 xor
        return [kind](Args &a, Ctx &c) -> Res {
            int t = 0, n = 0;
            Value err;
            for (auto &x : a)
                each(ev(x.get(), c), c, [&](const Value &v, bool fromRange) {
                    if (err.t == VT::Err) return;
                    if (v.t == VT::Err) { err = v; return; }
                    if (v.t == VT::Num || v.t == VT::Bool) { n++; t += v.n != 0; }
                    else if (v.t == VT::Str && !fromRange) {
                        Value e; bool b = toBool(v, e);
                        if (e.t == VT::Err) err = e; else { n++; t += b; }
                    }
                });
            TRY(err);
            if (!n) return Value::err("#VALUE!");
            return Value::boolean(kind == 0 ? t == n : kind == 1 ? t > 0 : t % 2 == 1);
        };
    };
    m["AND"] = logic(0);
    m["OR"] = logic(1);
    m["XOR"] = logic(2);
    m["NOT"] = [](Args &a, Ctx &c) -> Res {
        Value e; bool b = toBool(val(a, 0, c), e); TRY(e);
        return Value::boolean(!b);
    };
    m["TRUE"] = [](Args &, Ctx &) -> Res { return Value::boolean(true); };
    m["FALSE"] = [](Args &, Ctx &) -> Res { return Value::boolean(false); };
    m["IFERROR"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() != 2) return Value::err("#VALUE!");
        Res x = ev(a[0].get(), c);
        if (scalar(x, c).t == VT::Err) return ev(a[1].get(), c);
        return x;
    };
    m["IFNA"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() != 2) return Value::err("#VALUE!");
        Res x = ev(a[0].get(), c);
        Value v = scalar(x, c);
        if (v.t == VT::Err && v.s == "#N/A") return ev(a[1].get(), c);
        return x;
    };
    m["CHOOSE"] = [](Args &a, Ctx &c) -> Res {
        double i; Value e = numArg(a, 0, c, i); TRY(e);
        if (i < 1 || i >= a.size()) return Value::err("#VALUE!");
        return ev(a[(size_t)i].get(), c);
    };
    m["NA"] = [](Args &, Ctx &) -> Res { return Value::err("#N/A"); };

    // ---------------- info ----------------
    auto is = [](std::function<bool(const Value &)> f) {
        return [f](Args &a, Ctx &c) -> Res { return Value::boolean(f(val(a, 0, c))); };
    };
    m["ISBLANK"] = is([](const Value &v) { return v.t == VT::Empty; });
    m["ISNUMBER"] = is([](const Value &v) { return v.t == VT::Num; });
    m["ISTEXT"] = is([](const Value &v) { return v.t == VT::Str; });
    m["ISNONTEXT"] = is([](const Value &v) { return v.t != VT::Str; });
    m["ISLOGICAL"] = is([](const Value &v) { return v.t == VT::Bool; });
    m["ISERROR"] = is([](const Value &v) { return v.t == VT::Err; });
    m["ISERR"] = is([](const Value &v) { return v.t == VT::Err && v.s != "#N/A"; });
    m["ISNA"] = is([](const Value &v) { return v.t == VT::Err && v.s == "#N/A"; });
    m["ISEVEN"] = num1([](double x) { return Value::boolean(((long long)trunc(x)) % 2 == 0); });
    m["ISODD"] = num1([](double x) { return Value::boolean(((long long)trunc(x)) % 2 != 0); });
    m["N"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c);
        return v.t == VT::Num || v.t == VT::Bool ? Value::num(v.n) : v.t == VT::Err ? v : Value::num(0);
    };
    m["T"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c);
        return v.t == VT::Str || v.t == VT::Err ? v : Value::str("");
    };

    // ---------------- text ----------------
    auto text1 = [](std::function<Value(const std::string &)> f) {
        return [f](Args &a, Ctx &c) -> Res {
            if (a.size() != 1) return Value::err("#VALUE!");
            Value v = val(a, 0, c); TRY(v);
            return f(toText(v));
        };
    };
    m["LEN"] = text1([](const std::string &s) { return Value::num((double)u32(s).size()); });
    m["LOWER"] = text1([](const std::string &s) { return Value::str(lower(s)); });
    m["UPPER"] = text1([](const std::string &s) { return Value::str(upper(s)); });
    m["PROPER"] = text1([](const std::string &s) {
        std::string o; bool start = true;
        for (size_t i = 0; i < s.size(); i++) {
            unsigned char ch = s[i];
            std::string piece(1, s[i]);
            if (ch == 0xC3 && i + 1 < s.size()) { piece += s[++i]; }
            bool letter = isAlpha(ch) || ch >= 0x80;
            o += letter ? (start ? upper(piece) : lower(piece)) : piece;
            start = !letter && !isDigit(ch);
        }
        return Value::str(o);
    });
    m["TRIM"] = text1([](const std::string &s) {
        std::string o;
        for (char ch : s) {
            if (ch == ' ' && (o.empty() || o.back() == ' ')) continue;
            o += ch;
        }
        while (!o.empty() && o.back() == ' ') o.pop_back();
        return Value::str(o);
    });
    m["CLEAN"] = text1([](const std::string &s) {
        std::string o; for (unsigned char ch : s) if (ch >= 32) o += char(ch);
        return Value::str(o);
    });
    m["CODE"] = text1([](const std::string &s) { return s.empty() ? Value::err("#VALUE!") : Value::num((unsigned char)s[0] < 128 ? (unsigned char)s[0] : (double)u32(s)[0]); });
    m["UNICODE"] = text1([](const std::string &s) { return s.empty() ? Value::err("#VALUE!") : Value::num((double)u32(s)[0]); });
    m["CHAR"] = m["UNICHAR"] = num1([](double x) {
        if (x < 1 || x > 0x10FFFF) return Value::err("#VALUE!");
        return Value::str(u8(std::u32string(1, (char32_t)x)));
    });
    m["VALUE"] = m["NUMBERVALUE"] = text1([](const std::string &s) {
        Value v; std::string hint;
        if (parseInput(s, v, hint) && v.t == VT::Num) return v;
        return Value::err("#VALUE!");
    });
    m["CONCATENATE"] = m["CONCAT"] = [](Args &a, Ctx &c) -> Res {
        std::string o; Value err;
        for (auto &x : a) each(ev(x.get(), c), c, [&](const Value &v, bool) { if (v.t == VT::Err && err.t != VT::Err) err = v; o += toText(v); });
        TRY(err);
        return Value::str(o);
    };
    m["TEXTJOIN"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() < 3) return Value::err("#VALUE!");
        Value d = val(a, 0, c); TRY(d);
        Value e; bool skip = toBool(val(a, 1, c), e); TRY(e);
        std::string o, delim = toText(d); bool first = true; Value err;
        for (size_t i = 2; i < a.size(); i++)
            each(ev(a[i].get(), c), c, [&](const Value &v, bool) {
                if (v.t == VT::Err && err.t != VT::Err) err = v;
                std::string s = toText(v);
                if (skip && s.empty()) return;
                if (!first) o += delim;
                o += s; first = false;
            });
        TRY(err);
        return Value::str(o);
    };
    auto leftRight = [](bool left) {
        return [left](Args &a, Ctx &c) -> Res {
            Value v = val(a, 0, c); TRY(v);
            double n; Value e = numArg(a, 1, c, n, 1); TRY(e);
            if (n < 0) return Value::err("#VALUE!");
            std::u32string s = u32(toText(v));
            size_t k = std::min((size_t)n, s.size());
            return Value::str(u8(left ? s.substr(0, k) : s.substr(s.size() - k)));
        };
    };
    m["LEFT"] = leftRight(true);
    m["RIGHT"] = leftRight(false);
    m["MID"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c); TRY(v);
        double st, n; Value e = numArg(a, 1, c, st); TRY(e); e = numArg(a, 2, c, n); TRY(e);
        if (st < 1 || n < 0) return Value::err("#VALUE!");
        std::u32string s = u32(toText(v));
        if ((size_t)st > s.size()) return Value::str("");
        return Value::str(u8(s.substr((size_t)st - 1, (size_t)n)));
    };
    m["REPT"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c); TRY(v);
        double n; Value e = numArg(a, 1, c, n); TRY(e);
        if (n < 0 || n * toText(v).size() > 32767) return Value::err("#VALUE!");
        std::string o; for (int i = 0; i < (int)n; i++) o += toText(v);
        return Value::str(o);
    };
    m["EXACT"] = [](Args &a, Ctx &c) -> Res {
        Value x = val(a, 0, c), y = val(a, 1, c); TRY(x); TRY(y);
        return Value::boolean(toText(x) == toText(y));
    };
    auto findFn = [](bool search) {
        return [search](Args &a, Ctx &c) -> Res {
            Value f = val(a, 0, c), w = val(a, 1, c); TRY(f); TRY(w);
            double st; Value e = numArg(a, 2, c, st, 1); TRY(e);
            std::u32string needle = u32(search ? lower(toText(f)) : toText(f));
            std::u32string hay = u32(search ? lower(toText(w)) : toText(w));
            if (st < 1 || st > hay.size() + 1) return Value::err("#VALUE!");
            if (search && hasWild(toText(f))) {
                std::string pat = u8(needle) + "*";
                for (size_t i = (size_t)st - 1; i < hay.size(); i++)
                    if (wildMatch(pat.c_str(), u8(hay.substr(i)).c_str())) return Value::num(double(i + 1));
                return Value::err("#VALUE!");
            }
            size_t p = hay.find(needle, (size_t)st - 1);
            return p == std::u32string::npos ? Value::err("#VALUE!") : Value::num(double(p + 1));
        };
    };
    m["FIND"] = findFn(false);
    m["SEARCH"] = findFn(true);
    m["SUBSTITUTE"] = [](Args &a, Ctx &c) -> Res {
        Value t = val(a, 0, c), o = val(a, 1, c), n = val(a, 2, c); TRY(t); TRY(o); TRY(n);
        double inst; Value e = numArg(a, 3, c, inst, 0); TRY(e);
        std::string s = toText(t), from = toText(o), to = toText(n), out;
        if (from.empty()) return Value::str(s);
        int k = 0;
        size_t i = 0, p;
        while ((p = s.find(from, i)) != std::string::npos) {
            k++;
            out += s.substr(i, p - i);
            out += (inst == 0 || k == (int)inst) ? to : from;
            i = p + from.size();
        }
        return Value::str(out + s.substr(i));
    };
    m["REPLACE"] = [](Args &a, Ctx &c) -> Res {
        Value t = val(a, 0, c), nw = val(a, 3, c); TRY(t); TRY(nw);
        double st, n; Value e = numArg(a, 1, c, st); TRY(e); e = numArg(a, 2, c, n); TRY(e);
        if (st < 1 || n < 0) return Value::err("#VALUE!");
        std::u32string s = u32(toText(t));
        size_t b = std::min((size_t)st - 1, s.size());
        s.replace(b, std::min((size_t)n, s.size() - b), u32(toText(nw)));
        return Value::str(u8(s));
    };
    m["TEXT"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c), f = val(a, 1, c); TRY(v); TRY(f);
        if (v.t == VT::Str) { Value p; std::string h; if (parseInput(v.s, p, h)) v = p; }
        return Value::str(formatValue(v, toText(f)));
    };
    m["FIXED"] = [](Args &a, Ctx &c) -> Res {
        double x, d, nc; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, d, 2); TRY(e); e = numArg(a, 2, c, nc, 0); TRY(e);
        std::string f = nc ? "0" : "#,##0";
        if (d > 0) f += "." + std::string((size_t)d, '0');
        return Value::str(formatValue(Value::num(roundDec(x, (int)d)), f));
    };

    // ---------------- lookup & reference ----------------
    auto vh = [](bool vertical) {
        return [vertical](Args &a, Ctx &c) -> Res {
            if (a.size() < 3) return Value::err("#VALUE!");
            Value x = val(a, 0, c); TRY(x);
            Grid g(ev(a[1].get(), c), c);
            double idx; Value e = numArg(a, 2, c, idx); TRY(e);
            bool approx = true;
            if (!omitted(a, 3)) { approx = toBool(val(a, 3, c), e); TRY(e); }
            int span = vertical ? g.fullCols : g.fullRows;
            if (idx < 1) return Value::err("#VALUE!");
            if (idx > span) return Value::err("#REF!");
            int i = lookupIndex(g, vertical, x, approx ? 1 : 0);
            if (i < 0) return Value::err("#N/A");
            return vertical ? g.at(i, (int)idx - 1) : g.at((int)idx - 1, i);
        };
    };
    m["VLOOKUP"] = vh(true);
    m["HLOOKUP"] = vh(false);
    m["MATCH"] = [](Args &a, Ctx &c) -> Res {
        Value x = val(a, 0, c); TRY(x);
        Grid g(ev(a[1].get(), c), c);
        double type; Value e = numArg(a, 2, c, type, 1); TRY(e);
        bool byRow = g.fullCols == 1;
        int i = lookupIndex(g, byRow, x, type == 0 ? 0 : type > 0 ? 1 : -1);
        return i < 0 ? Value::err("#N/A") : Value::num(i + 1);
    };
    m["XMATCH"] = [](Args &a, Ctx &c) -> Res {
        Value x = val(a, 0, c); TRY(x);
        Grid g(ev(a[1].get(), c), c);
        double mode, search; Value e = numArg(a, 2, c, mode, 0); TRY(e); e = numArg(a, 3, c, search, 1); TRY(e);
        bool byRow = g.fullCols == 1;
        int i = lookupIndex(g, byRow, x, 0, search < 0, mode == 2);
        if (i < 0 && mode != 0 && mode != 2) i = lookupIndex(g, byRow, x, mode < 0 ? 1 : -1);
        return i < 0 ? Value::err("#N/A") : Value::num(i + 1);
    };
    m["XLOOKUP"] = [](Args &a, Ctx &c) -> Res {
        if (a.size() < 3) return Value::err("#VALUE!");
        Value x = val(a, 0, c); TRY(x);
        Grid look(ev(a[1].get(), c), c), ret(ev(a[2].get(), c), c);
        double mode, search; Value e = numArg(a, 4, c, mode, 0); TRY(e); e = numArg(a, 5, c, search, 1); TRY(e);
        bool byRow = look.fullCols == 1;
        int i = lookupIndex(look, byRow, x, 0, search < 0, mode == 2);
        if (i < 0 && (mode == -1 || mode == 1)) {   // next smaller / larger, any order
            int n = byRow ? look.rows : look.cols;
            for (int k = 0; k < n; k++) {
                Value v = byRow ? look.at(k, 0) : look.at(0, k);
                if (v.t != x.t) continue;
                int cmp = compare(v, x);
                if (mode == -1 ? cmp < 0 : cmp > 0) {
                    Value best = i < 0 ? Value() : (byRow ? look.at(i, 0) : look.at(0, i));
                    if (i < 0 || (mode == -1 ? compare(v, best) > 0 : compare(v, best) < 0)) i = k;
                }
            }
        }
        if (i < 0) return omitted(a, 3) ? Res(Value::err("#N/A")) : ev(a[3].get(), c);
        return sliceRes(ret, byRow, i);
    };
    m["LOOKUP"] = [](Args &a, Ctx &c) -> Res {
        Value x = val(a, 0, c); TRY(x);
        Grid look(ev(a[1].get(), c), c);
        bool byRow = look.fullRows >= look.fullCols;
        int i = lookupIndex(look, byRow, x, 1);
        if (i < 0) return Value::err("#N/A");
        if (a.size() > 2) {
            Grid ret(ev(a[2].get(), c), c);
            return ret.fullCols == 1 ? ret.at(i, 0) : ret.at(0, i);
        }
        return byRow ? look.at(i, look.fullCols - 1) : look.at(look.fullRows - 1, i);
    };
    m["INDEX"] = [](Args &a, Ctx &c) -> Res {
        if (a.empty()) return Value::err("#VALUE!");
        Res base = ev(a[0].get(), c);
        Grid g(base, c);
        double r, k; Value e = numArg(a, 1, c, r, 0); TRY(e); e = numArg(a, 2, c, k, 0); TRY(e);
        if (a.size() == 2 && g.fullRows == 1) { k = r; r = 1; }   // INDEX(row_vector, n)
        if (r < 0 || k < 0 || r > g.fullRows || k > g.fullCols) return Value::err("#REF!");
        if (g.isRef()) {
            Rect x = g.ref;
            if (r > 0) x.r1 = x.r2 = g.ref.r1 + (int)r - 1;
            if (k > 0) x.c1 = x.c2 = g.ref.c1 + (int)k - 1;
            return Res::mkref(g.sheet, x);
        }
        if (r == 0) r = 1;
        if (k == 0) k = 1;
        return g.at((int)r - 1, (int)k - 1);
    };
    auto rowcol = [](bool row) {
        return [row](Args &a, Ctx &c) -> Res {
            if (a.empty()) return Value::num(row ? c.row + 1 : c.col + 1);
            Res x = ev(a[0].get(), c);
            if (!x.isRef) return Value::err("#VALUE!");
            return Value::num(row ? x.ref.r1 + 1 : x.ref.c1 + 1);
        };
    };
    m["ROW"] = rowcol(true);
    m["COLUMN"] = rowcol(false);
    m["ROWS"] = [](Args &a, Ctx &c) -> Res { Grid g(ev(a[0].get(), c), c); return Value::num(g.fullRows); };
    m["COLUMNS"] = [](Args &a, Ctx &c) -> Res { Grid g(ev(a[0].get(), c), c); return Value::num(g.fullCols); };
    m["OFFSET"] = [](Args &a, Ctx &c) -> Res {
        Res base = ev(a[0].get(), c);
        if (!base.isRef) return Value::err("#VALUE!");
        double dr, dc, h, w;
        Value e = numArg(a, 1, c, dr); TRY(e);
        e = numArg(a, 2, c, dc); TRY(e);
        e = numArg(a, 3, c, h, base.ref.r2 - base.ref.r1 + 1); TRY(e);
        e = numArg(a, 4, c, w, base.ref.c2 - base.ref.c1 + 1); TRY(e);
        Rect r{base.ref.r1 + (int)dr, base.ref.c1 + (int)dc, 0, 0};
        r.r2 = r.r1 + (int)h - 1; r.c2 = r.c1 + (int)w - 1;
        if (h < 1 || w < 1 || r.r1 < 0 || r.c1 < 0 || r.r2 >= MAXROWS || r.c2 >= MAXCOLS) return Value::err("#REF!");
        return Res::mkref(base.sheet, r);
    };
    m["INDIRECT"] = [](Args &a, Ctx &c) -> Res {
        Value t = val(a, 0, c); TRY(t);
        Parser p;
        p.t = tokenize(toText(t));
        p.wb = &c.wb; p.sheet = c.sheet;
        size_t n = 0;
        for (auto &k : p.t) if (k.t != Tok::Space && k.t != Tok::End) n++;
        if (n != 1 || p.peek().t != Tok::Ref) return Value::err("#REF!");
        NodeP r = p.refNode(p.peek());
        if (r->k != Node::Ref) return Value::err("#REF!");
        return Res::mkref(r->sheet, r->ref);
    };
    m["ADDRESS"] = [](Args &a, Ctx &c) -> Res {
        double r, k, abs; Value e = numArg(a, 0, c, r); TRY(e); e = numArg(a, 1, c, k); TRY(e); e = numArg(a, 2, c, abs, 1); TRY(e);
        if (r < 1 || k < 1 || r > MAXROWS || k > MAXCOLS) return Value::err("#VALUE!");
        int ab = (int)abs;
        std::string s = (ab == 1 || ab == 3 ? "$" : "") + colName((int)k - 1) + (ab == 1 || ab == 2 ? "$" : "") + std::to_string((int)r);
        if (!omitted(a, 4)) s = quoteSheet(toText(val(a, 4, c))) + "!" + s;
        return Value::str(s);
    };
    m["TRANSPOSE"] = [](Args &a, Ctx &c) -> Res {
        Grid g(ev(a[0].get(), c), c);
        auto o = std::make_shared<Arr>();
        o->rows = g.fullCols; o->cols = g.fullRows;
        o->v.resize((size_t)o->rows * o->cols);
        for (int r = 0; r < o->rows; r++) for (int k = 0; k < o->cols; k++) o->at(r, k) = g.at(k, r);
        Res x; x.arr = o; return x;
    };

    // ---------------- date & time ----------------
    m["TODAY"] = [](Args &, Ctx &) -> Res { return Value::num(floor(nowSerial())); };
    m["NOW"] = [](Args &, Ctx &) -> Res { return Value::num(nowSerial()); };
    m["DATE"] = [](Args &a, Ctx &c) -> Res {
        double y, mo, d; Value e = numArg(a, 0, c, y); TRY(e); e = numArg(a, 1, c, mo); TRY(e); e = numArg(a, 2, c, d); TRY(e);
        if (y < 1900) y += 1900;
        double s = dateSerial((int)y, (int)mo, (int)d);
        return s < 0 ? Value::err("#NUM!") : Value::num(s);
    };
    m["TIME"] = [](Args &a, Ctx &c) -> Res {
        double h, mi, s; Value e = numArg(a, 0, c, h); TRY(e); e = numArg(a, 1, c, mi); TRY(e); e = numArg(a, 2, c, s); TRY(e);
        double t = (h * 3600 + mi * 60 + s) / 86400;
        return t < 0 ? Value::err("#NUM!") : Value::num(t - floor(t));
    };
    auto datePart = [](int which) {
        return [which](Args &a, Ctx &c) -> Res {
            Value v = val(a, 0, c); TRY(v);
            Value e; double x = toNumber(v, e); TRY(e);
            if (x < 0) return Value::err("#NUM!");
            int y, mo, d;
            serialToDate(x, y, mo, d);
            double t = (x - floor(x)) * 86400 + 0.5e-3;
            switch (which) {
            case 0: return Value::num(y);
            case 1: return Value::num(mo);
            case 2: return Value::num(d);
            case 3: return Value::num(floor(t / 3600));
            case 4: return Value::num(floor(fmod(t, 3600) / 60));
            default: return Value::num(floor(fmod(t, 60)));
            }
        };
    };
    m["YEAR"] = datePart(0);
    m["MONTH"] = datePart(1);
    m["DAY"] = datePart(2);
    m["HOUR"] = datePart(3);
    m["MINUTE"] = datePart(4);
    m["SECOND"] = datePart(5);
    m["WEEKDAY"] = [](Args &a, Ctx &c) -> Res {
        double x, type; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, type, 1); TRY(e);
        int w = weekday(x);   // 0 Sunday
        if (type == 1) return Value::num(w + 1);
        if (type == 2) return Value::num(w == 0 ? 7 : w);
        if (type == 3) return Value::num(w == 0 ? 6 : w - 1);
        return Value::err("#NUM!");
    };
    m["WEEKNUM"] = [](Args &a, Ctx &c) -> Res {
        double x, type; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, type, 1); TRY(e);
        int y, mo, d; serialToDate(x, y, mo, d);
        double jan1 = dateSerial(y, 1, 1);
        int start = type == 2 ? 1 : 0;   // week starts Sunday (1) or Monday (2)
        int off = (weekday(jan1) - start + 7) % 7;
        return Value::num(floor((x - jan1 + off) / 7) + 1);
    };
    m["ISOWEEKNUM"] = [](Args &a, Ctx &c) -> Res {
        double x; Value e = numArg(a, 0, c, x); TRY(e);
        x = floor(x);
        double thursday = x - ((weekday(x) + 6) % 7) + 3;
        int y, mo, d; serialToDate(thursday, y, mo, d);
        return Value::num(floor((thursday - dateSerial(y, 1, 1)) / 7) + 1);
    };
    auto edate = [](bool eom) {
        return [eom](Args &a, Ctx &c) -> Res {
            double x, n; Value e = numArg(a, 0, c, x); TRY(e); e = numArg(a, 1, c, n); TRY(e);
            int y, mo, d; serialToDate(x, y, mo, d);
            int total = y * 12 + (mo - 1) + (int)trunc(n);
            int ny = total / 12, nm = total % 12 + 1;
            double last = dateSerial(ny, nm + 1, 1) - 1;
            if (eom) return Value::num(last);
            int ly, lm, ld; serialToDate(last, ly, lm, ld);
            return Value::num(dateSerial(ny, nm, std::min(d, ld)));
        };
    };
    m["EDATE"] = edate(false);
    m["EOMONTH"] = edate(true);
    m["DAYS"] = [](Args &a, Ctx &c) -> Res {
        double e1, s1; Value e = numArg(a, 0, c, e1); TRY(e); e = numArg(a, 1, c, s1); TRY(e);
        return Value::num(floor(e1) - floor(s1));
    };
    m["DATEDIF"] = [](Args &a, Ctx &c) -> Res {
        double s, en; Value e = numArg(a, 0, c, s); TRY(e); e = numArg(a, 1, c, en); TRY(e);
        std::string u = upper(toText(val(a, 2, c)));
        if (s > en) return Value::err("#NUM!");
        int y1, m1, d1, y2, m2, d2;
        serialToDate(s, y1, m1, d1); serialToDate(en, y2, m2, d2);
        int months = (y2 - y1) * 12 + (m2 - m1) - (d2 < d1 ? 1 : 0);
        if (u == "D") return Value::num(floor(en) - floor(s));
        if (u == "M") return Value::num(months);
        if (u == "Y") return Value::num(months / 12);
        if (u == "YM") return Value::num(months % 12);
        if (u == "MD") return Value::num(d2 >= d1 ? d2 - d1 : floor(en) - dateSerial(y2, m2 - 1, d1));
        if (u == "YD") {
            double anchor = dateSerial(y2, m1, d1);
            if (anchor > en) anchor = dateSerial(y2 - 1, m1, d1);
            return Value::num(floor(en) - anchor);
        }
        return Value::err("#NUM!");
    };
    m["NETWORKDAYS"] = [](Args &a, Ctx &c) -> Res {
        double s, en; Value e = numArg(a, 0, c, s); TRY(e); e = numArg(a, 1, c, en); TRY(e);
        std::vector<double> hol;
        if (a.size() > 2) { Args h{a[2]}; e = nums(h, c, hol); TRY(e); }
        int sign = 1;
        if (s > en) { std::swap(s, en); sign = -1; }
        double n = 0;
        for (double d = floor(s); d <= floor(en); d++) {
            int w = weekday(d);
            if (w != 0 && w != 6 && std::find(hol.begin(), hol.end(), d) == hol.end()) n++;
        }
        return Value::num(sign * n);
    };
    m["WORKDAY"] = [](Args &a, Ctx &c) -> Res {
        double s, n; Value e = numArg(a, 0, c, s); TRY(e); e = numArg(a, 1, c, n); TRY(e);
        std::vector<double> hol;
        if (a.size() > 2) { Args h{a[2]}; e = nums(h, c, hol); TRY(e); }
        double d = floor(s);
        int step = n < 0 ? -1 : 1;
        for (int left = (int)fabs(n); left > 0;) {
            d += step;
            int w = weekday(d);
            if (w != 0 && w != 6 && std::find(hol.begin(), hol.end(), d) == hol.end()) left--;
        }
        return Value::num(d);
    };
    m["DATEVALUE"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c), p; TRY(v);
        std::string h;
        if (v.t == VT::Str && parseInput(v.s, p, h) && isDateFormat(h)) return Value::num(floor(p.n));
        return Value::err("#VALUE!");
    };
    m["TIMEVALUE"] = [](Args &a, Ctx &c) -> Res {
        Value v = val(a, 0, c), p; TRY(v);
        std::string h;
        if (v.t == VT::Str && parseInput(v.s, p, h) && isDateFormat(h)) return Value::num(p.n - floor(p.n));
        return Value::err("#VALUE!");
    };

    // ---------------- financial ----------------
    auto fin = [](int what) {   // 0 PMT 1 FV 2 PV 3 NPER
        return [what](Args &a, Ctx &c) -> Res {
            double r, x1, x2, x3, type;
            Value e = numArg(a, 0, c, r); TRY(e);
            e = numArg(a, 1, c, x1); TRY(e);
            e = numArg(a, 2, c, x2); TRY(e);
            e = numArg(a, 3, c, x3, 0); TRY(e);
            e = numArg(a, 4, c, type, 0); TRY(e);
            double t = type != 0 ? 1 : 0, out;
            switch (what) {
            case 0: {   // PMT(rate, nper, pv, fv, type)
                double n = x1, pv = x2, fv = x3;
                if (n == 0) return Value::err("#NUM!");
                out = r == 0 ? -(pv + fv) / n : -(r * (fv + pv * pow(1 + r, n))) / ((1 + r * t) * (pow(1 + r, n) - 1));
                break;
            }
            case 1: {   // FV(rate, nper, pmt, pv, type)
                double n = x1, pmt = x2, pv = x3;
                out = r == 0 ? -(pv + pmt * n) : -(pv * pow(1 + r, n) + pmt * (1 + r * t) * (pow(1 + r, n) - 1) / r);
                break;
            }
            case 2: {   // PV(rate, nper, pmt, fv, type)
                double n = x1, pmt = x2, fv = x3;
                out = r == 0 ? -(fv + pmt * n) : -(fv + pmt * (1 + r * t) * (pow(1 + r, n) - 1) / r) / pow(1 + r, n);
                break;
            }
            default: {  // NPER(rate, pmt, pv, fv, type)
                double pmt = x1, pv = x2, fv = x3;
                if (r == 0) { if (pmt == 0) return Value::err("#NUM!"); out = -(pv + fv) / pmt; break; }
                double k = pmt * (1 + r * t) / r;
                out = log((k - fv) / (k + pv)) / log(1 + r);
            }
            }
            return std::isfinite(out) ? Value::num(out) : Value::err("#NUM!");
        };
    };
    m["PMT"] = fin(0);
    m["FV"] = fin(1);
    m["PV"] = fin(2);
    m["NPER"] = fin(3);
    m["NPV"] = [](Args &a, Ctx &c) -> Res {
        double r; Value e = numArg(a, 0, c, r); TRY(e);
        Args rest(a.begin() + 1, a.end());
        std::vector<double> v; e = nums(rest, c, v); TRY(e);
        double s = 0;
        for (size_t i = 0; i < v.size(); i++) s += v[i] / pow(1 + r, (double)i + 1);
        return Value::num(s);
    };
    m["IRR"] = [](Args &a, Ctx &c) -> Res {
        Args first{a[0]};
        std::vector<double> v; Value e = nums(first, c, v); TRY(e);
        double r; e = numArg(a, 1, c, r, 0.1); TRY(e);
        for (int it = 0; it < 100; it++) {
            double f = 0, df = 0;
            for (size_t i = 0; i < v.size(); i++) {
                f += v[i] / pow(1 + r, (double)i);
                df -= i * v[i] / pow(1 + r, (double)i + 1);
            }
            if (df == 0) break;
            double nr = r - f / df;
            if (fabs(nr - r) < 1e-12) return Value::num(nr);
            r = nr;
        }
        return Value::err("#NUM!");
    };
    m["RATE"] = [](Args &a, Ctx &c) -> Res {
        double n, pmt, pv, fv, type, r;
        Value e = numArg(a, 0, c, n); TRY(e);
        e = numArg(a, 1, c, pmt); TRY(e);
        e = numArg(a, 2, c, pv); TRY(e);
        e = numArg(a, 3, c, fv, 0); TRY(e);
        e = numArg(a, 4, c, type, 0); TRY(e);
        e = numArg(a, 5, c, r, 0.1); TRY(e);
        double t = type != 0;
        auto f = [&](double x) {
            if (fabs(x) < 1e-12) return pv + pmt * n + fv;
            double p = pow(1 + x, n);
            return pv * p + pmt * (1 + x * t) * (p - 1) / x + fv;
        };
        for (int it = 0; it < 100; it++) {
            double y = f(r), dy = (f(r + 1e-7) - y) / 1e-7;
            if (dy == 0) break;
            double nr = r - y / dy;
            if (fabs(nr - r) < 1e-10) return Value::num(nr);
            r = nr;
        }
        return Value::err("#NUM!");
    };

    return m;
}

std::vector<std::string> functionNames() {
    std::vector<std::string> v;
    for (auto &kv : fns()) v.push_back(kv.first);
    std::sort(v.begin(), v.end());
    return v;
}

static Res ev(Node *n, Ctx &c) {
    switch (n->k) {
    case Node::Num: return Value::num(n->n);
    case Node::Str: return Value::str(n->s);
    case Node::Bool: return Value::boolean(n->n != 0);
    case Node::Err: return Value::err(n->s.c_str());
    case Node::Ref: return Res::mkref(n->sheet, n->ref);
    case Node::Arr: {
        auto a = std::make_shared<Arr>();
        a->rows = n->rows; a->cols = n->cols;
        for (auto &x : n->a) a->v.push_back(ev(x.get(), c).v);
        Res r; r.arr = a; return r;
    }
    case Node::Neg:
        return unaryMap(c, ev(n->a[0].get(), c), [](const Value &v) {
            Value e; double x = toNumber(v, e);
            return e.t == VT::Err ? e : Value::num(-x);
        });
    case Node::Pct:
        return unaryMap(c, ev(n->a[0].get(), c), [](const Value &v) {
            Value e; double x = toNumber(v, e);
            return e.t == VT::Err ? e : Value::num(x / 100);
        });
    case Node::Bin: {
        Res a = ev(n->a[0].get(), c), b = ev(n->a[1].get(), c);
        const std::string &op = n->s;
        return elementwise(c, a, b, [&](const Value &x, const Value &y) { return arith(op, x, y); });
    }
    case Node::Func: {
        auto &m = fns();
        auto it = m.find(n->s);
        if (it == m.end()) return Value::err("#NAME?");
        return it->second(n->a, c);
    }
    }
    return Value::err("#VALUE!");
}

Value evalCell(Workbook &wb, int s, int r, int c) {
    Cell *cl = wb.sheets[s].get(r, c);
    if (!cl) return {};
    if (cl->f.empty() || cl->calc == 0) return cl->v;
    if (cl->calc == 1) { wb.circular = true; return Value::num(0); }
    cl->calc = 1;
    if (!cl->ast) cl->ast = parse(cl->f, wb, s);
    Ctx ctx{wb, s, r, c};
    Value v = cl->ast ? scalar(ev(cl->ast.get(), ctx), ctx) : Value::err("#NAME?");
    if (v.t == VT::Empty) v = Value::num(0);
    if (v.t == VT::Num && v.n == 0) v.n = 0;   // no -0
    cl = wb.sheets[s].get(r, c);               // evaluation never inserts, but stay safe
    cl->v = v;
    cl->calc = 0;
    return v;
}

void Workbook::recalc() {
    circular = false;
    for (auto &sh : sheets)
        for (auto &kv : sh.cells)
            if (!kv.second.f.empty()) kv.second.calc = 2;
    for (size_t s = 0; s < sheets.size(); s++)
        for (auto &kv : sheets[s].cells)
            if (kv.second.calc == 2) evalCell(*this, (int)s, krow(kv.first), kcol(kv.first));
}

void Workbook::invalidate() {
    for (auto &sh : sheets)
        for (auto &kv : sh.cells) kv.second.ast.reset();
}

void setCellInput(Workbook &wb, int s, int r, int c, const std::string &text) {
    Sheet &sh = wb.sheets[s];
    if (text.empty()) {
        Cell *cl = sh.get(r, c);
        if (!cl) return;
        if (cl->style == 0) sh.cells.erase(ckey(r, c));
        else { cl->v = {}; cl->f.clear(); cl->ast.reset(); }
        return;
    }
    Cell &cl = sh.at(r, c);
    cl.f.clear();
    cl.ast.reset();
    cl.calc = 0;
    if (text[0] == '=' && text.size() > 1) {
        cl.f = text.substr(1);
        cl.calc = 2;
        cl.v = {};
        return;
    }
    if (text[0] == '\'') { cl.v = Value::str(text.substr(1)); return; }
    std::string hint;
    if (parseInput(text, cl.v, hint)) {
        if (!hint.empty() && wb.styles[cl.style].fmt == "General") {
            Style st = wb.styles[cl.style];
            st.fmt = hint;
            cl.style = wb.styleId(st);
        }
        return;
    }
    cl.v = Value::str(text);
}
