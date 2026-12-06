# The system's "game" mark for this app (Kirby's ksa\game_mode.ps1, OoT's oot/game_mode.ps1, as NX2Harmony's device.mark_game sets it,
# nx2h/device.py:650-664): the game service (system ability 66006) keeps a developer list of bundles it treats as games;
# a bundle on it gets the system's game policy (the GPU held at its top frequency among other things). sw5\boot.ps1 sets it
# before every start; this script shows, sets or removes it by hand.
#   native-harmonyos\sw5\game_mode.ps1 [-Action status|on|off] [-Bundle <name>]   (default bundle: ohos_env.ps1's, nx2h.u000000.sw5)
# on:  cem publish -e game.assistant.custom.deviceTemplate ; hidumper -s 66006 -a "-se <bundle>"   (isGame(dev) = 1)
# off: hidumper -s 66006 -a "-sd <bundle>" ; hidumper -s 66006 -a "-sc <bundle>"                   (the record is removed)
# The mark is kept by the system, not by the app: it stays until "off".
param([ValidateSet('status', 'on', 'off')][string]$Action = 'status', [string]$Bundle = '')
$pick = $Bundle   # ohos_env.ps1 sets $bundle, which is this parameter (names ignore case)
. "$PSScriptRoot\sw5_env.ps1"   # ohos_env.ps1, and SW5_HDC for the offline test double
if ($pick) { $Bundle = $pick }
if ($Bundle -notmatch '^[A-Za-z0-9._-]+$') { throw "bundle name '$Bundle'" }
function Sh([string]$c) { (& $hdc @d shell $c | Out-String).Trim() }
function Status {
    $t = Sh "hidumper -s 66006 -a '-t $Bundle'"
    $line = ($t -split "`n" | Where-Object { $_ -match [regex]::Escape($Bundle) } | Select-Object -First 1)
    $head = ($t -split "`n" | Where-Object { $_ -match 'isGame\(live\)' } | Select-Object -First 1)
    if ($head) { "  $($head.Trim())" }
    if ($line) { "  $($line.Trim())" } else { "  no record for $Bundle" }
}
switch ($Action) {
    'on' {
        $null = Sh 'cem publish -e game.assistant.custom.deviceTemplate'
        Start-Sleep -Milliseconds 500
        $r = Sh "hidumper -s 66006 -a '-se $Bundle'"
        if ($r -notmatch [regex]::Escape("set bundleName=$Bundle isGame=1 success.")) { "the system did not confirm: $r" } else { "game mark on: $Bundle" }
    }
    'off' {
        $null = Sh 'cem publish -e game.assistant.custom.deviceTemplate'
        Start-Sleep -Milliseconds 500
        $r1 = Sh "hidumper -s 66006 -a '-sd $Bundle'"
        $r2 = Sh "hidumper -s 66006 -a '-sc $Bundle'"
        if ($r1 -match 'isGame=0 success' -and $r2 -match 'cancel game recognition') { "game mark off: $Bundle" } else { "the system did not confirm: $r1 | $r2" }
    }
}
Status
