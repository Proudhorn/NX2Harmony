# Watch a run the player drives by hand: every few seconds the process's graphics memory (hidumper --mem GL, Graph)
# and the phone's MemAvailable into artifacts\runs\<Run>\mem.csv; when the process goes away (or after -Minutes) the
# runtime log and hilog are pulled and the kill reason, if any, is printed.
#   native-harmonyos\mkw\watch.ps1 -Run mkw-play-lag [-Minutes 20] [-Every 5]
param([Parameter(Mandatory = $true)][string]$Run, [int]$Minutes = 20, [int]$Every = 5)
. "$PSScriptRoot\..\ohos_env.ps1"
$out = Join-Path $runs $Run; New-Item -ItemType Directory -Force $out | Out-Null
$csv = Join-Path $out 'mem.csv'; "time,pid,gl_kb,graph_kb,avail_kb" | Set-Content -Encoding utf8 $csv
$t0 = Get-Date; $p = ''; $seen = ''
while (((Get-Date) - $t0).TotalMinutes -lt $Minutes) {
    $p = "$(& $hdc @d shell "pidof $bundle")".Trim()
    if ($p) { $seen = $p }
    elseif ($seen) { break }   # it ran and is gone
    if ($p) {
        $m = & $hdc @d shell "hidumper --mem $p"
        $gl = ($m | Select-String '^\s*GL\s+(\d+)' | Select-Object -First 1); $gr = ($m | Select-String '^\s*Graph\s+(\d+)' | Select-Object -First 1)
        $av = (((& $hdc @d shell "grep MemAvailable /proc/meminfo") -split '\s+')[1])
        "$((Get-Date).ToString('HH:mm:ss')),$p,$(if ($gl) { $gl.Matches[0].Groups[1].Value }),$(if ($gr) { $gr.Matches[0].Groups[1].Value }),$av" | Add-Content -Encoding utf8 $csv
    }
    Start-Sleep -Seconds $Every
}
& $hdc @d shell "hilog -x" | Out-File -Encoding utf8 (Join-Path $out 'hilog.txt')
$null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out 'race.log')
$kill = if ($seen) { Select-String -Path (Join-Path $out 'hilog.txt') -Pattern "Kill Reason:[A-Za-z_]+" | Where-Object { $_.Line -match "pid $seen\b" } | Select-Object -First 1 } else { $null }
"watch ${Run}: pid $seen, $(if ($p) { 'still running' } else { 'gone' })$(if ($kill) { ', ' + $kill.Matches[0].Value })"
