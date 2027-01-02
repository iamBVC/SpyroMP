<#
.SYNOPSIS
  Configures and builds SpyroMP for Windows x64 (MSVC + Ninja).

.DESCRIPTION
  Needs Visual Studio 2022 with the C++ compiler, CMake 3.21+, Ninja,
  Python 3.10+, Git for Windows (Git Bash), and the toolchain in
  build/toolchain (wasi-sdk, wabt, SDL3). Whatever is missing is installed:
  the programs with winget (after asking, unless -Yes), the toolchain with
  tools/setup_toolchain.sh through Git Bash. Deleting the build folder deletes
  the toolchain too; the next build installs it again.

.EXAMPLE
  ./build.ps1            # Release build into build/win64
  ./build.ps1 -Yes       # install missing programs without asking
  ./build.ps1 -Setup     # re-run the toolchain setup (and its checks)
  ./build.ps1 -Clean     # wipe build/win64 first (the toolchain is kept)
  ./build.ps1 -Run       # build, then start the game
#>
param(
  [ValidateSet('Release', 'RelWithDebInfo', 'Debug')]
  [string]$Config = 'Release',
  [switch]$Setup,
  [switch]$Yes,
  [switch]$Clean,
  [switch]$Run
)

$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
$BuildDir = Join-Path $Root 'build/win64'
$Toolchain = Join-Path $Root 'build/toolchain'
$LogFile = Join-Path $Root 'build/build.log'

# Prints a problem and how to fix it, then stops (exit code 1), without
# PowerShell's stack trace.
function Stop-Build([string]$Problem, [string[]]$Fix) {
  Write-Host ''
  Write-Host "ERROR: $Problem" -ForegroundColor Red
  foreach ($line in $Fix) { Write-Host "  $line" -ForegroundColor Yellow }
  Write-Host ''
  exit 1
}

function Write-Step([string]$Text) { Write-Host "==> $Text" -ForegroundColor Cyan }

# Git Bash (Git for Windows' bin/bash.exe). git.exe can be found in cmd/,
# bin/ or mingw64/bin/ depending on how PATH was set up, so each one found is
# walked up; then Git for Windows' registered install folder, then the default.
function Find-GitBash {
  $candidates = @()
  foreach ($git in @(Get-Command git.exe -All -ErrorAction SilentlyContinue)) {
    $dir = Split-Path $git.Source -Parent
    for ($up = 0; $up -lt 3 -and $dir; $up++) {
      $candidates += Join-Path $dir 'bin/bash.exe'
      $dir = Split-Path $dir -Parent
    }
  }
  foreach ($key in 'HKLM:\SOFTWARE\GitForWindows', 'HKCU:\SOFTWARE\GitForWindows') {
    $installPath = (Get-ItemProperty $key -ErrorAction SilentlyContinue).InstallPath
    if ($installPath) { $candidates += Join-Path $installPath 'bin/bash.exe' }
  }
  $candidates += Join-Path $env:ProgramFiles 'Git/bin/bash.exe'
  foreach ($c in $candidates) { if (Test-Path $c) { return (Resolve-Path $c).Path } }
  return $null
}

# --- installing what is missing ---------------------------------------------------

# Reads PATH back from the registry, so programs installed during this run are
# found without opening a new window; keeps what this process added (MSVC).
function Update-SessionPath {
  $machine = [Environment]::GetEnvironmentVariable('Path', 'Machine')
  $user = [Environment]::GetEnvironmentVariable('Path', 'User')
  $known = @(
    (Join-Path $env:LOCALAPPDATA 'Microsoft/WinGet/Links'),
    (Join-Path $env:ProgramFiles 'CMake/bin'),
    (Join-Path $env:ProgramFiles 'Git/cmd')
  ) + @(Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Programs/Python') -Directory -Filter 'Python3*' `
        -ErrorAction SilentlyContinue | Sort-Object Name -Descending |
        ForEach-Object { $_.FullName; Join-Path $_.FullName 'Scripts' })
  $parts = @($env:Path -split ';') + @("$machine;$user" -split ';') + $known |
    Where-Object { $_ -and (Test-Path $_) } | Select-Object -Unique
  $env:Path = $parts -join ';'
}

# Installs the programs in $Packages (each @{ Name; Id; Extra }) with winget,
# after asking (or not, with -Yes). Stops the build if that is not possible.
function Install-Programs($Packages) {
  Write-Host ''
  Write-Host 'These programs are needed and missing:' -ForegroundColor Yellow
  foreach ($p in $Packages) { Write-Host "  - $($p.Name)" -ForegroundColor Yellow }
  if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
    Stop-Build 'They cannot be installed automatically: winget is not available.' @(
      'Install "App Installer" from the Microsoft Store (it provides winget), or',
      'install the programs above by hand, then run .\build.ps1 again.')
  }
  if (-not $Yes) {
    $answer = Read-Host 'Install them now with winget? Windows may ask for permission [Y/n]'
    if ($answer -and $answer -notmatch '^(y|yes|s|si)$') {
      Stop-Build 'The missing programs were not installed.' @(
        'Install them by hand, or run .\build.ps1 again and answer Y.')
    }
  }
  foreach ($p in $Packages) {
    Write-Step "Installing $($p.Name) (winget $($p.Id))"
    $wingetArgs = @('install', '--id', $p.Id, '--exact', '--source', 'winget',
      '--accept-package-agreements', '--accept-source-agreements') + $p.Extra
    & winget @wingetArgs
    # winget returns non-zero also for "already installed": PATH decides below.
  }
  Update-SessionPath
}

# --- the tools on PATH ---------------------------------------------------------

Write-Step 'Checking the build tools'
Update-SessionPath

function Test-Python {
  $py = Get-Command python -ErrorAction SilentlyContinue
  if (-not $py -or $py.Source -like '*WindowsApps*') { return $false }
  $v = (& python -c "import sys; print('%d.%d' % sys.version_info[:2])") 2>$null
  return $v -and [version]$v -ge [version]'3.10'
}
function Test-CMake {
  if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { return $false }
  $v = (cmake --version | Select-Object -First 1) -replace '^cmake version\s+', '' -replace '-.*$', ''
  return [version]$v -ge [version]'3.21'
}
function Test-VisualCpp {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
  if (-not (Test-Path $vswhere)) { return $false }
  $vs = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  return [bool]$vs
}

$needed = @()
if (-not (Test-CMake)) {
  $needed += @{ Name = 'CMake 3.21 or newer'; Id = 'Kitware.CMake'; Extra = @() }
}
if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
  $needed += @{ Name = 'Ninja'; Id = 'Ninja-build.Ninja'; Extra = @() }
}
if (-not (Test-Python)) {
  $needed += @{ Name = 'Python 3.12'; Id = 'Python.Python.3.12'
    Extra = @('--override', '/quiet InstallAllUsers=0 PrependPath=1 Include_launcher=0') }
}
if (-not (Find-GitBash)) {
  $needed += @{ Name = 'Git for Windows (Git Bash)'; Id = 'Git.Git'; Extra = @() }
}
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -and -not (Test-VisualCpp)) {
  $needed += @{ Name = 'Visual Studio 2022 Build Tools with the C++ compiler (~3 GB)'
    Id = 'Microsoft.VisualStudio.2022.BuildTools'
    Extra = @('--override', '--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended') }
}
if ($needed.Count -gt 0) {
  Install-Programs $needed
  $still = @()
  if (-not (Test-CMake)) { $still += 'CMake 3.21+ : https://cmake.org/download/' }
  if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) { $still += 'Ninja       : https://github.com/ninja-build/ninja/releases' }
  if (-not (Test-Python)) { $still += 'Python 3.10+: https://www.python.org/downloads/ (tick "Add python.exe to PATH")' }
  if (-not (Find-GitBash)) { $still += 'Git         : https://git-scm.com/download/win' }
  if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -and -not (Test-VisualCpp)) {
    $still += 'Visual Studio 2022 with "Desktop development with C++": https://visualstudio.microsoft.com/'
  }
  if ($still.Count -gt 0) {
    Stop-Build 'Some programs are still missing after the installation:' ($still + @(
        'If they were just installed, open a new PowerShell window and run .\build.ps1 again;',
        'otherwise install them by hand from the links above.'))
  }
}

# --- MSVC ------------------------------------------------------------------------

# Load the MSVC x64 environment (cl, link, Windows SDK) into this process.
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
  Write-Step 'Loading the Visual Studio C++ environment'
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
  $vs = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  $vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
  cmd /c "`"$vcvars`" >nul 2>nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
  }
  if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    Stop-Build "Could not load the C++ environment from $vcvars." @(
      'Repair Visual Studio from the Visual Studio Installer, then try again.')
  }
}

# --- the toolchain (wasi-sdk, wabt, SDL3) ----------------------------------------

# Installed into build/toolchain whenever it is missing (it is not in the
# repository, and deleting the build folder deletes it), on -Setup, or when
# the pinned SDL3 has changed.
$toolchainReady = Test-Path (Join-Path $Toolchain 'wasm2c-runtime/wasm-rt-impl.c')
# Also when tools/setup_toolchain.sh names another SDL3 than the installed one.
$sdlWanted = ''
if ((Get-Content (Join-Path $Root 'tools/setup_toolchain.sh') -Raw) -match '(?m)^SDL3_VERSION="([^"]+)"') { $sdlWanted = "$($Matches[1]) static" }
$sdlStamp = Join-Path $Toolchain 'sdl3/VERSION'
$sdlFound = ''
if (Test-Path $sdlStamp) { $sdlFound = "$(Get-Content $sdlStamp -TotalCount 1)".Trim() }
$sdlOutdated = $toolchainReady -and $sdlWanted -and ($sdlFound -ne $sdlWanted)
if ($sdlOutdated) {
  Write-Host "SDL3 has changed version: updating it (from '$sdlFound' to '$sdlWanted')." -ForegroundColor Yellow
}
if ($Setup -or $sdlOutdated -or -not $toolchainReady) {
  $bash = Find-GitBash
  if (-not $toolchainReady) {
    Write-Host ''
    Write-Host "The toolchain (wasi-sdk, wabt, SDL3) is missing from $Toolchain." -ForegroundColor Yellow
    Write-Host 'Installing it now: it downloads about 600 MB and takes a few minutes.' -ForegroundColor Yellow
  }
  Write-Step "Installing the toolchain with $bash"
  # A login shell, for Git Bash's full PATH (curl, tar), that stays in the
  # current folder (CHERE_INVOKING); no quoted arguments, which Windows
  # PowerShell 5.1 mangles on the way to native programs.
  Push-Location $Root
  $env:CHERE_INVOKING = '1'
  try {
    & $bash -l tools/setup_toolchain.sh
    $setupExit = $LASTEXITCODE
  } finally {
    Remove-Item env:CHERE_INVOKING -ErrorAction SilentlyContinue
    Pop-Location
  }
  if ($setupExit -ne 0 -or -not (Test-Path (Join-Path $Toolchain 'wasm2c-runtime/wasm-rt-impl.c'))) {
    Stop-Build "The toolchain setup failed (exit code $setupExit)." @(
      'Read the "error:" line above. Common causes: no internet connection, a proxy',
      'or antivirus blocking the downloads, or a missing tool it names.',
      'Fix it and run .\build.ps1 again: finished parts are not redone.')
  }
}

# --- the disc (only a warning: building does not need it) -------------------------

if (-not (Get-ChildItem (Join-Path $Root 'disc') -Filter '*.cue' -ErrorAction SilentlyContinue)) {
  Write-Host 'WARNING: no .cue file in disc\. The game builds, but to play it you need your' -ForegroundColor Yellow
  Write-Host '         own disc image (.cue + .bin) in that folder.' -ForegroundColor Yellow
}

# --- configure and build ------------------------------------------------------------

if ($Clean -and (Test-Path $BuildDir)) {
  Write-Step "Deleting $BuildDir"
  Remove-Item -Recurse -Force $BuildDir
}
New-Item -ItemType Directory -Force (Split-Path $LogFile) | Out-Null

# Runs a command with its output shown and also kept in the log.
function Invoke-Logged([string]$What, [scriptblock]$Command) {
  Write-Step $What
  & $Command 2>&1 | Tee-Object -FilePath $LogFile -Append | Out-Host
  return $LASTEXITCODE
}

Set-Content -Path $LogFile -Value "SpyroMP build $(Get-Date -Format s)" -Encoding utf8
$rc = Invoke-Logged 'Configuring with CMake' {
  cmake -S $Root -B $BuildDir -G Ninja "-DCMAKE_BUILD_TYPE=$Config"
}
if ($rc -ne 0) {
  Stop-Build "CMake configuration failed (exit code $rc)." @(
    'Look for "CMake Error" in the output above or in:',
    "    $LogFile",
    'If you moved or renamed the project folder, run .\build.ps1 -Clean.')
}
$rc = Invoke-Logged 'Compiling' { cmake --build $BuildDir }
if ($rc -ne 0) {
  Stop-Build "Compilation failed (exit code $rc)." @(
    'The first "error" line in the output above (or in the log) is the cause:',
    "    $LogFile",
    'If the build folder came from another place or an older version, try .\build.ps1 -Clean.')
}

$exe = Join-Path $BuildDir 'spyro.exe'
Write-Host ''
Write-Host "Built $exe" -ForegroundColor Green
if ($Run) {
  & $exe
}
