@echo off
rem The game's output (stdout + stderr) goes to logs\host_DATE_TIME.log.
cd /d "%~dp0"
if not exist logs mkdir logs
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
set LOG=logs\host_%STAMP%.log
echo Log: %LOG%
.\build\win64\spyro.exe --host --name Brian --set debug.start.level=10 > "%LOG%" 2>&1
echo Partita terminata (codice %ERRORLEVEL%). Log salvato in %LOG%
