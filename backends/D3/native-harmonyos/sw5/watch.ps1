# Watch a run the player drives by hand (Kirby's ksa\watch.ps1, MKW's mkw\watch.ps1): every few seconds the process's
# graphics memory (hidumper --mem GL, Graph), its resident memory (RssAnon, RssFile, RssShmem) and the phone's
# MemAvailable into artifacts\runs\<Run>\mem.csv, with the GPU_LEAK_KILL line (32% of MemTotal) as the last column. When
# the process goes away or its pid changes (the app was started again), hilog is saved at once (hilog-gone.txt), then,
# as after -Minutes, the runtime log, hilog and the shader requests (<run>\shader-requests) are pulled and the kill
# reason, if any, is printed.
# The stall watch (as boot.ps1; MKW's stall.ps1, PB 13.9): with -StallS a screenshot every -StallEvery seconds, and the
# same picture for StallS seconds (or, with -DarkKB, pictures under DarkKB KB) is reported with stall-<t>.jpeg,
# stall-<t>.log and hilog-stall-<t>.txt; the watch goes on (a player may be on a still menu on purpose) unless -StallEnds.
# Off by default here (-StallS 0): a hand-driven run has still screens of its own. A screenshot that did not come back is
# no picture and never makes a stall (sw5_env.ps1 Get-Shot, Test-Stall); screenshots failing for StallS seconds are noted.
# As boot.ps1: a pidof answer without the pid is asked again before the watch ends on "gone" (Resolve-AppGone); a phone
# that does not answer is waited for up to -LostWaitS seconds, then the watch ends as "hdc lost" without pulling;
# files/android/shots (a pass dump, vk_draw.c) is pulled into <run>\shots when the phone has it; a run folder that
# already holds files is refused.
#   native-harmonyos\sw5\watch.ps1 -Run sw5-play1 [-Minutes 20] [-Every 5] [-StallS 180 [-StallEvery 10] [-DarkKB 0] [-StallEnds]]
#                                  [-LostWaitS 60]
param([Parameter(Mandatory = $true)][string]$Run, [double]$Minutes = 20, [int]$Every = 5, [int]$StallS = 0,
      [int]$StallEvery = 10, [int]$DarkKB = 0, [switch]$StallEnds, [int]$LostWaitS = 60)
. "$PSScriptRoot\sw5_env.ps1"
if ($Run -notmatch '^[A-Za-z0-9._-]+$') { throw "-Run: letters, digits, . _ - only: '$Run'" }
$out = Join-Path $runs $Run
if ((Test-Path -LiteralPath $out) -and @(Get-ChildItem -LiteralPath $out -Force).Count) { throw "$out holds an earlier run: give another -Run (or move that folder away)" }
New-Item -ItemType Directory -Force $out | Out-Null
$memTotal = [long](((Sh 'grep MemTotal /proc/meminfo') -split '\s+')[1])
$line = [long]($memTotal * 32 / 100)
$csv = Join-Path $out 'mem.csv'; "time,pid,gl_kb,graph_kb,rss_anon_kb,rss_file_kb,rss_shmem_kb,avail_kb,line_kb" | Set-Content -Encoding utf8 $csv
$t0 = Get-Date; $p = ''; $seen = ''; $why = 'time up'; $watch = New-StallWatch $StallS $DarkKB; $nextStall = 0; $stallLog = @()
$lost = $false; $notes = @(); $blips = 0
while (((Get-Date) - $t0).TotalMinutes -lt $Minutes) {
    $s = [int]((Get-Date) - $t0).TotalSeconds
    $all = @(Get-AppPids); $p = if ($all.Count) { $all[0] } else { '' }
    if ($seen -and $all -notcontains $seen) {   # it ran and is gone, or another process: its own run (asked again first)
        $g = Resolve-AppGone $seen $all
        if ($g.State -eq 'lost') {
            "hdc: the phone stopped answering at $s s; waiting up to $LostWaitS s for it"
            if (Wait-Device $LostWaitS) {
                $back = [int]((Get-Date) - $t0).TotalSeconds
                $notes += "hdc lost at $s s, back at $back s"; "hdc: the phone answers again at $back s"
                $g = Resolve-AppGone $seen @(Get-AppPids)
            }
            if ($g.State -eq 'lost') { $lost = $true; $why = "hdc lost at $s s"; break }
        }
        if ($g.State -ne 'alive') {
            $why = if ($g.State -eq 'changed') { "pid changed to $($g.Pid) at $s s" } else { "gone at $s s" }
            Save-Hilog (Join-Path $out 'hilog-gone.txt')
            break
        }
        $blips++; $p = $seen   # a failed call: the app is there
    }
    if ($p) {
        $seen = $p
        $m = Get-MemRow $p
        "$((Get-Date).ToString('HH:mm:ss')),$p,$($m.Gl),$($m.Graph),$($m.Anon),$($m.File),$($m.Shmem),$($m.Avail),$line" | Add-Content -Encoding utf8 $csv
        if ($StallS -gt 0 -and $s -ge $nextStall) {
            $nextStall = $s + $StallEvery
            $shot = Get-Shot $out 'stall-watch'
            $st = Test-Stall $watch $shot $s
            if ($st -like 'noshot*') { $notes += "$st (at $s s)"; "screenshots: $st" }
            elseif ($st) {
                $stallLog += "stall at $s s ($st)"; "stall at $s s ($st)"
                Copy-Item -LiteralPath $shot.Path (Join-Path $out "stall-$s.jpeg") -Force
                Save-Hilog (Join-Path $out "hilog-stall-$s.txt")
                $null = Receive-AppFile 'android/totk-native.log' (Join-Path $out "stall-$s.log")
                if ($StallEnds) { $why = "stall at $s s"; break }
                $watch = New-StallWatch $StallS $DarkKB
            }
        }
    }
    Start-Sleep -Seconds $Every
}
Remove-Item -LiteralPath (Join-Path $out 'stall-watch.jpeg') -ErrorAction SilentlyContinue
$kill = $null; $shotNote = ''
if ($lost) {
    "hdc: the phone did not answer for $LostWaitS s: nothing pulled; once it is back: pull_log.ps1 -Tag $Run -Requests -Hilog -Shots"
    $req = [pscustomobject]@{ Count = 'not pulled' }
} else {
    Save-Hilog (Join-Path $out 'hilog.txt')
    $null = Receive-AppFile 'android/totk-native.log' (Join-Path $out 'totk-native.log')
    $req = Receive-Requests $out
    $sh = Receive-Shots $out
    if ($sh) { $shotNote = ", shots\ $($sh.Count) files" }
    $kill = Get-KillReason (Join-Path $out $(if (Test-Path (Join-Path $out 'hilog-gone.txt')) { 'hilog-gone.txt' } else { 'hilog.txt' })) $seen
}
if ($blips) { $notes += "$blips pidof answers without the pid while the app was there" }
"watch ${Run}: pid $(if ($seen) { $seen } else { 'none' }), $why, shader requests $($req.Count)$shotNote$(if ($kill) { ', ' + $kill })$(if ($stallLog) { ', ' + ($stallLog -join '; ') })$(if ($notes) { '; ' + ($notes -join '; ') })"
