@echo off
rem Builds build\kalkylator.exe and runs the engine self-test. Needs Visual Studio 2022 (C++ tools).
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
cl /nologo /W4 /utf-8 /Fe:build\test.exe /Fo:build\ src\test.c || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\kalkylator.res src\kalkylator.rc || exit /b 1
cl /nologo /O1 /MT /W4 /utf-8 /Fe:build\kalkylator.exe /Fo:build\ src\main.c build\kalkylator.res /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF || exit /b 1
echo built build\kalkylator.exe
