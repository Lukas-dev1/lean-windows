@echo off
rem Builds build\skrivark.exe and runs the self-test. Needs Visual Studio 2022 (C++ tools).
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
set FLAGS=/nologo /c /O2 /MT /EHsc /utf-8 /std:c++20 /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS
if not exist build\miniz.obj cl %FLAGS% /W0 /Fo:build\ vendor\miniz.c vendor\pugixml.cpp || exit /b 1
cl %FLAGS% /W4 /Fo:build\ src\docx.cpp src\rtf.cpp src\image.cpp src\editor.cpp src\test.cpp || exit /b 1
set CORE=build\docx.obj build\rtf.obj build\image.obj build\editor.obj build\miniz.obj build\pugixml.obj
link /nologo /out:build\test.exe build\test.obj %CORE% user32.lib ole32.lib || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\skrivark.res src\skrivark.rc || exit /b 1
cl %FLAGS% /W4 /Fo:build\ src\docops.cpp src\frame.cpp src\dialogs.cpp || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF /out:build\skrivark.exe build\docops.obj build\frame.obj build\dialogs.obj %CORE% build\skrivark.res || exit /b 1
echo built build\skrivark.exe
