# Build signed HarmonyOS HAP for Diablo III: Eternal Collection (d31441792)
param([string]$Tag = 'd3-v1', [string]$DevEcoRoot = 'C:\Program Files\Huawei\DevEco Studio')
$ErrorActionPreference = 'Stop'
$port = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $port

$node = Join-Path $DevEcoRoot 'tools\node\node.exe'
$ohpm = Join-Path $DevEcoRoot 'tools\ohpm\bin\pm-cli.js'
$hvigor = Join-Path $DevEcoRoot 'tools\hvigor\bin\hvigorw.js'
foreach ($t in $node, $ohpm, $hvigor) { if (-not (Test-Path $t)) { throw "missing $t" } }

$libDir = Join-Path $port 'artifacts\harmonyos-native\lib-vk'
foreach ($so in 'libtotk_ohos.so', 'libtotk_guest.so') {
    if (-not (Test-Path "$libDir\$so")) { throw "missing $libDir\$so" }
}

foreach ($stale in 'entry\build', 'entry\libs') {
    if (Test-Path $stale) { Remove-Item -Recurse -Force $stale }
}
New-Item -ItemType Directory -Force 'entry\libs\arm64-v8a' | Out-Null
Copy-Item "$libDir\libtotk_ohos.so", "$libDir\libtotk_guest.so" 'entry\libs\arm64-v8a\' -Force

$env:DEVECO_SDK_HOME = Join-Path $DevEcoRoot 'sdk'
$env:NODE_HOME = Join-Path $DevEcoRoot 'tools\node'
$env:PATH = "$env:NODE_HOME;$(Join-Path $DevEcoRoot 'tools\ohpm\bin');$env:PATH"
if (-not (Get-Command java -ErrorAction SilentlyContinue)) {
    $jbr = Join-Path $DevEcoRoot 'jbr'
    $env:JAVA_HOME = $jbr
    $env:PATH = "$(Join-Path $jbr 'bin');$env:PATH"
}

$out = "artifacts\release\$Tag"
New-Item -ItemType Directory -Force $out | Out-Null
$log = "$out\build.log"
$icon = Join-Path $port 'prepared\d3\control\icon_SimplifiedChinese.dat'
$iconTool = Join-Path $port 'native-harmonyos\ksa\hap_icon.py'

$ErrorActionPreference = 'Continue'
try {
    if (Test-Path $icon) { python -B $iconTool swap $icon 2>&1 | Tee-Object -FilePath $log }
    & $node $ohpm install 2>&1 | Out-File -Append -Encoding utf8 $log
    $code = $LASTEXITCODE
    if ($code -eq 0) {
        & $node $hvigor --no-daemon assembleHap --mode module -p module=entry@default -p product=default 2>&1 | Out-File -Append -Encoding utf8 $log
        $code = $LASTEXITCODE
    }
} finally {
    python -B $iconTool restore 2>&1 | Out-File -Append -Encoding utf8 $log
}
$ErrorActionPreference = 'Stop'
if ($code -ne 0) {
    Get-Content $log -Tail 40
    throw "HAP build failed ($code), see $log"
}
$signed = 'entry\build\default\outputs\default\entry-default-signed.hap'
if (-not (Test-Path $signed)) { throw "no signed HAP found: configure Signing Configs in DevEco Studio first" }
$hap = "$out\d3-harmony-$Tag-signed.hap"
Copy-Item $signed $hap -Force
Write-Output "HAP READY: $hap ($([math]::Round((Get-Item $hap).Length / 1MB, 1)) MB)"
