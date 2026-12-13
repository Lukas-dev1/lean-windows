// app.h - application state and commands shared by the window code.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "model.h"
#include "resource.h"
#include <functional>
#include <optional>

struct View {
    int r = 0, c = 0;     // active cell
    Rect sel;             // selection (contains the active cell)
    int top = 0, left = 0;   // first scrolled row / column (>= frozen ones)
};

struct UndoRec {
    int kind = 0;   // 0 cells, 1 cells + sheet layout, 2 whole workbook
    int sheet = 0, active = 0;
    View view;
    std::vector<Rect> rects;                       // areas whose cells are restored
    std::vector<std::pair<uint64_t, Cell>> cells;  // cells that existed inside rects
    Sheet layout;            // kind 1: the sheet without its cells
    std::vector<Sheet> all;  // kind 2
};

struct Clip {
    bool valid = false, cut = false;
    int sheet = 0;
    Rect src;
    std::vector<std::pair<uint64_t, Cell>> cells;   // keyed relative to src top-left
    DWORD seq = 0;                                   // clipboard sequence after our copy
};

struct App {
    Workbook wb;
    int cur = 0;
    std::vector<View> views;
    std::wstring path;
    bool dirty = false, isCsv = false, gridlines = true;
    char delim = ',';
    int zoom = 100;
    std::vector<UndoRec> undo, redo;
    Clip clip;
    HWND frame = 0, grid = 0, cellEdit = 0, formulaEdit = 0, nameBox = 0, fontBox = 0, sizeBox = 0;
    HINSTANCE inst = 0;
    bool editing = false, enterMode = false, syncing = false;
    uint32_t fillColor = 0xFFFF00, fontColor = 0xC00000;
};
extern App app;

// state helpers
inline Sheet &sheet() { return app.wb.sheets[app.cur]; }
inline View &view() { return app.views[app.cur]; }
const Style &styleAt(int r, int c);
std::wstring wide(const std::string &s);
std::string utf8(const std::wstring &w);
int dpiScale(int v);              // v * dpi / 96
double cellScale();               // dpi and zoom

// commands (app.cpp)
void newWorkbook();
bool openFile(const std::wstring &path);
bool saveFile();
bool saveAs();
bool confirmClose();
void changed();                   // after any edit: recalc, mark dirty, refresh
void refresh();                   // repaint grid, formula bar, toolbar state, status
void updateTitle();
void beginUndo(int kind, const std::vector<Rect> &rects = {});
void doUndo();
void doRedo();
void setInput(int r, int c, const std::string &text);
void setInputRange(const Rect &rc, const std::string &text);   // Ctrl+Enter
void applyStyle(const std::function<void(Style &)> &fn);
void applyStyleAt(const std::function<void(Style &, int r, int c)> &fn);   // per-position (borders)
void clearSelection(int what);    // 0 contents, 1 formats, 2 all
void copySelection(bool cut);
void pasteClipboard(int mode);    // 0 all, 1 values, 2 formats
void fillSelection(bool down);
void autoFill(const Rect &src, const Rect &dst);
void insertDelete(bool rows, bool insert);
void sortSelection(bool asc);
void toggleMerge();
void toggleFreeze();
void autoSum();
void hideSelection(bool rows, bool hide);
void setColWidth(double px, bool autofit);
void setRowHeight(double px, bool autofit);
void addSheet();
void deleteSheet(int i);
bool renameSheet(int i, const std::string &name);
void activateSheet(int i);
void selectRange(const Rect &r, int activeR, int activeC);
bool goToReference(std::string ref);
std::string editTextFor(int r, int c);   // what the formula bar shows
std::string displayText(int r, int c, int maxChars = 11);
bool findNext(const std::string &what, bool matchCase, bool whole, bool inFormulas, bool backwards = false);
int replaceAll(const std::string &what, const std::string &with, bool matchCase, bool whole);
bool replaceOne(const std::string &what, const std::string &with, bool matchCase, bool whole);
void showLostFeatures();

// grid.cpp
int measureText(const Style &st, const std::string &text);   // width in sheet pixels (100% zoom)
void registerGrid();
void gridEnsureVisible(int r, int c);
void gridStartEdit(const std::wstring &text, bool enterMode, bool fromFormulaBar = false);
bool gridCommitEdit(int dr, int dc, bool allSelected = false);
void gridCancelEdit();
void gridLayoutEdit();
void gridUpdateScroll();
void gridZoom(int zoom);
void gridEditInsert(const std::wstring &text);
void gridSubclassEdit(HWND edit);          // Enter/Esc/Tab handling for the formula bar
void gridSyncEdits(HWND from);

// frame.cpp
void frameRefresh();              // toolbar / formula bar / tabs / status
void frameRenameTab(int i);
std::string localeCurrencyFormat(int decimals);
std::string localeDateFormat();
void ensureFontList();

// dialogs.cpp
extern HWND g_findDlg;   // modeless Find / Replace, for IsDialogMessage
void showFindDialog(bool replace);
void showGotoDialog();
void showFormatDialog();
bool askNumber(const wchar_t *title, const wchar_t *label, double &value);
