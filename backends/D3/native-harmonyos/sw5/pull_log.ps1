# Pull the running game's log (no restart) to artifacts\runs\<Tag>.log and print its tail without the periodic lines
# (Kirby's ksa\pull_log.ps1). -Requests also pulls files/android/shader-requests into artifacts\runs\<Tag>\shader-requests;
# -Hilog saves hilog into artifacts\runs\<Tag>-hilog.txt; -Shots pulls files/android/shots (a pass dump's passdump/,
# vk_draw.c TOTK_VK_PASS_DUMP) into artifacts\runs\<Tag>\shots.
#   native-harmonyos\sw5\pull_log.ps1 -Tag sw5-a2b [-Wait 50] [-Lines 40] [-Grep <regex>] [-Requests] [-Hilog] [-Shots]
param([Parameter(Mandatory = $true)][string]$Tag, [int]$Wait = 0, [int]$Lines = 40, [string]$Grep = '', [switch]$Requests,
      [switch]$Hilog, [switch]$Shots)
. "$PSScriptRoot\sw5_env.ps1"
if ($Tag -notmatch '^[A-Za-z0-9._-]+$') { throw "-Tag: letters, digits, . _ - only: '$Tag'" }
New-Item -ItemType Directory -Force $runs | Out-Null
if ($Wait) { Start-Sleep -Seconds $Wait }
$log = Join-Path $runs "$Tag.log"
Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue   # a failed pull must not show an older log of that tag
$null = Receive-AppFile 'android/totk-native.log' $log
"pid: '$(Get-AppPid)'"
if ($Hilog) { Save-Hilog (Join-Path $runs "$Tag-hilog.txt"); "hilog: $(Join-Path $runs "$Tag-hilog.txt")" }
if ($Requests) {
    $dir = Join-Path $runs $Tag; New-Item -ItemType Directory -Force $dir | Out-Null
    $req = Receive-Requests $dir
    "shader requests: $($req.Count) in $(Join-Path $dir 'shader-requests')"
}
if ($Shots) {
    $dir = Join-Path $runs $Tag; New-Item -ItemType Directory -Force $dir | Out-Null
    $sh = Receive-Shots $dir
    if ($sh) { "shots: $($sh.Count) files in $(Join-Path $dir 'shots')" } else { 'shots: no files/android/shots on the phone' }
}
if (-not (Test-Path -LiteralPath $log)) { "no totk-native.log on the phone for $bundle"; return }
# the periodic lines left out of the tail (Kirby's set): pinning, RomFS verification progress, gyro
$text = Get-Content -LiteralPath $log | Where-Object { $_ -notmatch '^\[ohos-pin\]|Verifying game data|^\[gyro\]' }
if ($Grep) { $text = $text | Where-Object { $_ -match $Grep } }
$text | Select-Object -Last $Lines | ForEach-Object { $_.Substring(0, [Math]::Min(240, $_.Length)) }
