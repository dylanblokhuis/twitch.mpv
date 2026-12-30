@echo off
setlocal
cd /d "%~dp0"
echo Testing hardware video decoding with a short local, silent H.264 clip.
echo No Twitch connection or login is needed.
echo.
app-tests.exe --show --check-gpu
set "RESULT=%ERRORLEVEL%"
echo.
if "%RESULT%"=="0" (
  echo PASS - This computer presented hardware-decoded D3D11VA frames.
) else (
  echo A hardware decode could not be verified. See the output above.
  echo The main player also supports software decoding.
)
echo.
pause
exit /b %RESULT%
