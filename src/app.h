// Dokvy: shared types and the document core (doc.cpp), used by the UI and the self-test.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <memory>
#include <string>
#include <vector>
#include "fpdfview.h"
#include "fpdf_annot.h"
#include "fpdf_doc.h"
#include "fpdf_edit.h"
#include "fpdf_formfill.h"
#include "fpdf_ppo.h"
#include "fpdf_save.h"
#include "fpdf_text.h"

struct Pt {
    float x, y;
};

// 2D affine matrix in PDF convention: x' = a x + c y + e, y' = b x + d y + f
struct Mat {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};
Mat matMul(const Mat& m, const Mat& n);  // apply m first, then n
Mat matInv(const Mat& m);
void matApply(const Mat& m, double x, double y, double& ox, double& oy);
inline Mat matTranslate(double x, double y) { return {1, 0, 0, 1, x, y}; }
inline Mat matScale(double sx, double sy) { return {sx, 0, 0, sy, 0, 0}; }

// Vector artwork (signatures, check marks). Coordinates in pt, y down, inside 0..w x 0..h.
struct Seg {
    char op;  // 'M' 'L' 'C' (three points) 'Z'
    float x[3], y[3];
};
struct Shape {
    std::vector<Seg> segs;
    bool fill = false;  // filled with the nonzero rule, else stroked with round caps
    float width = 1;
};
struct Art {
    float w = 0, h = 0;
    std::vector<Shape> shapes;
    int iw = 0, ih = 0;       // or an image: straight-alpha BGRA, iw x ih
    std::vector<BYTE> bgra;
    COLORREF color = RGB(0, 0, 0);
    bool isImage() const { return iw > 0; }
};
std::shared_ptr<Art> artCheck();
std::shared_ptr<Art> artCross();
// Smoothed pen strokes (points in any unit, scaled by `scale` to pt) -> Art
std::shared_ptr<Art> artFromStrokes(const std::vector<std::vector<Pt>>& strokes, float scale, float penWidth, COLORREF color);
std::shared_ptr<Art> artFromText(const std::wstring& text, const std::wstring& font, COLORREF color);
// Image file -> Art, optionally turning a light background transparent; nullptr on failure
std::shared_ptr<Art> artFromImage(const std::wstring& file, bool removeBackground);
std::string artSerialize(const Art& a);
std::shared_ptr<Art> artParse(const std::string& s);

// Something the user placed on a page that is not yet written into the PDF.
enum ItemKind { IK_ART, IK_TEXT, IK_INK, IK_HIGHLIGHT };
struct Item {
    ItemKind kind = IK_ART;
    int page = 0;
    Mat m;              // content box (0..w x 0..h, pt, y down) -> page user space
    double w = 0, h = 0;
    std::shared_ptr<const Art> art;                // IK_ART
    std::wstring text;                             // IK_TEXT, lines split by '\n'
    double size = 12;                              // IK_TEXT font size
    std::vector<std::vector<Pt>> strokes;      // IK_INK, content coordinates
    float width = 2;                               // IK_INK pen width (content units)
    std::vector<FS_RECTF> rects;                   // IK_HIGHLIGHT, user space
    COLORREF color = RGB(0, 0, 0);
};
// Text metrics shared by the on-screen preview and the written PDF (Helvetica/Arial)
constexpr double kAscent = 0.905, kLineGap = 1.15;
void textMeasure(Item& it);  // sets w/h of a text item from its text and size

// Page "visual" space (pt, origin top-left of the page as displayed, rotation applied) -> user space
Mat pageVisualToUser(FPDF_PAGE page);
// Write items into the document as page content (art, text) and annotations (ink, highlight)
bool applyItems(FPDF_DOCUMENT doc, const std::vector<Item>& items);

// Open documents
struct Doc {
    FPDF_DOCUMENT doc = nullptr;
    HANDLE file = INVALID_HANDLE_VALUE;
    FPDF_FILEACCESS access{};
    std::shared_ptr<std::vector<char>> mem;  // set when loaded from memory
    std::wstring path;                       // empty for a new, unsaved document
    std::string password;
    bool canIncremental = false;
};
// Returns FPDF_ERR_SUCCESS or an FPDF_ERR_* code (FPDF_ERR_PASSWORD when a password is needed)
unsigned long docOpenFile(Doc& d, const std::wstring& path, const std::string& password);
unsigned long docOpenMem(Doc& d, std::shared_ptr<std::vector<char>> mem, const std::string& password);
void docClose(Doc& d);
std::vector<char> docToMem(FPDF_DOCUMENT doc, int flags);
// Writes the document to `path` through a temporary file in the same folder that then replaces it.
bool docWriteFile(FPDF_DOCUMENT doc, int flags, const std::wstring& path, std::wstring& err);
std::wstring errText(unsigned long fpdfErr);

FPDF_DOCUMENT imagesToPdf(const std::vector<std::wstring>& files, std::wstring& err);
bool appendImagePage(FPDF_DOCUMENT doc, const std::wstring& file, int index);
bool isImageFile(const std::wstring& path);

// Checks the cross-reference chain of a saved file: every in-use entry must point at "n g obj".
bool checkXref(const std::vector<char>& pdf, std::string& why);

std::string toUtf8(const std::wstring& w);
std::wstring fromUtf8(const std::string& s);
std::wstring fromUtf16(const unsigned short* p, size_t n);
std::wstring todayText();
