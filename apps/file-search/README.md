# Hitta

Instant file and folder search for Windows. Type a few letters and every matching file on your
fixed drives shows up while you type: no waiting for Windows Search, no indexing service, and no
background service or scheduled task. Hitta is a single native exe.

## Features

- **Results as you type** over millions of files. A query over the whole index usually takes a few
  milliseconds, and the status bar shows the exact time.
- **Index kept current.** While Hitta runs, it watches every indexed drive for changes, so new,
  renamed and deleted files show up within a moment. The index is saved to
  `%LOCALAPPDATA%\Hitta\index.bin` when Hitta exits. On the next start the saved results appear at
  once while a low-priority background pass catches up with whatever changed in the meantime.
- **Search syntax** (Help → Search syntax, or F1):

  | Query | Matches |
  |---|---|
  | `report 2025` | names containing both words |
  | `jpg\|png` | either word |
  | `!tmp` | names not containing `tmp` |
  | `"annual report"` | an exact phrase with a space |
  | `*.pdf`, `IMG_????.jpg` | wildcards against the whole name |
  | `docs\report` | a term with `\` matches against the full path |
  | `ext:pdf;docx` | by extension |
  | `path:projekt` | inside a folder whose path contains `projekt` |
  | `size:>10mb`, `size:<1kb`, `size:1mb..1gb` | by size |
  | `dm:today`, `dm:7d`, `dm:2025-12`, `dm:>2025-01-01` | by date modified |
  | `file:`, `folder:` | only files or only folders |
  | `regex:^IMG_\d+` | a regular expression |

  Match case (Ctrl+I), Match path (Ctrl+U) and Regular expressions (Ctrl+R) are toggles in the
  Search menu.
- **Results list:** Name, Path, Size and Date modified columns with file-type icons. Click a
  header to sort, and click it again to reverse the order.
- **Actions:**
  - Enter or a double-click opens the selection.
  - Ctrl+Enter opens the containing folder with the item selected.
  - Ctrl+C or Ctrl+Shift+C copies the full paths.
  - Right-click shows the normal Explorer context menu (Open with, Send to, 7-Zip, Properties, …),
    with *Open folder location* and *Copy full path* at the top.
  - Drag items out to Explorer, the desktop or another app to copy, move or link them.
- **Keyboard first.** Down arrow moves from the search box into the results, and typing in the
  list goes back to the search box. Ctrl+F focuses the search box, and Ctrl+Backspace deletes a
  word.
- **Global hotkey** (off by default): Index → Global hotkey turns on Ctrl+Alt+Space. With the
  hotkey on, closing the window keeps Hitta running in the notification area, so the index stays
  live and the window pops up instantly. Exit from the tray icon's menu.
- **Drives:** Index → Drives lists every fixed NTFS, ReFS, exFAT and FAT drive; untick one to
  leave it out. Removable and network drives are not indexed.
- **Run as administrator for full-speed index** (Index menu) restarts Hitta elevated. Elevated,
  Hitta first reads every name straight from the NTFS master file table, then fills in sizes and
  dates.
- Dark mode follows Windows, per-monitor DPI aware, one instance (launching it again brings the
  window forward).

## Numbers

Measured on the development PC: Windows 11, 16 logical processors, an NVMe system drive (NTFS)
and a USB SSD (exFAT). 3.46 million files and folders. Other heavy builds were running at the
same time.

| | |
|---|---|
| First index, not elevated | 26 s for 3.46 M entries |
| Start with a saved index | window in 0.05–0.3 s, first results in 0.65–1.3 s |
| Name search over 3.46 M entries | 5–25 ms |
| Path search (`windows\system32\drivers`, `path:`) | 100–250 ms |
| Live change shows up in results | about 0.2–0.3 s |
| Index in memory | about 74 MB per million entries |
| Whole process with 3.46 M entries | about 325 MB private |
| Saved index on disk | 231 MB, saves in 0.3–0.8 s |
| Background catch-up pass at start (below-normal priority) | 1–2 min |
| hitta.exe | about 570 KB, no dependencies |

## Not yet supported

- **No file contents search.** Hitta searches names, paths, size and date only.
- **The administrator path is untested.** The MFT reading used when elevated is implemented but
  was not tested, because testing it needs a UAC prompt. Unelevated (the default) is fully tested.
- **No live updates from the NTFS change journal.** Windows doesn't let a normal user read the
  change journal, so changes made while Hitta was closed are found by the background pass at the
  next start rather than replayed.
- **Generic icons for programs and shortcuts.** File-type icons come from the extension, so
  `.exe`, `.lnk` and `.ico` files show the generic icon rather than their own.
- **Folders show no size.**
- **Plain ordinal sort.** Names sort case-insensitively by character code, so `file10` comes
  before `file2`, and å/ä/ö sort after z but as ä, å, ö.
- **No inline rename** (F2) and no history of recent searches.
- **No result filters or bookmarks** beyond the query syntax.
- **No indexing of network shares or removable drives.**
- The regular expression engine is the C++ standard one, which is much slower than plain search
  (about a second over a few million files) and has no Unicode-aware case folding.

## Build

Needs Visual Studio 2022 or its Build Tools with the C++ workload.

```
build.bat
```

This builds and runs the self-test (`build\test.exe`) and then builds `build\hitta.exe`. The exe
uses the static runtime and has no dependencies.

## Files

| File | What |
|---|---|
| `src/index.h`, `src/index.cpp` | index storage, lookup table, ranks, persistence, query parser and search |
| `src/scan.cpp` | parallel directory walk, MFT enumeration, change watcher |
| `src/main.cpp` | window, list view, shell integration, settings |
| `src/test.cpp` | self-test |
| `src/hitta.rc`, `src/resource.h`, `src/hitta.manifest` | menus, accelerators, version info, manifest |
| `src/logo.svg`, `src/hitta.ico` | logo and app icon |
