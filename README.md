# Anteckna

A small, fast Notepad for Windows. One native Win32 window around a RichEdit control in plain-text mode:
a 250 KB exe with no installer and no runtime. It starts in about 60 ms and uses about 3 MB of private memory.

## Features

- **Encodings**: opens UTF-8, UTF-8 with BOM, UTF-16 LE/BE (with or without BOM) and ANSI (the system code page),
  detected automatically. Saves in any of them, picked under Format > Encoding or in the Save As dialog.
- **Line endings**: Windows (CRLF), Unix (LF) and Macintosh (CR) are detected and kept. They can be converted under
  Format > Line Ending or in the Save As dialog. Unchanged files save back byte for byte.
- **Safe saving**: writes to a temporary file and swaps it in, so a failed save never truncates the original. Warns
  before saving characters that ANSI cannot store.
- **Editing**: multi-level undo and redo, cut/copy/paste as plain text, Time/Date (F5), Ctrl+Backspace deletes a word.
- **Find and Replace** (Ctrl+F, Ctrl+H): match case, whole word, wrap around, up/down. F3 / Shift+F3 find next or
  previous. Replace All is a single undo step.
- **Go To Line** (Ctrl+G).
- **View**: word wrap, font picker, zoom 10–500 % (Ctrl+Plus/Minus/0, Ctrl+wheel), status bar with Ln/Col,
  character count, zoom, line ending and encoding.
- **Themes**: light and dark, following the Windows setting by default (View > Theme). Dark mode covers the title bar,
  menu bar and scroll bars.
- **Printing**: Page Setup (margins, paper) and Print, including printing only the selection.
  `anteckna /p file` prints to the default printer, and `anteckna /pt file "printer"` to a named printer, as in Notepad.
- **Large files**: an 80 MB, one-million-line file opens in about 6 seconds. After that, typing and saving are instant.
- Open by drag and drop or from the command line. Unsaved-changes prompt. New Window (Ctrl+Shift+N).
  Window position, font, wrap, status bar and theme are remembered.
- Per-monitor DPI aware.

## Not yet supported

- Tabs (several documents in one window), session restore and autosave.
- Colour emoji: they show as boxes, because RichEdit draws with GDI.
- Regular-expression search.
- Reopening a file with a different encoding. The encoding is always detected.
- Print headers and footers (file name, page numbers).
- Dark theme for dialogs (Find, Go To, Font, Page Setup). They stay light.
- NUL characters are shown and saved as spaces. Opening such a file warns about this.
- Mixed line endings are saved in the file's most common style. UTF-16 is always saved with a BOM.
- Files over 1 GB.
- In a file with about a million lines, the first jump to the end takes a few seconds while RichEdit lays out the lines.

## Build

Needs Visual Studio 2022 with the C++ desktop tools.

```
build.bat
```

This runs the encoding and line-ending self-test (`build\test.exe`) and then builds `build\anteckna.exe`.

| File | What it does |
| --- | --- |
| `src/text.cpp` | Encoding and line-ending detection, decoding and encoding |
| `src/test.cpp` | Self-test, including byte-exact round trips for every encoding and line ending |
| `src/main.cpp` | Window, editor, files, find/replace, printing, themes |
| `src/anteckna.rc` | Menu, shortcuts, dialogs, icon, version info |
| `src/logo.svg` | Logo source for `anteckna.ico` |
