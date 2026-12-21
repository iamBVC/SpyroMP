@echo off
rem Joins a game. Output goes to logs\client_DATE_TIME.log.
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
rem Player name: asked each time, Enter keeps the last one (name.txt).
set LAST=
if exist name.txt set /p LAST=<name.txt
set NAME=
if "%LAST%"=="" (
  set /p NAME=Player name: 
) else (
  set /p NAME=Player name [Enter = %LAST%]: 
)
if "%NAME%"=="" set NAME=%LAST%
if "%NAME%"=="" set NAME=Player
> name.txt echo %NAME%

rem Server IP address, IP or IP:port: asked each time, Enter keeps the last one (host.txt).
set LAST=
if exist host.txt set /p LAST=<host.txt
set HOST=
if "%LAST%"=="" (
  set /p HOST=Server IP address, IP or IP:port: 
) else (
  set /p HOST=Server IP address, IP or IP:port [Enter = %LAST%]: 
)
if "%HOST%"=="" set HOST=%LAST%
if "%HOST%"=="" (
  echo The server's IP address is needed.
  echo Press any key to close this window . . .
  pause >nul
  exit /b 1
)
> host.txt echo %HOST%

set LOG=logs\client_%STAMP%.log
echo.
echo Joining %HOST% as %NAME%. Log: %LOG%
"%EXE%" --join %HOST% --name "%NAME%" > "%LOG%" 2>&1
echo The game has closed (exit code %ERRORLEVEL%). Log saved in %LOG%
echo Press any key to close this window . . .
pause >nul
