# Skrivark

A fast, lightweight word processor for Windows that opens and saves Word documents (`.docx`),
Rich Text (`.rtf`) and plain text. One small native executable, no installer, no runtime.

- Starts in a fraction of a second and uses a few megabytes of memory.
- Shows documents the way Word does: styles, theme fonts, numbering, table styles and
  "contextual spacing" are resolved to exactly the formatting Word applies.
- Saves files Word opens without complaint, keeping everything Skrivark does not edit
  (styles, theme, settings, headers, footers...) byte for byte.

## Features

**Files**
- Open and save `.docx`, `.rtf` and `.txt` (UTF-8, UTF-16 and ANSI text are detected).
- New documents use Word's default look (Calibri 11, 1.08 line spacing, Word's heading styles).
- A warning lists anything in a document Skrivark can't keep, before you save over it.
- Print (with the page size and margins of the document) and Page Setup; "Microsoft Print to PDF"
  makes PDFs.
- Drag a file onto the window or pass it on the command line. Opening a file while a document is
  being edited opens a new window, like Word.

**Text**
- Font, size, bold, italic, underline, strikethrough, subscript, superscript, font color and
  highlight; grow/shrink font; the Font dialog; Clear All Formatting.
- With no selection, formatting applies to the word around the cursor, like Word.
- Paragraph alignment, indents, spacing before/after, line spacing, keep with next, keep lines
  together, page break before (Paragraph dialog).
- Paragraph styles: Normal, No Spacing, Heading 1-4, Title, Subtitle, Quote, Intense Quote,
  List Paragraph, plus every paragraph style of an opened document. Enter after a heading
  continues in Normal.
- Bullets and numbering (1. 1) a. a) A. i. I.), Tab / Shift+Tab to change the level,
  Enter on an empty item ends the list, Backspace removes the bullet. Typing `* `, `- `, `1. `
  or `a) ` at the start of a paragraph starts a list.
- Hyperlinks (Ctrl+K); typed web addresses become links; Ctrl+click follows a link.
- Pictures (PNG, JPEG, GIF, BMP, TIFF, ICO; pasted screenshots become PNG).
- Tables: insert, type with Tab between cells, insert or delete rows and columns, delete table;
  merged cells, borders and shading from Word documents are kept.
- Page breaks (Ctrl+Enter), today's date (Alt+Shift+D).
- Find, Replace and Replace All; spell checking (red squiggles) through Windows.
- Page, word and character counts; zoom from 10 to 500 %, page width.

## Not supported yet

- Headers and footers are kept when saving but not shown or editable.
- Footnotes, endnotes and comments are removed; tracked changes are accepted on open.
- Text boxes, shapes, charts and SmartArt are removed; floating pictures are shown in line with the text.
- Several sections or text columns: the document gets one page setup and section breaks become page breaks.
- Fields such as tables of contents and page numbers in the body keep their current text but no longer update.
- Equations are shown as plain text.
- Tables inside tables are flattened; repeating header rows are not kept.
- Multi-level list labels such as `1.1` are shown as `1`.
- Paragraph borders and shading.
- Older Word 97-2003 `.doc` files and OpenDocument `.odt` files.
- The page is shown as one continuous column (no separate pages on screen); page breaks and page
  counts follow the printed layout.

## Building

Needs Visual Studio 2022 with the C++ desktop tools. Run `build.bat`: it compiles, runs the
self-test (`build\test.exe`: .docx and RTF round trips, through a real RichEdit control, and a
check that saved packages are what Word expects) and links `build\skrivark.exe`.

`build\test.exe --dump file.docx` prints how Skrivark reads a document;
`build\test.exe --validate file.docx` checks a package the way Word would.

## Files

| File | What it does |
| --- | --- |
| `src/doc.h` | The document model: paragraphs, runs, tables, pictures, styles, page setup |
| `src/docx.cpp` | `.docx` reading (styles, numbering, table styles, themes) and writing |
| `src/rtf.cpp` | Model to RTF and back; RTF is how documents go in and out of the editor |
| `src/editor.cpp` | The RichEdit editing surface: loading, saving, paragraph styles |
| `src/image.cpp` | Picture conversion (WIC) |
| `src/docops.cpp` | Commands: files, formatting, lists, styles, tables, find, print, counts |
| `src/frame.cpp` | Main window: toolbar, page canvas, status bar, menus, shortcuts |
| `src/dialogs.cpp` | Paragraph, Insert Table and Insert Link dialogs |
| `src/test.cpp` | Self-test |
| `vendor/` | [miniz](https://github.com/richgel999/miniz) 3.0.2 and [pugixml](https://pugixml.org) 1.14 (MIT) |
