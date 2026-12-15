@echo off
rem Builds build\aktivitet.exe and runs the self-test. Needs Visual Studio 2022 (C++ tools).
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
set FLAGS=/nologo /c /O2 /MT /EHsc /utf-8 /std:c++20 /W4 /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /D_WIN32_WINNT=0x0A00
cl %FLAGS% /Fo:build\ src\logic.cpp src\nvml.cpp src\test.cpp || exit /b 1
link /nologo /out:build\test.exe build\test.obj build\logic.obj build\nvml.obj user32.lib || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\aktivitet.res src\aktivitet.rc || exit /b 1
cl %FLAGS% /Fo:build\ src\sample.cpp src\pages.cpp src\table.cpp src\perf.cpp src\main.cpp || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF /out:build\aktivitet.exe build\main.obj build\table.obj build\perf.obj build\pages.obj build\sample.obj build\logic.obj build\nvml.obj build\aktivitet.res || exit /b 1
echo built build\aktivitet.exe
