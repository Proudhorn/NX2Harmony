# TOTK parity A/B on the phone (docs/design/P6-totk-parity.md): each group a cold start into the race with $base plus the
# group's switches, groups in the order given (A B ... B A), a rest between runs.
#   native-harmonyos\mkw\tp_batch.ps1 -Batch B1 [-Drives 10] [-Rest 90]
param([Parameter(Mandatory = $true)][ValidateSet('B1', 'B2')][string]$Batch, [int]$Drives = 10, [int]$Rest = 90,
      [string[]]$Extra = @())
. "$PSScriptRoot\..\ohos_env.ps1"
$base = @('TOTK_OHOS_MKW_FE=1', 'TOTK_VK_REC_THREADS=2', 'TOTK_VK_REC_PUSH_LOCK=1', 'TOTK_OHOS_RECW_CPUS=8',
          'TOTK_VK_TEX_MEMO=1', 'TOTK_OHOS_TEX_AUDIT=64') + $Extra
$g = @{
    '0'   = @()
    'i16' = @('TOTK_VK_REC_INLINE_DRAWS=16')
    'i0'  = @('TOTK_VK_REC_INLINE_DRAWS=0')
    'i0p' = @('TOTK_VK_REC_INLINE_DRAWS=0', 'TOTK_OHOS_PUSHDESC=0')
    'ng'  = @('TOTK_OHOS_SCHED=ng', 'TOTK_OHOS_SELF_MS=50', 'TOTK_OHOS_CRIT_PIN=1', 'TOTK_OHOS_RECW_CPUS=9,7')
    'ngw' = @('TOTK_OHOS_SCHED=ng', 'TOTK_OHOS_SELF_MS=50', 'TOTK_OHOS_CRIT_PIN=1', 'TOTK_OHOS_RECW_CPUS=9,7', 'TOTK_OHOS_WALK_CORE=13')
    'sm'  = @('TOTK_OHOS_TEX_VOL_DECAY=150', 'TOTK_VK_DESC_STOCK_MAX_SETS=2048')
}
$order = if ($Batch -eq 'B1') { @('0a', 'i16a', 'i0a', 'i0pa', 'i0pb', 'i0b', 'i16b', '0b') } else { @('0a', 'nga', 'ngwa', 'sma', 'smb', 'ngwb', 'ngb', '0b') }
foreach ($o in $order) {
    $key = $o.Substring(0, $o.Length - 1)
    "=== $Batch $o $(Get-Date -Format HH:mm:ss)"
    & "$PSScriptRoot\race.ps1" -Run "mkw-tp-$Batch-$o" -Env ($base + $g[$key]) -Drives $Drives
    $null = & $hdc @d shell "aa force-stop $bundle"
    Start-Sleep -Seconds $Rest
}
$null = & $hdc @d shell "rm -f /data/app/el2/100/base/$bundle/haps/entry/files/android/env-dev-zz-run.txt"
"=== $Batch done $(Get-Date -Format HH:mm:ss)"
