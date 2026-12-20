<#
.SYNOPSIS
  Publish a MitcadToME fork release: sign the update manifest and upload the
  installer + manifest to the fork's GitHub Releases (self-hosted update channel).

.DESCRIPTION
  Run this in a build environment that has produced the Windows installer
  (see docs/fork-self-update.md). The private release seed is read from
  -KeyFile (or MITCAD_RELEASE_KEY_FILE); it is never committed or passed on the
  command line. The GitHub token is taken from MITCAD_GITHUB_TOKEN, else the
  Git Credential Manager.

.PARAMETER Version
  Semantic version, e.g. 0.86.0. The release tag is v<Version>.

.PARAMETER Installer
  Path to the built Windows NSIS installer (.exe).

.PARAMETER Repo
  GitHub owner/name. Default: wodeya163/MitcadToME.

.PARAMETER KeyFile
  Path to the private Ed25519 seed (64 hex digits). Default:
  E:\sc_tools\mitcad-fork-release.key.

.PARAMETER AssetName
  Name the installer gets in the release. Default: mitcad-<Version>-windows-x64.exe.

.PARAMETER Prerelease
  Mark the GitHub release as a pre-release.

.EXAMPLE
  .\publish.ps1 -Version 0.86.0 -Installer D:\build\mitcad-0.86.0-windows-x64.exe
#>

param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$Installer,
    [string]$Repo = "wodeya163/MitcadToME",
    [string]$KeyFile = "E:\sc_tools\mitcad-fork-release.key",
    [string]$AssetName = "",
    [string]$PartsDir = "",
    [switch]$Prerelease
)

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Resolve-Path (Join-Path $here "..\..")

if (-not (Test-Path -LiteralPath $Installer)) { throw "Installer not found: $Installer" }
if (-not (Test-Path -LiteralPath $KeyFile))  { throw "Release key not found: $KeyFile" }
if (-not $AssetName) { $AssetName = "mitcad-$Version-windows-x64.exe" }
if ($PartsDir -and -not (Test-Path -LiteralPath (Join-Path $PartsDir "parts.json"))) {
    throw "parts.json not found in PartsDir: $PartsDir"
}

# A version and its published assets are immutable. Refuse to repackage an
# existing version instead of silently leaving or replacing an asset.
$cmake = Get-Content -LiteralPath (Join-Path $repoRoot "CMakeLists.txt") -Raw
$declared = [regex]::Match($cmake, '(?s)project\s*\(\s*Mitcad\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)')
if (-not $declared.Success -or $declared.Groups[1].Value -ne $Version) {
    throw "CMakeLists.txt version does not match $Version; bump the source version first"
}
& git ls-remote --exit-code --tags "https://github.com/$Repo.git" "refs/tags/v$Version" *> $null
if ($LASTEXITCODE -eq 0) {
    throw "tag v$Version already exists; releases are immutable, increment the patch version"
}
if ($LASTEXITCODE -ne 2) {
    throw "could not verify that tag v$Version is unused (git exit $LASTEXITCODE)"
}

$env:MITCAD_RELEASE_KEY_FILE = (Resolve-Path -LiteralPath $KeyFile).Path
$tag = "v$Version"
$notes = "https://github.com/$Repo/releases/tag/$tag"
$stage = Join-Path $env:TEMP "mitcad-fork-release-$Version"
New-Item -ItemType Directory -Force -Path $stage | Out-Null
$manifest = Join-Path $stage "update-manifest.json"

$py = Get-Command python.exe -All -ErrorAction SilentlyContinue |
    Where-Object { $_.Source -notmatch '\\WindowsApps\\' } |
    Select-Object -First 1 -ExpandProperty Source
if (-not $py) { throw "python not found on PATH" }

# 1. Sign the manifest against this repo's release download URLs.
& $py (Join-Path $here "mitcad_fork_release.py") manifest `
    --version $Version --notes $notes `
    --asset windows-x64 $Installer "https://github.com/$Repo/releases/download/$tag/$AssetName" `
    --out $manifest
if ($LASTEXITCODE -ne 0) { throw "manifest signing failed" }

# 2. Verify the manifest + installer against the built-in fork public key.
$pub = (& $py (Join-Path $here "mitcad_fork_release.py") public-key --key-file $KeyFile).Trim()
& $py (Join-Path $here "mitcad_fork_release.py") verify `
    --manifest $manifest --key $pub --asset windows-x64 $Installer
if ($LASTEXITCODE -ne 0) { throw "manifest verification failed" }

# 3. Upload the manifest and installer to the GitHub release.
$uploadArgs = @("upload", "--repo", $Repo, "--tag", $tag, "--manifest", $manifest,
                "--asset", $Installer, $AssetName)
if ($PartsDir) { $uploadArgs += @("--part-dir", (Resolve-Path -LiteralPath $PartsDir).Path) }
if ($Prerelease) { $uploadArgs += "--prerelease" }
& $py (Join-Path $here "mitcad_fork_release.py") @uploadArgs
if ($LASTEXITCODE -ne 0) { throw "release upload failed" }

Write-Host ""
Write-Host "Released $tag to https://github.com/$Repo/releases" -ForegroundColor Green
Write-Host "Stable channel: https://github.com/$Repo/releases/latest/download/update-manifest.json"
