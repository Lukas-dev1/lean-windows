# Anteckna

A small, fast Notepad for Windows: one native Win32 exe of about 300 KB, with no installer and no runtime. It starts in
about 60 ms and uses about 3 MB of private memory, and opens files of any size, gigabytes included, in about a tenth of
a second.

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
- **Large files**: files of 8 MB and up open in a streaming view instead of RichEdit. Nothing is loaded up front: the
  file is memory-mapped, edits go into a piece table, and only the rows on screen are laid out. Line numbers are
  counted in the background (the status bar shows the progress). Measured on this machine:

  | File | First screen (from process start) | Private memory | Line count ready | Jump to end | Replace All (1 in 1000 lines) |
  | --- | --- | --- | --- | --- | --- |
  | 100 MB, 1.2 M lines | 100–180 ms | ~3.5 MB | 0.1 s | instant | 0.2 s |
  | 1 GB, 12 M lines | 85–100 ms | ~5 MB | 1.6 s | under 0.4 s | 2.8 s |
  | 3 GB, 37 M lines | 115–125 ms | ~9 MB | 1.5 s | ~30 ms | 3.9 s |

  Searching scans about 1 GB/s for case-sensitive or ASCII text and about 150 MB/s for case-insensitive non-ASCII text
  in UTF-8. Long searches, Replace All and saves show progress and can be cancelled with Esc. Saving streams to a temp
  file; when it replaces the file being shown, the old copy is kept (hidden, deleted on close) so undo still works.
  The view keeps NUL bytes and mixed line endings exactly as they are.
- Open by drag and drop or from the command line. Unsaved-changes prompt. New Window (Ctrl+Shift+N).
  Window position, font, wrap, status bar and theme are remembered.
- Per-monitor DPI aware.

## Not yet supported

- Tabs (several documents in one window), session restore and autosave.
- Colour emoji: they show as boxes (RichEdit) or in black and white (large-file view), because both draw with GDI.
- Regular-expression search.
- Reopening a file with a different encoding. The encoding is always detected.
- Print headers and footers (file name, page numbers).
- Dark theme for dialogs (Find, Go To, Font, Page Setup). They stay light.
- Files under 8 MB: NUL characters are shown and saved as spaces (opening such a file warns about this), and mixed line
  endings are saved in the file's most common style. UTF-16 is always saved with a BOM.
- The large-file view has no screen reader support yet (RichEdit, used below 8 MB, has it), and no IME reconversion.
- In the large-file view, lines longer than 10,000 characters are shown split into rows of at most 10,000 characters
  even with word wrap off; the text itself is not changed.
- Go To Line in a large file waits until the line count is ready (a second or two per few GB).
- Large ANSI files in double-byte code pages (Chinese, Japanese, Korean Windows) are decoded up front, not streamed.
- Copying more than 256 M characters to the clipboard at once.

## Build

Needs Visual Studio 2022 with the C++ desktop tools.

```
build.bat
```

This runs the self-tests (`build\test.exe`) and then builds `build\anteckna.exe`.

| File | What it does |
| --- | --- |
| `src/text.cpp` | Encoding and line-ending detection, decoding and encoding |
| `src/doc.cpp` | Large-file engine: memory-mapped sources, piece table with undo, background line index, search, replace, streaming save |
| `src/bigview.cpp` | Large-file view: only the rows on screen, caret, selection, keyboard, mouse, IME, clipboard, printing |
| `src/test.cpp`, `src/doctest.cpp` | Self-tests: byte-exact round trips for every encoding and line ending, piece table fuzzing against a model, line index, decoders, search, replace |
| `src/main.cpp` | Window, menus, files, find/replace, printing, themes; picks RichEdit or the large-file view |
| `src/anteckna.rc` | Menu, shortcuts, dialogs, icon, version info |
| `src/logo.svg` | Logo source for `anteckna.ico` |
