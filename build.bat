@echo off
rem Builds all twelve apps and the setup, running every self-test, and packs the release into dist\.
rem Needs Visual Studio 2022 with the C++ tools. Optional: set LW_VERSION=1.2.3 first.
setlocal
cd /d "%~dp0"
if not defined LW_VERSION set LW_VERSION=dev
for %%a in (calculator spreadsheet word-processor presentations notepad task-manager pdf-reader photo-viewer file-search screenshot media-player archiver) do (
  echo === %%a
  call "apps\%%a\build.bat" || (echo *** %%a failed & exit /b 1)
)
echo === installer
call installer\build.bat || (echo *** installer failed & exit /b 1)

if exist dist rd /s /q dist
mkdir dist\lean-windows || exit /b 1
call :pack calculator Kalkylator kalkylator.exe || exit /b 1
call :pack spreadsheet Kalkylark kalkylark.exe || exit /b 1
call :pack word-processor Skrivark skrivark.exe || exit /b 1
call :pack presentations Bildspel bildspel.exe || exit /b 1
call :pack notepad Anteckna anteckna.exe || exit /b 1
call :pack task-manager Aktivitet aktivitet.exe || exit /b 1
call :pack pdf-reader Dokvy dokvy.exe || exit /b 1
copy /y apps\pdf-reader\build\pdfium.dll dist\lean-windows\Dokvy\ >nul || exit /b 1
call :pack photo-viewer Bildvy bildvy.exe || exit /b 1
call :pack file-search Hitta hitta.exe || exit /b 1
call :pack screenshot Klipp klipp.exe || exit /b 1
call :pack media-player Spela spela.exe || exit /b 1
call :pack archiver Packa packa.exe || exit /b 1
copy /y installer\build\lw-redirect.exe dist\lean-windows\ >nul || exit /b 1
copy /y installer\build\lean-windows-setup.exe dist\ >nul || exit /b 1
copy /y installer\install.ps1 dist\ >nul || exit /b 1
pushd dist\lean-windows
tar -a -cf "..\lean-windows-%LW_VERSION%-x64.zip" Kalkylator Kalkylark Skrivark Bildspel Anteckna Aktivitet Dokvy Bildvy Hitta Klipp Spela Packa lw-redirect.exe || (popd & exit /b 1)
popd
powershell -NoProfile -Command "Get-ChildItem dist -File | Sort-Object Name | ForEach-Object { (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower() + '  ' + $_.Name } | Set-Content -Encoding ascii dist\SHA256SUMS.txt" || exit /b 1
echo.
echo release files in dist\:
dir /b dist
exit /b 0

:pack
mkdir "dist\lean-windows\%2" || exit /b 1
copy /y "apps\%1\build\%3" "dist\lean-windows\%2\" >nul || exit /b 1
exit /b 0