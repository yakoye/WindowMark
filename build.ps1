param([string]$BuildDir = $env:WINDOWMARK_BUILD_DIR)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
if (!$BuildDir) { $BuildDir = 'build/current' }
cmake -S . -B $BuildDir -A x64 -DWINDOWMARK_BUILD_TESTS=ON
if ($LASTEXITCODE) { exit $LASTEXITCODE }
cmake --build $BuildDir --config Release --parallel
if ($LASTEXITCODE) { exit $LASTEXITCODE }
ctest --test-dir $BuildDir -C Release --output-on-failure
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$exe = Get-Item (Join-Path $BuildDir 'Release/WindowMark.exe')
Write-Host "WindowMark $($exe.VersionInfo.ProductVersion) - $($exe.FullName)"
