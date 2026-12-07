# Pull totk-native.log and any missing shader-requests from Mate 80 Pro Max
param([string]$Bundle = 'com.d3harmony.mate80', [int]$Tail = 120)
$hdc = 'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\toolchains\hdc.exe'
$target = (& $hdc list targets | Where-Object { $_ -and $_ -notmatch 'Empty' } | Select-Object -First 1)
if (-not $target) { throw 'No device connected' }
$target = $target.Trim()
$real = "/data/app/el2/100/base/$Bundle/haps/entry/files"
$view = '/data/storage/el2/base/haps/entry/files'
$out = Join-Path (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path "artifacts\runs\latest"
New-Item -ItemType Directory -Force $out | Out-Null

Write-Output "=== Process status ==="
& $hdc -t $target shell "pidof $Bundle || echo NOT_RUNNING"
Write-Output "=== Pulling totk-native.log ==="
& $hdc -t $target file recv -b $Bundle "$view/android/totk-native.log" "$out\totk-native.log" 2>&1
if (Test-Path "$out\totk-native.log") {
    Write-Output "=== totk-native.log (last $Tail lines) ==="
    Get-Content "$out\totk-native.log" -Tail $Tail
}
Write-Output "=== Shader requests on phone ==="
& $hdc -t $target shell "ls -1 $real/android/shader-requests 2>/dev/null | head -n 30; ls -1 $real/android/shader-requests 2>/dev/null | wc -l"
