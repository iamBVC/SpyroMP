<#
.SYNOPSIS
  Configures and builds SpyroMP for Windows x64 (MSVC + Ninja).

.DESCRIPTION
  Needs, once: Visual Studio 2022 with the "Desktop development with C++"
  workload, CMake, Ninja, Python 3.10+, and the toolchain from
  tools/setup_toolchain.sh (run it from Git Bash).

.EXAMPLE
  ./build.ps1            # Release build into build/win64
  ./build.ps1 -Clean     # wipe build/win64 first
  ./build.ps1 -Run       # build, then start the game
#>
param(
  [ValidateSet('Release', 'RelWithDebInfo', 'Debug')]
  [string]$Config = 'Release',
  [switch]$Clean,
  [switch]$Run
)

$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
$BuildDir = Join-Path $Root 'build/win64'
$Toolchain = Join-Path $Root 'build/toolchain'

if (-not (Test-Path (Join-Path $Toolchain 'wasm2c-runtime/wasm-rt-impl.c'))) {
  throw "Toolchain missing: run 'bash tools/setup_toolchain.sh' from Git Bash first."
}

# Load the MSVC x64 environment (cl, link, Windows SDK) into this process.
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
  if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found: install Visual Studio 2022.' }
  $vs = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vs) { throw 'MSVC x64 tools not found (Desktop development with C++).' }
  $vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
  cmd /c "`"$vcvars`" >nul 2>nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
  }
}
foreach ($tool in 'cmake', 'ninja', 'python') {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found on PATH." }
}

if ($Clean -and (Test-Path $BuildDir)) { Remove-Item -Recurse -Force $BuildDir }

cmake -S $Root -B $BuildDir -G Ninja "-DCMAKE_BUILD_TYPE=$Config"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
cmake --build $BuildDir
if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }

$exe = Join-Path $BuildDir 'spyro.exe'
Write-Host "Built $exe"
if ($Run) {
  if (-not (Test-Path (Join-Path $Root 'spyro.toml'))) {
    throw 'No spyro.toml: copy spyro.example.toml to spyro.toml and set disc.'
  }
  & $exe --config (Join-Path $Root 'spyro.toml')
}
