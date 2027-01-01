@echo off
rem Package.bat - puts the built game, the disc image in disc\, the launch
rem scripts and a short guide in dist\SpyroMP_DATE.zip, to give to other
rem players. Build the game first (.\build.ps1). dist\ is git-ignored.
setlocal
cd /d "%~dp0"

set EXE=build\win64\spyro.exe
if not exist "%EXE%" (
  echo ERROR: %EXE% not found. Build the game first with .\build.ps1
  goto :fail
)
if not exist disc\*.cue (
  echo ERROR: no .cue file in the disc folder.
  goto :fail
)
if not exist disc\*.bin (
  echo ERROR: no .bin file in the disc folder.
  goto :fail
)
where tar >nul 2>nul
if errorlevel 1 (
  echo ERROR: tar.exe not found ^(included in Windows 10 1803 and later^).
  goto :fail
)

for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmm"') do set STAMP=%%t
set STAGE=dist\SpyroMP
set ZIP=dist\SpyroMP_%STAMP%.zip

echo Gathering the files in %STAGE% ...
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%\disc" "%STAGE%\licenses" || goto :fail

copy /y "%EXE%" "%STAGE%\" >nul || goto :fail
rem The whole disc folder (every .cue and its tracks), not .gitkeep.
robocopy disc "%STAGE%\disc" /e /xf .gitkeep /njh /njs /ndl /nfl /np >nul
if errorlevel 8 goto :fail
copy /y StartHost.bat "%STAGE%\" >nul || goto :fail
copy /y StartClient.bat "%STAGE%\" >nul || goto :fail
copy /y StartBot.bat "%STAGE%\" >nul || goto :fail
copy /y tools\package\README.md "%STAGE%\README.md" >nul || goto :fail
copy /y spyro.example.toml "%STAGE%\" >nul || goto :fail
copy /y README.md "%STAGE%\licenses\SpyroMP-README.md" >nul
rem Licenses of the open-source parts built into spyro.exe.
copy /y third_party\psyz\LICENSE "%STAGE%\licenses\psyz.txt" >nul
copy /y third_party\imgui\LICENSE.txt "%STAGE%\licenses\imgui.txt" >nul
copy /y third_party\implot\LICENSE "%STAGE%\licenses\implot.txt" >nul
copy /y third_party\tomlc17\LICENSE "%STAGE%\licenses\tomlc17.txt" >nul
if exist build\toolchain\sdl3\licenses (
  robocopy build\toolchain\sdl3\licenses "%STAGE%\licenses\SDL3" /e /njh /njs /ndl /nfl /np >nul
)

echo Creating %ZIP% ^(the disc image is large, this takes a while^) ...
if exist "%ZIP%" del /q "%ZIP%"
pushd dist
tar -a -c -f "SpyroMP_%STAMP%.zip" SpyroMP
set RC=%ERRORLEVEL%
popd
if not "%RC%"=="0" (
  echo ERROR: creating the zip failed.
  goto :fail
)
rmdir /s /q "%STAGE%"

for %%z in ("%ZIP%") do set SIZE=%%~zz
echo.
echo Done: %ZIP% ^(%SIZE% bytes^)
echo Players extract it and start StartHost.bat or StartClient.bat.
echo README.md in the zip explains networking and controls.
if /i not "%~1"=="/nopause" echo Press any key to close this window . . .
if /i not "%~1"=="/nopause" pause >nul
exit /b 0

:fail
echo Package NOT created.
if /i not "%~1"=="/nopause" echo Press any key to close this window . . .
if /i not "%~1"=="/nopause" pause >nul
exit /b 1
