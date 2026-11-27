# CI steps on Windows: configure, build, test (the twin of scripts/ci.sh).
# Requires: Visual Studio 2022 or later (or its Build Tools) with the C++ workload, CMake and Ninja, and VCPKG_ROOT pointing to a vcpkg clone.
# Usage: scripts\ci.ps1 [preset]   (default: windows-debug, with ASan)
param([string]$Preset = 'windows-debug')
$ErrorActionPreference = 'Stop'

if (-not $env:VCPKG_ROOT) {
  Write-Error "VCPKG_ROOT is not set"
}

# Outside a "Developer PowerShell" prompt, load the MSVC x64 environment (Visual Studio's cl, ninja, cmake).
if (-not (Get-Command cl -ErrorAction SilentlyContinue)) {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vs) { Write-Error "MSVC not found (vswhere)" }
  Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
  Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
}

Set-Location (Join-Path $PSScriptRoot '..')

foreach ($step in @(@('--preset', $Preset), @('--build', '--preset', $Preset))) {
  & cmake @step
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
& ctest --preset $Preset
exit $LASTEXITCODE
