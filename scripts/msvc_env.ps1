# Loads the MSVC environment (Visual Studio's cl, ninja, cmake and cpack) for a preset's target architecture: dot-sourced by ci.ps1 and package.ps1.
# Presets whose name contains "arm64" target ARM64 (cross-compiled from an x64 host); the others target x64.
function Enter-MsvcEnvironment([string]$Preset) {
  $target = if ($Preset -match 'arm64') { 'arm64' } else { 'x64' }
  $hostArch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
  # Already in a developer prompt for this target (VSCMD_ARG_TGT_ARCH is set by VsDevCmd): nothing to do.
  if ($env:VSCMD_ARG_TGT_ARCH -eq $target) { return $target }
  if ($env:VSCMD_ARG_TGT_ARCH) { Write-Error "This prompt targets $($env:VSCMD_ARG_TGT_ARCH), preset $Preset needs ${target}: run from a plain PowerShell" }
  $component = if ($target -eq 'arm64') { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  $vs = & $vswhere -latest -products * -requires $component -property installationPath
  if (-not $vs) { Write-Error "MSVC for $target not found (vswhere, component $component)" }
  Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
  Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=$target -host_arch=$hostArch" | Out-Null
  return $target
}
