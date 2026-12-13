// doc.h - document model shared by the .docx and RTF converters and the editor.
// Lengths are twips (1/1440 inch) unless noted; colors are 0xRRGGBB.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

const uint32_t AUTO = 0xFF000000;   // "automatic" text color / no highlight / no shading

enum Underline { U_NONE, U_SINGLE, U_DOUBLE, U_THICK, U_DOTTED, U_DASH, U_WAVE, U_WORDS };
enum ListKind { L_NONE, L_BULLET, L_DECIMAL, L_LOWERLETTER, L_UPPERLETTER, L_LOWERROMAN, L_UPPERROMAN };
enum ListSuffix { LS_PERIOD, LS_PAREN, LS_PARENS, LS_PLAIN };   // 1.  1)  (1)  1

struct CharFmt {
    std::wstring font = L"Calibri";
    int hps = 22;                 // size in half points
    bool b = false, i = false, strike = false, dstrike = false, caps = false, smallCaps = false, hidden = false;
    int u = U_NONE;
    uint32_t color = AUTO, highlight = AUTO;
    int va = 0;                   // 1 superscript, 2 subscript
    int spacing = 0;              // character spacing in twips
    bool operator==(const CharFmt &) const = default;
};

struct Run {
    std::wstring text;            // \t tab, \v line break, \f page break
    CharFmt f;
    int image = -1;               // index into Doc::images; text is empty then
    std::wstring link;            // hyperlink target, empty if none
};

struct TabStop {
    int pos = 0;
    int align = 0;                // 0 left, 1 center, 2 right, 3 decimal
    int leader = 0;               // 0 none, 1 dots, 2 dashes, 3 underline
    bool operator==(const TabStop &) const = default;
};

struct ParaFmt {
    int align = 0;                // 0 left, 1 center, 2 right, 3 justify
    int left = 0, right = 0, first = 0;   // first < 0 is a hanging indent
    int before = 0, after = 0;
    int line = 240, lineRule = 0; // rule 0: line/240 lines, 1: exactly line, 2: at least line
    bool keepNext = false, keepLines = false, pageBreakBefore = false;
    std::vector<TabStop> tabs;
    int list = L_NONE, listLevel = 0, listNum = 1, listSuffix = LS_PERIOD;   // listNum: number shown
    int style = 0;                // index into Doc::styles; 0 is Normal
    bool operator==(const ParaFmt &) const = default;
};

struct Para {
    ParaFmt p;
    std::vector<Run> runs;
    CharFmt mark;                 // formatting of the paragraph mark (matters for empty paragraphs)
};

struct Border {
    int sz = 0;                   // eighths of a point; 0 = none
    uint32_t color = AUTO;
    bool operator==(const Border &) const = default;
};

struct Cell {
    int right = 0;                // right edge, measured from the left margin (like RTF cellx)
    int vmerge = 0;               // 1 first cell of a vertical merge, 2 merged into the cell above
    int valign = 0;               // 0 top, 1 center, 2 bottom
    uint32_t shade = AUTO;
    Border border[4];             // top, left, bottom, right
    std::vector<Para> paras;
};

struct Row {
    std::vector<Cell> cells;
    int left = 0;                 // left edge of the row
    int gap = 108;                // half the space between cells (cell left/right padding)
    int height = 0;               // > 0 at least, < 0 exactly
    int align = 0;                // 0 left, 1 center, 2 right
    bool header = false;
};

struct Block {
    bool isTable = false;
    Para para;
    std::vector<Row> rows;
};

struct Image {
    std::string data;
    std::string ext;              // png, jpeg or emf
    int cx = 0, cy = 0;           // display size in twips
    std::string alt;              // alternative text (UTF-8)
};

struct Section {
    int w = 11906, h = 16838;     // A4
    int top = 1440, right = 1440, bottom = 1440, left = 1440, header = 708, footer = 708, gutter = 0;
    bool landscape = false;
};

struct StyleDef {
    std::string id, name;         // docx styleId and display name
    int next = 0;                 // style for the paragraph after Enter
    ParaFmt p;                    // resolved look (p.style is unused)
    CharFmt c;
};

// Package parts of an opened .docx that Skrivark does not edit but keeps on save
// (styles, theme, settings, headers, footers...), so a round trip leaves them intact.
struct DocxKeep {
    struct Rel { std::string id, type, target; bool external = false; };
    bool active = false;          // the document came from a .docx
    std::map<std::string, std::string> parts;   // kept package parts (and their .rels), verbatim
    std::vector<Rel> rels;        // document relationships that point at kept parts
    std::vector<std::string> defaults, overrides;   // [Content_Types] entries for kept parts (XML)
    std::string docPath = "word/document.xml";
    std::string sectPr;           // original body sectPr (header/footer references, columns...)
    std::string styles;           // original styles.xml; styles Skrivark uses but lacks are added
    std::string numbering;        // original numbering.xml; Skrivark's lists are appended
    std::map<std::string, bool> styleHasNumbering;   // paragraph style id -> style turns on numbering
    bool compat15 = true;         // Word 2013+ table positioning
};

struct Doc {
    std::vector<Block> blocks;
    std::vector<Image> images;
    Section sect;
    std::vector<StyleDef> styles;  // [0] is Normal
    DocxKeep keep;
    std::vector<std::wstring> lost;   // features that were dropped on load (shown to the user)
    std::vector<std::wstring> kept;   // features kept on save but not shown
};

// Built-in paragraph styles (Word 365 look). Used for new documents and when a .docx lacks one.
std::vector<StyleDef> builtinStyles();
int styleIndex(const Doc &d, const std::string &name);   // by display name, case-insensitive; -1 if none

// .docx
bool loadDocx(const std::wstring &path, Doc &d, std::wstring &err);
bool saveDocx(const std::wstring &path, const Doc &d, std::wstring &err);
bool readDocxBytes(const std::string &zip, Doc &d, std::wstring &err);
bool writeDocxBytes(const Doc &d, std::string &zip, std::wstring &err);

// RTF (the editing surface speaks RTF)
std::string docToRtf(const Doc &d);
void rtfToDoc(const std::string &rtf, Doc &d);   // fills blocks and images; keeps styles/sect/keep

// images
bool toPng(const std::string &in, std::string &png, int &pxW, int &pxH);   // any WIC-readable image
bool imageSize(const std::string &data, int &pxW, int &pxH);
bool dibToPng(const std::string &dib, std::string &png, int &pxW, int &pxH);
bool wmfToEmf(const std::string &wmf, std::string &emf, int xExtHimetric = 0, int yExtHimetric = 0);
bool flattenAlpha(const std::string &png, std::string &out);   // transparent PNG -> PNG on white

// text helpers
std::string utf8(const std::wstring &w);
std::wstring wide(const std::string &s);
bool readFile(const std::wstring &path, std::string &out);
bool writeFileAtomic(const std::wstring &path, const std::string &data);

// Heading level 1-9 of a style, by its (language-independent) name "heading N"; 0 if not a heading.
inline int headingLevel(const StyleDef &s) {
    const std::string &n = s.name;
    if (n.size() != 9 || (n[0] != 'h' && n[0] != 'H') || n.compare(1, 7, "eading ") != 0 || n[8] < '1' || n[8] > '9') return 0;
    return n[8] - '0';
}
