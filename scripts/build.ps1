param(
    [switch]$Release,
    [switch]$Debug,
    [switch]$Test,
    [switch]$Run,
    [switch]$Update,
    [switch]$Package,
    [string]$GithubRepo = '',
    [string]$WebView2SdkDir = ''
)

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot 'build'
$DistExe  = Join-Path $RepoRoot 'dist\Searcher.exe'

$Config = 'Release'
if ($Debug -and -not $Release) {
    $Config = 'Debug'
}

function Find-VsBuildTools {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $found = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath -sort | Select-Object -First 1
        if ($found -and (Test-Path (Join-Path $found 'VC\Auxiliary\Build\vcvars64.bat'))) {
            return $found
        }
    }

    $fallbacks = @(
        'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools',
        'C:\Program Files\Microsoft Visual Studio\18\Community',
        'C:\Program Files\Microsoft Visual Studio\2022\BuildTools',
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools',
        'C:\Program Files\Microsoft Visual Studio\2022\Community',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise'
    )
    foreach ($dir in $fallbacks) {
        if (Test-Path (Join-Path $dir 'VC\Auxiliary\Build\vcvars64.bat')) {
            return $dir
        }
    }
    throw 'Unable to locate Visual Studio BuildTools (vcvars64.bat not found).'
}

function Import-VcVars64([string]$VsInstallDir) {
    $vcvars = Join-Path $VsInstallDir 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) {
        throw "vcvars64.bat not found at $vcvars"
    }

    $cmdOutput = cmd.exe /s /c "`"$vcvars`" >nul && set"
    if ($LASTEXITCODE -ne 0) {
        throw "vcvars64.bat failed with exit code $LASTEXITCODE"
    }

    foreach ($line in $cmdOutput) {
        $eqIdx = $line.IndexOf('=')
        if ($eqIdx -gt 0) {
            $name = $line.Substring(0, $eqIdx)
            $val  = $line.Substring($eqIdx + 1)
            [System.Environment]::SetEnvironmentVariable($name, $val, 'Process')
        }
    }

    # Ensure VS-bundled CMake and Ninja are on PATH if not already
    $cmakeBin = Join-Path $VsInstallDir 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    $ninjaBin = Join-Path $VsInstallDir 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
    $extraPaths = @()
    if ((Test-Path $cmakeBin) -and -not (Get-Command cmake -ErrorAction SilentlyContinue)) {
        $extraPaths += $cmakeBin
    }
    if ((Test-Path $ninjaBin) -and -not (Get-Command ninja -ErrorAction SilentlyContinue)) {
        $extraPaths += $ninjaBin
    }
    if ($extraPaths.Count -gt 0) {
        $env:PATH = ($extraPaths -join ';') + ';' + $env:PATH
    }
}

$appDir = Join-Path $env:LOCALAPPDATA 'Searcher\app'
$installedExe = Join-Path $appDir 'Searcher.exe'

function Stop-RunningSearcher([string]$InstalledPath, [string]$DistPath) {
    if ($InstalledPath -and (Test-Path $InstalledPath)) {
        try { & $InstalledPath --quit | Out-Null } catch {}
    }
    if ($DistPath -and (Test-Path $DistPath)) {
        try { & $DistPath --quit | Out-Null } catch {}
    }

    $deadline = (Get-Date).AddSeconds(5)
    while ((Get-Date) -lt $deadline) {
        $procs = Get-Process -Name 'Searcher' -ErrorAction SilentlyContinue
        if (-not $procs) { break }
        Start-Sleep -Milliseconds 150
    }

    $remaining = Get-Process -Name 'Searcher' -ErrorAction SilentlyContinue
    if ($remaining) {
        $remaining | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 300
    }
}

$vsPath = Find-VsBuildTools
Write-Host "Using VS BuildTools: $vsPath ($Config)"
Import-VcVars64 -VsInstallDir $vsPath

$cmakeArgs = @(
    '-S', $RepoRoot,
    '-B', $BuildDir,
    '-G', 'Ninja',
    "-DCMAKE_BUILD_TYPE=$Config"
)
if ($GithubRepo) {
    $cmakeArgs += "-DAPP_GITHUB_REPO=$GithubRepo"
}
if ($WebView2SdkDir) {
    $cmakeArgs += "-DWEBVIEW2_SDK_DIR=$WebView2SdkDir"
}

Write-Host "Configuring CMake + Ninja in $BuildDir..."
& cmake @cmakeArgs
if ($LASTEXITCODE -ne 0) {
    throw "CMake configure failed with exit code $LASTEXITCODE"
}

$buildExePath = Join-Path $BuildDir 'Searcher.exe'
$lockingBuildProcs = Get-Process -Name 'Searcher' -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -eq $buildExePath -or $_.Path -eq $DistExe
}
if ($Update -or $Run -or $lockingBuildProcs) {
    Stop-RunningSearcher -InstalledPath $installedExe -DistPath $DistExe
}

$targets = @('Searcher')
if ($Test) {
    $targets += 'searcher_tests'
}

Write-Host "Building targets: $($targets -join ', ')..."
& cmake --build $BuildDir --target @targets
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

if ($Test) {
    Write-Host 'Running CTest suite...'
    & ctest --test-dir $BuildDir --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        throw "CTest failed with exit code $LASTEXITCODE"
    }
}

if ($Package) {
    $packageScript = Join-Path $PSScriptRoot 'package.ps1'
    Write-Host "Packaging portable release via $packageScript..."
    & $packageScript -ExePath $DistExe
    if ($LASTEXITCODE -ne 0) {
        throw "Packaging failed with exit code $LASTEXITCODE"
    }
}

if (-not $Update -and (Test-Path $installedExe) -and (Test-Path $DistExe)) {
    $lockingInstalled = Get-Process -Name 'Searcher' -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -eq $installedExe
    }
    if (-not $lockingInstalled) {
        Copy-Item -Path $DistExe -Destination $installedExe -Force
        Write-Host "Synced $installedExe from $DistExe (preserved settings.json, frecency.json, index.bin)"
    } else {
        Write-Host "Skipped syncing $installedExe (running instance holds lock; run with -Update to restart & update)"
    }
}

if ($Update) {
    if (-not (Test-Path $DistExe)) {
        throw "Built binary not found at $DistExe"
    }

    Stop-RunningSearcher -InstalledPath $installedExe -DistPath $DistExe

    New-Item -ItemType Directory -Force -Path $appDir | Out-Null
    Copy-Item -Path $DistExe -Destination $installedExe -Force
    Write-Host "Updated $installedExe (preserved settings.json, frecency.json, index.bin)"

    Start-Process -FilePath $installedExe -WorkingDirectory $appDir
    Write-Host "Started $installedExe"
} elseif ($Run) {
    if (-not (Test-Path $DistExe)) {
        throw "Built binary not found at $DistExe"
    }
    Start-Process -FilePath $DistExe -WorkingDirectory (Split-Path -Parent $DistExe)
    Write-Host "Started $DistExe"
}
