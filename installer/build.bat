@echo off
rem Builds build\lean-windows-setup.exe and build\lw-redirect.exe and runs the setup self-test.
rem Needs Visual Studio 2022 (C++ tools). Set LW_VERSION to stamp a release version.
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
set MZ=..\apps\archiver\vendor
set FLAGS=/nologo /c /O1 /MT /EHsc /utf-8 /std:c++20 /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /I%MZ%
if defined LW_VERSION set FLAGS=%FLAGS% /DLW_VERSION=L\"%LW_VERSION%\"
if not exist build\miniz.obj cl %FLAGS% /W0 /Fo:build\ %MZ%\miniz.c || exit /b 1
cl %FLAGS% /W4 /Fo:build\ src\apps.cpp src\reg.cpp src\net.cpp src\test.cpp src\main.cpp src\redirect.cpp || exit /b 1
set LIBS=advapi32.lib shell32.lib ole32.lib uuid.lib winhttp.lib bcrypt.lib user32.lib
link /nologo /out:build\test.exe build\test.obj build\apps.obj build\reg.obj build\net.obj build\miniz.obj %LIBS% || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\setup.res src\setup.rc || exit /b 1
rc /nologo /fo build\redirect.res src\redirect.rc || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:NO /MANIFESTINPUT:src\setup.manifest /OPT:REF /OPT:ICF /out:build\lean-windows-setup.exe build\main.obj build\apps.obj build\reg.obj build\net.obj build\miniz.obj build\setup.res %LIBS% comctl32.lib gdi32.lib || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF /out:build\lw-redirect.exe build\redirect.obj build\apps.obj build\redirect.res advapi32.lib shell32.lib user32.lib || exit /b 1
echo built build\lean-windows-setup.exe and build\lw-redirect.exe