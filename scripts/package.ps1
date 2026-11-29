# Builds the game's Windows distribution package (.zip; see cmake/packaging.cmake) in build\<preset>\package (the twin of scripts/package.sh).
# Requires: same as scripts\ci.ps1. Usage: scripts\package.ps1 [preset]   (default: windows-release; windows-arm64-release for ARM64)
param([string]$Preset = 'windows-release')
$ErrorActionPreference = 'Stop'

if (-not $env:VCPKG_ROOT) {
  Write-Error "VCPKG_ROOT is not set"
}

# Outside a "Developer PowerShell" prompt for the preset's architecture, load the MSVC environment (scripts\msvc_env.ps1).
. (Join-Path $PSScriptRoot 'msvc_env.ps1')
$target = Enter-MsvcEnvironment $Preset

Set-Location (Join-Path $PSScriptRoot '..')

foreach ($step in @(@('--preset', $Preset), @('--build', '--preset', $Preset))) {
  & cmake @step
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
Set-Location (Join-Path 'build' $Preset)
if (Test-Path package) { Remove-Item -Recurse -Force package }
& cpack --config CPackConfig.cmake
exit $LASTEXITCODE
