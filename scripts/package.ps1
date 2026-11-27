# Builds the game's Windows distribution package (.zip; see cmake/packaging.cmake) in build\<preset>\package (the twin of scripts/package.sh).
# Requires: same as scripts\ci.ps1. Usage: scripts\package.ps1 [preset]   (default: windows-release)
param([string]$Preset = 'windows-release')
$ErrorActionPreference = 'Stop'

if (-not $env:VCPKG_ROOT) {
  Write-Error "VCPKG_ROOT is not set"
}

# Outside a "Developer PowerShell" prompt, load the MSVC x64 environment (Visual Studio's cl, ninja, cmake and cpack).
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
Set-Location (Join-Path 'build' $Preset)
if (Test-Path package) { Remove-Item -Recurse -Force package }
& cpack --config CPackConfig.cmake
exit $LASTEXITCODE
