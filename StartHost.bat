@echo off
rem Hosts a game. Output goes to logs\host_DATE_TIME.log.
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
rem Host name: asked each time, Enter keeps the last one (name.txt).
set LAST=
if exist name.txt set /p LAST=<name.txt
set NAME=
if "%LAST%"=="" (
  set /p NAME=Host name: 
) else (
  set /p NAME=Host name [Enter = %LAST%]: 
)
if "%NAME%"=="" set NAME=%LAST%
if "%NAME%"=="" set NAME=Host
> name.txt echo %NAME%

set LOG=logs\host_%STAMP%.log
echo.
echo Hosting the game as %NAME%. Other players join your IP address,
echo UDP port 47300 ^(forward it on your router to play over the Internet^).
echo Log: %LOG%
"%EXE%" --host --name "%NAME%" > "%LOG%" 2>&1
echo The game has closed (exit code %ERRORLEVEL%). Log saved in %LOG%
echo Press any key to close this window . . .
pause >nul
