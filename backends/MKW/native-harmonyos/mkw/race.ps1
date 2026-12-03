# From a cold start into a Grand Prix race on the phone, through the on-screen racing layout (play.ps1), then drive.
#   native-harmonyos\mkw\race.ps1 -Run mkw-race5 [-Env 'TOTK_OHOS_MDI=0','...'] [-Drives 3]
# -Env writes env-dev-zz-run.txt on the phone for this run (read after env-dev-mkw.txt; removed by the next run that
# gives none). The menu path from the title: L+R, Single Player, Grand Prix, the default driver, kart, cup and class,
# OK; then the intro, then -Drives runs of 8 s holding accelerate, a screenshot after each, and the runtime log.
# -Rec <frames>: from the race start, record that many presented frames (TOTK_OHOS_FRAME_REC, every 4th pixel, after the
# white-frame filter: what the screen showed) into <run>\frame-rec.raw (oot/frame_rec.py reads it); -RecAt <n> starts it
# before the n-th drive instead of the first (the countdown and the start straight take about the first three).
param([Parameter(Mandatory = $true)][string]$Run, [string[]]$Env = @(), [int]$Drives = 3, [int]$Title = 110, [int]$Rec = 0, [int]$RecAt = 1)
. "$PSScriptRoot\..\ohos_env.ps1"
Set-Location $port
$files = "/data/app/el2/100/base/$bundle/haps/entry/files/android"
function alive { "$(& $hdc @d shell "pidof $bundle")".Trim() }
$null = & $hdc @d shell "aa start -b $bundle -a EntryAbility"; Start-Sleep 3
$null = & $hdc @d shell "rm -f $files/env-dev-zz-run.txt"
if ($Rec -gt 0) { $Env = @($Env) + @("TOTK_OHOS_FRAME_REC=${Rec}:4"); $null = & $hdc @d shell "rm -f $files/frame-rec.raw $files/frame-rec-go" }
if ($Env.Count) {
    $tmp = Join-Path $env:TEMP 'env-dev-zz-run.txt'; Set-Content -Encoding ascii -Path $tmp -Value $Env
    $null = & $hdc @d file send -b $bundle $tmp /data/storage/el2/base/haps/entry/files/android/env-dev-zz-run.txt
}
& "$PSScriptRoot\boot.ps1" -Run $Run -Seconds $Title -Shots "$($Title - 5)" -Keep
if (alive) { & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'L+R,WAIT5,A,WAIT5,A,WAIT6,A,WAIT6,A,WAIT6,A,WAIT6,A,WAIT6' -Shot 'ok' | Out-Null }
if (alive) { & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT30' -Shot 'intro' | Out-Null }
# the course intro shows "A Skip": taps (not a hold) skip it; then the countdown
if (alive) { & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT3,A,WAIT3,A,WAIT6' -Shot 'start' | Out-Null }
$out = Join-Path $runs $Run
$memRace = Join-Path $out 'mem-race.csv'; "drive,gl_kb,graph_kb,avail_kb" | Set-Content -Encoding utf8 $memRace
$null = & $hdc @d file send "$PSScriptRoot\threads.sh" /data/local/tmp/mkw_threads.sh
for ($i = 1; $i -le $Drives; $i++) {
    if ($Rec -gt 0 -and $i -eq $RecAt -and (alive)) {   # the go file starts the recorder within 15 presents
        $go = Join-Path $env:TEMP 'frame-rec-go'; [IO.File]::WriteAllText($go, "go`n")
        $null = & $hdc @d file send -b $bundle $go /data/storage/el2/base/haps/entry/files/android/frame-rec-go
    }
    if (alive) {
        $t0 = if ($i -eq 5) { & $hdc @d shell "sh /data/local/tmp/mkw_threads.sh $bundle"; $s0 = Get-Date } else { $null }
        & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'DRIVE8' -Shot "drive$i" | Out-Null
        if ($t0) {   # per-thread CPU over the fifth drive (% of one CPU; ticks are 10 ms)
            $t1 = & $hdc @d shell "sh /data/local/tmp/mkw_threads.sh $bundle"; $dt = ((Get-Date) - $s0).TotalSeconds
            $a = @{}; foreach ($l in $t0) { $f = "$l".Trim() -split '\s+'; if ($f.Count -eq 4 -and $f[0] -match '^\d+$') { $a[$f[0]] = [long]$f[2] } }
            $rows = foreach ($l in $t1) { $f = "$l".Trim() -split '\s+'; if ($f.Count -eq 4 -and $a.ContainsKey($f[0])) { [pscustomobject]@{ tid = $f[0]; name = $f[1]; pct = [math]::Round(([long]$f[2] - $a[$f[0]]) / $dt, 1); cpu = $f[3] } } }
            $rows | Sort-Object pct -Descending | Select-Object -First 20 | Format-Table -AutoSize | Out-String | Set-Content -Encoding utf8 (Join-Path $out 'threads-race.txt')
        }
        $q = alive   # graphics memory and the phone's MemAvailable after each drive (a run that dies in the race shows the trend)
        if ($q) {
            $m = & $hdc @d shell "hidumper --mem $q"
            $gl = ($m | Select-String '^\s*GL\s+(\d+)' | Select-Object -First 1); $gr = ($m | Select-String '^\s*Graph\s+(\d+)' | Select-Object -First 1)
            $av = (((& $hdc @d shell "grep MemAvailable /proc/meminfo") -split '\s+')[1])
            "$i,$(if ($gl) { $gl.Matches[0].Groups[1].Value }),$(if ($gr) { $gr.Matches[0].Groups[1].Value }),$av" | Add-Content -Encoding utf8 $memRace
        }
    }
}
$null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out 'race.log')
if ($Rec -gt 0) { $null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/frame-rec.raw (Join-Path $out 'frame-rec.raw') }
$p = alive
if (-not $p) {   # gone during the drives: keep the system log of the end (boot.ps1's hilog.txt stops at the title)
    $h = Join-Path $out 'hilog-end.txt'; & $hdc @d shell "hilog -x" | Out-File -Encoding utf8 $h
    $k = Select-String -Path $h -Pattern 'Kill Reason:[A-Za-z_]+' | Select-Object -Last 1
    if ($k) { "kill: $($k.Line.Trim())" }
}
"run ${Run}: alive $([bool]$p)$(if ($p) { '; ' + (((& $hdc @d shell "hidumper --mem $p") | Select-String '^\s*(GL|Graph)\s' | ForEach-Object { ($_.Line -split '\s+')[1..2] -join ' ' }) -join ', ') })"
