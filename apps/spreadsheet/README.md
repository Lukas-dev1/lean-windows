<img src="src/logo.svg" width="96" alt="">

# Kalkylark

A fast, lightweight spreadsheet for Windows that opens and saves real Excel (`.xlsx`) and `.csv` files. Native C++ and Win32: one 1.5 MB `kalkylark.exe`, no installer, no runtime, about 3 MB of memory, opens in a blink.

## What it does

**Files**
- Opens and saves `.xlsx` with values, formulas, cached results, multiple sheets, fonts, bold/italic/underline/strikethrough, font and fill colors (including theme colors), borders, alignment, wrap, number formats, merged cells, frozen panes, column widths, row heights and hidden rows/columns. Files saved by Kalkylark open in Excel without repair prompts.
- Opens and saves `.csv` (detects `,` `;` tab `|`, UTF-8, UTF-16 and ANSI). Saves UTF-8 with your locale's list separator, like Excel's "CSV UTF-8".
- Tells you up front when a workbook contains things it can't keep yet (see below), so you can Save As instead of overwriting.

**Formulas**: 160+ Excel functions with Excel's rules for precedence, ranges, whole columns (`A:A`), cross-sheet references (`'My Sheet'!B2`), array constants, array maths (`SUMPRODUCT((A1:A9>2)*B1:B9)`), error values and circular-reference detection.
Math and statistics (SUM, SUMIFS, AVERAGEIFS, COUNTIFS, MAXIFS, SUMPRODUCT, ROUND*, MEDIAN, STDEV, PERCENTILE, RANK, ...), logic (IF, IFS, SWITCH, IFERROR, AND/OR/XOR, ...), text (TEXT, TEXTJOIN, CONCAT, LEFT/MID/RIGHT, SUBSTITUTE, FIND/SEARCH with wildcards, PROPER, ...), lookup (XLOOKUP, XMATCH, VLOOKUP, HLOOKUP, INDEX/MATCH, OFFSET, INDIRECT, ...), date and time (DATE, EDATE, EOMONTH, DATEDIF, NETWORKDAYS, WORKDAY, WEEKNUM, ...) and finance (PMT, FV, PV, NPV, IRR, RATE, NPER).

**Working like Excel**
- Type to enter, F2 to edit, Alt+Enter for a line break, Ctrl+Enter to fill a selection, Tab across a row then Enter to return to its first column.
- Click or arrow to insert references while typing a formula; F4 cycles `$` anchors; referenced ranges are highlighted in color; function names autocomplete; missing closing parentheses are added for you.
- Ctrl+arrows jump to data edges; Shift extends; Ctrl/Shift+Space select columns/rows; Ctrl+PgUp/PgDn switch sheets.
- Fill handle drag with series detection (numbers, dates, `Item 1`, weekdays, months, quarters) and formula shifting; Ctrl+D / Ctrl+R.
- Copy/paste with Excel (tab-separated text) and within Kalkylark (formulas, formats, Paste Values, Paste Formatting, tiling into a larger selection, cut to move).
- Insert/delete rows and columns with every formula reference updated, sort A-Z / Z-A with header detection, merge & center, freeze panes, hide/unhide, autofit (double-click a header border), AutoSum (Alt+=).
- Find and Replace, Go To (F5), Format Cells (Ctrl+1), zoom (Ctrl+wheel), status bar sum/average/count, undo/redo (100 steps).
- Your locale's currency and short-date formats; number formats with sections, colors, thousands scaling, scientific, percent, elapsed time (`[h]:mm`).

Help > Keyboard Shortcuts lists the rest.

## Not yet supported

Kept honest so nothing surprises you. When a file contains these, Kalkylark warns on open; saving drops them:

- charts, pictures and shapes
- pivot tables
- conditional formatting, data validation, AutoFilter
- comments and hyperlinks
- named ranges and tables
- macros (`.xlsm` opens, macros are not kept)
- dynamic array spilling (`FILTER`, `SORT`, `UNIQUE`, `SEQUENCE`); array formulas use their top-left value
- printing and page setup
- whole-column/row formatting only affects cells that already exist
- localized function names (`SUMMA`, `OM`): formulas use English names and `,` like the file format

Numbers are IEEE doubles with Excel's 15-digit display.

## Build

Requires Visual Studio 2022 (or Build Tools) with the C++ workload.

```
build.bat
```

Runs the self-test (`src/test.cpp`: formulas, formats, input parsing, xlsx and csv round trips), then writes `build\kalkylark.exe`.

`build\test.exe --dump file.xlsx` prints every cell's formula and computed value, which is handy for comparing against Excel.

## Layout

| File | Contents |
|---|---|
| `src/model.h` | workbook, sheet, cell and style types |
| `src/formula.cpp` | tokenizer, parser, evaluator, worksheet functions, reference rewriting |
| `src/format.cpp` | number formats, typed-input parsing, date serials |
| `src/io.cpp` | `.xlsx` and `.csv` reading and writing |
| `src/app.cpp` | document commands: files, undo, clipboard, fill, sort, find |
| `src/grid.cpp` | the grid window: drawing, mouse, keyboard, in-cell editing |
| `src/frame.cpp` | main window, toolbar, formula bar, tabs, status bar, menus |
| `src/dialogs.cpp` | Find/Replace, Go To, Format Cells |
| `vendor/` | [miniz](https://github.com/richgel999/miniz) (zip) and [pugixml](https://pugixml.org) (XML), MIT licensed |
