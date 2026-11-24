# Builds the LOGOS browser simulator: one self-contained HTML file
# (dist/logos-sim.html) with the logos-core library compiled to WebAssembly.
#
# Requires the Emscripten SDK (https://emscripten.org). If emcc is not on the
# PATH, the script loads it from $env:EMSDK or C:\emsdk.
#
# Usage (PowerShell):  .\tools\simulator\build.ps1

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$lib = (Resolve-Path (Join-Path $here '..\..')).Path

if (-not (Get-Command em++ -ErrorAction SilentlyContinue)) {
  $emsdk = if ($env:EMSDK) { $env:EMSDK } else { 'C:\emsdk' }
  $envScript = Join-Path $emsdk 'emsdk_env.ps1'
  if (-not (Test-Path $envScript)) { throw "em++ not found and no emsdk at $emsdk" }
  & $envScript *> $null
}

$dist = Join-Path $here 'dist'
New-Item -ItemType Directory -Force $dist | Out-Null
$sources = @(Join-Path $here 'sim_api.cpp') + (Get-ChildItem (Join-Path $lib 'src\logos\*.cpp') | ForEach-Object { $_.FullName })

$emccArgs = @(
  '-std=c++17', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter',
  '-I', (Join-Path $lib 'src'),
  '-I', (Join-Path $lib 'tools\sim')
) + $sources + @(
  '--shell-file', (Join-Path $here 'shell.html'),
  '--pre-js', (Join-Path $here 'ui.js'),
  '-sSINGLE_FILE=1',
  '-sENVIRONMENT=web',
  '-sALLOW_MEMORY_GROWTH=1',
  '-sEXPORTED_RUNTIME_METHODS=UTF8ToString',
  '-o', (Join-Path $dist 'logos-sim.html')
)

& em++ @emccArgs
if ($LASTEXITCODE -ne 0) { throw "em++ failed ($LASTEXITCODE)" }
Write-Host "Built $(Join-Path $dist 'logos-sim.html')"
