// model.h - presentation data model shared by the file I/O, renderer and editor.
// Units: positions and sizes are EMU (914400 per inch, 12700 per point); font sizes are 1/100 pt.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

using EMU = int64_t;
const EMU EMU_PT = 12700;

std::string utf8(const std::wstring &w);
std::wstring wide(const std::string &s);

// A colour as written in DrawingML: literal RGB or a theme slot, plus modifiers (lumMod, tint, alpha...).
struct ColorSpec {
    enum Kind : uint8_t { None, Rgb, Scheme } kind = None;
    uint32_t rgb = 0;                                   // 0xRRGGBB
    std::string scheme;                                 // accent1, tx1, bg1, phClr...
    std::vector<std::pair<std::string, int>> mods;      // in file order
    bool set() const { return kind != None; }
    static ColorSpec fromRgb(uint32_t c) { ColorSpec s; s.kind = Rgb; s.rgb = c; return s; }
    static ColorSpec fromScheme(const std::string &n) { ColorSpec s; s.kind = Scheme; s.scheme = n; return s; }
    bool operator==(const ColorSpec &o) const { return kind == o.kind && rgb == o.rgb && scheme == o.scheme && mods == o.mods; }
};

struct Fill {
    enum Kind : uint8_t { Inherit, None, Solid, Grad, Blip, Pattern, Group } kind = Inherit;
    ColorSpec color;                                    // Solid; Pattern foreground
    std::vector<std::pair<int, ColorSpec>> stops;       // Grad: position 0..100000
    int angle = 0;                                      // Grad: 60000ths of a degree
    bool path = false;                                  // Grad: radial/path gradient
    std::string blipRel;                                // Blip: relationship id (slide-scoped)
    std::vector<ColorSpec> duotone;                     // Blip: recolour dark..light
    int alpha = 100000;                                 // Blip: alphaModFix
    bool tile = false;                                  // Blip: tiled rather than stretched
    int tileSx = 100000, tileSy = 100000;
};

struct LineSpec {
    bool present = false;                               // an a:ln element exists
    Fill fill;                                          // Inherit / None / Solid (others kept via raw)
    int w = -1;                                         // EMU, -1 = inherit
    std::string dash;                                   // prstDash, "" = inherit
    std::string head, tail;                             // arrowhead types, "" = none/inherit
};

struct RunProps {
    int sz = 0;                                         // 1/100 pt, 0 = inherit
    int8_t b = -1, i = -1;                              // -1 inherit
    std::string u, strike, cap;                         // "" inherit
    int baseline = 0;                                   // 1/1000 percent (superscript > 0)
    ColorSpec color;
    std::string latin;                                  // typeface, "+mj-lt"/"+mn-lt" theme refs
    std::string raw;                                    // original a:rPr / a:defRPr / a:endParaRPr
};

struct Run {
    enum Kind : uint8_t { Text, Break, Field } kind = Text;
    std::wstring text;                                  // Break = L"\x2028"
    RunProps rp;
    std::string fldId, fldType;
};

struct ParaProps {
    int lvl = 0;
    std::string algn;                                   // "" inherit, l ctr r just dist
    int marL = -1, indent = INT32_MIN;                  // EMU, unset sentinels
    enum Bullet : uint8_t { BuInherit, BuNone, BuChar, BuAuto } bu = BuInherit;
    std::wstring buChar;
    std::string buAuto, buFont;
    int buStart = 1, buSzPct = 0;                       // 1/1000 percent
    ColorSpec buClr;
    int lnSpcPct = 0, lnSpcPts = 0;                     // 1/1000 percent or 1/100 pt; 0 = inherit
    int spcBefPts = -1, spcAftPts = -1, spcBefPct = -1, spcAftPct = -1;
    RunProps defRPr;                                    // list-style level defaults
    bool hasDefRPr = false;
    std::string raw;
};

struct Para {
    ParaProps pp;
    std::vector<Run> runs;
    RunProps endRp;
    std::wstring text() const { std::wstring t; for (auto &r : runs) t += r.text; return t; }
};

struct BodyProps {
    std::string anchor;                                 // "" inherit, t ctr b
    int lIns = -1, tIns = -1, rIns = -1, bIns = -1;
    std::string wrap;                                   // "" inherit, square none
    enum Fit : uint8_t { FitInherit, FitNone, FitNorm, FitShape } fit = FitInherit;
    int fontScale = 100000, lnReduce = 0;
    int rot = 0;
    std::string vert;
    bool anchorCtr = false;
    std::string raw;
};

struct ListStyle {                                      // lvl1pPr..lvl9pPr
    ParaProps lvl[9];
    bool has[9] = {};
};

struct TextBody {
    BodyProps bp;
    ListStyle lst;
    std::vector<Para> paras;
    std::wstring plain() const;                         // paragraphs joined with \n
    bool empty() const { for (auto &p : paras) for (auto &r : p.runs) if (!r.text.empty()) return false; return true; }
};

struct Xfrm {
    EMU x = 0, y = 0, cx = 0, cy = 0;
    int rot = 0;                                        // 60000ths of a degree, clockwise
    bool flipH = false, flipV = false, set = false;
    EMU chx = 0, chy = 0, chcx = 0, chcy = 0;           // group child space
};

struct Rel {
    std::string type;                                   // full relationship type URI
    std::string target;                                 // absolute part name, or URL when external
    bool external = false;
};

struct TableCell {
    TextBody tx;
    Fill fill;
    int gridSpan = 1, rowSpan = 1;
    bool hMerge = false, vMerge = false;
    LineSpec border[4];                                 // L T R B
    int marL = 91440, marR = 91440, marT = 45720, marB = 45720;
    std::string anchor;
};
struct Table {
    std::vector<EMU> cols;
    std::vector<EMU> rowH;
    std::vector<std::vector<TableCell>> rows;
    bool firstRow = false, bandRow = false;
    std::string styleId;
};

struct Shape {
    enum Kind : uint8_t { Sp, Pic, Cxn, Group, Frame, Alt } kind = Sp;
    int id = 0;
    std::string name;
    Xfrm xf;
    std::string geom = "rect";                          // preset geometry
    std::vector<std::pair<std::string, int>> adj;       // avLst guide values
    std::string custGeom;                               // raw a:custGeom when present
    Fill fill;
    LineSpec line;
    int fillRef = -1, lnRef = -1;                       // p:style indexes
    ColorSpec fillRefClr, lnRefClr, fontRefClr;
    std::string fontRef;                                // "major" / "minor"
    bool ph = false, txBox = false;
    std::string phType;                                 // "" = obj
    int phIdx = -1;
    bool hasText = false;
    TextBody text;
    std::string imgRel;                                 // Pic: blip r:embed
    Fill blip;                                          // Pic: the picture's blip fill (recolour, transparency)
    int crop[4] = {};                                   // srcRect l t r b, 1/1000 percent
    std::vector<Shape> kids;                            // Group children (and Alt fallback)
    std::string frameKind;                              // Frame: tbl chart dgm ole
    std::shared_ptr<const Table> table;
    std::string dgmDrawing;                             // Frame/dgm: drawing part with the rendered shapes
    std::string raw;                                    // the element as loaded (or synthesised), patched on save
    std::map<std::string, Rel> rels;                    // relationship ids used inside raw
    bool isLine() const { return kind == Cxn || geom == "line" || geom == "straightConnector1"; }
};

struct Theme {
    uint32_t clr[12] = {0x000000, 0xFFFFFF, 0x44546A, 0xE7E6E6, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72};
    std::string major = "Calibri Light", minor = "Calibri";
    std::vector<Fill> fills, bgFills;                   // fmtScheme fillStyleLst / bgFillStyleLst
    std::vector<LineSpec> lines;
    std::map<std::string, Rel> rels;                    // pictures used by theme fills
};

// Slide master or layout (or notes master).
struct Master {
    std::string part, name, type;
    std::string parent;                                 // layout -> master part
    std::string theme;                                  // master -> theme part
    std::map<std::string, std::string> clrMap;          // bg1 -> lt1 ...; on a layout: override (may be empty)
    std::vector<Shape> shapes;
    Fill bg;
    int bgRef = -1;
    ColorSpec bgRefClr;
    bool showMasterSp = true;
    ListStyle titleStyle, bodyStyle, otherStyle;        // master only
    std::map<std::string, Rel> rels;
    std::vector<std::string> layouts;                   // master: its layouts in order
};

struct Slide {
    std::string part;                                   // empty until first saved
    unsigned sldId = 0;
    std::string layout;
    std::vector<Shape> shapes;
    Fill bg;
    int bgRef = -1;
    ColorSpec bgRefClr;
    bool hasBg = false, bgChanged = false;
    bool showMasterSp = true, hidden = false;
    std::map<std::string, std::string> clrMapOvr;
    std::wstring notes, notesOrig;
    std::string notesPart;
    std::string raw;                                    // the slide XML as loaded (transitions, timing, extLst ride along)
    std::map<std::string, Rel> rels;                    // relationships of the slide part (excluding layout/notes)
    uint64_t version = 0;                               // bumped on every edit; keys thumbnail caches
    int nextId() const;
};

struct Deck {
    std::map<std::string, std::vector<uint8_t>> parts;  // every package part, as loaded
    std::map<std::string, std::string> ctOverride, ctDefault;
    EMU cx = 12192000, cy = 6858000;
    std::vector<std::shared_ptr<Slide>> slides;
    std::map<std::string, std::shared_ptr<Master>> masters, layouts;
    std::map<std::string, Theme> themes;
    std::vector<std::string> masterOrder;
    ListStyle defaultText;
    std::string presPart = "ppt/presentation.xml";
    std::map<std::string, std::string> presSlideRel;    // slide part -> presentation rel id (as loaded)
    int mediaCounter = 0;

    const Master *layoutOf(const Slide &s) const;
    const Master *masterOf(const Master *layout) const;
    const Theme &themeOf(const Master *master) const;
    std::string addMedia(const std::vector<uint8_t> &bytes, const std::string &ext);   // returns part name
};

// ---------------- pptx.cpp ----------------
bool loadPptx(const std::wstring &path, Deck &deck, std::string &err);
bool loadPptxBytes(const std::vector<uint8_t> &bytes, Deck &deck, std::string &err);
bool savePptx(const std::wstring &path, Deck &deck, std::string &err);
bool savePptxBytes(Deck &deck, std::vector<uint8_t> &out, std::string &err);
void newDeck(Deck &deck);
std::shared_ptr<Slide> slideFromLayout(const Deck &deck, const std::string &layoutPart);
Shape makeShape(const std::string &geom, EMU x, EMU y, EMU cx, EMU cy, int id);
Shape makeTextBox(EMU x, EMU y, EMU cx, EMU cy, int id, bool wrap);
Shape makePicture(const std::string &part, EMU x, EMU y, EMU cx, EMU cy, int id, const std::wstring &name);
void applyLayout(const Deck &deck, Slide &s, const std::string &layoutPart);
const Shape *findPh(const std::vector<Shape> &shapes, const Shape &s, bool inMaster);
Xfrm effXfrm(const Deck &deck, const Slide &slide, const Shape &s);
std::wstring notesFromXml(const std::string &xml);
std::string relativeTarget(const std::string &fromPart, const std::string &toPart);
std::string resolveTarget(const std::string &fromPart, const std::string &target);
const std::string &layoutName(const Deck &deck, const std::string &part);

// relationship type URIs
extern const char *const REL_IMAGE, *const REL_SLIDE, *const REL_LAYOUT, *const REL_MASTER, *const REL_THEME, *const REL_NOTES, *const REL_NOTESMASTER;

// ---------------- text.cpp: editing operations on a text body ----------------
struct TextPos {
    int para = 0, off = 0;                              // offset in the paragraph's concatenated run text
    bool operator==(const TextPos &o) const { return para == o.para && off == o.off; }
    bool operator!=(const TextPos &o) const { return !(*this == o); }
    bool operator<(const TextPos &o) const { return para < o.para || (para == o.para && off < o.off); }
};
TextPos textEnd(const TextBody &t);
TextPos insertText(TextBody &t, TextPos p, const std::wstring &s, const RunProps *props);   // "\n" splits paragraphs
TextPos eraseText(TextBody &t, TextPos a, TextPos b);
std::wstring textRange(const TextBody &t, TextPos a, TextPos b);
const RunProps &propsAt(const TextBody &t, TextPos p);                                      // props a typed char would get
void editRunProps(TextBody &t, TextPos a, TextPos b, const std::function<void(RunProps &)> &fn);
void normalizeRuns(Para &p);
void setPlainText(TextBody &t, const std::wstring &s);
int wordBoundary(const std::wstring &s, int off, int dir);
