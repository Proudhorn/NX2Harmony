# P8 recording cost, first batch on the phone (docs/design/P8-recording-cost.md 4.1): zero-code switches on top of the
# defaults, mirrored order, cold start into the Mushroom Cup's first race, -Drives 12, perfdash /api saved per run.
#   native-harmonyos\mkw\p8_batch.ps1 -Group A|B|C|D|E|F [-Rest 60] [-Drives 12] [-Extra @('K=V')]
param([Parameter(Mandatory = $true)][ValidateSet('A', 'B', 'E', 'F')][string]$Group, [int]$Rest = 60, [int]$Drives = 12,
      [string[]]$Extra = @())
. "$PSScriptRoot\..\ohos_env.ps1"
$fe = @('TOTK_OHOS_MKW_FE=1') + $Extra
$l1 = @('TOTK_OHOS_MKW_ASYNC=1', 'TOTK_OHOS_MKW_ASYNC_LAG=1', 'TOTK_OHOS_MKW_ASYNC_GL_MB=5000', 'TOTK_OHOS_MKW_ASYNC_LAG_FROM=5400', 'TOTK_OHOS_MKW_ASYNC_INVAL=0')
$t3 = @('TOTK_VK_REC_THREADS=3', 'TOTK_OHOS_RECW_CPUS=8,6,4', 'TOTK_OHOS_WORKER_CPUS=4,5,6,7,9')
$groups = @{
    A = [ordered]@{ 'p8a-0a' = @(); 'p8a-d1' = @('TOTK_VK_DESC_STOCK_MAX_SETS=2048'); 'p8a-w1' = @('TOTK_VK_REC_WAKE_BATCH=1'); 'p8a-c64' = @('TOTK_VK_REC_CHUNK_DRAWS=64')
                    'p8a-c64b' = @('TOTK_VK_REC_CHUNK_DRAWS=64'); 'p8a-w1b' = @('TOTK_VK_REC_WAKE_BATCH=1'); 'p8a-d1b' = @('TOTK_VK_DESC_STOCK_MAX_SETS=2048'); 'p8a-0b' = @() }
    B = [ordered]@{ 'p8b-0a' = @(); 'p8b-w200' = @('TOTK_VK_REC_WAKE_BATCH=200'); 'p8b-t3v' = $t3 + @('TOTK_VK_REC_VERIFY=3', 'TOTK_OHOS_BLOB=1'); 'p8b-t3' = $t3
                    'p8b-t3s' = @('TOTK_VK_REC_THREADS=3'); 'p8b-w200b' = @('TOTK_VK_REC_WAKE_BATCH=200'); 'p8b-0b' = @() }
    E = [ordered]@{ 'p8e-l1a' = $l1; 'p8e-r12a' = $l1 + @('TOTK_VK_RING=12'); 'p8e-r12b' = $l1 + @('TOTK_VK_RING=12'); 'p8e-l1b' = $l1 }
    F = [ordered]@{ 'p8f-fifo' = @('TOTK_OHOS_FIFO=1'); 'p8f-spin0' = @('TOTK_OHOS_SPIN=0') }
}
foreach ($n in $groups[$Group].Keys) {
    "=== $n $(Get-Date -Format HH:mm:ss)"
    & "$PSScriptRoot\race.ps1" -Run "mkw-$n" -Env ($fe + $groups[$Group][$n]) -Drives $Drives
    try { (Invoke-WebRequest -UseBasicParsing -TimeoutSec 10 http://127.0.0.1:18765/api).Content | Out-File -Encoding utf8 (Join-Path $runs "mkw-$n\perfdash-api.json") } catch { "perfdash: $_" }
    $null = & $hdc @d shell "aa force-stop $bundle"
    Start-Sleep -Seconds $Rest
}
$null = & $hdc @d shell "rm -f /data/app/el2/100/base/$bundle/haps/entry/files/android/env-dev-zz-run.txt"
"=== P8 group $Group done $(Get-Date -Format HH:mm:ss)"
