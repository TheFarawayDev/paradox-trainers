<#
.SYNOPSIS
    Renders the Paradox library and trainer window offscreen in their main states and saves PNGs,
    so the UI can be checked without anyone looking at the screen.

.DESCRIPTION
    Uses Paradox.exe's render harness (--screenshot: Direct3D 11 WARP, no window). For the attached
    states it starts its OWN copy of tools\paradox-re\tests\target\target.exe (building it with
    build.bat when it is missing), passes that process id with --pid, and stops only that process
    when done. It never looks for or touches any other process.

    The demo cheat file games\test-target\trainer.json is copied to the output folder with
    game.builds set to the started target's build (so the window shows "verified"), plus variants:
    signatures that fail, a refused process, a cheat file that waits for a game that is not running.
    Settings (hotkey ini) go to <out>\settings, never to %APPDATA%.

    The library shots use fixture data only: app\tests\data\library (made-up games, a fixture
    Steam root with generated covers, an Epic LauncherInstalled.dat and a GOG registry fixture) is
    copied to <out>\library-fixture and given small fake game exes (PE headers only), then passed
    with --catalog / --steam-root / --epic-file / --gog-file. The harness never reads the
    machine's real Steam, Epic or GOG data, and nothing is launched.

.PARAMETER Config
    Build configuration whose Paradox.exe is used (default Release).

.PARAMETER BuildDir
    Build folder (default .\build).

.PARAMETER OutDir
    Where the PNGs go (default .work\screenshots; not committed).

.PARAMETER Docs
    Also copy the attached 1280x800 screenshot to docs\platform\screenshots\trainer-window.png,
    the library game page with a remembered cheat to game-page.png
    and the real-catalog library at 1280x800 to docs\platform\screenshots\library.png.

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

# ---------------------------------------------------------------- library fixture (made-up games)
$LibFixture = Join-Path $OutDir 'library-fixture'
Copy-Item -Recurse (Join-Path $Root 'app\tests\data\library') $LibFixture
function Write-FakePe([string]$Path, [uint32]$Timestamp) {
    # Only what Paradox reads: MZ, e_lfanew, "PE\0\0", TimeDateStamp, SizeOfImage. Not a runnable program.
    $b = New-Object byte[] 512
    $b[0] = 0x4D; $b[1] = 0x5A; $b[0x3C] = 0x80; $b[0x80] = 0x50; $b[0x81] = 0x45
    [BitConverter]::GetBytes($Timestamp).CopyTo($b, 0x88)
    [BitConverter]::GetBytes([uint32]0x400000).CopyTo($b, 0x80 + 24 + 56)
    New-Item -ItemType Directory -Force -Path (Split-Path $Path) | Out-Null
    [IO.File]::WriteAllBytes($Path, $b)
}
Write-FakePe (Join-Path $LibFixture 'steam\steamapps\common\Starfall Colony\StarfallColony.exe') 0x6A000001          # a verified build
Write-FakePe (Join-Path $LibFixture 'steam-library2\steamapps\common\Harbor Tycoon\Binaries\Win64\HarborTycoon.exe') 0x6A0000FF   # not verified
Write-FakePe (Join-Path $LibFixture 'gog-games\Lanternfall\Lanternfall.exe') 0x6A000003
Write-FakePe (Join-Path $LibFixture 'my-games\Copper Valley\CopperValley.exe') 0x6A000004
$LibSettings = Join-Path $OutDir 'library-settings'
$copper = (Join-Path $LibFixture 'my-games\Copper Valley\CopperValley.exe').Replace('\', '\\')
Write-Text (Join-Path $LibSettings 'library.json') "{ `"format`": 1, `"games`": [ { `"id`": `"manual-coppervalley`", `"name`": `"Copper Valley`", `"exe`": `"$copper`" } ] }`n"
$LibArgs = @('--catalog', "`"$(Join-Path $LibFixture 'games\catalog.json')`"", '--steam-root', "`"$(Join-Path $LibFixture 'steam')`"",
             '--epic-file', "`"$(Join-Path $LibFixture 'epic\LauncherInstalled.dat')`"", '--gog-file', "`"$(Join-Path $LibFixture 'gog\gog_registry.json')`"")
# The test target's game page uses the real catalog (hidden entry, --dev) with the verified copy.
$TtCatalogDir = Join-Path $OutDir 'tt-catalog'
New-Item -ItemType Directory -Force -Path (Join-Path $TtCatalogDir 'games\test-target') | Out-Null
Copy-Item (Join-Path $Root 'games\catalog.json') (Join-Path $TtCatalogDir 'games\catalog.json')
Copy-Item $verified (Join-Path $TtCatalogDir 'games\test-target\trainer.json')
Copy-Item (Join-Path $OutDir 'test-target\sigs.ini') (Join-Path $TtCatalogDir 'games\test-target\sigs.ini')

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

    function Shot([string]$Name, [string[]]$ArgList, [string]$SettingsDir = $Settings) {
        $out = Join-Path $OutDir "$Name.png"
        $all = @('--screenshot', "`"$out`"", '--settings-dir', "`"$SettingsDir`"") + $ArgList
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

    # The library (fixture data only).
    Shot 'library-1280x800' (@('--size', '1280x800', '--delay', '0') + $LibArgs) $LibSettings
    Shot 'library-800x560' (@('--size', '800x560', '--delay', '0') + $LibArgs) $LibSettings
    Shot 'library-1280x800-scale150' (@('--size', '1280x800', '--scale', '1.5', '--delay', '0') + $LibArgs) $LibSettings
    Shot 'library-dev-search' (@('--size', '1280x800', '--delay', '0', '--dev', '--search', 'a') + $LibArgs) $LibSettings
    Shot 'library-search-none' (@('--size', '800x560', '--delay', '0', '--search', 'zzz') + $LibArgs) $LibSettings
    Shot 'library-hover-badge' (@('--size', '1280x800', '--delay', '0', '--mouse', '332,716') + $LibArgs) $LibSettings
    Shot 'legacy-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'game:supremeruler2030') + $LibArgs) $LibSettings
    Shot 'legacy-800x560' (@('--size', '800x560', '--delay', '0', '--page', 'game:supremeruler2030') + $LibArgs) $LibSettings
    Shot 'manual-no-trainer-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'game:manual-coppervalley') + $LibArgs) $LibSettings
    Shot 'planned-800x560' (@('--size', '800x560', '--delay', '0', '--page', 'game:quiet-orbit') + $LibArgs) $LibSettings
    Shot 'updates-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'updates') + $LibArgs) $LibSettings
    Shot 'settings-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'settings') + $LibArgs) $LibSettings
    Shot 'credits-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'credits') + $LibArgs) $LibSettings
    Shot 'credits-800x560' (@('--size', '800x560', '--delay', '0', '--page', 'credits') + $LibArgs) $LibSettings
    Shot 'settings-800x560' (@('--size', '800x560', '--delay', '0', '--page', 'settings', '--dev') + $LibArgs) $LibSettings
    # Game pages with the trainer: a made-up game that is not running (waits by its made-up exe
    # name) and the test target, attached to OUR target process by pid.
    Shot 'game-waiting-1280x800' (@('--size', '1280x800', '--delay', '300', '--page', 'game:starfall-colony') + $LibArgs) $LibSettings
    Shot 'game-waiting-800x560' (@('--size', '800x560', '--delay', '300', '--page', 'game:starfall-colony') + $LibArgs) $LibSettings
    $ttArgs = @('--catalog', "`"$(Join-Path $TtCatalogDir 'games\catalog.json')`"", '--no-detect', '--dev', '--page', 'game:test-target', '--pid', $tpid,
                '--toggle', 'freeze_gold', '--set', 'treasury=25000000')
    Shot 'game-attached-1280x800' (@('--size', '1280x800') + $ttArgs)
    Shot 'game-attached-800x560' (@('--size', '800x560') + $ttArgs)
    # Remember cheats end to end: a remembered switch comes back on when the trainer attaches.
    $RemSettings = Join-Path $OutDir 'remember-settings'
    Remove-Item $RemSettings -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force (Join-Path $RemSettings 'games') | Out-Null
    Set-Content -Path (Join-Path $RemSettings 'games\test-target.ini') -Encoding ascii -Value "[options]`r`nremember_cheats = 1`r`n`r`n[restore]`r`nfreeze_treasury = on`r`n"
    $remArgs = @('--catalog', "`"$(Join-Path $TtCatalogDir 'games\catalog.json')`"", '--no-detect', '--dev', '--page', 'game:test-target', '--pid', $tpid)
    Shot 'game-remember-1280x800' (@('--size', '1280x800') + $remArgs) $RemSettings
    # The same page with the first category folded, so the money cheats and the switch that came
    # back on are in view: the picture at the top of the site.
    Shot 'game-money-1280x800' (@('--size', '1280x800', '--fold', 'player') + $remArgs) $RemSettings
    $remIni = Get-Content (Join-Path $RemSettings 'games\test-target.ini') -Raw
    if ((Get-Content (Join-Path $OutDir 'game-remember-1280x800.out.log') -Raw) -match 'turned 1 switch back on' -or $remIni -match '(?m)^freeze_treasury = on') {
        Write-Host '  + remembered switch kept in settings\games\test-target.ini' -ForegroundColor Green
    } else {
        Write-Host "  x remember cheats: unexpected ini:`n$remIni" -ForegroundColor Red
        $failures++
    }
    # Presets: two saved sets of switches, shown in the Presets popup of the attached trainer.
    $PreSettings = Join-Path $OutDir 'preset-settings'
    Remove-Item $PreSettings -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force (Join-Path $PreSettings 'games') | Out-Null
    Set-Content -Path (Join-Path $PreSettings 'games\test-target.ini') -Encoding ascii -Value "[presets]`r`n1 = Easy start | freeze_gold, freeze_treasury`r`n2 = All off |`r`n"
    Shot 'game-presets-1280x800' (@('--size', '1280x800', '--show', 'presets') + $ttArgs) $PreSettings
    Shot 'game-presets-800x560' (@('--size', '800x560', '--show', 'presets') + $ttArgs) $PreSettings
    Shot 'poster-presets-2x' (@('--size', '800x1000', '--scale', '2', '--show', 'presets') + $ttArgs) $PreSettings
    # An in-game trainer's page in the fixture library (fixed states; no process is opened).
    Shot 'plugin-waiting-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'game:supremeruler2030', '--plugin-state', 'waiting') + $LibArgs) $LibSettings
    Shot 'plugin-loaded-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'game:supremeruler2030', '--processes', 'SupremeRuler2030.exe', '--plugin-state', 'loaded') + $LibArgs) $LibSettings
    Shot 'plugin-failed-800x560' (@('--size', '800x560', '--delay', '0', '--page', 'game:supremeruler2030', '--processes', 'SupremeRuler2030.exe', '--plugin-state', 'failed') + $LibArgs) $LibSettings
    # Running games (a made-up process list; the harness never reads the real one), the Help page
    # about the attached test target, and the startup animation at three moments.
    Shot 'library-running-1280x800' (@('--size', '1280x800', '--delay', '0', '--processes', 'StarfallColony.exe,QuietOrbit.exe') + $LibArgs) $LibSettings
    Shot 'help-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'help') + $LibArgs) $LibSettings
    Shot 'help-800x560' (@('--size', '800x560', '--delay', '0', '--page', 'help', '--ask', (& $q 'is it safe')) + $LibArgs) $LibSettings
    Shot 'help-game-1280x800' (@('--size', '1280x800', '--ask', (& $q 'how do I change a hotkey')) + $ttArgs)
    Shot 'help-game-problem-1280x800' (@('--size', '1280x800', '--ask', (& $q 'it does not work')) + $ttArgs)
    # What a player sees: the real catalog, with one real game installed (a Steam fixture holding
    # Supreme Ruler 2030 and Paradox's own cover art for it), and with nothing installed. No
    # made-up games; these are the screenshots the docs and the website use.
    $RealLib = Join-Path $Root 'app\tests\data\real-library'
    # Real cover art is not kept in the repository (the fixture holds a drawn cover). When
    # .work\art\<steam app>_library_600x900.jpg exists, the shots use a copy of the fixture with it.
    $Art = Join-Path $Root '.work\art'
    if (Test-Path (Join-Path $Art '*_library_600x900.jpg')) {
        $RealCopy = Join-Path $OutDir 'real-library'
        Remove-Item $RealCopy -Recurse -Force -ErrorAction SilentlyContinue
        Copy-Item -Recurse $RealLib $RealCopy
        Copy-Item (Join-Path $Art '*_library_600x900.jpg') (Join-Path $RealCopy 'steam\appcache\librarycache') -Force
        $RealLib = $RealCopy
        Write-Host '  + real cover art from .work\art' -ForegroundColor Green
    }
    # The catalog next to the app, so an in-game trainer built with build.ps1 -Trainers is found
    # beside it (from the repository's own games\ folder it would show as missing).
    $RealCatalog = Join-Path (Split-Path $Exe) 'games\catalog.json'
    $RealArgs = @('--catalog', "`"$RealCatalog`"", '--steam-root', "`"$(Join-Path $RealLib 'steam')`"")
    $RealSettings = Join-Path $OutDir 'real-settings'
    Shot 'library-real-1280x800' (@('--size', '1280x800', '--delay', '0') + $RealArgs) $RealSettings
    Shot 'library-real-800x560' (@('--size', '800x560', '--delay', '0') + $RealArgs) $RealSettings
    Shot 'poster-library-2x' (@('--size', '800x1000', '--scale', '2', '--delay', '0') + $RealArgs) $RealSettings
    Shot 'poster-help-2x' (@('--size', '800x1000', '--scale', '2', '--delay', '0', '--page', 'help') + $RealArgs) $RealSettings
    Shot 'library-none-1280x800' @('--size', '1280x800', '--delay', '0', '--catalog', "`"$(Join-Path $Root 'games\catalog.json')`"") $RealSettings
    Shot 'game-real-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'game:supremeruler2030') + $RealArgs) $RealSettings
    Shot 'settings-real-1280x800' (@('--size', '1280x800', '--delay', '0', '--page', 'settings') + $RealArgs) $RealSettings
    foreach ($t in @('0.5', '1.0', '1.6', '2.0')) {
        Shot "splash-$t" (@('--size', '1280x800', '--delay', '0', '--splash', $t) + $RealArgs) $RealSettings
    }

    # The trainer window on its own (a cheat file argument).
    Shot 'attached-1280x800' (@('--size', '1280x800') + $attachedArgs)
    Shot 'attached-800x560' (@('--size', '800x560') + $attachedArgs)
    Shot 'attached-1280x800-scale150' (@('--size', '1280x800', '--scale', '1.5') + $attachedArgs)
    # The 800x560 layout at double size: tools\site\posters.py cuts the website's posters
    # (site\assets\img\poster-*.png) from these.
    Shot 'poster-trainer-2x' (@('--size', '800x1000', '--scale', '2') + $attachedArgs)
    Shot 'attached-capture-hotkey' (@('--size', '1280x800', '--capture', 'freeze_treasury') + $attachedArgs)
    Shot 'sigfail-1280x800' @('--size', '1280x800', '--pid', $tpid, (& $q $sigfail))
    Shot 'sigfail-800x560' @('--size', '800x560', '--pid', $tpid, (& $q $sigfail))
    Shot 'sigfail-signatures-popup' @('--size', '1280x800', '--pid', $tpid, '--show', 'signatures', (& $q $sigfail))
    Shot 'refused-1280x800' @('--size', '1280x800', '--pid', $tpid, (& $q $refused))
    Shot 'waiting-1280x800' @('--size', '1280x800', '--delay', '600', (& $q $waiting))
    Shot 'badfile-800x560' @('--size', '800x560', (& $q (Join-Path $Root 'app\tests\data\bad\trainer.json')))

    # Tooltips (mouse positions are logical px in the 1280x800 layout).
    Shot 'sigfail-hover-unavailable' @('--size', '1280x800', '--pid', $tpid, '--mouse', '82,553', (& $q $sigfail))
    Shot 'sigfail-hover-signatures' @('--size', '1280x800', '--pid', $tpid, '--mouse', '780,196', (& $q $sigfail))
    Shot 'attached-hover-hotkey' (@('--size', '1280x800', '--mouse', '864,377') + $attachedArgs)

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
    Copy-Item (Join-Path $OutDir 'game-money-1280x800.png') (Join-Path $docsDir 'game-page.png') -Force
    Write-Host "  + docs\platform\screenshots\game-page.png" -ForegroundColor Green
    Write-Host "  + docs\platform\screenshots\trainer-window.png"
    Copy-Item (Join-Path $OutDir 'library-real-1280x800.png') (Join-Path $docsDir 'library.png') -Force
    Write-Host "  + docs\platform\screenshots\library.png"
    Copy-Item (Join-Path $OutDir 'help-game-1280x800.png') (Join-Path $docsDir 'help.png') -Force
    Write-Host "  + docs\platform\screenshots\help.png"
    Copy-Item (Join-Path $OutDir 'splash-2.0.png') (Join-Path $docsDir 'startup.png') -Force
    Write-Host "  + docs\platform\screenshots\startup.png"
    # The installer's first screen, drawn by the installer's own render harness.
    $setupExe = Join-Path (Split-Path $Exe) 'Paradox-Setup.exe'
    if (Test-Path $setupExe) {
        $setupPng = Join-Path $OutDir 'setup-welcome.png'
        Start-Process -FilePath $setupExe -ArgumentList @('--screenshot', "`"$setupPng`"", '--state', 'welcome', '--scale', '2') -Wait -NoNewWindow | Out-Null
        if (Test-Path $setupPng) {
            Copy-Item $setupPng (Join-Path $docsDir 'installer.png') -Force
            Write-Host "  + docs\platform\screenshots\installer.png"
        }
    }
}
if ($failures) { exit 1 }
