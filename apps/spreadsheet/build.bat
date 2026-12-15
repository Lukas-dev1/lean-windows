@echo off
rem Builds build\kalkylark.exe and runs the self-test. Needs Visual Studio 2022 (C++ tools).
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
if not exist build mkdir build
set FLAGS=/nologo /c /O2 /MT /EHsc /utf-8 /std:c++20 /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS
if not exist build\miniz.obj cl %FLAGS% /W0 /Fo:build\ vendor\miniz.c vendor\pugixml.cpp || exit /b 1
cl %FLAGS% /W4 /Fo:build\ src\formula.cpp src\format.cpp src\io.cpp src\test.cpp || exit /b 1
set CORE=build\formula.obj build\format.obj build\io.obj build\miniz.obj build\pugixml.obj
rem deep formula chains recurse; a 64 MB reserved stack (committed only as used) keeps them safe
link /nologo /STACK:67108864 /out:build\test.exe build\test.obj %CORE% || exit /b 1
build\test.exe || exit /b 1
rc /nologo /fo build\kalkylark.res src\kalkylark.rc || exit /b 1
cl %FLAGS% /W4 /Fo:build\ src\app.cpp src\grid.cpp src\frame.cpp src\dialogs.cpp || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF /STACK:67108864 /out:build\kalkylark.exe build\app.obj build\grid.obj build\frame.obj build\dialogs.obj %CORE% build\kalkylark.res || exit /b 1
echo built build\kalkylark.exe
