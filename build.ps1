<#
.SYNOPSIS
    Builds the Paradox platform (the trainer engine, and later the app) with one command.

.DESCRIPTION
    Finds CMake from Visual Studio 2022 (Build Tools or any edition), configures the repository
    root into .\build with the "Visual Studio 17 2022" x64 generator and builds it.
    supremeruler2030\ (the in-game trainer for Supreme Ruler 2030) is a separate project with its
    own build.ps1 and is not built here, unless -Trainers is given.

.PARAMETER Config
    Debug or Release (default Release).

.PARAMETER Clean
    Delete the build folder first and configure from scratch.

.PARAMETER Tests
    Also build the engine tests (PARADOX_BUILD_TESTS=ON) and run them with ctest. The end-to-end
    test starts its own copy of tools\paradox-re\tests\target\target.exe (building it with
    build.bat when it is missing) and stops only that process.

.PARAMETER Trainers
    Also build the in-game trainers (supremeruler2030\) and put Paradox.dll and sigs.ini next to the
    app in games\supremeruler2030\, where the app loads them from once the catalog lists the trainer
    as an in-game one (see games\catalog_extra.json).

.PARAMETER BuildDir
    Build folder (default .\build). If the repository sits in a very deep folder, MSBuild would hit
    the Windows 260-character path limit, so the script then builds in
    %LOCALAPPDATA%\Paradox\platform-build-<id> instead and says so.

.PARAMETER Version
    The version to build the app and installer as, like 0.1.7 (default: the one in CMakeLists.txt).
    The release workflow passes it.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\build.ps1 -Tests
.EXAMPLE
    .\build.ps1 -Config Debug -Clean
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    [switch]$Clean,
    [switch]$Tests,
    [switch]$Trainers,
    [string]$BuildDir = '',
    [ValidatePattern('^(\d+\.\d+\.\d+)?$')]
    [string]$Version = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Root      = $PSScriptRoot
$Generator = 'Visual Studio 17 2022'
# MSBuild's file tracker writes paths ~90 characters deeper than the build folder and fails past
# MAX_PATH (260), so keep the build folder path short.
$MaxBuildDirLength = 150

function Write-Step([string]$Text) { Write-Host "  > $Text" -ForegroundColor Cyan }
function Write-Ok([string]$Text)   { Write-Host "  + $Text" -ForegroundColor Green }
function Write-Note([string]$Text) { Write-Host "    $Text" -ForegroundColor DarkGray }
function Stop-Build([string]$Text, [string]$Hint) {
    Write-Host ''
    Write-Host "  x $Text" -ForegroundColor Red
    if ($Hint) { Write-Host "    $Hint" -ForegroundColor Yellow }
    Write-Host ''
    exit 1
}

function Find-CMake {
    $candidates = New-Object System.Collections.Generic.List[string]
    $bundled = 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    $candidates.Add((Join-Path 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools' $bundled))

    # Any Visual Studio 2022 edition that has the C++ tools.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        try {
            $paths = & $vswhere -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            foreach ($p in @($paths)) { if ($p) { $candidates.Add((Join-Path $p $bundled)) } }
        } catch { }
    }
    foreach ($edition in 'Community', 'Professional', 'Enterprise') {
        $candidates.Add((Join-Path "C:\Program Files\Microsoft Visual Studio\2022\$edition" $bundled))
    }
    foreach ($c in $candidates) { if (Test-Path $c) { return $c } }

    $onPath = Get-Command cmake.exe -ErrorAction SilentlyContinue
    if ($onPath) { return $onPath.Source }
    return $null
}

Write-Host ''
Write-Host '  Paradox platform build' -ForegroundColor White
Write-Host ''

# ---------------------------------------------------------------- prerequisites
$cmake = Find-CMake
if (-not $cmake) {
    Stop-Build 'CMake / Visual Studio 2022 C++ tools not found.' `
        'Install "Build Tools for Visual Studio 2022" with the "Desktop development with C++" workload.'
}
Write-Ok "CMake: $cmake"

foreach ($dep in 'engine\CMakeLists.txt', 'CMakeLists.txt') {
    if (-not (Test-Path (Join-Path $Root $dep))) {
        Stop-Build "Missing $dep" 'The repository is incomplete; restore it from git.'
    }
}

# ---------------------------------------------------------------- build folder
if ($BuildDir) {
    $BuildDir = [System.IO.Path]::GetFullPath($(if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path (Get-Location) $BuildDir }))
} else {
    $BuildDir = Join-Path $Root 'build'
    if ($BuildDir.Length -gt $MaxBuildDirLength) {
        $sha = [System.Security.Cryptography.SHA1]::Create()
        $hash = $sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($Root.ToLowerInvariant()))
        $id = -join ($hash[0..3] | ForEach-Object { $_.ToString('x2') })
        $BuildDir = Join-Path $env:LOCALAPPDATA "Paradox\platform-build-$id"
        Write-Ok "Build folder: $BuildDir"
        Write-Note 'The repository path is too long for MSBuild, so a short build folder is used.'
    }
}
if ($BuildDir.Length -gt $MaxBuildDirLength) {
    Stop-Build "Build folder path is too long ($($BuildDir.Length) characters)." `
        'Pass a shorter one, e.g.  .\build.ps1 -BuildDir C:\px-build'
}

# ---------------------------------------------------------------- clean / configure
if ($Clean -and (Test-Path $BuildDir)) {
    Write-Step 'Removing old build folder'
    Remove-Item -Recurse -Force $BuildDir
}

$cache = Join-Path $BuildDir 'CMakeCache.txt'
if (Test-Path $cache) {
    $line = Select-String -Path $cache -Pattern '^CMAKE_GENERATOR:INTERNAL=(.*)$' | Select-Object -First 1
    if ($line -and $line.Matches[0].Groups[1].Value -ne $Generator) {
        Stop-Build "The build folder was configured with '$($line.Matches[0].Groups[1].Value)'." `
            'Run again with -Clean to reconfigure.'
    }
}

Write-Step "Configuring ($Generator, x64)"
$configureArgs = @('-S', $Root, '-B', $BuildDir, '-G', $Generator, '-A', 'x64')
if ($Tests) { $configureArgs += '-DPARADOX_BUILD_TESTS=ON' } else { $configureArgs += '-DPARADOX_BUILD_TESTS=OFF' }
# A version given here is kept by the build folder until another one is given.
if ($Version) { $configureArgs += "-DPARADOX_VERSION=$Version" }
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) {
    Stop-Build 'CMake configure failed (see the messages above).' `
        'If the C++ workload or Windows SDK is missing, add them in the Visual Studio Installer. Try -Clean.'
}

# ---------------------------------------------------------------- build
# ---------------------------------------------------------------- in-game trainers
# Supreme Ruler 2030: its own project, built into <build>\sr2030, then copied next to the app.
# This runs before the app's build, because that build packs everything next to the app into
# the installer.
$trainerOut = Join-Path $BuildDir "bin\$Config\games\supremeruler2030"
if ($Trainers) {
    $srBuild = Join-Path $Root 'supremeruler2030\build.ps1'
    if (Test-Path $srBuild) {
        Write-Step 'Building the Supreme Ruler 2030 in-game trainer'
        $srDir = Join-Path $BuildDir 'sr2030'
        & $srBuild -Config $Config -BuildDir $srDir *> $null
        if ($LASTEXITCODE -ne 0) {
            Stop-Build 'The Supreme Ruler 2030 trainer did not build.' "Run supremeruler2030\build.ps1 to see why."
        }
        New-Item -ItemType Directory -Force $trainerOut | Out-Null
        foreach ($f in 'Paradox.dll', 'sigs.ini') {
            $src = Join-Path $srDir "bin\$Config\$f"
            if (-not (Test-Path $src)) { Stop-Build "The trainer build did not produce $f." '' }
            Copy-Item -Force $src (Join-Path $trainerOut $f)
        }
        Write-Ok "In-game trainer: $trainerOut"
    }
}

Write-Step "Building $Config"
& $cmake --build $BuildDir --config $Config --parallel -- -nologo
if ($LASTEXITCODE -ne 0) {
    Stop-Build "Build failed ($Config)." 'Scroll up to the first "error" line for the cause.'
}

if ($Tests) {
    Write-Step 'Running tests'
    $ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
    & $ctest --test-dir $BuildDir -C $Config --output-on-failure
    if ($LASTEXITCODE -ne 0) { Stop-Build 'Tests failed.' '' }
}

# ---------------------------------------------------------------- summary
Write-Host ''
Write-Ok "Build succeeded ($Config)"
Write-Host ''
Write-Host "  Engine library: $(Join-Path $BuildDir "lib\$Config\paradox_engine.lib")" -ForegroundColor White
if ($Tests) { Write-Host "  Test programs:  $(Join-Path $BuildDir "bin\$Config")" -ForegroundColor White }
Write-Host ''
