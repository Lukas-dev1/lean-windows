<p align="center"><img src="docs/logo.png" width="96" alt=""></p>

<h1 align="center">Lean Windows</h1>

<p align="center">Twelve small, native replacements for the apps that come with Windows.<br>
They start in a fraction of a second, use a few megabytes of memory and have no runtimes, services or telemetry.</p>

---

Windows' own apps have become slow and heavy. Photos takes seconds to show a picture, Notepad used 536 MB and
10 seconds to open a 100 MB log on our test machine, and zipping with PowerShell's `Compress-Archive` took
almost four minutes for what takes three seconds here. Lean Windows replaces them with plain C/C++ Win32 programs
that do the same job, open the same files (`.xlsx`, `.docx`, `.pptx`, `.pdf`, …), and stay out of the way.

> **Nothing of Windows is removed.** The setup never uninstalls, disables or deprovisions a Windows app
> (Notepad, Calculator, Task Manager, Snipping Tool, Photos, Media Player, Office, Explorer's zip support…).
> Every replacement is a redirect at launch time. Uncheck the box or uninstall Lean Windows, and the originals
> work exactly as before.

## The apps

| App | Instead of | Exe size | Start-up | Memory | Measured against the original |
|---|---|---|---|---|---|
| **Kalkylator** | Calculator | 0.3 MB | — | — | |
| **Kalkylark** | Excel | 1.5 MB | 0.1–0.2 s | ~3 MB | `.xlsx` files open in Excel without repair, formulas give the same results |
| **Skrivark** | Word | 1.0 MB | 0.25–0.35 s | ~4 MB | `.docx` files round-trip through Word |
| **Bildspel** | PowerPoint | 1.2 MB | 0.15–0.35 s | 17–35 MB | `.pptx` files open in PowerPoint without errors |
| **Anteckna** | Notepad | 0.35 MB | 0.05 s | ~3 MB | 100 MB file: text on screen in 0.3–0.5 s using 4 MB, Notepad 10.5 s and 536 MB; a 3 GB file opens in 0.1 s |
| **Aktivitet** | Task Manager | 0.5 MB | 0.1–0.3 s | ~5 MB | |
| **Dokvy** | PDF in Edge | 0.6 MB + PDFium | 0.1–0.2 s | ~10 MB | read, search, fill in forms, sign, merge and reorder pages |
| **Bildvy** | Photos | 0.4 MB | a 24 MP photo in 0.13–0.33 s | 35–60 MB | next picture in ~10 ms |
| **Hitta** | Windows Search (file names) | 0.6 MB | 0.05–0.3 s | ~75 MB per million files | 5–25 ms per search over 3.5 million files |
| **Klipp** | Snipping Tool | 0.4 MB | 0.07–0.13 s | ~2 MB idle | |
| **Spela** | Media Player | 0.4 MB | 0.1 s | most of it is the GPU video decoder | |
| **Packa** | Explorer's zip | 0.55 MB | 0.1 s | ~4 MB | 505 MB in 5,000 files: zip in 3.0 s, `Compress-Archive` 234 s; extract in ~6 s, `Expand-Archive` 196 s |

Numbers are from one Windows 11 laptop (i7-13620H) while other work was running; your results will differ.
Every app has its own README in `apps/<role>/` with the details and an honest list of what it can't do yet.

## Install

**Option 1, the setup:** download **`lean-windows-setup.exe`** from the
[latest release](https://github.com/Lukas-dev1/lean-windows/releases/latest) and run it. It needs nothing else
installed. It downloads the release zip from GitHub over HTTPS, checks it against the published SHA-256, unpacks
it to `%LOCALAPPDATA%\Programs\LeanWindows` and registers the apps.

**Option 2, one line in PowerShell** (downloads and checks the setup, then runs it):

```powershell
irm https://github.com/Lukas-dev1/lean-windows/releases/latest/download/install.ps1 | iex
```

**Option 3, just the programs:** download `lean-windows-<version>-x64.zip` and run the exes from wherever
you like. Nothing is registered.

The setup is unsigned, so SmartScreen may warn you the first time ("More info" → "Run anyway"). Check the file
against `SHA256SUMS.txt` in the release if you want to be sure it is the one built here.

Silent use: `lean-windows-setup.exe /S` installs everything with the default choices, `/S /noreplace` installs
without taking over any Windows program, `/uninstall /S` removes everything.

<p align="center"><img src="docs/setup.png" width="560" alt="The Lean Windows setup window"></p>

## What the setup changes

### Always, for every app you install (per user, no administrator rights)

- A **Start menu shortcut**, so Windows search finds the app.
- An **App Paths** entry, so `Win+R` → `anteckna` works.
- Explorer's **"Open with"** list for the app's file types, plus an entry in **Settings → Default apps**.
  Your current default apps are **not** changed.
- Packa adds **"Extract here (Packa)"** to the right-click menu of archives.
- An entry in **Settings → Apps** so you can uninstall it like any other program.

### Default apps: you choose them

Since Windows 8, only you can change which app opens a file type; Windows protects that choice with a hash so
programs can't overwrite it. Lean Windows does not try to get around that. After installing, click
**Choose defaults…** in the setup: it opens the Settings page for each app, where one click per file type (or
"Set default" for all of them) makes it the default.

### "Replace Windows defaults" (checkboxes in the setup)

| Checkbox | How | Administrator | How reliable |
|---|---|---|---|
| Task Manager and Ctrl+Shift+Esc open **Aktivitet** | IFEO redirect of `taskmgr.exe` | yes | standard technique (Process Explorer's "Replace Task Manager" uses it) |
| Notepad opens **Anteckna** | IFEO redirect of `notepad.exe`, including the per-path filters Windows 11 adds for the new Notepad | yes | standard technique; the Windows 11 Notepad app is expected to follow, not yet confirmed on a real system |
| Calculator opens **Kalkylator** | IFEO redirect of `calc.exe` and `CalculatorApp.exe` | yes | `calc.exe` standard; the Calculator app from Start is experimental |
| Snipping Tool opens **Klipp** | IFEO redirect of `SnippingTool.exe` | yes | experimental (Store app) |
| Photos opens **Bildvy** | IFEO redirect of `Photos.exe` | yes | experimental (Store app) |
| Media Player, Windows Media Player and Movies & TV open **Spela** | IFEO redirect of `Microsoft.Media.Player.exe`, `wmplayer.exe`, `Video.UI.exe` | yes | `wmplayer.exe` standard; the two Store apps experimental |
| The Print Screen key opens **Klipp** | turns off Windows' "Use the Print screen key to open screen capture", starts Klipp in the tray at sign-in with Print Screen as its hotkey | no | reliable; Windows may need a sign-out to release the key |
| Start Hitta with Windows (off by default) | Hitta in the tray at sign-in, shown with Ctrl+Alt+Space | no | reliable; costs the memory of its index |

**How the program redirects work.** Windows has a long-standing switch, *Image File Execution Options*, that
starts a chosen program whenever a given exe name is launched. The setup points it at a tiny helper,
`C:\Program Files\LeanWindows\lw-redirect.exe`. The helper starts your Lean Windows app if **you** installed it
and ticked that box. Otherwise (another account on the PC, the app was removed, the box is unchecked) it starts
the original Windows program unchanged, so nobody is left without a Task Manager. "Experimental" above means the
redirect is written and tested in the registry, but Windows starts Store apps through a different path and we
have not yet confirmed on a real machine that it honours the switch for them. If it doesn't, the Store app simply
opens as before.

**Not replaced, on purpose:**

- **Win+Shift+S** is handled inside Windows' shell and can't be redirected. Klipp registers for the
  `ms-screenclip:` link so Settings can offer it, but the shortcut itself stays Windows'.
- **Windows Search / Win+S** can't be replaced. Use Hitta from Start, or turn on its Ctrl+Alt+Space hotkey.
- **Edge for PDFs** is never redirected (that would break the browser). Make Dokvy the default for `.pdf`
  in Settings instead.
- **Word, Excel and PowerPoint** are never redirected. Doing that would break Office itself: Outlook
  attachments, add-ins and other programs that drive Office in the background. Make Skrivark, Kalkylark and
  Bildspel the defaults for `.docx`, `.xlsx`, `.csv` and `.pptx` in Settings instead.
- **Explorer's zip support** is part of Explorer, not a program. Make Packa the default for `.zip` and use its
  "Extract here" menu.

### Undoing it

Every registry value, key and shortcut the setup touches is first written to a backup
(`HKCU\Software\LeanWindows\Backup`, and `HKLM\SOFTWARE\LeanWindows\Backup` for the redirects). **Uninstall**
(Settings → Apps → Lean Windows, or `lean-windows-setup.exe /uninstall`) plays that backup in reverse: values
come back with their old data and type, keys the setup created are removed, and shortcuts it replaced come back.
The self-test installs and uninstalls twice into a copy of a Windows 11 registry and checks that it comes back
byte for byte. Running the setup again ("Update / repair") undoes the previous install the same way first, so
Windows or Store updates that re-register their apps are handled by simply running it again.

The one thing not put back is the old one-folder-per-app install from before Lean Windows existed
(`%LOCALAPPDATA%\Programs\<App>`), which the setup replaces.

## Want Windows itself leaner too?

Lean Windows only replaces apps. For a deeper clean-up of Windows (removing preinstalled apps, turning off
telemetry, ads, suggestions and other clutter) have a look at
**[Win11Debloat](https://github.com/Raphire/Win11Debloat)** by Raphire. It is a separate, third-party project
that is not affiliated with Lean Windows. It makes system-wide changes, so read what each option does before you
run it, and make a restore point first.

## Building from source

You need Visual Studio 2022 (or the Build Tools) with the "Desktop development with C++" workload.

```bat
git clone https://github.com/Lukas-dev1/lean-windows
cd lean-windows
build.bat
```

`build.bat` builds every app and the setup, runs every self-test (more than 2,300 checks), and writes the release
files to `dist\`. Each app also builds on its own with `apps\<role>\build.bat`. Releases are built by
[GitHub Actions](.github/workflows/release.yml) from a `v*` tag, and every push runs the same build and tests.

| Folder | What |
|---|---|
| `apps/calculator` | Kalkylator |
| `apps/spreadsheet` | Kalkylark |
| `apps/word-processor` | Skrivark |
| `apps/presentations` | Bildspel |
| `apps/notepad` | Anteckna |
| `apps/task-manager` | Aktivitet |
| `apps/pdf-reader` | Dokvy |
| `apps/photo-viewer` | Bildvy |
| `apps/file-search` | Hitta |
| `apps/screenshot` | Klipp |
| `apps/media-player` | Spela |
| `apps/archiver` | Packa |
| `installer/` | `lean-windows-setup.exe`, `lw-redirect.exe`, `install.ps1` |

## What's missing

Each app's README lists its gaps in full. The biggest ones:

- **Kalkylark:** no charts, pivot tables, conditional formatting, filters, macros or printing; English
  function names only.
- **Skrivark:** headers and footers are kept but not editable; footnotes, comments, text boxes and shapes are
  dropped (with a warning); no page view.
- **Bildspel:** animations are kept but don't play; charts and SmartArt can't be edited; no presenter view or
  printing.
- **Dokvy:** visible signatures only (no certificate signatures); existing text can't be edited.
- **Bildvy:** no printing; saves JPEG, PNG, BMP, TIFF and GIF only.
- **Hitta:** file names only, no contents search; uses ~325 MB with a full index of a large PC.
- **Spela:** no embedded subtitles or audio-track choice; HDR shows as SDR.
- **Packa:** creates zip only; can't decrypt 7z or rar.
- **All apps:** dialogs stay light in dark mode; the setup and apps are not code-signed.

## Licence

MIT, see [LICENSE](LICENSE). Bundled third-party code (miniz, pugixml, PDFium and the libraries inside PDFium) is
listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Lean Windows is an independent project and is not affiliated with, endorsed by or sponsored by Microsoft.
Windows, Excel, Word, PowerPoint, Outlook, Edge and Microsoft Office are trademarks of the Microsoft group of
companies. The app names describe what each program replaces; they do not imply any connection.
