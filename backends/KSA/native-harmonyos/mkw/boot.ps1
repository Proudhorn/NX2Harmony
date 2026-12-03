# Boot the installed Mario Kart World build on the phone and watch it: graphics memory (hidumper --mem: GL, Graph)
# every few seconds against the GPU_LEAK_KILL line (32% of MemTotal, docs/review/gpu-leak-kill-2026-11-20.md),
# screenshots at the given seconds, then the runtime log and hilog. The game keeps running when -Keep is given (to
# play on with play.ps1); otherwise it is stopped at the end.
#   native-harmonyos\mkw\boot.ps1 -Run mkw-boot6 [-Seconds 120] [-Shots 30,60,90] [-Keep]
param([Parameter(Mandatory = $true)][string]$Run, [int]$Seconds = 120, [string]$Shots = '30,60,90,120', [switch]$Keep)
. "$PSScriptRoot\..\ohos_env.ps1"
$files = '/data/storage/el2/base/haps/entry/files'; $real = "/data/app/el2/100/base/$bundle/haps/entry/files/android"
# the system's game mark (game service SA 66006's list, as NX2Harmony's device.mark_game sets it): without it the game
# service answers every scene report with "pid ... not in gaming" and keeps no game policy for this app. Idempotent.
$null = & $hdc @d shell "cem publish -e game.assistant.custom.deviceTemplate"; Start-Sleep -Milliseconds 500
$mark = "$(& $hdc @d shell "hidumper -s 66006 -a '-se $bundle'")"
if ($mark -notmatch 'isGame=1 success') { Write-Warning "game mark not confirmed: $($mark.Trim())" }
$out = Join-Path $runs $Run; New-Item -ItemType Directory -Force $out | Out-Null
$memTotal = [long](((& $hdc @d shell "grep MemTotal /proc/meminfo") -split '\s+')[1])
$line = [long]($memTotal * 32 / 100)
& $hdc @d shell "aa force-stop $bundle" | Out-Null; & $hdc @d shell "rm -f $real/totk-native.log" | Out-Null; & $hdc @d shell "hilog -r" | Out-Null
$t0 = Get-Date; & $hdc @d shell "aa start -b $bundle -a EntryAbility --ps view game" | Out-Null
$p = ''; for ($i = 0; $i -lt 20 -and -not $p; $i++) { Start-Sleep -Milliseconds 500; $p = "$(& $hdc @d shell "pidof $bundle")".Trim() }
$shotAt = @($Shots.Split(',') | Where-Object { $_ } | ForEach-Object { [int]$_ }); $peak = 0; $csv = Join-Path $out 'mem.csv'
"t,gl_kb,graph_kb,avail_kb" | Set-Content -Encoding utf8 $csv
while ($true) {
    $s = [int]((Get-Date) - $t0).TotalSeconds
    if ($s -ge $Seconds) { break }
    if (-not "$(& $hdc @d shell "pidof $bundle")".Trim()) { "gone at $s s"; break }
    $m = & $hdc @d shell "hidumper --mem $p"
    $gl = ($m | Select-String '^\s*GL\s+(\d+)' | Select-Object -First 1); $gr = ($m | Select-String '^\s*Graph\s+(\d+)' | Select-Object -First 1)
    $glk = if ($gl) { [long]$gl.Matches[0].Groups[1].Value } else { -1 }; $grk = if ($gr) { [long]$gr.Matches[0].Groups[1].Value } else { -1 }
    $av = [long](((& $hdc @d shell "grep MemAvailable /proc/meminfo") -split '\s+')[1])
    "$s,$glk,$grk,$av" | Add-Content -Encoding utf8 $csv
    if ($glk -gt $peak) { $peak = $glk }
    while ($shotAt.Count -and $s -ge $shotAt[0]) {
        $n = $shotAt[0]; $shotAt = @($shotAt | Select-Object -Skip 1)
        $null = & $hdc @d shell "snapshot_display -f /data/local/tmp/mkw-s$n.jpeg"; $null = & $hdc @d file recv "/data/local/tmp/mkw-s$n.jpeg" (Join-Path $out "t$n.jpeg")
    }
    Start-Sleep -Seconds 2
}
$alive = "$(& $hdc @d shell "pidof $bundle")".Trim()
& $hdc @d shell "hilog -x" | Out-File -Encoding utf8 (Join-Path $out 'hilog.txt')
$null = & $hdc @d file recv -b $bundle "$files/android/totk-native.log" (Join-Path $out 'totk-native.log')
if (-not $Keep) { & $hdc @d shell "aa force-stop $bundle" | Out-Null }
$kill = Select-String -Path (Join-Path $out 'hilog.txt') -Pattern "Kill Reason:[A-Za-z_]+.*" | Where-Object { $_.Line -match "pid $p\b" } | Select-Object -First 1
"run ${Run}: pid $p, alive at end: $([bool]$alive), GL peak $([math]::Round($peak / 1024)) MiB (line $([math]::Round($line / 1024)) MiB)$(if ($kill) { ', ' + $kill.Matches[0].Value })"
