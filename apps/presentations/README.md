# Bildspel

A fast, lightweight presentation editor for Windows that opens and saves PowerPoint `.pptx` files.
One native exe (C++ / Win32 / Direct2D), no installer, no runtime, no telemetry.

## What it does

- **Opens PowerPoint files faithfully.** Slide masters, layouts, themes (colours, fonts, background
  pictures and gradients), placeholders and inherited text styles, preset and custom shapes, pictures
  (cropped, recoloured, transparent, tiled) and groups are rendered the way PowerPoint draws them. Tables use
  their cell formatting (and an approximation of PowerPoint's default table style); SmartArt is drawn from
  the copy PowerPoint saves with it. Office's cloud fonts (Aptos and friends) are used when Office has
  downloaded them.
- **Saves without losing what it does not edit.** Every part of the package is kept; each shape is
  written by patching its original XML, so animations, transitions, charts, sections, comments,
  hyperlinks and effects survive a round trip. Animations that point at a deleted shape are dropped so
  PowerPoint never has to repair the file.
- **Editing like PowerPoint**
  - Slide thumbnails: click, drag to reorder, right-click menu, Ctrl+M new slide, duplicate, delete, hide.
  - New slide and change layout from the master's layouts; placeholders with "Click to add title" prompts.
  - Select, Shift/Ctrl-click, rubber band; move with smart guides (slide and shape edges and centres),
    resize from eight handles (Shift keeps proportions, Ctrl from the centre), rotate (Shift snaps to 15°),
    line end points, arrow-key nudging.
  - Text editing in place: caret, mouse and keyboard selection, word jumps, bullets and numbering,
    Tab / Shift+Tab list levels, Shift+Enter line breaks, bold / italic / underline / strikethrough,
    font, size, colour, alignment, vertical anchor. Text boxes grow with their text and placeholders shrink
    text that overflows, as PowerPoint's AutoFit does.
  - Shapes gallery, text boxes, pictures (file, drag-and-drop, clipboard), fill and outline with an
    Office-style theme colour picker, outline weight, dashes and arrowheads, z-order, align and distribute,
    rotate and flip, duplicate, cut / copy / paste (also between presentations), slide background colour.
  - Speaker notes pane; undo / redo (200 steps).
- **Slide show** (F5 / Shift+F5): full screen on the window's monitor, skips hidden slides, number + Enter
  jumps, B / W blank the screen, right-click menu, cursor hides itself.
- **Export** the current slide or all slides as PNG.
- Opens `.pptx`, `.ppsx`, `.potx` and `.pptm` and always saves a plain `.pptx` (macros are not kept).

## Not yet supported

Kept in the file but not shown or not editable:

- Animations and transitions are not played in the slide show.
- Charts show as a placeholder box. Tables are drawn but their cells cannot be edited.
- SmartArt is drawn from the copy PowerPoint saves with it and cannot be edited.
- Video and audio show their poster frame only.
- Shadows, glow, reflection, soft edges and 3-D effects are not drawn.
- Vertical text, text columns and WordArt warps are drawn as plain horizontal text.

Not available yet:

- Inserting tables, charts or SmartArt; grouping / ungrouping; editing points; cropping pictures.
- Editing masters and layouts, applying another design, changing the slide size.
- Find and replace, spell check, format painter, comments, clickable hyperlinks in the show.
- Presenter view, printing and PDF export (PNG export works).
- Old binary `.ppt` files.

## Keyboard

| Keys | Action |
| --- | --- |
| Ctrl+N / O / S, F12 | new / open / save / save as |
| Ctrl+M | new slide |
| Ctrl+Z / Ctrl+Y | undo / redo |
| Ctrl+X / C / V, Ctrl+D | cut / copy / paste, duplicate |
| Enter or F2, Esc | edit the selected shape's text, stop editing |
| Tab / Shift+Tab | next / previous object (in text: list level) |
| Arrows (Ctrl: fine) | nudge objects |
| Ctrl+B / I / U, Ctrl+] / [ | bold / italic / underline, larger / smaller text |
| Ctrl+L / E / R / J | align left / center / right / justify |
| Ctrl+Shift+] / [ | bring to front / send to back |
| Page Up / Page Down | previous / next slide |
| F5 / Shift+F5 | slide show from the start / from the current slide |
| Ctrl+Wheel | zoom |

## Build

Needs Visual Studio 2022 with the C++ desktop tools. Run:

```
build.bat
```

It builds and runs `build\test.exe` (editing and round-trip self-test), then builds `build\bildspel.exe`.
`test.exe` also has file tools: `--dump in.pptx`, `--png in.pptx outdir [width]`, `--resave in.pptx out.pptx`.

## Layout

| File | What it holds |
| --- | --- |
| `src/model.h` | presentation model: slides, shapes, text, masters, themes |
| `src/pptx.cpp` | `.pptx` reader / writer and the blank-presentation template |
| `src/text.cpp` | text editing primitives (insert, erase, format ranges) |
| `src/render.cpp` | Direct2D / DirectWrite renderer |
| `src/app.cpp` | document commands, undo, clipboard |
| `src/canvas.cpp` | slide editing view |
| `src/frame.cpp` | main window, thumbnails, notes, toolbar, slide show |
| `src/test.cpp` | self-test and file tools |
| `vendor/` | [miniz](https://github.com/richgel999/miniz) and [pugixml](https://pugixml.org) (MIT) |
