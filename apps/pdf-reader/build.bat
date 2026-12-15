@echo off
rem Builds build\dokvy.exe (with pdfium.dll next to it) and runs the self-test. Needs Visual Studio 2022 (C++ tools).
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
copy /y vendor\pdfium\bin\pdfium.dll build\ >nul || exit /b 1
set FLAGS=/nologo /c /O2 /MT /EHsc /utf-8 /std:c++20 /W4 /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Ivendor\pdfium\include
set LIBS=vendor\pdfium\lib\pdfium.dll.lib user32.lib gdi32.lib ole32.lib windowscodecs.lib
cl %FLAGS% /Fo:build\ src\doc.cpp src\test.cpp || exit /b 1
link /nologo /out:build\test.exe build\test.obj build\doc.obj %LIBS% || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\dokvy.res src\dokvy.rc || exit /b 1
cl %FLAGS% /Fo:build\ src\main.cpp src\view.cpp src\sign.cpp || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:src\dokvy.manifest /OPT:REF /OPT:ICF /out:build\dokvy.exe build\main.obj build\view.obj build\sign.obj build\doc.obj build\dokvy.res %LIBS% comctl32.lib comdlg32.lib shell32.lib uxtheme.lib dwmapi.lib gdiplus.lib advapi32.lib || exit /b 1
echo built build\dokvy.exe
