@echo off
setlocal
cd /d "%~dp0"
if not defined MSYS2_ROOT set "MSYS2_ROOT=C:\msys64"
if not exist "%MSYS2_ROOT%\usr\bin\bash.exe" (
  echo Install MSYS2 UCRT64 or set MSYS2_ROOT to its directory. See README.md.
  exit /b 1
)
set "CHERE_INVOKING=1"
set "MSYSTEM=UCRT64"
set "TARGET=windows"
if /i "%~1"=="test" set "TARGET=test-windows"
if /i "%~1"=="package" set "TARGET=package-windows"
"%MSYS2_ROOT%\usr\bin\bash.exe" -lc "make %TARGET%"
if errorlevel 1 exit /b 1
echo Built "%CD%\build\win\twitch.mpv.exe"
