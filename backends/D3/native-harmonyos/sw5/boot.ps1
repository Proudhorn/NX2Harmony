# Boot the installed Samurai Warriors 5 build on the phone and watch it (Kirby's ksa\boot.ps1, MKW's mkw\boot.ps1, with
# this game's names and what docs/DESIGN-SW5.md P5 / 10.9 asks of a run): graphics and resident memory every few seconds
# against the GPU_LEAK_KILL line (32% of MemTotal), screenshots at the given seconds, then the runtime log, hilog and the
# shader requests into artifacts\runs\<Run>. The first start after a RomFS push verifies the 9.9 GB image's SHA-256
# (about 2 minutes) before the game runs. The game keeps running when -Keep is given; otherwise it is stopped at the end.
# A start slower than the first 10 s is waited for (the pid is taken when it appears).
# What this adds to Kirby's:
#   - the run's own environment: -Env 'KEY=VALUE',... goes to the phone as files/android/env-dev-zz-<Run>-<time>.txt
#     before the start (read after env.txt and every other env-dev-*.txt, so its lines win) and is deleted at the end
#     unless -KeepEnv (ARC:683: env files are removed after use); a run without -Env leaves the env files as they are
#   - a run that ends early saves hilog at once: the process gone (killed, crashed) or replaced by another pid (the app
#     started again) -> hilog-gone.txt and totk-native-gone.log before anything else, and the kill reason if hilog has one
#   - the stall watch (MKW's stall.ps1, PB 13.9; sw5_env.ps1 Test-Stall): a screenshot every -StallEvery seconds; the
#     same picture for -StallS seconds (or, with -DarkKB, nothing but pictures under DarkKB KB) is a stall: stall-<t>.jpeg,
#     stall-<t>.log and hilog-stall-<t>.txt are kept and the run ends there (10.9 item 5: a stall ends the run), unless
#     -StallGoOn; -StallS 0 turns it off
#   - files/android/shader-requests pulled into <run>\shader-requests at the end (fill_shaders_ohos.py --version
#     sw5196608 --requests <run>\shader-requests fills them offline), and resident memory (RssAnon / RssFile / RssShmem)
#     in mem.csv beside GL, Graph and MemAvailable (docs/DESIGN-SW5.md 8.1)
#   - the frame recorder (P5: TOTK_OHOS_FRAME_REC, ohos/anative_window_ohos.c; MKW's race.ps1 -Rec): -Rec <frames> arms
#     it through the run's env file (every 4th pixel), -RecAt <s> starts it at that second (the file frame-rec-go), and
#     <run>\frame-rec.raw is pulled at the end (sw5\recgaps.py <run> for the present intervals, oot\frame_rec.py for the
#     pictures)
#   - files/android/shots pulled into <run>\shots at the end when the phone has that folder (TOTK_VK_PASS_DUMP writes its
#     passdump/ there, vk_draw.c; the folder is not cleared before a run, so files of an earlier dump may be among them)
# What guards the run's evidence (review of 2026-12-04):
#   - env-dev files already on the phone are read by this start too (totk_napi.c reads every env-dev-*.txt): a profiler
#     or dump switch left by an earlier run would ride into this one unseen, so their names and lines are printed and
#     the run stops unless -AllowEnv (devenv.ps1 -List / -Remove all clears them); the run's own env file is deleted in a
#     finally block, so a run stopped by Ctrl+C or an error does not leave it either
#   - a pidof answer without the app's pid is asked again twice (sw5_env.ps1 Resolve-AppGone) before the run ends as
#     "gone"; when the phone itself does not answer (a Wi-Fi hdc that dropped), the run waits up to -LostWaitS seconds
#     for it (tconn for an <ip>:<port> target) and goes on when it is back; if it is not, the run ends as "hdc lost",
#     nothing is pulled and the game is not stopped (pull_log.ps1 -Tag <Run> -Requests -Hilog -Shots later)
#   - a screenshot that did not come back is no picture (sw5_env.ps1 Get-Shot deletes the old file first; Test-Stall
#     skips it): it never makes a stall; screenshots failing for -StallS seconds are noted ("noshot") and the run goes on
#   - a run folder that already holds files is refused (an older hilog-gone.txt would give this run's kill reason)
#   native-harmonyos\sw5\boot.ps1 -Run sw5-boot1 [-Seconds 300] [-Shots 60,120,180,240] [-Keep] [-Env 'TOTK_MEM_LOG=1',...]
#                                 [-KeepEnv] [-AllowEnv] [-StallS 120] [-StallEvery 10] [-DarkKB 0] [-StallGoOn] [-Every 2]
#                                 [-Rec 600 [-RecAt 60]] [-LostWaitS 60]
#   P5 (10 minutes on the title and menus after the first start's check of about 2 minutes): -Seconds 900
#   -Shots 60,180,300,600,840, or -Keep and then watch.ps1
param([Parameter(Mandatory = $true)][string]$Run, [int]$Seconds = 300, [string]$Shots = '60,120,180,240', [switch]$Keep,
      [string[]]$Env = @(), [switch]$KeepEnv, [switch]$AllowEnv, [int]$StallS = 120, [int]$StallEvery = 10, [int]$DarkKB = 0,
      [switch]$StallGoOn, [int]$Every = 2, [int]$Rec = 0, [int]$RecAt = 60, [int]$LostWaitS = 60)
. "$PSScriptRoot\sw5_env.ps1"
foreach ($l in $Env) { if ($l -notmatch '^[A-Za-z_][A-Za-z0-9_]*=') { throw "-Env: not KEY=VALUE: '$l'" } }
if ($Run -notmatch '^[A-Za-z0-9._-]+$') { throw "-Run: letters, digits, . _ - only: '$Run'" }
$out = Join-Path $runs $Run
if ((Test-Path -LiteralPath $out) -and @(Get-ChildItem -LiteralPath $out -Force).Count) { throw "$out holds an earlier run: give another -Run (or move that folder away)" }
if ((Sh "bm dump -n $bundle") -notmatch 'bundleName') { throw "$bundle is not installed on the phone" }
$before = @(Get-EnvDevFiles)
if ($before.Count) {
    "env-dev files on the phone, read by this start too:"
    foreach ($n in $before) { "  ${n}: $(@((Sh "cat $real/android/$n") -split "`r?`n" | Where-Object { $_.Trim() }) -join ' ')" }
    if (-not $AllowEnv) { throw "env-dev files on the phone would ride into this run ($($before -join ', ')): remove them (devenv.ps1 -Remove all) or give -AllowEnv" }
}
# the system's game mark (game service SA 66006's list, as NX2Harmony's device.mark_game sets it): without it the game
# service answers every scene report with "pid ... not in gaming" and keeps no game policy for this app. Idempotent.
$null = Sh 'cem publish -e game.assistant.custom.deviceTemplate'; Start-Sleep -Milliseconds 500
$mark = Sh "hidumper -s 66006 -a '-se $bundle'"
if ($mark -notmatch 'isGame=1 success') { Write-Warning "game mark not confirmed: $mark" }
New-Item -ItemType Directory -Force $out | Out-Null
$memTotal = [long](((Sh 'grep MemTotal /proc/meminfo') -split '\s+')[1])
$line = [long]($memTotal * 32 / 100)
$null = Sh "aa force-stop $bundle"; $null = Sh "rm -f $real/android/totk-native.log"; $null = Sh 'hilog -r'
if ($Rec -gt 0) { $Env = @($Env) + @("TOTK_OHOS_FRAME_REC=${Rec}:4"); $null = Sh "rm -f $real/android/frame-rec.raw $real/android/frame-rec-go" }
$shotsBefore = (Sh "[ -d $real/android/shots ] && echo present || echo absent") -match 'present'
$envName = ''; $lost = $false; $notes = @(); $blips = 0
try {
    if ($Env.Count) {
        $envName = "env-dev-zz-$Run-$(Get-Date -Format 'yyyyMMddHHmmssfff').txt"
        $tmp = Join-Path $env:TEMP $envName
        [IO.File]::WriteAllText($tmp, (($Env -join "`n") + "`n"))   # UTF-8 without BOM, LF
        $r = (Invoke-Hdc ($d + @('file', 'send', '-b', $bundle, $tmp, "$view/android/$envName")) -Merge) | Select-Object -Last 1
        Remove-Item -LiteralPath $tmp
        if ((Sh "stat -c %s $real/android/$envName 2>/dev/null") -notmatch '^\d+$') { throw "the run's env file did not reach the phone: $r" }
        "env: files/android/$envName ($($Env -join ' '))"
    }
    $t0 = Get-Date; $null = Sh "aa start -b $bundle -a EntryAbility --ps view game"
    $p = ''; for ($i = 0; $i -lt 20 -and -not $p; $i++) { Start-Sleep -Milliseconds 500; $p = Get-AppPid }
    $shotAt = @($Shots.Split(',') | Where-Object { $_ } | ForEach-Object { [int]$_ } | Sort-Object); $peak = 0; $csv = Join-Path $out 'mem.csv'
    $late = @($shotAt | Where-Object { $_ -ge $Seconds })
    if ($late -and $PSBoundParameters.ContainsKey('Shots')) { Write-Warning "no shot at $($late -join ', ') s: the watch ends at -Seconds $Seconds" }
    "t,gl_kb,graph_kb,rss_anon_kb,rss_file_kb,rss_shmem_kb,avail_kb,line_kb" | Set-Content -Encoding utf8 $csv
    $watch = New-StallWatch $StallS $DarkKB; $nextStall = 0; $end = 'time up'; $stallLog = @(); $recSent = $false
    while ($true) {
        $s = [int]((Get-Date) - $t0).TotalSeconds
        if ($s -ge $Seconds) { break }
        $all = @(Get-AppPids); $q = if ($all.Count) { $all[0] } else { '' }
        if ($p -and $all -notcontains $p) {   # asked again before the run ends on it (Resolve-AppGone)
            $g = Resolve-AppGone $p $all
            if ($g.State -eq 'lost') {
                "hdc: the phone stopped answering at $s s; waiting up to $LostWaitS s for it"
                if (Wait-Device $LostWaitS) {
                    $back = [int]((Get-Date) - $t0).TotalSeconds
                    $notes += "hdc lost at $s s, back at $back s"; "hdc: the phone answers again at $back s"
                    $g = Resolve-AppGone $p @(Get-AppPids)
                }
                if ($g.State -eq 'lost') { $lost = $true; $end = "hdc lost at $s s"; break }
            }
            if ($g.State -ne 'alive') {
                $end = if ($g.State -eq 'changed') { "pid changed to $($g.Pid) at $s s (the app started again)" } else { "gone at $s s" }
                Save-Hilog (Join-Path $out 'hilog-gone.txt')   # first: the kill or crash lines are the newest in the buffer
                $null = Receive-AppFile 'android/totk-native.log' (Join-Path $out 'totk-native-gone.log')
                break
            }
            $blips++; $q = $p   # a failed call: the app is there
        }
        if ($q -and -not $p) { $p = $q; "pid $p at $s s" }   # slower than the first 10 s to appear (a cold first start)
        if ($p) {   # (no pid yet: nothing to sample, keep waiting; the shots below still go, of whatever the screen shows)
            $m = Get-MemRow $p
            "$s,$($m.Gl),$($m.Graph),$($m.Anon),$($m.File),$($m.Shmem),$($m.Avail),$line" | Add-Content -Encoding utf8 $csv
            if ($m.Gl -gt $peak) { $peak = $m.Gl }
        }
        while ($shotAt.Count -and $s -ge $shotAt[0]) {
            $n = $shotAt[0]; $shotAt = @($shotAt | Select-Object -Skip 1)
            $null = Get-Shot $out "t$n"
        }
        if ($Rec -gt 0 -and $p -and -not $recSent -and $s -ge $RecAt) {
            $go = Join-Path $env:TEMP 'frame-rec-go'; [IO.File]::WriteAllText($go, "go`n")
            $null = Invoke-Hdc ($d + @('file', 'send', '-b', $bundle, $go, "$view/android/frame-rec-go")); Remove-Item -LiteralPath $go
            $recSent = $true; "frame recorder started at $s s ($Rec frames)"
        }
        if ($p -and $StallS -gt 0 -and $s -ge $nextStall) {
            $nextStall = $s + $StallEvery
            $shot = Get-Shot $out 'stall-watch'
            $why = Test-Stall $watch $shot $s
            if ($why -like 'noshot*') { $notes += "$why (at $s s)"; "screenshots: $why" }
            elseif ($why) {
                $stallLog += "stall at $s s ($why)"; "stall at $s s ($why)"
                Copy-Item -LiteralPath $shot.Path (Join-Path $out "stall-$s.jpeg") -Force
                Save-Hilog (Join-Path $out "hilog-stall-$s.txt")
                $null = Receive-AppFile 'android/totk-native.log' (Join-Path $out "stall-$s.log")
                if (-not $StallGoOn) { $end = "stall at $s s"; break }
                $watch = New-StallWatch $StallS $DarkKB   # going on: the next stall is counted from here
            }
        }
        Start-Sleep -Seconds $Every
    }
    Remove-Item -LiteralPath (Join-Path $out 'stall-watch.jpeg') -ErrorAction SilentlyContinue
    $recNote = ''; $shotNote = ''; $kill = $null
    if ($lost) {
        "hdc: the phone did not answer for $LostWaitS s: nothing pulled and the game not stopped; once it is back: pull_log.ps1 -Tag $Run -Requests -Hilog -Shots"
        $alive = 'unknown (hdc lost)'; $req = [pscustomobject]@{ Count = 'not pulled' }
    } else {
        $alive = [bool](Get-AppPid)
        Save-Hilog (Join-Path $out 'hilog.txt')
        $null = Receive-AppFile 'android/totk-native.log' (Join-Path $out 'totk-native.log')
        $req = Receive-Requests $out
        $sh = Receive-Shots $out
        $dumpAsked = @($Env | Where-Object { $_ -match '^TOTK_VK_PASS_DUMP=.' }).Count -gt 0
        if ($sh) { $shotNote = ", shots\ $($sh.Count) files" + $(if ($shotsBefore) { ' (android/shots was on the phone before this run: older files may be among them)' } else { '' }) }
        elseif ($dumpAsked) { $shotNote = ', no android/shots on the phone (TOTK_VK_PASS_DUMP wrote nothing)' }
        if ($Rec -gt 0) {
            if ((Sh "stat -c %s $real/android/frame-rec.raw 2>/dev/null") -match '^\d+$') {
                $null = Receive-AppFile 'android/frame-rec.raw' (Join-Path $out 'frame-rec.raw')
                $recNote = ", frame-rec.raw $([math]::Round((Get-Item -LiteralPath (Join-Path $out 'frame-rec.raw')).Length / 1MB)) MiB"
            } else { $recNote = ', no frame recording on the phone' + $(if (-not $recSent) { " (not started: the run ended before $RecAt s)" } else { '' }) }
        }
        if (-not $Keep) { $null = Sh "aa force-stop $bundle" }
        $kill = Get-KillReason (Join-Path $out $(if (Test-Path (Join-Path $out 'hilog-gone.txt')) { 'hilog-gone.txt' } else { 'hilog.txt' })) $p
    }
} finally {
    # the run's env file goes whatever ended the run (Ctrl+C and errors too): left on the phone, its switches would ride
    # into the next start
    if ($envName -and -not $KeepEnv) {
        if ($lost -and -not (Test-Device)) { "env: files/android/$envName is still on the phone (hdc lost): devenv.ps1 -Remove $envName once it is back" }
        else {
            $null = Sh "rm -f $real/android/$envName"
            $st = Sh "[ -e $real/android/$envName ] && echo present || echo absent"   # "deleted" only when the phone says so
            if ($st -match 'absent') { "env: files/android/$envName deleted" }
            elseif ($st -match 'present') { "env: files/android/$envName is still on the phone: devenv.ps1 -Remove $envName" }
            else { "env: files/android/$envName not confirmed deleted (the phone answered '$st'): devenv.ps1 -List, -Remove $envName" }
        }
    }
}
if ($blips) { $notes += "$blips pidof answers without the pid while the app was there" }
"run ${Run}: pid $(if ($p) { $p } else { 'none (never started)' }), $end, alive at end: $alive, GL peak $([math]::Round($peak / 1024)) MiB (line $([math]::Round($line / 1024)) MiB), shader requests $($req.Count)$recNote$shotNote$(if ($kill) { ', ' + $kill })$(if ($stallLog) { ', ' + ($stallLog -join '; ') })$(if ($notes) { '; ' + ($notes -join '; ') })"
