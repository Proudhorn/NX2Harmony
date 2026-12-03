# The lag-1 quit stall (HANDOFF section 8): race, then quit -> main menu -> next race, -Quits times. After each quit the
# main menu's screenshot is checked: the loading screen is a small JPEG (~130 KB) and the menu a large one (~380 KB). A
# quit still on the loading screen after -StallS seconds is a stall: the file a1-lag-off is sent (TOTK_OHOS_MKW_ASYNC_LAG_FILE=1
# must be in -Env; lag goes off for 1800 frames) and the screen is watched for -RecoverS seconds. One line per quit.
#   native-harmonyos\mkw\stall.ps1 -Run mkw-st1 -Env $la,'TOTK_OHOS_MKW_ASYNC_LAG_FILE=1' [-Quits 4] [-Drives 3]
param([Parameter(Mandatory = $true)][string]$Run, [string[]]$Env = @(), [int]$Quits = 4, [int]$Drives = 3,
      [int]$StallS = 75, [int]$RecoverS = 180, [int]$MenuKB = 250)
. "$PSScriptRoot\..\ohos_env.ps1"
Set-Location $port
function alive { "$(& $hdc @d shell "pidof $bundle")".Trim() }
function shotkb([string]$name) {
    $f = Join-Path (Join-Path $runs $Run) "$name.jpeg"
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'WAIT0' -Shot $name | Out-Null
    if (Test-Path $f) { [int]((Get-Item $f).Length / 1024) } else { -1 }
}
$t0 = Get-Date
& "$PSScriptRoot\race.ps1" -Run $Run -Env $Env -Drives $Drives | Select-Object -Last 2
$out = Join-Path $runs $Run
$res = @()
for ($q = 1; $q -le $Quits; $q++) {
    if (-not (alive)) { $res += "quit ${q}: the game is gone before the quit"; break }
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'PLUS,WAIT2,STICKD,WAIT1,A,WAIT3' -Shot "quit$q" | Out-Null
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT5' | Out-Null
    $qt = Get-Date; $kb = 0; $menuAt = -1
    while (((Get-Date) - $qt).TotalSeconds -lt $StallS) {
        Start-Sleep -Seconds 10
        $kb = shotkb "menu$q"
        if ($kb -ge $MenuKB) { $menuAt = [int]((Get-Date) - $qt).TotalSeconds; break }
    }
    $line = "quit ${q}: "
    if ($menuAt -ge 0) { $line += "menu after ~$menuAt s ($kb KB)" }
    else {
        $null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out "stall$q.log")
        $go = Join-Path $env:TEMP 'a1-lag-off'; [IO.File]::WriteAllText($go, "off`n")
        $null = & $hdc @d file send -b $bundle $go /data/storage/el2/base/haps/entry/files/android/a1-lag-off
        $st = Get-Date; $rec = -1
        while (((Get-Date) - $st).TotalSeconds -lt $RecoverS) {
            Start-Sleep -Seconds 10
            $kb = shotkb "rec$q"
            if ($kb -ge $MenuKB) { $rec = [int]((Get-Date) - $st).TotalSeconds; break }
        }
        $line += "STALL (still loading after $StallS s, $kb KB); a1-lag-off sent: " + $(if ($rec -ge 0) { "menu $rec s later" } else { "no menu within $RecoverS s" })
        if ($rec -lt 0) { $res += $line; break }
    }
    $res += $line; $line
    if ($q -eq $Quits) { break }
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT5,A,WAIT6,A,WAIT6,A,WAIT6,A,WAIT6,A,WAIT6' -Shot "ok$q" | Out-Null
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT30' -Shot "intro$q" | Out-Null
    & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'A,WAIT3,A,WAIT3,A,WAIT6' -Shot "start$q" | Out-Null
    for ($i = 1; $i -le $Drives; $i++) { if (alive) { & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'DRIVE8' -Shot "q${q}drive$i" | Out-Null } }
}
$null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out 'race-end.log')
"stall ${Run}: $($res.Count) quits, alive at end: $([bool](alive)), $([int]((Get-Date) - $t0).TotalSeconds) s"
$res
