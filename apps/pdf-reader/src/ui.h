// Dokvy UI: shared declarations between the frame (main.cpp), the page view (view.cpp) and signatures (sign.cpp).
#pragma once
#include "app.h"
#include <algorithm>
#include <objidl.h>
namespace Gdiplus {
using std::max;
using std::min;
}  // gdiplus.h expects min/max, which NOMINMAX removes
#include <gdiplus.h>
#include "resource.h"

extern HINSTANCE g_inst;
extern HWND g_main, g_view, g_side;
extern UINT g_dpi;
extern bool g_dark;
inline int S(int v) { return MulDiv(v, (int)g_dpi, 96); }

struct Theme {
    COLORREF bg, bar, text, dim, hot, press, accent, border, canvas;
};
extern Theme T;
extern HFONT g_font;

// ---- frame (main.cpp)
void uiUpdate();              // refresh title, toolbar state, page number, zoom text
void sideRebuild();           // the document changed: rebuild thumbnails and outline
void sideInvalidate();        // thumbnails need repainting (current page, new thumbnails)
std::vector<int> sideSelection();  // selected pages in the thumbnail list (at least the current page)
void sideSelect(int page);
bool askPassword(HWND owner, const std::wstring& file, bool retry, std::string& pw);
void setStatus(const std::wstring& s);
void centerOnOwner(HWND dlg);  // dialogs open over the window, not the middle of the screen  // short message in the search area (e.g. "3 of 12")

// ---- page view (view.cpp)
enum Tool { TOOL_SELECT, TOOL_HIGHLIGHT, TOOL_INK, TOOL_TEXT, TOOL_PLACE };
enum Fit { FIT_NONE, FIT_WIDTH, FIT_PAGE };
extern Doc g_doc;
extern bool g_dirty;
extern Tool g_tool;
extern COLORREF g_inkColor;

void viewRegister();
bool viewOpen(const std::wstring& path);
void viewAdoptNew(FPDF_DOCUMENT doc);     // a new, unsaved document (combined files, pictures)
void viewClose();
bool viewSave(bool saveAs);
bool viewConfirmClose();                  // asks to save unsaved changes; false = cancel
bool viewHasDoc();
int viewPageCount();
int viewCurrentPage();
void viewGoTo(int page);
double viewZoom();
int viewFit();
void viewSetZoom(double z, int fit);
void viewZoomStep(int dir);
void viewSetTool(Tool t);
void viewPlace(std::shared_ptr<const Art> art);  // attach artwork to the pointer; the next click places it
void viewPlaceText(const std::wstring& text);
bool viewCanUndo();
bool viewCanRedo();
void viewUndo();
void viewRedo();
bool viewHasSelection();
void viewCopy();
void viewSelectAll();
void viewDeleteSelected();
void viewHighlightSelection();
void viewFind(const std::wstring& q, int dir);  // dir: +1 next, -1 previous, 0 new search from the current page
void viewFindClose();
bool viewWantsKeys();  // a form field or the text box has the keyboard
void viewRotatePages(const std::vector<int>& pages, int quarter);
void viewDeletePages(const std::vector<int>& pages);
void viewMovePages(const std::vector<int>& pages, int dest);
void viewInsertFile(const std::wstring& path, int index);
bool viewExtractPages(const std::vector<int>& pages, const std::wstring& path);
void viewPrint();
bool printToPrinter(const std::wstring& printer, const std::wstring& file, const std::wstring& output);
std::wstring viewTitle();
void viewThemeChanged();
void viewDpiChanged();
HBITMAP viewThumb(int page, int width, int& height);  // nullptr = not rendered yet (queued)
void viewProperties();

// drawing helpers shared with the signature dialog and menus
void drawArt(Gdiplus::Graphics& g, const Art& a, COLORREF color, const Mat& m);

// ---- signatures (sign.cpp)
const std::vector<std::shared_ptr<Art>>& savedSignatures();
void deleteSignature(size_t i);
std::shared_ptr<Art> signatureDialog(HWND owner);
