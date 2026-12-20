@echo off
rem The game's output (stdout + stderr) goes to logs\client_DATE_TIME.log.
cd /d "%~dp0"
if not exist logs mkdir logs
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
set LOG=logs\client_%STAMP%.log
echo Log: %LOG%
.\build\win64\spyro.exe --join 127.0.0.1 --name Amico --set debug.start.level=10 > "%LOG%" 2>&1
echo Partita terminata (codice %ERRORLEVEL%). Log salvato in %LOG%
