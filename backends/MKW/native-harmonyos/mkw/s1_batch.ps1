# P6 S1 batch on the phone (docs/design/P6-perf-plan.md 10.5): the flash dump run, the push-lock run, then the stage 1
# A/B in the order 0-1-2-3-3-2-1-0, each a cold start into the Mushroom Cup's first race and 10 drives of 8 s.
#   native-harmonyos\mkw\s1_batch.ps1 [-Prefix mkw-s1] [-Drives 10]
param([string]$Prefix = 'mkw-s1', [int]$Drives = 10)
. "$PSScriptRoot\..\ohos_env.ps1"
$fe = 'TOTK_OHOS_MKW_FE=1'
$batch = @(
    @{ n = 'flash';  e = @('TOTK_VK_REC_THREADS=3', 'TOTK_OHOS_FLASH_DUMP=4600-6400') },
    @{ n = 'g4lock'; e = @('TOTK_VK_REC_THREADS=3', 'TOTK_OHOS_BLOB=1', 'TOTK_VK_REC_PUSH_LOCK=1') },
    @{ n = 'g0a';    e = @($fe) },
    @{ n = 'g1a';    e = @($fe, 'TOTK_VK_TEX_MEMO=1', 'TOTK_OHOS_TEX_AUDIT=64') },
    @{ n = 'g2a';    e = @($fe, 'TOTK_OHOS_RECW_CPUS=8') },
    @{ n = 'g3a';    e = @($fe, 'TOTK_OHOS_MESH_BARRIER=narrow') },
    @{ n = 'g3b';    e = @($fe, 'TOTK_OHOS_MESH_BARRIER=narrow') },
    @{ n = 'g2b';    e = @($fe, 'TOTK_OHOS_RECW_CPUS=8') },
    @{ n = 'g1b';    e = @($fe, 'TOTK_VK_TEX_MEMO=1', 'TOTK_OHOS_TEX_AUDIT=64') },
    @{ n = 'g0b';    e = @($fe) }
)
foreach ($r in $batch) {
    $name = "$Prefix-$($r.n)"
    & "$PSScriptRoot\race.ps1" -Run $name -Env $r.e -Drives $Drives
    if ($r.n -eq 'flash') {
        $null = & $hdc @d file recv -b $bundle /data/storage/el2/base/haps/entry/files/android/shots/flashdump (Join-Path $runs $name)
    }
    $null = & $hdc @d shell "aa force-stop $bundle"
    Start-Sleep -Seconds 60   # a minute of rest between runs
}
$null = & $hdc @d shell "rm -f /data/app/el2/100/base/$bundle/haps/entry/files/android/env-dev-zz-run.txt"
"S1 batch done"
