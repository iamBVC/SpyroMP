@echo off
rem Local test: hosts as TestHost. Start TestClient.bat on the same PC.
rem Output goes to logs\testhost_DATE_TIME.log.
setlocal
cd /d "%~dp0"
rem spyro.exe: next to this script (the zip from Package.bat) or in the build.
set EXE=.\spyro.exe
if not exist "%EXE%" set EXE=.\build\win64\spyro.exe
if not exist "%EXE%" (
  echo spyro.exe not found. Build the game with .\build.ps1, or extract
  echo the whole zip into a folder and start the script from there.
  echo Press any key to close this window . . .
  pause >nul
  exit /b 1
)
if not exist logs mkdir logs
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
set LOG=logs\testhost_%STAMP%.log
echo Local test: hosting as TestHost. Log: %LOG%
"%EXE%" --host --name TestHost --set debug.start.level=10 > "%LOG%" 2>&1
echo The game has closed (exit code %ERRORLEVEL%). Log saved in %LOG%
