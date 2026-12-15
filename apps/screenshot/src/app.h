// app.h - declarations shared by main.cpp (window, editor) and capture.cpp (screen grab, overlay).
#pragma once
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include "logic.h"

enum { MODE_RECT, MODE_WINDOW, MODE_FULL, MODE_FREE, MODE_COUNT };

// A frozen copy of the whole virtual screen (or a test picture standing in for it).
struct Frame {
    HBITMAP bmp = nullptr;
    uint32_t *bits = nullptr;  // premultiplied BGRA, top-down, alpha forced to 255
    int w = 0, h = 0;
    Rc origin;                 // where the frame sits in virtual-screen coordinates
};

struct Captured {
    Picture img;
    Rc screen;  // the captured area in virtual-screen coordinates (picks the monitor for the editor)
};

#define WM_APP_CAPTURED (WM_APP + 1)  // overlay -> main window; lParam = Captured* or nullptr (cancelled)

HBITMAP makeDib(int w, int h, uint32_t **bits);  // top-down 32-bit DIB section
bool grabScreen(Frame &f);                       // copy the virtual screen
bool frameFromImage(Frame &f, const Picture &img);
void freeFrame(Frame &f);
std::vector<Rc> monitorRects();
std::vector<Rc> listWindows(const Rc &bounds);  // visible top-level windows, topmost first
// Shows the full-screen selection overlay; posts WM_APP_CAPTURED to owner when done.
// test = true keeps it off-screen and never activates it (for automated checks).
HWND startOverlay(HWND owner, Frame frame, std::vector<Rc> windows, int mode, bool test);
int monitorDpi(const Rc &r);

extern const wchar_t *const MODE_NAMES[MODE_COUNT];
