<#
.SYNOPSIS
    Builds Paradox (Paradox.dll + ParadoxLauncher.exe) with one command.

.DESCRIPTION
    Finds CMake from Visual Studio 2022 (Build Tools or any edition), configures the project into
    .\build with the "Visual Studio 17 2022" x64 generator and builds it. Prints the output folder
    and the files to run when done.

.PARAMETER Config
    Debug or Release (default Release).

.PARAMETER Clean
    Delete .\build first and configure from scratch.

.PARAMETER Tests
    Also build the unit test executables (SC_BUILD_TESTS=ON) and run them.

.PARAMETER BuildDir
    Build folder (default .\build). If the project sits in a very deep folder, MSBuild would hit the
    Windows 260-character path limit, so the script then builds in
    %LOCALAPPDATA%\Paradox\build-<id> instead and says so.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\build.ps1
.EXAMPLE
    .\build.ps1 -Config Debug -Clean
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    [switch]$Clean,
    [switch]$Tests,
    [string]$BuildDir = ''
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
Write-Host '  Paradox build' -ForegroundColor White
Write-Host ''

# ---------------------------------------------------------------- prerequisites
$cmake = Find-CMake
if (-not $cmake) {
    Stop-Build 'CMake / Visual Studio 2022 C++ tools not found.' `
        'Install "Build Tools for Visual Studio 2022" with the "Desktop development with C++" workload.'
}
Write-Ok "CMake: $cmake"

foreach ($dep in 'third_party\imgui\imgui.cpp', 'third_party\minhook\include\MinHook.h') {
    if (-not (Test-Path (Join-Path $Root $dep))) {
        Stop-Build "Missing $dep" 'The third_party folder is incomplete; restore it from the repository.'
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
        $BuildDir = Join-Path $env:LOCALAPPDATA "Paradox\build-$id"
        Write-Ok "Build folder: $BuildDir"
        Write-Note 'The project folder path is too long for MSBuild, so a short build folder is used.'
    }
}
if ($BuildDir.Length -gt $MaxBuildDirLength) {
    Stop-Build "Build folder path is too long ($($BuildDir.Length) characters)." `
        'Pass a shorter one, e.g.  .\build.ps1 -BuildDir C:\sc-build'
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
if ($Tests) { $configureArgs += '-DSC_BUILD_TESTS=ON' } else { $configureArgs += '-DSC_BUILD_TESTS=OFF' }
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) {
    Stop-Build 'CMake configure failed (see the messages above).' `
        'If the C++ workload or Windows SDK is missing, add them in the Visual Studio Installer. Try -Clean.'
}

# ---------------------------------------------------------------- build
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
$out = Join-Path $BuildDir "bin\$Config"
Write-Host ''
Write-Ok "Build succeeded ($Config)"
Write-Host ''
Write-Host "  Output folder: $out" -ForegroundColor White
$missing = $false
foreach ($f in 'ParadoxLauncher.exe', 'Paradox.dll', 'sigs.ini') {
    $p = Join-Path $out $f
    if (Test-Path $p) {
        $size = '{0,8:N0} KB' -f [math]::Ceiling((Get-Item $p).Length / 1KB)
        Write-Host ("    {0,-24} {1}" -f $f, $size)
    } else {
        Write-Host ("    {0,-24} missing" -f $f) -ForegroundColor Yellow
        $missing = $true
    }
}
Write-Host ''
Write-Host '  To play:' -ForegroundColor White
Write-Note "1. Run $(Join-Path $out 'ParadoxLauncher.exe')"
Write-Note '   (it starts Supreme Ruler 2030 through Steam if the game is not running)'
Write-Note '2. Press the toggle key (Insert by default) in the game to open the Paradox menu.'
if ($missing) {
    Write-Host ''
    Write-Host '  Some files are missing. sigs.ini comes from data\sigs.ini (copy it next to the DLL);' -ForegroundColor Yellow
    Write-Host '  Paradox.dll is only built when src\ has sources.' -ForegroundColor Yellow
}
Write-Host ''
