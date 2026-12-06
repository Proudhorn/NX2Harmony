# Keeps the phone's screen on while tests run: wakes it and overrides the screen-off time every $Period seconds. Kirby's
# ksa\keep_awake.ps1 (OoT's oot/keep_awake.ps1) with NX2Harmony's later rules (nx2h/device.py:43-47, 83-89, 612-648): the override is 300017 ms
# (about five minutes, not "never": a loop killed meanwhile leaves a phone that still turns its screen off; the odd
# value tells a left-over override of ours from the user's own), and on exit (Ctrl+C too) the phone gets back the
# screen-off time it had: its own override if it had one, else "power-shell timeout -r". The device comes from
# ohos_env.ps1 through sw5_env.ps1 (TOTK_HDC_SERVER / TOTK_HDC_TARGET: local.ohos.ps1); a Wi-Fi target (<ip>:<port>) that dropped is
# connected again (hdc -s <server> tconn <ip>:<port>) on the next round. Nothing else on the phone is changed.
#   native-harmonyos\sw5\keep_awake.ps1 [-Period 20]     run it in its own window or as a background job
#   native-harmonyos\sw5\keep_awake.ps1 -Restore         only the restore (after a loop that was killed outright)
param([int]$Period = 20, [switch]$Restore)
. "$PSScriptRoot\sw5_env.ps1"   # ohos_env.ps1, and SW5_HDC for the offline test double
$AwakeMs = 300017; $NeverMs = 2147483647   # nx2h/device.py AWAKE_MS, NEVER_MS (what keep_awake set before 2026-11-16)
$tgt = $env:TOTK_HDC_TARGET
$srv = @(); if ($env:TOTK_HDC_SERVER) { $srv = @('-s', $env:TOTK_HDC_SERVER) }
function Sh([string]$c) { (& $hdc @d shell $c 2>$null | Out-String).Trim() }
function Connect-Target {
    if ($tgt -match '^\d+\.\d+\.\d+\.\d+:\d+$') {
        $st = (& $hdc @srv list targets 2>$null | Out-String)
        if ($st -notmatch [regex]::Escape($tgt)) { $null = & $hdc @srv tconn $tgt 2>$null }
    }
}
function Get-RestoreCommand {   # nx2h/device.py override_timeout + restore_command
    $t = Sh 'hidumper -s PowerManagerService -a -s'
    $n = [long]0; if ($t -match 'OverrideTimeout\s*=\s*(\d+)\s*ms') { $n = [long]$Matches[1] }
    if ($n -gt 0 -and $n -lt $NeverMs -and $n -ne $AwakeMs) { "power-shell timeout -o $n" } else { 'power-shell timeout -r' }
}
Connect-Target
$back = Get-RestoreCommand
if ($Restore) { $null = Sh $back; "restored: $back"; return }
"keeping the screen of $(if ($tgt) { $tgt } else { 'the phone' }) on (every $Period s; on exit: $back)"
try {
    while ($true) {
        Connect-Target
        $null = Sh "power-shell wakeup; power-shell timeout -o $AwakeMs"
        Start-Sleep -Seconds $Period
    }
} finally {
    Connect-Target
    $null = Sh $back
    Write-Host "restored: $back"
}
