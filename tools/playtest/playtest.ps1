# Playtest harness: hidden runs of the Windows game through a list of scenarios, with the HD
# renderer (xrender) reading the scene ring live, then a short report and a contact sheet per run.
#
# Each scenario is a JSON file in scenarios\. For each scenario and each aspect asked for, one run:
# the game headless with scripted input (autopad and a control file), the renderer with a hidden
# window writing shots, then report.py. Scenario fields:
#   name, about            the file's name without .json, and one line on what it covers
#   order                  runs sort by it (default 50): a save before the load that needs it
#   needs                  a scenario whose run (same aspect and tag) left the saves this one loads
#   deterministic          XENO_PC_DETERMINISTIC: input lands on the same frames every run
#   movies                 play movies from the launcher's conversions with sound to a file
#                          (else no audio, movies skipped)
#   exit_frame, secs       the game exits at that frame; the run is killed after secs (900)
#   autopad, control       XENO_PC_AUTOPAD, and the control file's lines ("@include NAME" pulls
#                          in routes\NAME.ctl; pc/src/pc_video.c and pc_playtest.c list commands)
#   env                    more game settings
#   marks                  {"frame": "what"}: the HD shot at or after each frame is kept as a PNG,
#                          and the game's own frame is written there too
#   game_shot_every, hd_shot_every   game PPM dumps every N frames; HD shots every S seconds
#   aspects                limit the run to these aspects
#   checks                 log_has, log_lacks (regexes), files (globs in the run folder),
#                          min_pairing, min_fps_median
#
# Nothing is shown on screen: every process starts through cmd.exe with CreateNoWindow, this
# script lowers its own priority first (the game and the renderer inherit BelowNormal), the HD
# window is created hidden (--window hidden), and every 5 s the script checks that no process it
# started owns a visible window. It kills only the processes it started, by PID.
#
# Hangs: a game whose frame (control.frame) stands still for 150 s is stopped, and a renderer that
# has not exited 45 s after the game is killed; before either, cdb (Windows SDK debuggers, x86 for
# the game, x64 for the renderer) writes every thread's stack to hang-stacks.txt.
#
# Usage:
#   playtest.ps1 -Bin <folder with xenosaga-game.exe and SDL2.dll> -Xr <xrender.exe>
#                [-Scenario name,name|all] [-Aspect 16:9,32:9] [-Tag a] [-Runs Q:\...\runs]
#                [-SheetDir <folder>] [-Baselines <folder>] [-SaveBaseline] [-NoReport]
# Runs are named pt-<scenario>-<169|329>-<tag> under -Runs. A scenario with "needs" copies the
# memory card and autosave folders of that scenario's run (same aspect and tag) before it starts.
param(
    [Parameter(Mandatory)] [string] $Bin,
    [Parameter(Mandatory)] [string] $Xr,
    [string[]] $Scenario = @('all'),
    [string[]] $Aspect = @('16:9', '32:9'),
    [string] $Tag = 'a',
    [string] $Runs = 'Q:\Xenosaga\build-win\runs',
    [string] $SheetDir = '',
    [string] $Baselines = '',
    [switch] $SaveBaseline,
    [switch] $NoReport,
    [string] $Python = 'python',
    # the game data, the disc image and the HD text styles (all read only)
    [string] $GameDir = 'Q:\Xenosaga\work\exe\ep1',
    [string] $Iso = 'Q:\Xenosaga\Xenosaga Episode I - Der Wille zur Macht (USA)\Xenosaga Episode I - Der Wille zur Macht (USA).iso',
    [string] $Package = 'Q:\Xenosaga\build-win\Xenosaga PC HD'
)
$ErrorActionPreference = 'Stop'
# -File passes "a,b" as one string
$Scenario = @($Scenario | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Aspect = @($Aspect | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
[System.Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$ScenDir = Join-Path $Here 'scenarios'
$RouteDir = Join-Path $Here 'routes'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PtVis {
    delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    public static int Visible(uint pid) {
        int n = 0;
        EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p); if (p == pid && IsWindowVisible(h)) n++; return true; }, IntPtr.Zero);
        return n;
    }
}
'@

function Read-Scenario([string] $name) {
    $p = Join-Path $ScenDir "$name.json"
    if (-not (Test-Path $p)) { throw "no scenario $name ($p)" }
    $s = Get-Content -Raw $p | ConvertFrom-Json
    if ($s.name -ne $name) { throw "$p names itself $($s.name)" }
    return $s
}

# The control file: the scenario's lines, with "@include NAME" replaced by routes\NAME.ctl
function Expand-Control($lines) {
    $out = New-Object System.Collections.Generic.List[string]
    foreach ($l in $lines) {
        if ($l -match '^@include\s+(\S+)$') {
            $r = Join-Path $RouteDir "$($Matches[1]).ctl"
            foreach ($x in (Get-Content $r)) { if ($x.Trim() -and -not $x.StartsWith('#')) { $out.Add($x) } }
        } else { $out.Add($l) }
    }
    return $out
}

function Start-Hidden([string] $cmdline, [string] $cwd) {
    $si = New-Object System.Diagnostics.ProcessStartInfo
    $si.FileName = "$env:SystemRoot\System32\cmd.exe"
    $si.Arguments = "/d /c `"$cmdline`""
    $si.WorkingDirectory = $cwd
    $si.UseShellExecute = $false
    $si.CreateNoWindow = $true
    return [System.Diagnostics.Process]::Start($si)
}

function Stop-Tree([int] $id, [string] $log) {
    Get-CimInstance Win32_Process -Filter "ParentProcessId=$id" | ForEach-Object {
        Stop-Tree $_.ProcessId $log
        "killing $($_.Name) pid $($_.ProcessId)" | Add-Content $log
        Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
    }
}

function Invoke-Run($s, [string] $asp) {
    $short = $asp.Replace(':', '')
    $name = "pt-$($s.name)-$short-$Tag"
    $Out = Join-Path $Runs $name
    if (Test-Path $Out) { throw "run folder $Out exists: pick a new -Tag" }
    New-Item -ItemType Directory -Force "$Out\shots", "$Out\hd", "$Out\save\memcard0", "$Out\mods", "$Out\live" | Out-Null
    $log = "$Out\run.txt"
    function Log([string] $t) { $t | Tee-Object -Append $log | Write-Host }

    if ($s.needs) {
        $src = Join-Path $Runs "pt-$($s.needs)-$short-$Tag\save"
        if (-not (Test-Path $src)) { throw "$name needs $src (run scenario $($s.needs) first)" }
        Copy-Item -Recurse -Force "$src\*" "$Out\save\"
        Log "saves copied from $src"
    }
    $ctl = [System.Collections.Generic.List[string]]::new()
    foreach ($x in @(Expand-Control $s.control)) { $ctl.Add($x) }
    if ($s.marks) {   # the game's own frame at each mark too (mNNNNN.ppm beside the control file)
        foreach ($p in $s.marks.PSObject.Properties) { $ctl.Add("@$($p.Name) shot m$(([int]$p.Name).ToString('00000'))") }
    }
    # the control file is read in order, and an "@F" line holds everything after it until frame F
    $ctl = $ctl | Sort-Object @{ e = { if ($_ -match '^@(\d+)') { [int]$Matches[1] } else { 0 } } } -Stable
    $ctl | Set-Content "$Out\control"
    $exitFrame = [int]$s.exit_frame
    $secs = if ($s.secs) { [int]$s.secs } else { 900 }
    $ring = "xscn-$name"

    Get-ChildItem Env: | Where-Object { $_.Name -like 'XENO_*' -or $_.Name -like 'SDL_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
    $vars = [ordered]@{
        XENO_GAME_DIR         = $GameDir
        XENO_ISO              = $Iso
        XENO_PC_HEADLESS      = '1'
        XENO_PC_RENDERER      = 'gl'          # the launcher's GPU GS (research 34, "Live 2D timing")
        XENO_PC_HD_WINDOW     = '1'           # as the launcher's HD mode
        XENO_PC_GSSTAT        = '1'           # "gs: ... game N fps" every 60 frames
        XENO_PC_SCENE_TICKLOG = '30'          # "scene: tick T at frame F", to place the HD shots
        XENO_PC_WIDESCREEN    = $asp
        XENO_PC_SHOT_DIR      = "$Out\shots"
        XENO_PC_SHOT_EVERY    = $(if ($s.game_shot_every) { "$($s.game_shot_every)" } else { '300' })
        XENO_PC_SHOT_HASH     = "$Out\frames.hash"
        XENO_SAVE_DIR         = "$Out\save\memcard0"
        XENO_PC_MODS_DIR      = "$Out\mods"
        XENO_PC_CONTROL       = "$Out\control"
        XENO_PC_EXIT_FRAME    = "$exitFrame"
        XENO_PC_SCENE_CAPTURE = $ring
    }
    if ($s.autopad) { $vars.XENO_PC_AUTOPAD = $s.autopad }
    if ($s.deterministic) { $vars.XENO_PC_DETERMINISTIC = '1' }
    if ($s.movies) {
        # the launcher's converted movies and music, read only; sound goes to a file, never a speaker
        $vars.XENO_PC_ORIGINAL_DIR = "$Package\mods\Original"
        $vars.XENO_PC_MOVIE_LOG = '1'
        $vars.SDL_AUDIODRIVER = 'disk'
        $vars.SDL_DISKAUDIOFILE = "$Out\audio.raw"
    } else {
        $vars.XENO_PC_NO_AUDIO = '1'
        $vars.XENO_PC_SKIP_MOVIES = '1'
    }
    if ($s.env) { foreach ($p in $s.env.PSObject.Properties) { $vars[$p.Name] = "$($p.Value)" } }
    foreach ($k in $vars.Keys) { [Environment]::SetEnvironmentVariable($k, $vars[$k], 'Process') }
    ($vars.GetEnumerator() | ForEach-Object { "$($_.Name)=$($_.Value)" }) | Set-Content "$Out\env.txt"

    $view = if ($asp -eq '32:9') { '--window-size 1920x540 --scale 2.666667' } else { '--window-size 1920x1080' }
    # deterministic runs go about twice real time: shoot more often; 32:9 shots are 22 MB each
    $every = if ($s.hd_shot_every) { $s.hd_shot_every } elseif ($s.deterministic) { if ($asp -eq '32:9') { 1 } else { 0.5 } } elseif ($asp -eq '32:9') { 3 } else { 1.5 }
    $live = "--window hidden --primary $view --aspect $asp --rate 60 --vsync off --mips --aniso 16 --shading lit " +
            "--hd-text `"$Package\hd-text`" --hd-style c1 --trace `"$Out\live\trace.csv`" --shots `"$Out\hd`" --shot-every $every"
    $s | ConvertTo-Json -Depth 6 | Set-Content "$Out\scenario.json"

    $t0 = Get-Date
    $l = Start-Hidden "`"$Xr`" live --ring $ring --wait $($secs + 60) --stats `"$Out\live\stats.json`" $live > `"$Out\live\stdout.log`" 2> `"$Out\live\stderr.log`"" $Bin
    Start-Sleep -Milliseconds 500
    $g = Start-Hidden "`"$Bin\xenosaga-game.exe`" > `"$Out\stdout.log`" 2> `"$Out\game.log`"" $Bin
    Log "run $name game-cmd pid=$($g.Id) live-cmd pid=$($l.Id) scenario $($s.name) aspect $asp exit frame $exitFrame det=$([bool]$s.deterministic) movies=$([bool]$s.movies) start $t0"
    Log "game: $Bin\xenosaga-game.exe"
    Log "xrender: $Xr"
    Log "live options: $live"
    $deadline = $t0.AddSeconds($secs)
    $nextVis = 0
    $vis = 0
    $lastFrame = ''; $lastMove = Get-Date
    while (-not $g.HasExited -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $t = ((Get-Date) - $t0).TotalSeconds
        # a hung game: its frame (control.frame, written as the control file is polled) stands still.
        # Loads and present stalls on a busy PC have reached 77 s, so allow 150 s.
        $f = Get-Content "$Out\control.frame" -ErrorAction SilentlyContinue
        if ("$f" -ne $lastFrame) { $lastFrame = "$f"; $lastMove = Get-Date }
        elseif (((Get-Date) - $lastMove).TotalSeconds -gt 150) {
            $gp = Get-CimInstance Win32_Process -Filter "ParentProcessId=$($g.Id) and Name='xenosaga-game.exe'" -ErrorAction SilentlyContinue | Select-Object -First 1
            $cdb86 = "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x86\cdb.exe"
            if ($gp -and (Test-Path $cdb86)) {
                & $cdb86 -pv -p $gp.ProcessId -c '~*kn 30;qd' > "$Out\hang-stacks.txt" 2>&1
                Log "game hung at frame $f for 150 s: stacks in hang-stacks.txt (add 0x000f0000, the image base, to each xenosaga_game+offset for addr2line)"
            } else {
                Log "game hung at frame $f for 150 s"
            }
            break
        }
        if ($t -ge $nextVis) {
            $nextVis = $t + 5
            Get-CimInstance Win32_Process -Filter "ParentProcessId=$($g.Id) or ParentProcessId=$($l.Id)" -ErrorAction SilentlyContinue | ForEach-Object {
                $v = [PtVis]::Visible([uint32]$_.ProcessId)
                if ($v) { $vis += $v; Log "WARNING: $v visible window(s) owned by $($_.Name) pid $($_.ProcessId)" }
            }
        }
    }
    if (-not $g.HasExited) {
        Stop-Tree $g.Id $log; Stop-Process -Id $g.Id -Force -ErrorAction SilentlyContinue
        Log "game killed after $([int]((Get-Date) - $t0).TotalSeconds)s (limit ${secs}s)"
    } else {
        Log "game exited rc=$($g.ExitCode) after $([int]((Get-Date) - $t0).TotalSeconds)s"
    }
    if (-not $l.HasExited) {
        $t1 = Get-Date
        if (-not $l.WaitForExit(45000)) {
            # where it stopped: every thread's stack, without symbols (research 34, "Pacing at 120 Hz")
            $cdb = "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\cdb.exe"
            $xp = Get-CimInstance Win32_Process -Filter "ParentProcessId=$($l.Id) and Name='xrender.exe'" -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($xp -and (Test-Path $cdb)) {
                & $cdb -pv -p $xp.ProcessId -y (Split-Path $Xr) -c '~*kn 30;qd' > "$Out\live\hang-stacks.txt" 2>&1
                Log "renderer pid $($xp.ProcessId) stacks in live\hang-stacks.txt"
            }
            Stop-Tree $l.Id $log; Stop-Process -Id $l.Id -Force -ErrorAction SilentlyContinue
            Log "renderer (cmd $($l.Id)) killed: it did not exit after the game"
        } else {
            Log "renderer (cmd $($l.Id)) exited rc=$($l.ExitCode) $([int]((Get-Date) - $t1).TotalMilliseconds) ms after we started waiting"
        }
    } else {
        Log "renderer (cmd $($l.Id)) exited rc=$($l.ExitCode) before the game"
    }
    Log "visible window warnings: $vis"
    if (-not $NoReport) {
        $ra = @('-P', (Join-Path $Here 'report.py'), $Out)
        if ($SheetDir) { $ra += @('--sheet-dir', $SheetDir) }
        if ($Baselines) { $ra += @('--baselines', $Baselines) }
        if ($SaveBaseline) { $ra += '--save-baseline' }
        & $Python @ra 2>&1 | Tee-Object -Append $log | Write-Host
    }
    return $Out
}

$names = if ($Scenario -contains 'all') {
    Get-ChildItem $ScenDir -Filter *.json | ForEach-Object { $_.BaseName }
} else { $Scenario }
# a scenario's "order" runs it before those with a higher one (a save before its load)
$list = $names | ForEach-Object { Read-Scenario $_ } | Sort-Object @{ e = { if ($_.order) { [int]$_.order } else { 50 } } }, name
$done = @()
foreach ($s in $list) {
    foreach ($a in $Aspect) {
        if ($s.aspects -and -not ($s.aspects -contains $a)) { continue }
        $done += Invoke-Run $s $a
    }
}
if (-not $NoReport -and $done.Count) {
    $sum = Join-Path $Runs "pt-summary-$Tag.md"
    & $Python -P (Join-Path $Here 'report.py') --summary $sum @done 2>&1 | Write-Host
}
