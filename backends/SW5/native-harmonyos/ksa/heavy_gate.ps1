# Waits while another project on this PC asks heavy work to yield, then returns. Heavy steps (RomFS merge, seed
# translation, native builds, big pushes from D:) call it first. The signal file comes from $env:KSA_YIELD_FILE
# (set in native-harmonyos\local.ohos.ps1, which git ignores: the path is machine-specific). Unset = no gate.
#   . "$PSScriptRoot\heavy_gate.ps1"; Wait-HeavyGate 'RomFS merge'
function Wait-HeavyGate([string]$What = 'heavy step', [int]$Poll = 15) {
    if (-not $env:KSA_YIELD_FILE) {
        $local = Join-Path $PSScriptRoot '..\local.ohos.ps1'
        if (Test-Path $local) { . $local }
    }
    $flag = $env:KSA_YIELD_FILE
    if (-not $flag) { return }
    $said = $false
    while (Test-Path -LiteralPath $flag) {
        if (-not $said) { Write-Output ("{0} {1}: waiting, the other project is benchmarking" -f (Get-Date -Format 'HH:mm:ss'), $What); $said = $true }
        Start-Sleep -Seconds $Poll
    }
    if ($said) { Write-Output ("{0} {1}: going on" -f (Get-Date -Format 'HH:mm:ss'), $What) }
}
if ($MyInvocation.InvocationName -ne '.') { Wait-HeavyGate @args }
