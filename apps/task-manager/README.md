# Aktivitet

A small, fast replacement for the Windows 11 Task Manager (Aktivitetshanteraren), written in C++ against plain Win32.
One 460 KB executable, no installer, no runtime. It opens in about 150–300 ms, uses about 5 MB of private memory on
the Processes page, and uses about 2 % of one CPU core while refreshing once a second.

![logo](src/logo.svg)

## Pages

- **Processes**: grouped into *Apps*, *Background processes* and *Windows processes*, like Task Manager. Processes of
  the same program fold into one expandable row, and child rows show window titles. svchost rows name the service they
  host. CPU, memory, disk and (optional) GPU columns are tinted by load, and the header shows the system totals.
  A *Kernel, drivers & shared* row shows the memory in use that no process owns privately: kernel and driver memory
  (GPU drivers included), and pages shared between processes. Task Manager leaves it out, which is why its rows add up
  to far less than the memory in use.
  Optional columns: PID, process name, publisher, type and command line.
- **Performance**: live 60-second graphs for CPU (overall or one graph per logical processor), memory (with a
  composition bar), each physical disk (active time and transfer rate), each network adapter (send and receive) and
  each GPU (3D, copy, video encode and decode engines plus dedicated and shared memory). It also shows the figures Task
  Manager shows: speed, processes, threads, handles, up time, caches, committed memory, paged and non-paged pool,
  response time, link speed, IP addresses and so on. Ctrl+C copies the current page as text.
- **Startup apps**: Run keys (per user, per machine, 32-bit) and both Startup folders. Enable and Disable write the
  same `StartupApproved` values that Windows itself uses, so the Settings app and Task Manager agree with Aktivitet.
- **Users**: each signed-in user with their total load. Expand a user to see their processes. Disconnect and Sign out
  are available.
- **Details**: every process, including System Idle Process. 27 columns can be chosen from the header's right-click
  menu, including threads, handles, base priority, CPU time, working sets, commit size, pools, page faults, I/O bytes,
  image path, command line and parent PID.
- **Services**: name, PID, description, status, svchost group and (optional) startup type. Start, stop and restart run
  in the background so the window never freezes. *Open Services* starts services.msc.

## Actions

- End task, and End process tree (children first; recycled parent ids are ignored). Both ask for confirmation.
- Set priority and processor affinity, Go to details, Go to service(s), Open file location and Properties.
- Run new task, optionally with administrative privileges.
- Search by name, publisher or PID on every list. Matching groups open automatically.
- Click a column to sort it, and right-click the header to choose columns. Widths, columns and sort order are remembered.
- Settings: update speed (high 0.5 s, normal 1 s, low 4 s, paused), refresh now, always on top, light or dark theme
  (or follow Windows), and restart as administrator.

It works without administrator rights. Processes, services and settings that need more access say so and suggest
*Settings > Restart as administrator*.

### Keyboard

| Key | Action |
| --- | --- |
| Ctrl+F / Ctrl+E | Search (Esc clears, Enter or ↓ moves to the list) |
| Del | End task |
| F5 | Refresh now |
| Ctrl+Tab / Ctrl+Shift+Tab | Next / previous page |
| Ctrl+N | Run new task |
| Ctrl+C | Copy the selected row, or the Performance page |
| → / ← / Enter | Expand or collapse a group, ← again goes to the parent |
| Shift+F10 | Context menu |

## How it gets its numbers

Everything is collected on a background thread and handed to the window as a finished snapshot, so a slow refresh never
freezes the window. Like Task Manager, Aktivitet runs at High priority to stay usable when every core is busy.

| What | Source |
| --- | --- |
| Processes, CPU time, memory, I/O, threads, suspended state | `NtQuerySystemInformation(SystemProcessInformation)`, one call per refresh |
| Total and per-core CPU | `GetSystemTimes`, `SystemProcessorPerformanceInformation` |
| Memory | `GlobalMemoryStatusEx`, plus `GetPerformanceInfo` while the Performance page is open |
| Disks | `IOCTL_DISK_PERFORMANCE` and storage property queries on `\\.\PhysicalDriveN` |
| Network | `GetIfEntry2` per adapter, `GetAdaptersAddresses` for addresses |
| GPU and CPU speed | PDH counters (English names, so any display language works), loaded on a worker thread only once the Performance page or a GPU column is shown |
| Apps and "Not responding" | top-level windows (`EnumWindows`, UWP frames resolved to their app), `IsHungAppWindow` |

The figures were checked against Windows: private working sets match WMI's `Win32_PerfFormattedData_PerfProc_Process`
to within a few KB.

## Not yet supported

Honest list of what Task Manager has and Aktivitet does not:

- App history, efficiency mode, "Create dump file", "Analyze wait chain", "Search online".
- A per-process **Network** column (that needs an ETW kernel trace session).
- Per-process **Disk** counts all file read and write I/O bytes. Task Manager counts physical disk I/O only.
- **CPU %** is processor time, as in Process Explorer. Windows 11 Task Manager defaults to "processor utility",
  which reads higher while the CPU boosts above base speed.
- Apps are grouped by executable, not by Task Manager's process-tree heuristics. Windows on other virtual desktops
  count as background processes.
- Packaged (Store) apps get the generic program icon.
- Startup impact is shown as "Not measured". Startup tasks of packaged apps and Task Scheduler entries are not listed.
- Services cannot be paused or resumed. Users has no "Switch user" or "Send message".
- The Run, affinity and confirmation dialogs stay light in dark mode.
- On machines with more than 64 logical processors, per-core graphs and affinity cover the first processor group.
- Lists select one row at a time, and columns cannot be reordered by dragging.

## Building

Needs Visual Studio 2022 with the C++ desktop tools. Run:

```
build.bat
```

It builds and runs `build\test.exe` (the self-test of the formatting, rate, sorting, filtering, process-tree and
parsing logic), then builds `build\aktivitet.exe`. The CRT is linked statically.

## Files

| File | What it does |
| --- | --- |
| `src/app.h` | Shared types: rows, processes, disks, adapters, GPUs, the table widget |
| `src/logic.cpp` | Pure helpers: number formatting, CPU and rate maths, sorting, filtering, process trees, parsing |
| `src/test.cpp` | Self-test for `logic.cpp` |
| `src/sample.cpp` | Collects process, CPU, memory, disk, network and GPU data |
| `src/pages.cpp` | What each page lists, Startup apps and Services data, process actions |
| `src/table.cpp` | Virtual owner-drawn list view with tree rows, heat tints and a custom header |
| `src/perf.cpp` | Performance page |
| `src/main.cpp` | Window, navigation, command bar, search, menus, dialogs, theme, settings |
| `src/aktivitet.rc`, `src/resource.h` | Icon, version info and dialog templates |
| `src/logo.svg`, `src/aktivitet.ico` | App logo |

Settings live in `HKCU\Software\Aktivitet`.
