# Attaches a folder's new-omikron-* packages to a Gitea Release (the Windows twin of "scripts/release.sh upload", called by
# .gitea/workflows/release.yml): assets with the same name are replaced (job rerun); their SHA-256 (sha256=<digest>  <name>,
# separated by ";") is written to $GITHUB_OUTPUT for the check in "scripts/release.sh checksums".
# Variables: RELEASE_API (.../api/v1/repos/<owner>/<repo>) and RELEASE_TOKEN. Usage: scripts\release.ps1 <tag> <id> <dir>
param([Parameter(Mandatory)][string]$Tag, [Parameter(Mandatory)][string]$Id, [Parameter(Mandatory)][string]$Dir)
$ErrorActionPreference = 'Stop'

if (-not $env:RELEASE_API) { Write-Error "RELEASE_API is not set" }
if (-not $env:RELEASE_TOKEN) { Write-Error "RELEASE_TOKEN is not set" }
$headers = @{ Authorization = "token $env:RELEASE_TOKEN" }
$version = $Tag -replace '^v', ''

$sums = @()
$files = @(Get-ChildItem -File (Join-Path $Dir 'new-omikron-*'))
if ($files.Count -eq 0) { Write-Error "No package in $Dir" }
foreach ($file in $files) {
  # The package version comes from `git describe` (cmake/version.cmake): it must be the tag's, without "+..." or ".dirty".
  if (-not $file.Name.StartsWith("new-omikron-$version-")) { Write-Error "$($file.Name) does not carry the version of $Tag" }
  foreach ($asset in @(Invoke-RestMethod -Headers $headers "$env:RELEASE_API/releases/$Id/assets")) {
    if ($asset.name -eq $file.Name) {
      Invoke-RestMethod -Method Delete -Headers $headers "$env:RELEASE_API/releases/$Id/assets/$($asset.id)" | Out-Null
    }
  }
  # PowerShell 5 has no multipart upload: use curl.exe, shipped with Windows 10 and later.
  & curl.exe -sS --fail-with-body -X POST -H "Authorization: token $env:RELEASE_TOKEN" -F "attachment=@$($file.FullName)" `
    "$env:RELEASE_API/releases/$Id/assets?name=$($file.Name)" | Out-Null
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  Write-Output "Attached: $($file.Name)"
  $sums += "$((Get-FileHash -Algorithm SHA256 $file.FullName).Hash.ToLowerInvariant())  $($file.Name)"
}
# Without a BOM (Out-File -Encoding utf8 writes one under PowerShell 5).
[IO.File]::AppendAllText($env:GITHUB_OUTPUT, "sha256=$($sums -join ';')`n")
