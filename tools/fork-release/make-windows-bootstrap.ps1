<#
.SYNOPSIS
  Split a versioned Windows offline installer and compile its resumable online
  bootstrap. Every invocation writes artifacts for one new version only.
#>
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$Installer,
    [string]$OutDir = "",
    [int]$PartMiB = 30
)

$ErrorActionPreference = "Stop"
if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "Version must be MAJOR.MINOR.PATCH" }
if (-not (Test-Path -LiteralPath $Installer)) { throw "Installer not found: $Installer" }
if ($PartMiB -lt 1) { throw "PartMiB must be positive" }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Resolve-Path (Join-Path $here "..\..")
$cmake = Get-Content -LiteralPath (Join-Path $repoRoot "CMakeLists.txt") -Raw
$declared = [regex]::Match($cmake, '(?s)project\s*\(\s*Mitcad\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)')
if (-not $declared.Success -or $declared.Groups[1].Value -ne $Version) {
    throw "CMakeLists.txt version does not match $Version"
}
if (-not $OutDir) { $OutDir = Join-Path $repoRoot "build\$Version-release-parts" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$installerName = "mitcad-$Version-windows-x64-offline.exe"
$full = Get-Item -LiteralPath $Installer
$fullHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Installer).Hash.ToLowerInvariant()
$partSize = [long]$PartMiB * 1MB
$parts = @()
$input = [IO.File]::OpenRead($full.FullName)
try {
    $index = 0
    while ($input.Position -lt $input.Length) {
        $name = "mitcad-$Version-windows-x64.exe.part{0:d2}" -f $index
        $path = Join-Path $OutDir $name
        $wanted = [Math]::Min($partSize, $input.Length - $input.Position)
        $output = [IO.File]::Open($path, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::None)
        try {
            $buffer = New-Object byte[] 1MB
            $left = $wanted
            while ($left -gt 0) {
                $read = $input.Read($buffer, 0, [Math]::Min($buffer.Length, $left))
                if ($read -le 0) { throw "Unexpected end of $Installer" }
                $output.Write($buffer, 0, $read)
                $left -= $read
            }
        } finally {
            $output.Dispose()
        }
        $parts += [pscustomobject]@{
            Name = $name
            Size = $wanted
            Sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLowerInvariant()
        }
        $index++
    }
} finally {
    $input.Dispose()
}
[IO.File]::WriteAllText((Join-Path $OutDir "parts.json"), ($parts | ConvertTo-Json),
    (New-Object Text.UTF8Encoding($false)))

$lines = foreach ($part in $parts) {
    '        new Part("{0}", {1}L, "{2}")' -f $part.Name, $part.Size, $part.Sha256
}
$source = Get-Content -LiteralPath (Join-Path $here "MitcadOnlineInstaller.cs.in") -Raw
$source = $source.Replace("@@VERSION@@", $Version)
$source = $source.Replace("@@FULL_HASH@@", $fullHash)
$source = $source.Replace("@@FULL_SIZE@@", [string]$full.Length)
$source = $source.Replace("@@PARTS@@", ($lines -join ",`r`n"))
$stage = Join-Path ([IO.Path]::GetTempPath()) ("mitcad-bootstrap-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $stage | Out-Null
$sourcePath = Join-Path $stage "MitcadOnlineInstaller.cs"
[IO.File]::WriteAllText($sourcePath, $source, (New-Object Text.UTF8Encoding($false)))
$bootstrap = Join-Path $OutDir "mitcad-$Version-bootstrap.exe"
& "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /optimize+ /target:exe `
    "/out:$bootstrap" /reference:System.dll $sourcePath
if ($LASTEXITCODE -ne 0) { throw "bootstrap compilation failed" }
Copy-Item -LiteralPath $bootstrap -Destination (Join-Path $OutDir "mitcad-$Version-windows-x64.exe") -Force
Write-Output "offline installer: $($full.Length) bytes, SHA-256 $fullHash"
Write-Output "$($parts.Count) parts and bootstrap written to $OutDir"
