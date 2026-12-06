# Boot the installed Kirby Star Allies build on the phone and watch it (MKW's mkw/boot.ps1 with this game's names):
# graphics memory (hidumper --mem: GL, Graph) every few seconds against the GPU_LEAK_KILL line (32% of MemTotal, MKW
# docs/review/gpu-leak-kill-2026-11-20.md), screenshots at the given seconds, then the runtime log and hilog into
# artifacts\runs\<Run>. The first start after a RomFS push verifies the image's SHA-256 (4.0 GB, about 45 s) before the
# game runs. The game keeps running when -Keep is given (to play on with play.ps1); otherwise it is stopped at the end.
# A start slower than the first 10 s is waited for (the pid is taken when it appears); the watch ends early only when
# the process it saw is gone or replaced by another pid (the app started again). A shot is taken only inside -Seconds.
#   native-harmonyos\ksa\boot.ps1 -Run ksa-boot1 [-Seconds 120] [-Shots 30,60,90,110] [-Keep]
param([Parameter(Mandatory = $true)][string]$Run, [int]$Seconds = 120, [string]$Shots = '30,60,90,110', [switch]$Keep)
. "$PSScriptRoot\..\ohos_env.ps1"
$files = '/data/storage/el2/base/haps/entry/files'; $real = "/data/app/el2/100/base/$bundle/haps/entry/files/android"
if ("$(& $hdc @d shell "bm dump -n $bundle")" -notmatch 'bundleName') { throw "$bundle is not installed on the phone" }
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
# pidof can list a second process of the same name (the crash dumper while the app dies): the app is the first.
function AppPid { (("$(& $hdc @d shell "pidof $bundle")".Trim()) -split '\s+')[0] }
$p = ''; for ($i = 0; $i -lt 20 -and -not $p; $i++) { Start-Sleep -Milliseconds 500; $p = AppPid }
$shotAt = @($Shots.Split(',') | Where-Object { $_ } | ForEach-Object { [int]$_ } | Sort-Object); $peak = 0; $csv = Join-Path $out 'mem.csv'
$late = @($shotAt | Where-Object { $_ -ge $Seconds })
if ($late -and $PSBoundParameters.ContainsKey('Shots')) { Write-Warning "no shot at $($late -join ', ') s: the watch ends at -Seconds $Seconds" }
"t,gl_kb,graph_kb,avail_kb" | Set-Content -Encoding utf8 $csv
while ($true) {
    $s = [int]((Get-Date) - $t0).TotalSeconds
    if ($s -ge $Seconds) { break }
    $q = AppPid
    if ($p -and $q -ne $p) { if ($q) { "pid changed to $q at $s s (the app started again)" } else { "gone at $s s" }; break }
    if ($q -and -not $p) { $p = $q; "pid $p at $s s" }   # slower than the first 10 s to appear (a cold first start)
    if ($p) {   # (no pid yet: nothing to sample, keep waiting; the shots below still go, of whatever the screen shows)
        $m = & $hdc @d shell "hidumper --mem $p"
        $gl = ($m | Select-String '^\s*GL\s+(\d+)' | Select-Object -First 1); $gr = ($m | Select-String '^\s*Graph\s+(\d+)' | Select-Object -First 1)
        $glk = if ($gl) { [long]$gl.Matches[0].Groups[1].Value } else { -1 }; $grk = if ($gr) { [long]$gr.Matches[0].Groups[1].Value } else { -1 }
        $av = [long](((& $hdc @d shell "grep MemAvailable /proc/meminfo") -split '\s+')[1])
        "$s,$glk,$grk,$av" | Add-Content -Encoding utf8 $csv
        if ($glk -gt $peak) { $peak = $glk }
    }
    while ($shotAt.Count -and $s -ge $shotAt[0]) {
        $n = $shotAt[0]; $shotAt = @($shotAt | Select-Object -Skip 1)
        $null = & $hdc @d shell "snapshot_display -f /data/local/tmp/ksa-s$n.jpeg"; $null = & $hdc @d file recv "/data/local/tmp/ksa-s$n.jpeg" (Join-Path $out "t$n.jpeg")
    }
    Start-Sleep -Seconds 2
}
$alive = "$(& $hdc @d shell "pidof $bundle")".Trim()
& $hdc @d shell "hilog -x" | Out-File -Encoding utf8 (Join-Path $out 'hilog.txt')
$null = & $hdc @d file recv -b $bundle "$files/android/totk-native.log" (Join-Path $out 'totk-native.log')
if (-not $Keep) { & $hdc @d shell "aa force-stop $bundle" | Out-Null }
$kill = if ($p) { Select-String -Path (Join-Path $out 'hilog.txt') -Pattern "Kill Reason:[A-Za-z_]+.*" | Where-Object { $_.Line -match "pid $p\b" } | Select-Object -First 1 } else { $null }
"run ${Run}: pid $(if ($p) { $p } else { 'none (never started)' }), alive at end: $([bool]$alive), GL peak $([math]::Round($peak / 1024)) MiB (line $([math]::Round($line / 1024)) MiB)$(if ($kill) { ', ' + $kill.Matches[0].Value })"
