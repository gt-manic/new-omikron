# CI steps on Windows: configure, build, test (the twin of scripts/ci.sh).
# Requires: Visual Studio 2022 or later (or its Build Tools) with the C++ workload, CMake and Ninja, and VCPKG_ROOT pointing to a vcpkg clone.
# Usage: scripts\ci.ps1 [preset]   (default: windows-debug, with ASan; windows-arm64-release cross-compiles for ARM64)
param([string]$Preset = 'windows-debug')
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
# An x64 host cannot run ARM64 binaries: a cross-compiled build stops after the build.
if ($target -eq 'arm64' -and $env:PROCESSOR_ARCHITECTURE -ne 'ARM64') {
  Write-Host "ARM64 build cross-compiled on $($env:PROCESSOR_ARCHITECTURE): tests skipped (they need a Windows on ARM machine)"
  exit 0
}
& ctest --preset $Preset
exit $LASTEXITCODE
