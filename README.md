# Packa

A fast archive tool for Windows that opens and extracts zip, 7z, RAR, tar and the rest, and creates zips many times faster than Explorer. It's a small native Win32 program in a single exe of about 500 KB, with no installer and nothing to ship next to it.

- **Zip, done by Packa itself**:
  - Every file is cut into 1 MB pieces that are compressed on all processor cores at once. Extraction also runs on all cores.
  - Supports ZIP64 (files and archives over 4 GB, more than 65,535 entries) and Unicode names.
  - Reads old names in the OEM code page, e.g. "ä" from Swedish Windows zips.
  - Opens zips protected with the classic ZipCrypto or WinZip AES. New zips can be protected with AES-256.
- **Everything else through Windows' own archive library** (`archiveint.dll`, the libarchive build behind `tar.exe` and Explorer's archive support):
  - Formats: 7z, RAR/RAR5, tar, tar.gz/.xz/.bz2/.zst, single .gz/.xz/.bz2 files, cab, iso, cpio.
  - Zips that use bzip2, LZMA, xz or zstd compression also go this way.
- **Browse an archive like a folder**:
  - Breadcrumb path, sortable columns with Explorer's file types and icons.
  - Double-click a file to open it.
  - Drag files out into Explorer.
- **Extract here**:
  - Extracts next to the archive. If everything in it is inside one folder, it goes there directly; otherwise into a new folder named after the archive ("name (2)" if that exists).
  - **Extract to…** picks a destination for everything or just the selection.
  - If files already exist, Packa asks once: replace or skip.
- **Create and edit zips**:
  - Drop files on the window to make a new zip, choosing the compression level and an optional password in the save dialog.
  - Drop files on an open zip to add them to the folder you're in.
  - Delete entries. Entries that aren't touched are copied as they are, not recompressed.
- **Test** decompresses everything and checks the CRC/HMAC without writing anything.
- **Safe by default**:
  - Entries whose path climbs out of the destination ("zip slip": `../`, absolute paths) are skipped with a warning.
  - Names Windows can't store (`CON`, `a:b`, trailing dots) are made safe.
  - A zip being written goes to a temporary file that only replaces the target when it's complete.
- **Progress** with speed and time left, cancel, and progress in the taskbar button.
- Light and dark mode follow Windows. Per-monitor DPI aware.
- **Explorer right-click menu** (optional, Options → "Show Packa in Explorer's right-click menu"): adds "Extract here (Packa)" and "Open with Packa" for the common archive types, for the current user only. Turning the option off removes them again.

## Speed

The test data was 505 MB in 5,006 files: 200 MB of log-like text, 200 MB of random data and 5,000 small text files. The machine was an Intel i7-13620H laptop (16 threads) with an NVMe disk. Times are wall-clock seconds, run from a command line.

| | Packa | 7-Zip 26.03 (`-tzip -mx5`) | PowerShell `Compress-Archive` / `Expand-Archive` |
|---|---|---|---|
| Create zip | **3.0 s** (fastest level 2.0 s) | 17.9 s | 234 s |
| Extract | **5.8–6.3 s** | 17.6–19.1 s | 196 s |
| Test | 1.0 s | | |
| Zip size | 399.0 MB | 395.1 MB | 397.0 MB |

Notes:

- **Explorer's built-in zip** wasn't timed directly, because it needs its own progress window. PowerShell's zip commands stand in for it; they're similarly single-threaded.
- **Background speed**: Windows runs command-line programs with no window in front on its efficiency cores ("EcoQoS"), and that applied to 7-Zip and PowerShell in this test. Packa asks Windows for full speed while a job runs. Without that, Packa took 16 s to create the zip, so part of the gap comes from this. 7-Zip in its own window in front would be faster than shown.
- **Antivirus scan**: the first time a newly written archive is opened, Microsoft Defender scans all of it first. One extraction right after the zip was created took 35 s, and the same thing happens with 7-Zip.
- **Startup and memory**: the window opens in about 0.1–0.15 s and uses about 4 MB of private memory. With a 5,000-file zip open it uses about 7 MB.

## Command line

`packa.exe` is a Windows (GUI) program, so `cmd` and PowerShell don't wait for it. Use `start /wait packa ...` in cmd, or `Start-Process packa -ArgumentList ... -Wait` in PowerShell, or redirect its output (`packa l x.zip > list.txt`).

```
packa [archive]                 open the window
packa x <archive> [folder]      extract (default: current folder)
packa xh <archive>              extract next to the archive, like "Extract here"
packa a <zip> <files...>        create a zip, or add to an existing one
packa d <zip> <paths...>        delete entries (and folders with their contents) from a zip
packa l <archive>               list
packa t <archive>               test

-y            replace existing files (default: skip them)
-p<password>  password for encrypted zips; with "a" the new entries are encrypted with AES-256
-0 ... -9     compression level for "a": 0 store, 1 fastest, 6 normal (default), 9 maximum
```

Exit code 0 means success, 1 an error, and 2 that it was cancelled or the arguments were wrong.

## Keyboard

| Key | Action |
|---|---|
| Ctrl+O / Ctrl+N / Ctrl+Shift+N | Open / new zip from files / new zip from a folder |
| Ctrl+E / Ctrl+Shift+E | Extract here / Extract to… |
| Ctrl+T | Test |
| Ctrl+Shift+A | Add files |
| Del | Delete from the archive |
| Enter, double-click | Open folder or file |
| Backspace, Alt+Up, mouse back button | Up one level |
| F10, Alt+F | Menu |
| Ctrl+W | Close the archive |

## Not supported yet

- **Encrypted 7z and RAR archives**: Windows' archive library can't decrypt them. Packa says so instead of failing silently.
- **Creating other formats**: Packa creates zip only, not 7z or tar.
- **Changing non-zip archives**: adding to or deleting from 7z, RAR and tar isn't possible. Zips that use bzip2/LZMA/xz/zstd can only be read and extracted.
- **Multi-volume archives**: split zips (`.z01`) and multi-part RARs aren't supported.
- **PKWARE "strong encryption"**: such zips aren't supported (they're handed to libarchive, which can't decrypt them either).
- **Links**: symbolic links stored in archives are skipped, not recreated.
- **Big entries**: a single huge entry is extracted on one core. Deflate can't be split, so only archives with many files extract on every core.
- **Passwords with non-ASCII letters**: Packa encrypts them as UTF-8, the way WinZip does. 7-Zip refuses non-ASCII zip passwords, so use plain ASCII passwords for zips that 7-Zip users must open.
- **Dragging out**: the selection is extracted to a temporary folder first, then dragged. Very large selections take a moment before the drag starts.
- **Dark mode**: the password dialog and the system file dialogs stay light.
- **`tar.exe` itself** can't write file names outside the ANSI code page (e.g. Greek on Swedish Windows), even from 7-Zip's archives. That's not something Packa can fix; Packa extracts those names correctly.

## Building

Visual Studio 2022 (or its Build Tools) with the C++ workload:

```
build.bat
```

The script compiles the core, runs the self-test (`build\test.exe`: zip round trips at every level, multi-chunk files, ZIP64 with 70,000 entries, Unicode and legacy names, Info-ZIP Unicode paths, zip slip, AES and wrong passwords, tamper detection, rewriting, 7z and tar.gz through libarchive, and tar.exe reading Packa's zips), then builds `build\packa.exe`. `build\test.exe --big` adds a 4.5 GB entry (from a sparse file, so it needs only a few MB of disk).

| File | What it is |
|---|---|
| `src/arc.h` | The core API: open, list, extract, write zips |
| `src/zip.cpp` | Zip reader, parallel extraction, the multithreaded zip writer, ZipCrypto and WinZip AES (Windows CNG) |
| `src/libarc.cpp` | Everything else through `archiveint.dll`, loaded at run time |
| `src/main.cpp` | Window, commands, progress, command line |
| `src/test.cpp` | Self-test |
| `vendor/miniz.*` | Deflate/inflate ([miniz](https://github.com/richgel999/miniz) 3.0.2, MIT licence) |
