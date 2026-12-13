<#
.SYNOPSIS
    Renders the Paradox trainer window offscreen in its main states and saves PNGs, so the UI can
    be checked without anyone looking at the screen.

.DESCRIPTION
    Uses Paradox.exe's render harness (--screenshot: Direct3D 11 WARP, no window). For the attached
    states it starts its OWN copy of tools\paradox-re\tests\target\target.exe (building it with
    build.bat when it is missing), passes that process id with --pid, and stops only that process
    when done. It never looks for or touches any other process.

    The demo cheat file games\test-target\trainer.json is copied to the output folder with
    game.builds set to the started target's build (so the window shows "verified"), plus variants:
    signatures that fail, a refused process, a cheat file that waits for a game that is not running.
    Settings (hotkey ini) go to <out>\settings, never to %APPDATA%.

.PARAMETER Config
    Build configuration whose Paradox.exe is used (default Release).

.PARAMETER BuildDir
    Build folder (default .\build).

.PARAMETER OutDir
    Where the PNGs go (default .work\screenshots; not committed).

.PARAMETER Docs
    Also copy the attached 1280x800 screenshot to docs\platform\screenshots\trainer-window.png.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File app\tools\screenshots.ps1 -Docs
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    [string]$BuildDir = '',
    [string]$OutDir = '',
    [switch]$Docs
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $BuildDir) { $BuildDir = Join-Path $Root 'build' }
if (-not $OutDir) { $OutDir = Join-Path $Root '.work\screenshots' }
$Exe = Join-Path $BuildDir "bin\$Config\Paradox.exe"
if (-not (Test-Path $Exe)) { throw "Paradox.exe not found: $Exe (run .\build.ps1 first)" }
$TargetDir = Join-Path $Root 'tools\paradox-re\tests\target'
$TargetExe = Join-Path $TargetDir 'target.exe'
$Utf8 = New-Object System.Text.UTF8Encoding($false)

function Write-Text([string]$Path, [string]$Text) {
    New-Item -ItemType Directory -Force -Path (Split-Path $Path) | Out-Null
    [IO.File]::WriteAllText($Path, $Text, $Utf8)
}

# ---------------------------------------------------------------- output folders and cheat files
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$Settings = Join-Path $OutDir 'settings'

if (-not (Test-Path $TargetExe)) {
    Write-Host '  > building the test target'
    & cmd /c "`"$(Join-Path $TargetDir 'build.bat')`""
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $TargetExe)) { throw 'building target.exe failed' }
}

# The build identity of target.exe (PE header), for builds[] of the verified copy.
$bytes = [IO.File]::ReadAllBytes($TargetExe)
$pe = [BitConverter]::ToInt32($bytes, 0x3C)
$timestamp = [BitConverter]::ToUInt32($bytes, $pe + 8)
$sizeOfImage = [BitConverter]::ToUInt32($bytes, $pe + 24 + 56)
$builds = '"builds": [ {{ "label": "test build", "pe_timestamp": "0x{0:X}", "size_of_image": "0x{1:X}" }} ]' -f $timestamp, $sizeOfImage

$demoJson = [IO.File]::ReadAllText((Join-Path $Root 'games\test-target\trainer.json'))
$demoSigs = [IO.File]::ReadAllText((Join-Path $Root 'games\test-target\sigs.ini'))
if (-not $demoJson.Contains('"builds": []')) { throw 'games\test-target\trainer.json: "builds": [] not found' }

$verified = Join-Path $OutDir 'test-target\trainer.json'
Write-Text $verified $demoJson.Replace('"builds": []', $builds)
Write-Text (Join-Path $OutDir 'test-target\sigs.ini') $demoSigs

# Signatures that do not match: the session pointer (player values) and the patch site.
$sigfail = Join-Path $OutDir 'test-target-sigfail\trainer.json'
Write-Text $sigfail $demoJson
$badSigs = $demoSigs.Replace('pattern  = 48 8B 05 ? ? ? ? 49 8B', 'pattern  = 48 8B 05 ? ? ? ? 49 8B 77 66 55').Replace('pattern  = FF 42 04 48 63 42', 'pattern  = FF 42 04 48 63 42 11 22 33')
if ($badSigs -eq $demoSigs) { throw 'could not break the signatures' }
Write-Text (Join-Path $OutDir 'test-target-sigfail\sigs.ini') $badSigs

# A cheat file for another exe: given our target's pid, the engine refuses it.
$refused = Join-Path $OutDir 'other-game\trainer.json'
Write-Text $refused $demoJson.Replace('"process": "target.exe"', '"process": "other-game.exe"').Replace('"module": "target.exe"', '"module": "other-game.exe"').Replace('"id": "test-target"', '"id": "other-game"').Replace('"name": "Paradox Test Target"', '"name": "Other Game"')
Write-Text (Join-Path $OutDir 'other-game\sigs.ini') $demoSigs

# A game that is not running (waits by exe name; no process with that name exists).
$waiting = Join-Path $OutDir 'not-running\trainer.json'
Write-Text $waiting $demoJson.Replace('"process": "target.exe"', '"process": "paradox-demo-not-running.exe"').Replace('"module": "target.exe"', '"module": "paradox-demo-not-running.exe"')
Write-Text (Join-Path $OutDir 'not-running\sigs.ini') $demoSigs

# A saved hotkey override, to show that the per-game ini is loaded.
Write-Text (Join-Path $Settings 'games\test-target.ini') "; screenshot harness`r`n[hotkeys]`r`nhealth = Ctrl+F4`r`n"

# ---------------------------------------------------------------- the target process (ours only)
$truth = Join-Path $OutDir 'target-truth.json'
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $TargetExe
$psi.Arguments = "`"$truth`""
$psi.WorkingDirectory = $TargetDir
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.CreateNoWindow = $true
$target = [System.Diagnostics.Process]::Start($psi)
$failures = 0
try {
    $ready = $target.StandardOutput.ReadLine()
    if ($ready -ne "ready $($target.Id)") { throw "target did not start: '$ready'" }
    $tpid = $target.Id
    Write-Host "  + started test target, pid $tpid"
    $target.StandardInput.WriteLine('auto 100')   # values move on their own, like a game
    $null = $target.StandardOutput.ReadLine()

    function Shot([string]$Name, [string[]]$ArgList) {
        $out = Join-Path $OutDir "$Name.png"
        $all = @('--screenshot', "`"$out`"", '--settings-dir', "`"$Settings`"") + $ArgList
        $errFile = Join-Path $OutDir "$Name.log"
        $outFile = Join-Path $OutDir "$Name.out.log"
        $p = Start-Process -FilePath $Exe -ArgumentList $all -Wait -PassThru -NoNewWindow -RedirectStandardError $errFile -RedirectStandardOutput $outFile
        $log = if (Test-Path $errFile) { (Get-Content $errFile -Raw) } else { '' }
        if (-not $log) { $log = '' }
        $imguiErrors = if (Test-Path $outFile) { @(Select-String -Path $outFile -Pattern 'imgui-error').Count } else { 0 }
        if ($imguiErrors) {
            Write-Host "  x $Name logged $imguiErrors Dear ImGui errors (see $outFile)" -ForegroundColor Red
            $script:failures++
        }
        if ($p.ExitCode -ne 0 -or -not (Test-Path $out)) {
            Write-Host "  x $Name failed (exit $($p.ExitCode)): $log" -ForegroundColor Red
            $script:failures++
        } else {
            Write-Host "  + $out" -ForegroundColor Green
            if ($log -match '(?m)^(toggle|press|set|note)') { Write-Host "    $($log.Trim())" -ForegroundColor DarkGray }
        }
    }

    $q = { param($p) "`"$p`"" }
    $attachedArgs = @('--pid', $tpid, '--toggle', 'freeze_gold', '--toggle', 'no_gold_tick', '--set', 'treasury=25000000',
                      '--set', 'health=75.5', '--set', 'ammo=250', (& $q $verified))

    Shot 'empty-1280x800' @('--size', '1280x800')
    Shot 'empty-800x560' @('--size', '800x560')
    Shot 'attached-1280x800' (@('--size', '1280x800') + $attachedArgs)
    Shot 'attached-800x560' (@('--size', '800x560') + $attachedArgs)
    Shot 'attached-1280x800-scale150' (@('--size', '1280x800', '--scale', '1.5') + $attachedArgs)
    Shot 'attached-capture-hotkey' (@('--size', '1280x800', '--capture', 'freeze_treasury') + $attachedArgs)
    Shot 'sigfail-1280x800' @('--size', '1280x800', '--pid', $tpid, (& $q $sigfail))
    Shot 'sigfail-800x560' @('--size', '800x560', '--pid', $tpid, (& $q $sigfail))
    Shot 'sigfail-signatures-popup' @('--size', '1280x800', '--pid', $tpid, '--show', 'signatures', (& $q $sigfail))
    Shot 'refused-1280x800' @('--size', '1280x800', '--pid', $tpid, (& $q $refused))
    Shot 'waiting-1280x800' @('--size', '1280x800', '--delay', '600', (& $q $waiting))
    Shot 'badfile-800x560' @('--size', '800x560', (& $q (Join-Path $Root 'app\tests\data\bad\trainer.json')))

    # Tooltips (mouse positions are logical px in the 1280x800 layout).
    Shot 'sigfail-hover-unavailable' @('--size', '1280x800', '--pid', $tpid, '--mouse', '70,509', (& $q $sigfail))
    Shot 'sigfail-hover-signatures' @('--size', '1280x800', '--pid', $tpid, '--mouse', '420,160', (& $q $sigfail))
    Shot 'attached-hover-hotkey' (@('--size', '1280x800', '--mouse', '875,349') + $attachedArgs)

    # The hotkey editor end to end: a captured key goes to the engine and into the per-game ini;
    # a key that another cheat uses is refused with a message on the row.
    Shot 'hotkey-conflict' (@('--size', '1280x800', '--capture', 'freeze_gold', '--key', 'F1') + $attachedArgs)
    Shot 'hotkey-set' (@('--size', '1280x800', '--capture', 'add_treasury', '--key', 'Ctrl+F6') + $attachedArgs)
    $ini = Get-Content (Join-Path $Settings 'games\test-target.ini') -Raw
    if ($ini -match '(?m)^add_treasury = Ctrl\+F6' -and $ini -match '(?m)^health = Ctrl\+F4' -and $ini -notmatch 'freeze_gold') {
        Write-Host '  + hotkey saved in settings\games\test-target.ini' -ForegroundColor Green
    } else {
        Write-Host "  x unexpected settings ini:`n$ini" -ForegroundColor Red
        $failures++
    }
    Shot 'hotkey-after-restart' (@('--size', '1280x800') + $attachedArgs)

    # Every Paradox.exe above has exited, so its engine restored the patch and stopped freezing:
    # gold grows by one per tick again.
    $target.StandardInput.WriteLine('auto 0'); $null = $target.StandardOutput.ReadLine()
    $target.StandardInput.WriteLine('get gold'); $g1 = [long]($target.StandardOutput.ReadLine() -replace '^ok ', '')
    $target.StandardInput.WriteLine('tick 5'); $null = $target.StandardOutput.ReadLine()
    $target.StandardInput.WriteLine('get gold'); $g2 = [long]($target.StandardOutput.ReadLine() -replace '^ok ', '')
    if ($g2 -eq $g1 + 5) { Write-Host "  + patch restored after exit (gold $g1 -> $g2 after 5 ticks)" -ForegroundColor Green }
    else { Write-Host "  x gold $g1 -> $g2 after 5 ticks: the patch was not restored" -ForegroundColor Red; $failures++ }
}
finally {
    if (-not $target.HasExited) {
        try { $target.StandardInput.WriteLine('quit') } catch { }
        if (-not $target.WaitForExit(3000)) { $target.Kill() }   # our own process object only
    }
    Write-Host "  + test target stopped"
}

if ($Docs) {
    $docsDir = Join-Path $Root 'docs\platform\screenshots'
    New-Item -ItemType Directory -Force -Path $docsDir | Out-Null
    Copy-Item (Join-Path $OutDir 'attached-1280x800.png') (Join-Path $docsDir 'trainer-window.png') -Force
    Write-Host "  + docs\platform\screenshots\trainer-window.png"
}
if ($failures) { exit 1 }
