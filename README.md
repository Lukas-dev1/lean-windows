# Spela

A small, quick media player for Windows, a light replacement for Windows Media Player and
Movies & TV. Native C++/Win32: Media Foundation does the decoding (on the GPU where the
hardware can), Direct3D 11 and Direct2D draw the picture. One `spela.exe`, nothing to install.

## Features

- **Video and music** in one window: the picture is scaled to fit with its correct aspect ratio
  (anamorphic DVDs included). Music shows its cover art, title, artist and album.
- **Formats** are whatever Windows can play: MP4, MKV, WebM, AVI, MOV, WMV, MPEG-TS, MP3, AAC/M4A,
  FLAC, WAV, WMA, ALAC, Ogg/Opus and more. When a codec is missing, Spela says so and names the
  Microsoft Store extension that adds it (HEVC, AV1, VP9, Web Media Extensions).
- **Control bar**: seek bar with the time under the pointer, play/pause, previous/next, speed
  (0.25× to 2×), subtitles on/off, volume and mute, full screen.
- **Subtitles**: a `.srt` file next to the video (`film.srt` or `film.sv.srt`) loads on its own.
  Open another one from the right-click menu or drop it on the window. UTF-8, UTF-16 and ANSI files work.
- **Playlist**: the other media files in the folder, in Explorer's name order. Next/previous, and
  the next file starts when one ends. Drop several files or a folder to play just those.
- **Remembers where you stopped** in files longer than a minute and continues there next time
  (Home starts over). Kept in `%LOCALAPPDATA%\Spela\resume.txt`, the last 200 files.
- **Windows media controls**: the media flyout, lock screen and media keys show and control Spela,
  also when another window has focus.
- Dark window, per-monitor DPI, drag and drop, open from the command line, always on top,
  fit window to video, frame stepping.

## Keys

| Key | Action |
| --- | --- |
| Space, K, Ctrl+P, click on picture | Play / pause |
| Left / Right | Back / forward 5 s |
| Ctrl+Left / Right, J / L | Back / forward 10 s |
| Up / Down, mouse wheel | Volume |
| M | Mute |
| F, F11, Alt+Enter, double-click | Full screen (Esc leaves) |
| PgUp / PgDn, Ctrl+B / Ctrl+F | Previous / next file |
| Home | Back to the start |
| `[` / `]`, Ctrl+Shift+S / Ctrl+Shift+G | Slower / faster |
| Backspace, Ctrl+Shift+N | Normal speed |
| `,` / `.` | One frame back / forward (pauses) |
| C | Subtitles on / off |
| Ctrl+O | Open file |
| Ctrl+S | Stop |
| Ctrl+W | Close file |
| Ctrl+T | Always on top |

Right-click the picture or the bar for the menu (subtitles, speed, playlist, show in folder).

## Not supported yet

- Subtitles: only external `.srt`; no subtitle tracks inside MKV/MP4, no ASS/SSA/WebVTT, and
  position or colour tags are ignored (italic/bold tags are removed, not shown).
- No choice of audio track in files with several; the default track plays.
- No shuffle/repeat, saved playlists (M3U), equalizer, visualizations, audio or subtitle delay,
  A-B repeat or frame screenshots.
- No network streams or URLs, DVD/Blu-ray menus or casting.
- HDR video is shown in SDR.
- Formats Windows can't decode (ProRes, FFV1 and the like) don't play. In MKV files Windows may
  drop such a video stream without telling, and then only the sound plays with no message.
- The media flyout shows title and artist but no cover picture.
- Each file opened from Explorer starts its own window; Spela doesn't register file types.

## Build

Needs Visual Studio 2022 with the C++ desktop tools. Run `build.bat`: it builds and runs the
self-test (`build\test.exe`), then builds `build\spela.exe`.

| File | What it holds |
| --- | --- |
| `src/logic.*` | Time text, `.srt` parsing and text decoding, playlist order, resume store, speed steps, aspect fit |
| `src/test.cpp` | Self-test for `logic.cpp` |
| `src/player.*` | Media Foundation engine, render thread: picture, subtitles, notices, music and message views |
| `src/smtc.*` | System Media Transport Controls (media flyout, media keys) |
| `src/main.cpp` | Window, control bar, keys, menus, playlist, settings |
| `src/spela.rc`, `src/spela.ico`, `src/logo.svg` | Version info and icon |

Settings (volume, mute, subtitles, always on top, window position) are in `HKCU\Software\Spela`.
