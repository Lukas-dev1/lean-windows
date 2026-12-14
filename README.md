# Klipp

A small, fast screenshot tool for Windows: a native replacement for Snipping Tool.
One 360 KB exe, no installer and no runtime, about 2 MB of memory while idle.

## Features

- **Capture modes**: rectangle, window, full screen (all monitors) and freeform.
  The screen is frozen when you start, so menus and tooltips stay put.
  The selection shows its size in pixels. Hold Shift for a square.
- **Delay**: none, 3, 5 or 10 seconds.
- **Multi-monitor and mixed DPI**: captures are in real screen pixels on every monitor, whatever its scaling.
- **Mark-up**:
  - pen, highlighter, arrow (Shift snaps to 45 degrees), rectangle (Shift for a square), text, pixelate and crop
  - 8 colours and 3 thicknesses, remembered per tool
  - undo / redo
- **Pixelate** hides passwords and personal details. It averages blocks of pixels, so the original can't be recovered from the saved picture (a blur can sometimes be reversed).
- **Output**:
  - copy (PNG and bitmap on the clipboard, so transparency survives where apps support it)
  - save as PNG or JPEG
  - optionally copy and/or save every capture automatically, to Pictures\Screenshots or a folder you choose
- **Mark up any picture**: open (Ctrl+O), drop a file on the window, or pass it on the command line.
- **Zoom**: fit, 100 %, Ctrl+wheel around the cursor, scroll bars.
- **Optional background mode** (off by default):
  - a notification-area icon that takes a screenshot on click
  - a capture shortcut: Print Screen, Ctrl+Print Screen or Ctrl+Shift+S
- **Theme**: light and dark, following the Windows app theme. Per-monitor DPI aware.

## Keys

| Key | Action |
| --- | --- |
| Ctrl+N | New screenshot (current mode and delay) |
| Esc / right-click | Cancel the capture |
| P, H, A, R, T, B, C | Pen, highlighter, arrow, rectangle, text, pixelate (blur), crop |
| Ctrl+Z / Ctrl+Y | Undo / redo |
| Ctrl+C / Ctrl+S | Copy / save as |
| Ctrl+O | Open a picture |
| Ctrl+0 / Ctrl+1 / Ctrl+wheel | Zoom to fit / actual size / zoom |
| Enter / Shift+Enter | Finish text / new line in text |

## Command line

```
klipp                     open the window
klipp /rect               capture right away (also /window, /full, /free)
klipp /rect /delay 5      ...after 5 seconds
klipp picture.png         open a picture to mark it up
```

A second `klipp` hands its command line to the one already running.
This lets a shortcut or hotkey tool start captures.

## Not supported yet

- **Capture**:
  - screen recording (video)
  - the mouse pointer in captures
  - HDR displays (captures can look washed out)
  - DRM-protected video, which comes out black, as in every screenshot tool
- **Window mode**: picks whole top-level windows only, not single controls.
- **Mark-up**:
  - drawn shapes can't be selected, moved or re-edited afterwards; use undo
  - no eraser
  - only pixelate, no blur
- **Files**:
  - opens PNG, JPEG, BMP, GIF (first frame) and TIFF; no WebP, HEIC or AVIF
  - JPEG quality is fixed at 95
- **Not available**:
  - text recognition (OCR)
  - printing and sharing
  - starting with Windows (put a shortcut in the Startup folder for that)
  - other shortcut keys than the three offered
- **Theme**: menus and the settings dialog stay light in dark mode.

## Build

Needs Visual Studio 2022 with the C++ desktop tools.

```
build.bat
```

This builds and runs the self-test (`build\test.exe`), then builds `build\klipp.exe`.

## Files

| File | What it does |
| --- | --- |
| `src/logic.*` | Pure helpers: rectangles, DPI scaling, monitor/window hit tests, zoom steps, arrow geometry, crop, pixelate, freeform cut, clipboard DIB, file names |
| `src/test.cpp` | Self-test for `logic.*` |
| `src/capture.cpp` | Screen grab, window list, the full-screen selection overlay |
| `src/main.cpp` | Main window, toolbar, mark-up canvas, saving, clipboard, settings, tray, hotkey |
| `src/klipp.rc`, `resource.h`, `klipp.manifest` | Shortcuts, settings dialog, version info, DPI awareness |
| `src/logo.svg`, `klipp.ico` | App icon |
