# P6 stage 3 on the phone: A1 (docs/design/P6-A1-async-lq.md 14.3, 19.5) and C9 (docs/design/P6-C9-bind-worker.md 6.2,
# appendix C), from the unified build of both (artifacts\harmonyos-native\lib-vk). Every run is a cold start; races go
# into the Mushroom Cup's first race and drive -Drives times 8 s (race.ps1); a minute of rest between runs.
#   native-harmonyos\mkw\s3_batch.ps1 [-Prefix mkw-s3] [-Phase boot|check|ab-a1|ab-c9|ab-both|all] [-Drives 8]
# boot     S-A1-a: A1 (lag 0) to the title with TOTK_EV_POLL=1. If it stalls, by hand in this order: TOTK_OHOS_MKW_ASYNC=2
#          (lockstep), then ASYNC=1 + TOTK_OHOS_MKW_ASYNC_POLL=50, then ASYNC=1 + TOTK_LQ=0 (the control).
# check    correctness before any frame-rate A/B: C9-0 (G1), C9a (VERIFY=19 + BLOB), C9a' (production timing, VERIFY=3),
#          S-A1-b (A1 lag 0 in the race), both on (A1 lag 1 + C9, VERIFY=19).
# ab-a1    default / A1 lag 0 / A1 lag 1, then back: 0-a0-a1-a1-a0-0 (S-A1-b, S-A1-c)
# ab-c9    0-c-c-0 (C9b; only after G1 and C9a passed)
# ab-both  0-ac-ac-0 (A1 lag 1 + C9: with the lag C9 keeps samplers on the walker, uniforms are still deferred)
# Every A/B run has TOTK_OHOS_MKW_FE=1 (the frame-end segments). Logs: artifacts\runs\<Prefix>-<name>\race.log.
param([string]$Prefix = 'mkw-s3', [string]$Phase = 'all', [int]$Drives = 8)
. "$PSScriptRoot\..\ohos_env.ps1"
$fe = 'TOTK_OHOS_MKW_FE=1'
$a0 = @('TOTK_OHOS_MKW_ASYNC=1', 'TOTK_OHOS_MKW_ASYNC_LAG=0')
$a1 = @('TOTK_OHOS_MKW_ASYNC=1', 'TOTK_OHOS_MKW_ASYNC_LAG=1')
$c9 = @('TOTK_VK_REC_BIND_WORKER=1')
$phases = [ordered]@{
    boot = @(@{ n = 'a1-boot'; boot = 150; e = $a0 + @('TOTK_EV_POLL=1') })
    check = @(
        @{ n = 'c9-prof';     e = @($fe, 'TOTK_VK_REC_BIND_PROFILE=1') },
        @{ n = 'c9-verify';   e = $c9 + @('TOTK_VK_REC_INLINE_DRAWS=0', 'TOTK_VK_REC_VERIFY=19', 'TOTK_OHOS_BLOB=1') },
        @{ n = 'c9-v3';       e = $c9 + @('TOTK_VK_REC_VERIFY=3', 'TOTK_OHOS_BLOB=1') },
        @{ n = 'a1-race';     e = $a0 + @($fe, 'TOTK_EV_POLL=1') },
        @{ n = 'both-verify'; e = $a1 + $c9 + @('TOTK_VK_REC_VERIFY=19', 'TOTK_OHOS_BLOB=1', $fe) }
    )
    'ab-a1' = @(
        @{ n = 'ab0a'; e = @($fe) }, @{ n = 'a0a'; e = $a0 + @($fe) }, @{ n = 'a1a'; e = $a1 + @($fe) },
        @{ n = 'a1b'; e = $a1 + @($fe) }, @{ n = 'a0b'; e = $a0 + @($fe) }, @{ n = 'ab0b'; e = @($fe) }
    )
    'ab-c9' = @(@{ n = 'c0a'; e = @($fe) }, @{ n = 'c9a'; e = $c9 + @($fe) }, @{ n = 'c9b'; e = $c9 + @($fe) }, @{ n = 'c0b'; e = @($fe) })
    'ab-both' = @(@{ n = 'b0a'; e = @($fe) }, @{ n = 'aca'; e = $a1 + $c9 + @($fe) }, @{ n = 'acb'; e = $a1 + $c9 + @($fe) }, @{ n = 'b0b'; e = @($fe) })
}
$names = if ($Phase -eq 'all') { @($phases.Keys) } else { @($Phase) }
foreach ($p in $names) {
    if (-not $phases.Contains($p)) { throw "unknown phase $p (boot, check, ab-a1, ab-c9, ab-both, all)" }
    foreach ($r in $phases[$p]) {
        $name = "$Prefix-$($r.n)"
        if ($r.boot) {   # to the title only: the run's switches as race.ps1 writes them (the app running), then boot.ps1
            $null = & $hdc @d shell "aa start -b $bundle -a EntryAbility"; Start-Sleep 3
            $tmp = Join-Path $env:TEMP 'env-dev-zz-run.txt'; Set-Content -Encoding ascii -Path $tmp -Value $r.e
            $null = & $hdc @d file send -b $bundle $tmp /data/storage/el2/base/haps/entry/files/android/env-dev-zz-run.txt
            & "$PSScriptRoot\boot.ps1" -Run $name -Seconds $r.boot -Shots '105,145'
        } else {
            & "$PSScriptRoot\race.ps1" -Run $name -Env $r.e -Drives $Drives
        }
        $null = & $hdc @d shell "aa force-stop $bundle"
        Start-Sleep -Seconds 60
    }
}
$null = & $hdc @d shell "rm -f /data/app/el2/100/base/$bundle/haps/entry/files/android/env-dev-zz-run.txt"
"S3 batch done ($($names -join ', '))"
