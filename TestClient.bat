@echo off
rem Local test: joins 127.0.0.1 as TestClient (start TestHost.bat too).
rem Output goes to logs\testclient_DATE_TIME.log.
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
set LOG=logs\testclient_%STAMP%.log
echo Local test: TestClient joins 127.0.0.1. Log: %LOG%
"%EXE%" --join 127.0.0.1 --name TestClient > "%LOG%" 2>&1
echo The game has closed (exit code %ERRORLEVEL%). Log saved in %LOG%
