// app.h - application state and the editing commands shared by the windows.
#pragma once
#include "model.h"
#include "render.h"
#include "resource.h"
#include <windows.h>

struct Snapshot {
    std::vector<std::shared_ptr<Slide>> slides;
    int cur = 0;
    std::vector<int> sel;
};

enum class Tool { Select, TextBox, Shape };

struct App {
    HINSTANCE inst = nullptr;
    HWND frame = nullptr, canvas = nullptr, thumbs = nullptr, notes = nullptr, fontBox = nullptr, sizeBox = nullptr;
    Deck deck;
    std::wstring path;
    bool dirty = false;
    int cur = 0;                          // current slide
    std::vector<int> sel;                 // selected shapes on the current slide (indices)
    // text editing inside one shape
    int edit = -1;
    TextPos caret, anchor;
    float caretX = -1;                    // remembered x for up/down movement
    RunProps pending;                     // formatting chosen with an empty selection, applied to the next typed text
    bool hasPending = false;
    // undo
    std::vector<Snapshot> undo, redo;
    int lastUndoKind = 0;                 // consecutive edits of the same kind (typing) share one undo step
    // tools
    Tool tool = Tool::Select;
    std::string toolGeom = "rect";
    ColorSpec fillColor = ColorSpec::fromScheme("accent1"), lineColor = ColorSpec::fromScheme("tx1"), fontColor = ColorSpec::fromRgb(0xC00000);
    float zoom = 0;                       // 0 = fit to window, else pixels per point
    bool notesVisible = true;
    bool notesUndoPushed = false;
};
extern App app;

enum { UNDO_PLAIN = 0, UNDO_TYPING = 1, UNDO_DELETE = 2, UNDO_NOTES = 3, UNDO_NUDGE = 4 };

int dpiScale(int v);
Slide &slide();                           // current slide, read-only use
Slide &mutSlide();                        // current slide, about to change (copy-on-write for undo)
void pushUndo(int kind = UNDO_PLAIN);
void doUndo();
void doRedo();
void refresh(bool thumbsToo = true);      // repaint views, toolbar state and title
void setDirty();
void selectSlide(int i);
void exitTextEdit();
void enterTextEdit(int shape, bool selectAll);

// files
void newPresentation();
bool openFile(const std::wstring &path);
bool saveFile();
bool saveAs();
bool confirmClose();
void exportPng(bool all);

// slides
void newSlide(const std::string &layout);   // empty = same layout as the current slide
void duplicateSlide();
void deleteSlide();
void moveSlide(int from, int to);
void toggleHideSlide();
void setLayout(const std::string &layout);
std::vector<std::string> layoutList();     // layouts of the current slide's master
void setBackground(const ColorSpec &c, bool all);

// shapes
void insertShape(const std::string &geom, EMU x, EMU y, EMU cx, EMU cy);
void insertTextBox(EMU x, EMU y, EMU cx, EMU cy, bool wrap);
void insertPictureFile();
bool insertPictureBytes(const std::vector<uint8_t> &bytes, const std::string &ext, const std::wstring &name);
void deleteSelection();
void duplicateSelection();
void copySelection(bool cut);
void paste();
void arrange(int cmd);
void rotateFlip(int cmd);
void alignShapes(int cmd);                  // CM_OBJ_* and CM_DIST_*: to each other, or to the slide for one shape
void setFill(const ColorSpec *c);           // nullptr = no fill
void setLine(const ColorSpec *c);           // nullptr = no line
void setLineWidth(int emu);
void setLineStyle(const char *dash, const char *head, const char *tail);   // nullptr leaves that part alone
void autoFit(Slide &s, Shape &sh);

// text formatting: applies to the selected text while editing, otherwise to all text in the selected shapes
void formatRuns(const std::function<void(RunProps &)> &fn);
void formatParas(const std::function<void(ParaProps &)> &fn);
void setAnchor(const char *a);
RunProps currentRunProps();                 // effective formatting at the caret / first selected shape
ParaProps currentParaProps();
bool insertTyped(const std::wstring &text);

// canvas.cpp
void registerCanvas();
void canvasZoom(float z);                   // 0 = fit
float canvasScale();
void canvasEnsureCaret();
void canvasCancelDrag();

// frame.cpp
void frameRefresh();
void thumbsInvalidate(bool scrollToCurrent);
void startSlideShow(int from);
void ensureFontList();
bool pickColor(HWND owner, POINT at, ColorSpec &out, bool &none, const wchar_t *noneLabel);
