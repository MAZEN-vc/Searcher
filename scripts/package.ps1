param(
    [string]$Version = '',
    [string]$ExePath = '',
    [string]$OutDir  = ''
)

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) {
    $OutDir = Join-Path $RepoRoot 'dist'
}
if (-not $ExePath) {
    $ExePath = Join-Path $OutDir 'Searcher.exe'
}

if (-not (Test-Path $ExePath)) {
    throw "Searcher executable not found at $ExePath. Run scripts\build.ps1 first."
}

if (-not $Version) {
    $cmakePath = Join-Path $RepoRoot 'CMakeLists.txt'
    $cmakeText = Get-Content -LiteralPath $cmakePath -Raw
    if ($cmakeText -match 'project\(\s*Searcher\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)') {
        $Version = $Matches[1]
    } else {
        throw "Unable to detect project version from $cmakePath. Pass -Version <X.Y.Z>."
    }
}
$Version = $Version.TrimStart('v', 'V')

$requiredDocs = @('LICENSE', 'THIRD_PARTY_NOTICES.md', 'CHANGELOG.md')
foreach ($doc in $requiredDocs) {
    $docPath = Join-Path $RepoRoot $doc
    if (-not (Test-Path $docPath)) {
        throw "Required release file missing: $docPath"
    }
}

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$packageName = "Searcher-v$Version-win64-portable"
$stageDir    = Join-Path $OutDir $packageName
$zipPath     = Join-Path $OutDir "$packageName.zip"
$sumsPath    = Join-Path $OutDir 'SHA256SUMS.txt'

if (Test-Path $stageDir) {
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
if (Test-Path $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}

New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

Copy-Item -LiteralPath $ExePath -Destination (Join-Path $stageDir 'Searcher.exe') -Force
foreach ($doc in $requiredDocs) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot $doc) -Destination (Join-Path $stageDir $doc) -Force
}

# Portable mode marker: tells Searcher.exe to keep settings, index cache, and WebView2 data in .\data
[System.IO.File]::WriteAllText(
    (Join-Path $stageDir 'portable.flag'),
    "Presence of this file enables portable mode (all Searcher data is stored in .\data next to Searcher.exe).`r`n",
    $utf8NoBom
)

$quickStart = @"
Searcher v$Version — Portable Edition (Windows x64)
===================================================

Quick Start
-----------
1. Extract this entire ZIP archive into a folder you can write to
   (for example: C:\Tools\Searcher or a folder on a USB drive).
2. Double-click Searcher.exe to start Searcher.
3. Press Alt+Space at any time to open or hide the floating search bar.
   You can also click the Searcher icon in the system tray.

Portable Mode
-------------
Because portable.flag is in this folder, Searcher stores all settings,
the file index cache, frecency data, and WebView2 profile inside .\data
right next to Searcher.exe.

- To back up or move Searcher: copy this entire folder.
- To uninstall: quit Searcher from the tray icon and delete this folder.
- To switch to standard per-user storage (%LOCALAPPDATA%\Searcher):
  delete portable.flag before launching Searcher.exe.

Windows SmartScreen Note
------------------------
Official community builds of Searcher are not signed with a paid
commercial EV certificate. The first time you run Searcher.exe,
Windows SmartScreen may display "Windows protected your PC".
Verify the SHA-256 checksum against SHA256SUMS.txt from the release
page, then click "More info" -> "Run anyway".

Requirements
------------
- Windows 10 (64-bit) or Windows 11 (64-bit).
- Microsoft Edge WebView2 Runtime (pre-installed on Windows 11 and
  most updated Windows 10 machines). If missing, download the Evergreen
  Standalone Installer from:
  https://developer.microsoft.com/microsoft-edge/webview2/

Useful Search Filters
---------------------
- ext:pdf;docx        Filter by file extension(s)
- folder: / file:     Only folders or only files
- size:>10mb          Filter by file size
- dm:today / dm:7d    Filter by date modified (today, 24h, 7d, 2026)
- drive:d             Limit to a specific drive
- path:projects       Match parent path
- !temp / !ext:tmp    Exclude matching names or extensions
- 12 * 34 / 5km to mi Built-in calculator and unit converter

Automatic Updates
-----------------
Searcher can check GitHub Releases for new versions in
Settings -> Updates & About. Updates are verified against SHA256SUMS.txt
before applying and preserve your .\data folder and portable.flag.

Licensing
---------
Searcher is released under the MIT License (see LICENSE).
Third-party notices, including the Microsoft WebView2 SDK BSD-3-Clause
license notice, are included in THIRD_PARTY_NOTICES.md.
"@

[System.IO.File]::WriteAllText(
    (Join-Path $stageDir 'README.txt'),
    $quickStart,
    $utf8NoBom
)

Write-Host "Creating portable archive: $zipPath"
Compress-Archive -Path (Join-Path $stageDir '*') -DestinationPath $zipPath -CompressionLevel Optimal -Force

$exeHash = (Get-FileHash -LiteralPath $ExePath -Algorithm SHA256).Hash.ToLowerInvariant()
$zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$zipName = Split-Path -Leaf $zipPath

$sumsContent = "$exeHash  Searcher.exe`n$zipHash  $zipName`n"
[System.IO.File]::WriteAllText($sumsPath, $sumsContent, $utf8NoBom)

Write-Host "Staged portable directory: $stageDir"
Write-Host "Created portable ZIP:      $zipPath"
Write-Host "Generated checksums:       $sumsPath"
Write-Host "  $exeHash  Searcher.exe"
Write-Host "  $zipHash  $zipName"
