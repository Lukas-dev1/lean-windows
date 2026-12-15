// The text view used for large files: draws only the rows on screen, straight from a Doc.
#pragma once
#include <windows.h>
#include <string>
#include "doc.h"

#define VN_SELCHANGE 0x7001  // WM_COMMAND notification: caret or selection moved (EN_CHANGE: text changed)

struct ViewLook {
    std::wstring face = L"Consolas";
    int size10 = 110, weight = FW_NORMAL, zoom = 100;
    bool italic = false, wrap = true, dark = false;
};

namespace bigview {
HWND create(HWND parent, int id);
void setDoc(Doc* d);  // nullptr detaches; resets caret and scroll position
void setLook(const ViewLook& look, UINT dpi);
void setEol(const wchar_t* eol);  // what Enter and pasted line breaks become
void refresh();                   // the document changed outside the view

Pos caret();
Pos anchor();
void select(Pos anchor, Pos caret);  // and scroll it into view
void replaceSelection(const std::wstring& s);
void undo();
void redo();
void cut();
void copy();
void paste();
void clear();
void selectAll();

// prints [a, b) on a printer DC already inside StartDoc; margins are in twips
bool print(HDC dc, const RECT& margins, Pos a, Pos b);
}  // namespace bigview
