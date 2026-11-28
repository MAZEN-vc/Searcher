param(
    [switch]$Desktop
)

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$DistExe  = Join-Path $RepoRoot 'dist\Searcher.exe'
$AppDir   = Join-Path $env:LOCALAPPDATA 'Searcher\app'
$AppExe   = Join-Path $AppDir 'Searcher.exe'

if (-not (Test-Path $AppExe)) {
    if (-not (Test-Path $DistExe)) {
        throw "Neither $AppExe nor $DistExe exists. Run scripts\build.ps1 first."
    }
    New-Item -ItemType Directory -Force -Path $AppDir | Out-Null
    Copy-Item -Path $DistExe -Destination $AppExe -Force
    Write-Host "Installed $AppExe from $DistExe"
}

$WshShell = New-Object -ComObject WScript.Shell

$programsDir = [Environment]::GetFolderPath('Programs')
$startMenuShortcut = Join-Path $programsDir 'Searcher.lnk'
$sc = $WshShell.CreateShortcut($startMenuShortcut)
$sc.TargetPath = $AppExe
$sc.WorkingDirectory = $AppDir
$sc.IconLocation = "$AppExe,0"
$sc.Description = 'Searcher - Instant Windows File Search'
$sc.Save()
Write-Host "Created Start Menu shortcut: $startMenuShortcut"

if ($Desktop) {
    $desktopDir = [Environment]::GetFolderPath('Desktop')
    $desktopShortcut = Join-Path $desktopDir 'Searcher.lnk'
    $dsc = $WshShell.CreateShortcut($desktopShortcut)
    $dsc.TargetPath = $AppExe
    $dsc.WorkingDirectory = $AppDir
    $dsc.IconLocation = "$AppExe,0"
    $dsc.Description = 'Searcher - Instant Windows File Search'
    $dsc.Save()
    Write-Host "Created Desktop shortcut: $desktopShortcut"
}
