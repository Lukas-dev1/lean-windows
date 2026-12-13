// app.h - application state and the operations the window layer calls.
#pragma once
#include "doc.h"
#include "editor.h"
#include "resource.h"
#include <richedit.h>

struct App {
    HWND frame = nullptr, canvas = nullptr, page = nullptr, re = nullptr;
    HWND fontBox = nullptr, sizeBox = nullptr, styleBox = nullptr;
    Doc doc;                      // styles, page setup and kept .docx parts; content lives in `re`
    std::wstring path;            // empty for a new document
    int format = 0;               // 0 docx, 1 rtf, 2 txt
    int untitled = 1;
    int zoom = 100;
    uint32_t fontColor = 0xFF0000, highlight = 0xFFFF00;
    int pages = 1, page1 = 1, words = 0, selWords = -1;
    bool statsDirty = true;
};
extern App app;

// helpers
int dpiScale(int px);
void frameRefresh();              // toolbar state, title, status
void frameLayout();
void scheduleStats();

// documents (docops.cpp)
void newDocument();
bool openDocument(const std::wstring &path);
bool saveDocument(bool saveAs);
bool confirmClose();
bool isDirty();
std::wstring docTitle();

// formatting (docops.cpp)
void toggleChar(DWORD mask, DWORD effect);
void setCharColor(uint32_t rgb, bool background);
void setFontFace(const std::wstring &face);
void setFontSize(double pt);
void growFont(int dir);
void clearFormatting();
void showFontDialog();
void setAlign(WORD align);
void toggleList(int kind, int suffix);
void changeIndent(int dir);
void setLineSpacing(double lines);
void toggleSpace(bool before);
void applyStyle(int idx);
int styleAtCaret();
int enterAction(int &next);       // 0 default, 1 handled, 2 insert then apply style `next`
void handleTab(bool shift, bool &handled);
void handleBackspace(bool &handled);
bool autoList();                  // "* " or "1. " typed at a paragraph start
bool autoLink();                  // a typed web address becomes a link
void insertPageBreak();
void insertPicture();
void insertTable(int rows, int cols);
void insertLink(const std::wstring &text, const std::wstring &url);
void tableCommand(int cmd);
bool caretInTable();
void pasteSpecial(bool textOnly);
void insertDate();

// find, print, statistics (docops.cpp)
void showFind(bool replace);
void handleFindMessage(LPARAM lp);
void findNext();
void printDocument();
void pageSetup();
void computeStats();
void wordCountDialog();

// dialogs (dialogs.cpp)
void paragraphDialog();
bool tableDialog(int &rows, int &cols);
bool linkDialog(std::wstring &text, std::wstring &url);
extern HWND findDlg;
