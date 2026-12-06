# Watch a run the player drives by hand (MKW's mkw/watch.ps1): every few seconds the process's graphics memory
# (hidumper --mem GL, Graph) and the phone's MemAvailable into artifacts\runs\<Run>\mem.csv; when the process goes away or
# its pid changes (the app was started again), or after -Minutes, the runtime log and hilog are pulled and the kill
# reason, if any, is printed. The GPU_LEAK_KILL line (32% of MemTotal) is the last column of every row, for comparison.
#   native-harmonyos\ksa\watch.ps1 -Run ksa-play1 [-Minutes 20] [-Every 5]
param([Parameter(Mandatory = $true)][string]$Run, [int]$Minutes = 20, [int]$Every = 5)
. "$PSScriptRoot\..\ohos_env.ps1"
$out = Join-Path $runs $Run; New-Item -ItemType Directory -Force $out | Out-Null
$memTotal = [long](((& $hdc @d shell "grep MemTotal /proc/meminfo") -split '\s+')[1])
$line = [long]($memTotal * 32 / 100)
$csv = Join-Path $out 'mem.csv'; "time,pid,gl_kb,graph_kb,avail_kb,line_kb" | Set-Content -Encoding utf8 $csv
$t0 = Get-Date; $p = ''; $seen = ''; $why = 'time up'
while (((Get-Date) - $t0).TotalMinutes -lt $Minutes) {
    $p = "$(& $hdc @d shell "pidof $bundle")".Trim()
    if ($p -and $seen -and $p -ne $seen) { $why = "pid changed to $p"; break }   # another process: its own run
    if ($p) { $seen = $p }
    elseif ($seen) { $why = 'gone'; break }   # it ran and is gone
    if ($p) {
        $m = & $hdc @d shell "hidumper --mem $p"
        $gl = ($m | Select-String '^\s*GL\s+(\d+)' | Select-Object -First 1); $gr = ($m | Select-String '^\s*Graph\s+(\d+)' | Select-Object -First 1)
        $av = (((& $hdc @d shell "grep MemAvailable /proc/meminfo") -split '\s+')[1])
        "$((Get-Date).ToString('HH:mm:ss')),$p,$(if ($gl) { $gl.Matches[0].Groups[1].Value }),$(if ($gr) { $gr.Matches[0].Groups[1].Value }),$av,$line" | Add-Content -Encoding utf8 $csv
    }
    Start-Sleep -Seconds $Every
}
& $hdc @d shell "hilog -x" | Out-File -Encoding utf8 (Join-Path $out 'hilog.txt')
$null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out 'totk-native.log')
$kill = if ($seen) { Select-String -Path (Join-Path $out 'hilog.txt') -Pattern "Kill Reason:[A-Za-z_]+" | Where-Object { $_.Line -match "pid $seen\b" } | Select-Object -First 1 } else { $null }
"watch ${Run}: pid $seen, $why$(if ($kill) { ', ' + $kill.Matches[0].Value })"
