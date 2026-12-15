# Dokvy

A light, native PDF reader for Windows: read, search, fill in forms and sign. It starts in about 0.1-0.2 seconds and uses around
10 MB of memory for an ordinary document. You don't need a browser to open a PDF.

Dokvy is plain C++ and Win32. PDF parsing, rendering and writing come from [PDFium](https://pdfium.googlesource.com/pdfium/),
the same engine that Chrome and Edge use.

## Features

**Reading**
- Smooth scrolling through all pages, rendered in tiles in the background (a 300-page file opens instantly)
- Zoom with Ctrl+wheel, Ctrl+Plus/Minus, presets, fit width (Ctrl+0), fit page (Ctrl+2) and actual size (Ctrl+1)
- Sidebar with page thumbnails and the document outline (bookmarks), F4 to toggle
- Text selection (drag, double-click for a word, Shift+click to extend) and copy
- Find in document (Ctrl+F, Enter / F3 / Shift+F3) with every hit highlighted and an "n of N" count
- Links inside the document and to the web (web links ask before opening)
- Password-protected PDFs
- Printing with the Windows print dialog. Form fields and annotations print as they look on screen.
- Light and dark theme that follows Windows (or set it under View)

**Fill & sign**
- Fill in PDF forms: text fields, check boxes, radio buttons, lists. Tab moves to the next field.
- Signatures: draw one with the mouse or pen, type your name in a handwriting font, or use a picture of your
  signature. Dokvy can make a photo's light paper background transparent. Saved signatures are offered in the
  Sign menu next time.
- Add text, today's date, check marks and cross marks anywhere on a page
- Highlight text and draw freehand (ink)
- Everything you place can be moved, resized from a corner, recoloured or deleted until you save, with undo/redo

**Pages**
- Rotate, delete, move up/down or drag pages in the sidebar to reorder them (multi-select with Ctrl/Shift)
- Insert pages from another PDF or from pictures, and save selected pages as a new PDF
- Combine several PDFs and pictures into one PDF, or create a PDF from pictures (A4, the photo's EXIF rotation applied)
- Drop PDFs or pictures on the window

**Saving keeps the original intact**
Dokvy saves changes as an *incremental update*: the bytes of the original file stay exactly as they were, and the
changes are appended after them. Digitally signed revisions therefore stay verifiable, encrypted files stay encrypted,
and other readers (Edge, Acrobat, Windows' own PDF engine) show the result. Saving writes a temporary file and then
replaces the original, so a failed save never leaves a half-written PDF.

## Keyboard

| Keys | Action |
| --- | --- |
| Ctrl+O, Ctrl+S, Ctrl+Shift+S, Ctrl+P, Ctrl+W | Open, save, save as, print, close |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| Ctrl+F, F3, Shift+F3, Esc | Find, next, previous, close search |
| Ctrl+G | Go to page |
| Ctrl+Plus, Ctrl+Minus, Ctrl+0, Ctrl+1, Ctrl+2 | Zoom in, zoom out, fit width, actual size, fit page |
| Ctrl+Shift+Plus, Ctrl+Shift+Minus | Rotate page clockwise, counterclockwise |
| Delete | Delete the selected item (or the selected pages in the sidebar) |
| Arrow keys | Scroll, or nudge the selected item (Shift: 10 pt) |
| F4 | Show or hide the sidebar |
| Alt | Open the menu |

Command line: `dokvy file.pdf` opens a file. `dokvy /pt "printer" file.pdf [output]` prints without showing a window.

## Not supported yet

- Real digital signatures (certificate-based). Dokvy's signatures are visible signatures, like Edge's and Acrobat
  Reader's "Fill & Sign". Files that already carry digital signatures keep them valid, because saves are incremental.
- Editing the existing text or pictures of a PDF.
- Comments/sticky notes, shapes, stamps, underline/strikeout, and editing existing annotations from other programs
  (they are shown and kept).
- Placed items become part of the page when you save; after that they can no longer be moved.
- JavaScript in forms (calculated fields, format scripts) and XFA forms. Plain AcroForms work.
- Two-page view, presentation mode, reading aloud.
- Text added with "Add text" uses Helvetica/Arial; scripts that Arial doesn't cover (for example Chinese) won't show.
- Dialogs stay light in dark mode.
- Files over 4 GB.

## Build

Needs Visual Studio 2022 (or the Build Tools) with the C++ workload.

```
build.bat
```

This builds and runs the self-test (`build\test.exe`), then builds `build\dokvy.exe`. `dokvy.exe` needs `pdfium.dll`
next to it; the build copies it into `build\`.

## Files

| Path | What |
| --- | --- |
| `src/app.h`, `src/doc.cpp` | Document core: open/save (incremental, atomic), writing signatures/text/marks/ink/highlights into the PDF, pictures to PDF, signature artwork, xref check |
| `src/test.cpp` | Self-test for the core |
| `src/ui.h`, `src/main.cpp` | Window, toolbar, sidebar, menus, settings |
| `src/view.cpp` | Page view: tiled rendering, zoom, selection, search, forms, placing items, undo, page tools, printing |
| `src/sign.cpp` | Signature dialog and saved signatures (`%APPDATA%\Dokvy\Signatures`) |
| `vendor/pdfium` | PDFium 161.0.8206 binaries and headers from [pdfium-binaries](https://github.com/bblanchon/pdfium-binaries) (BSD/Apache licences in `vendor/pdfium/LICENSE` and `licenses/`) |
