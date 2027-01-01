@echo off
rem Sends a bot into a game: a player that plays by itself, with no window of
rem its own. It follows the host, attacks the enemies near them and, when hurt,
rem hunts animals for their butterflies. What it does shows here; the rest of
rem its output goes to logs\bot_DATE_TIME.log.
rem
rem   StartBot.bat [NAME] [HOST]
rem
rem NAME is "Bot" and HOST (IP or IP:port) is this PC unless given. Start it
rem again, with another name, for more bots.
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
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss_fff"') do set STAMP=%%t
set NAME=%~1
if "%NAME%"=="" set NAME=Player
set HOST=%~2
if "%HOST%"=="" set HOST=127.0.0.1

title SpyroMP bot: %NAME%
set LOG=logs\bot_%STAMP%.log
echo %NAME% joins the game at %HOST% and follows its host. Log: %LOG%
echo If the game is not running yet, it waits for it.
echo Close this window, or press Ctrl+C, to send it away.
echo.
"%EXE%" --bot --join %HOST% --name "%NAME%" > "%LOG%" 2>&1
echo The bot has left (exit code %ERRORLEVEL%). Log saved in %LOG%
echo Press any key to close this window . . .
pause >nul
