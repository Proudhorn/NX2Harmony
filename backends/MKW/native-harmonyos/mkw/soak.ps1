# Several races in one session on the phone: race.ps1 for the first (cold start, Grand Prix, -Drives drives), then for each
# further race the pause menu's quit (退出游戏, 是), the main menu, the same Grand Prix path and its drives. A screenshot
# after every step, the runtime log at the end (race-end.log beside race.log). For lag 1 and other modes that must hold
# through menus and loading (docs/design/P9-lag1-readback.md: the boot's world-map gate).
#   native-harmonyos\mkw\soak.ps1 -Run mkw-soak1 [-Env 'TOTK_...=1', ...] [-Races 3] [-Drives 10]
param([Parameter(Mandatory = $true)][string]$Run, [string[]]$Env = @(), [int]$Races = 3, [int]$Drives = 10)
. "$PSScriptRoot\..\ohos_env.ps1"
Set-Location $port
function alive { "$(& $hdc @d shell "pidof $bundle")".Trim() }
$t0 = Get-Date
& "$PSScriptRoot\race.ps1" -Run $Run -Env $Env -Drives $Drives | Select-Object -Last 2
$out = Join-Path $runs $Run
$steps = @()
for ($r = 2; $r -le $Races; $r++) {
    if (-not (alive)) { "race ${r}: the game is gone before the quit"; break }
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'PLUS,WAIT2,STICKD,WAIT1,A,WAIT3' -Shot "quit$r" | Out-Null
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT30' -Shot "menu$r" | Out-Null
    if (-not (alive)) { "race ${r}: the game is gone after the quit"; break }
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT5,A,WAIT6,A,WAIT6,A,WAIT6,A,WAIT6,A,WAIT6' -Shot "ok$r" | Out-Null
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT30' -Shot "intro$r" | Out-Null
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT3,A,WAIT3,A,WAIT6' -Shot "start$r" | Out-Null
    for ($i = 1; $i -le $Drives; $i++) {
        if (-not (alive)) { break }
        & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'DRIVE8' -Shot "r${r}drive$i" | Out-Null
    }
    $steps += "race ${r}: alive $([bool](alive)) at $([int]((Get-Date) - $t0).TotalSeconds) s"
}
$steps
$null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out 'race-end.log')
$p = alive
"soak ${Run}: $Races races, alive at end: $([bool]$p), $([int]((Get-Date) - $t0).TotalSeconds) s"
if (-not $p) { & $hdc @d shell "hilog -x" | Out-File -Encoding utf8 (Join-Path $out 'hilog-end.txt') }
