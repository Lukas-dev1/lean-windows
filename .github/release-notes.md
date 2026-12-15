Twelve small, native replacements for the apps that come with Windows. See the
[README](https://github.com/Lukas-dev1/lean-windows#readme) for what each one does and what it can't do yet.

**Install:** download `lean-windows-setup.exe` below and run it, or in PowerShell:

```powershell
irm https://github.com/Lukas-dev1/lean-windows/releases/latest/download/install.ps1 | iex
```

**Just the programs:** `lean-windows-<version>-x64.zip` holds every app; run them from anywhere.

Nothing of Windows is removed. The "Replace Windows defaults" options redirect programs at launch and are undone
by unchecking them or by uninstalling (Settings → Apps → Lean Windows).

The files are not code-signed; compare them with `SHA256SUMS.txt`, which was produced by the same build.