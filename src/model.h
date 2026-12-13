// model.h - workbook data model, formula engine, formatting and file IO declarations.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

constexpr int MAXROWS = 1048576, MAXCOLS = 16384;   // Excel limits

// ---------- values ----------
enum class VT : uint8_t { Empty, Num, Str, Bool, Err };

struct Value {
    VT t = VT::Empty;
    double n = 0;
    std::string s;   // text, or error code such as "#DIV/0!"
    static Value num(double d) { Value v; v.t = VT::Num; v.n = d; return v; }
    static Value str(std::string x) { Value v; v.t = VT::Str; v.s = std::move(x); return v; }
    static Value boolean(bool b) { Value v; v.t = VT::Bool; v.n = b; return v; }
    static Value err(const char *e) { Value v; v.t = VT::Err; v.s = e; return v; }
    bool operator==(const Value &o) const { return t == o.t && n == o.n && s == o.s; }
};

// ---------- styles ----------
enum { H_GENERAL, H_LEFT, H_CENTER, H_RIGHT };
enum { V_TOP, V_CENTER, V_BOTTOM };
enum { B_LEFT = 1, B_RIGHT = 2, B_TOP = 4, B_BOTTOM = 8 };

struct Style {
    std::string font = "Calibri";
    double size = 11;
    bool bold = false, italic = false, underline = false, strike = false;
    uint32_t color = 0;      // 0xRRGGBB
    uint32_t fill = 0;       // 0 = none, else 0x01RRGGBB (high byte marks "set")
    uint8_t halign = H_GENERAL, valign = V_BOTTOM;
    bool wrap = false;
    uint8_t border = 0;      // B_* bits, thin black
    std::string fmt = "General";
    bool operator==(const Style &) const = default;
};

// ---------- cells / sheets ----------
struct Node;

struct Cell {
    Value v;                       // constant, or cached result of the formula
    std::string f;                 // formula text without '=' ("" = constant)
    int style = 0;
    std::shared_ptr<Node> ast;     // parsed formula, rebuilt lazily
    uint8_t calc = 0;              // 0 clean, 1 evaluating, 2 dirty
};

inline uint64_t ckey(int r, int c) { return ((uint64_t)r << 14) | (uint64_t)c; }
inline int krow(uint64_t k) { return (int)(k >> 14); }
inline int kcol(uint64_t k) { return (int)(k & 16383); }

struct Rect {
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
    bool has(int r, int c) const { return r >= r1 && r <= r2 && c >= c1 && c <= c2; }
    bool operator==(const Rect &) const = default;
};

struct Sheet {
    std::string name;
    std::unordered_map<uint64_t, Cell> cells;
    std::map<int, double> colW, rowH;      // pixels at 100% zoom; 0 = hidden
    double defColW = 64, defRowH = 20;
    std::vector<Rect> merges;
    int freezeR = 0, freezeC = 0;
    int maxR = -1, maxC = -1;              // used range (grows; recomputed by usedRange())

    Cell *get(int r, int c) { auto i = cells.find(ckey(r, c)); return i == cells.end() ? nullptr : &i->second; }
    const Cell *get(int r, int c) const { auto i = cells.find(ckey(r, c)); return i == cells.end() ? nullptr : &i->second; }
    Cell &at(int r, int c) {
        if (r > maxR) maxR = r;
        if (c > maxC) maxC = c;
        return cells[ckey(r, c)];
    }
    double cw(int c) const { auto i = colW.find(c); return i == colW.end() ? defColW : i->second; }
    double rh(int r) const { auto i = rowH.find(r); return i == rowH.end() ? defRowH : i->second; }
    void usedRange();                       // recompute maxR / maxC
    const Rect *mergeAt(int r, int c) const;
};

struct Workbook {
    std::vector<Sheet> sheets;
    std::vector<Style> styles{Style{}};
    bool circular = false;                 // last recalc met a circular reference
    std::vector<std::string> lostFeatures; // parts of a loaded xlsx we can't keep

    int styleId(const Style &s);           // find or add
    int sheetIndex(const std::string &name) const;   // case-insensitive, -1 if none
    void recalc();                         // recompute every formula
    void invalidate();                     // drop parsed formulas (after sheet rename/delete)
};

// ---------- formulas (formula.cpp) ----------
Value evalCell(Workbook &wb, int sheet, int r, int c);
void setCellInput(Workbook &wb, int sheet, int r, int c, const std::string &text);   // as typed by the user
std::string shiftFormula(const std::string &f, int dr, int dc);                       // relative refs move
// Insert (n > 0) or delete (n < 0) rows/columns at index `at` on sheet `name`; refs to deleted cells become #REF!
std::string adjustFormula(const std::string &f, const std::string &curSheet, const std::string &name,
                          bool rows, int at, int n);
std::string renameInFormula(const std::string &f, const std::string &oldName, const std::string &newName);
bool checkFormula(const std::string &f);                                             // syntax only
std::string formulaForFile(const std::string &f);    // adds _xlfn. prefixes Excel expects in files
std::string formulaFromFile(const std::string &f);
std::string quoteSheet(const std::string &name);
std::string colName(int c);
std::string cellName(int r, int c);
bool parseCellName(const std::string &s, int &r, int &c);
bool parseRangeName(const std::string &s, Rect &out);   // "A1", "A1:C5", "A:A", "3:5"
std::vector<std::string> functionNames();
extern const char *g_valueErrors[];

// ---------- formatting (format.cpp) ----------
std::string formatValue(const Value &v, const std::string &fmt, uint32_t *color = nullptr);
std::string generalNumber(double d, int maxChars = 11);
std::string numberToText(double d);                     // full precision, for editing / CSV
bool isDateFormat(const std::string &fmt);
bool parseInput(const std::string &s, Value &v, std::string &fmtHint);   // number/date/bool/percent literal
double dateSerial(int y, int m, int d);
void serialToDate(double serial, int &y, int &m, int &d);
double nowSerial();

// ---------- files (io.cpp) ----------
bool loadXlsx(const std::wstring &path, Workbook &wb, std::string &err);
bool saveXlsx(const std::wstring &path, Workbook &wb, std::string &err);
bool loadCsv(const std::wstring &path, Workbook &wb, std::string &err, char *delimOut = nullptr);
bool saveCsv(const std::wstring &path, Workbook &wb, int sheet, char delim, std::string &err);
