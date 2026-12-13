@echo off
rem Builds build\anteckna.exe and runs the self-test. Needs Visual Studio 2022 (C++ tools).
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
set FLAGS=/nologo /c /O1 /MT /EHsc /utf-8 /std:c++20 /W4 /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS
cl %FLAGS% /Fo:build\ src\text.cpp src\doc.cpp src\test.cpp src\doctest.cpp || exit /b 1
link /nologo /out:build\test.exe build\test.obj build\doctest.obj build\text.obj build\doc.obj || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\anteckna.res src\anteckna.rc || exit /b 1
cl %FLAGS% /Fo:build\ src\main.cpp src\bigview.cpp || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:NO /OPT:REF /OPT:ICF /out:build\anteckna.exe build\main.obj build\bigview.obj build\text.obj build\doc.obj build\anteckna.res || exit /b 1
echo built build\anteckna.exe
