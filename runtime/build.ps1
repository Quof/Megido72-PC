# Build m72host on Windows with the portable toolchain in ..\tools (llvm-mingw + CMake + Ninja).
# usage: .\build.ps1 [-Config RelWithDebInfo|Debug|Release] [-Clean]
param([string]$Config = "RelWithDebInfo", [switch]$Clean)
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$Tools = Join-Path $Root "tools"
$llvm = Get-ChildItem $Tools -Directory -Filter "llvm-mingw-*" | Select-Object -First 1
$cmake = Get-ChildItem $Tools -Directory -Filter "cmake-*" | Select-Object -First 1
$env:PATH = "$($llvm.FullName)\bin;$($cmake.FullName)\bin;$Tools\ninja;$env:PATH"
$Build = Join-Path $PSScriptRoot "build-win"
if ($Clean -and (Test-Path $Build)) { Remove-Item -Recurse -Force $Build }
cmake -S $PSScriptRoot -B $Build -G Ninja "-DCMAKE_BUILD_TYPE=$Config" `
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-DBOOST_ROOT=$Tools\boost\boost-1.92.0"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
cmake --build $Build --parallel
exit $LASTEXITCODE
