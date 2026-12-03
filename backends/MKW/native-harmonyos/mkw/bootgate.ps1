# The boot world-map gate under lag 1 from the start (P9 1.8; no TOTK_OHOS_MKW_ASYNC_LAG_FROM): does turning lag off
# (TOTK_OHOS_MKW_ASYNC_LAG_FILE=1 in -Env, the file a1-lag-off) let a stuck gate open? Boots with -Env, screenshots at
# -At seconds; if the screen at the last one still is not the title (the title is a large JPEG, the world map smaller:
# compare by eye in the run folder), sends a1-lag-off and takes screenshots for -RecoverS seconds. The log at the end.
#   native-harmonyos\mkw\bootgate.ps1 -Run mkw-bg1 -Env $la_without_lag_from,'TOTK_OHOS_MKW_ASYNC_LAG_FILE=1' [-Send]
param([Parameter(Mandatory = $true)][string]$Run, [string[]]$Env = @(), [int]$Seconds = 150, [string]$At = '90,120,145',
      [switch]$Send, [int]$RecoverS = 90)
. "$PSScriptRoot\..\ohos_env.ps1"
Set-Location $port
$files = "/data/app/el2/100/base/$bundle/haps/entry/files/android"
$null = & $hdc @d shell "aa start -b $bundle -a EntryAbility"; Start-Sleep 3
$null = & $hdc @d shell "rm -f $files/env-dev-zz-run.txt"
if ($Env.Count) {
    $tmp = Join-Path $env:TEMP 'env-dev-zz-run.txt'; Set-Content -Encoding ascii -Path $tmp -Value $Env
    $null = & $hdc @d file send -b $bundle $tmp /data/storage/el2/base/haps/entry/files/android/env-dev-zz-run.txt
}
& "$PSScriptRoot\boot.ps1" -Run $Run -Seconds $Seconds -Shots $At -Keep
$out = Join-Path $runs $Run
if ($Send) {
    $go = Join-Path $env:TEMP 'a1-lag-off'; [IO.File]::WriteAllText($go, "off`n")
    $null = & $hdc @d file send -b $bundle $go /data/storage/el2/base/haps/entry/files/android/a1-lag-off
    "a1-lag-off sent at $(Get-Date -Format HH:mm:ss)"
    for ($s = 30; $s -le $RecoverS; $s += 30) {
        Start-Sleep -Seconds 30
        & "$PSScriptRoot\play.ps1" -Run $Run -Seq 'WAIT0' -Shot "rec$s" | Out-Null
    }
}
$null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/totk-native.log (Join-Path $out 'race.log')
Get-ChildItem "$out\*.jpeg" | ForEach-Object { "$($_.Name) $([int]($_.Length / 1024)) KB" }
Select-String -Path (Join-Path $out 'race.log') -Pattern 'a1-lag-off|lag 1 live' | Select-Object -Last 3 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(200, $_.Line.Length)) }
