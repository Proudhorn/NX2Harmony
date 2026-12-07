# Install Diablo III signed HAP and push game data + 5.61 GB Simplified Chinese AOC + 17.14 GB RomFS + 24 MB seed.vkpack to Mate 80 Pro Max
param(
    [string]$Hap = '',
    [string]$Bundle = 'com.d3harmony.mate80',
    [switch]$SkipRomFS,
    [switch]$SkipAOC,
    [switch]$Force
)
$ErrorActionPreference = 'Stop'
$hdc = 'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\toolchains\hdc.exe'
$port = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$prep = "$port\prepared\d3"
$view = '/data/storage/el2/base/haps/entry/files'
$real = "/data/app/el2/100/base/$Bundle/haps/entry/files"

$target = (& $hdc list targets | Where-Object { $_ -and $_ -notmatch 'Empty' } | Select-Object -First 1)
if (-not $target) { throw "No HarmonyOS device found via hdc list targets (unlock phone & allow USB debugging)" }
$target = $target.Trim()
Write-Output "Target device: $target ($Bundle)"

if ($Hap) {
    Write-Output "=== Installing HAP: $Hap ==="
    & $hdc -t $target install -r $Hap
    if ($LASTEXITCODE -ne 0) { throw "hdc install failed" }
}

Write-Output "=== Checking phone free space ==="
& $hdc -t $target shell "df -h /data"

# Launch once briefly so Launcher.ets creates files/game-d3, files/game-d3/aoc_00B, files/android/shaders/d31441792
Write-Output "=== Ensuring app sandbox directories exist ==="
& $hdc -t $target shell "aa start -a EntryAbility -b $Bundle" | Out-Null
Start-Sleep -Seconds 3
& $hdc -t $target shell "aa force-stop $Bundle" | Out-Null

foreach ($d in @('game-d3', 'game-d3/aoc_00B', 'android/shaders/d31441792')) {
    $ok = (& $hdc -t $target shell "[ -d $real/$d ] && echo present || echo absent" | Out-String).Trim()
    Write-Output "  dir $d : $ok"
    if ($ok -ne 'present') { throw "Directory $real/$d missing; open app on phone once and retry" }
}

function Send-IfNeeded([string]$local, [string]$remote) {
    if (-not (Test-Path -LiteralPath $local)) { throw "Missing local file: $local" }
    $localSize = (Get-Item -LiteralPath $local).Length
    if (-not $Force) {
        $remoteSize = (& $hdc -t $target shell "stat -c %s $real/$remote 2>/dev/null" | Out-String).Trim()
        if ($remoteSize -eq "$localSize") {
            Write-Output "  [SKIP] $remote ($localSize bytes already on phone)"
            return
        }
    }
    $mb = [math]::Round($localSize / 1MB, 1)
    Write-Output "  [SEND] $remote ($mb MB)..."
    $t0 = Get-Date
    $res = (& $hdc -t $target file send -b $Bundle $local "$view/$remote" 2>&1 | Out-String).Trim()
    if ($res -match '\[Fail\]' -or $LASTEXITCODE -ne 0) { throw "hdc file send failed for ${remote}: $res" }
    $got = (& $hdc -t $target shell "stat -c %s $real/$remote 2>/dev/null" | Out-String).Trim()
    if ($got -ne "$localSize") { throw "Size mismatch for ${remote}: got=$got expected=$localSize ($res)" }
    $dt = [math]::Max(0.1, ((Get-Date) - $t0).TotalSeconds)
    $spd = [math]::Round(($localSize / 1MB) / $dt, 1)
    Write-Output "    OK (${dt}s, ${spd} MB/s)"
}

Write-Output "=== [1/3] Pushing game-data & shader seed ==="
Send-IfNeeded "$prep\game-data\runtime-tables.bin" "game-d3/runtime-tables.bin"
Send-IfNeeded "$prep\game-data\romfs-config.txt" "game-d3/romfs-config.txt"
Send-IfNeeded "$prep\romfs\runtime-index.bin" "game-d3/runtime-index.bin"
Send-IfNeeded "$prep\seed-build\shaders\d31441792\sb-align.txt" "android/shaders/d31441792/sb-align.txt"
Send-IfNeeded "$prep\seed-build\shaders\d31441792\seed.vkpack" "android/shaders/d31441792/seed.vkpack"

if (-not $SkipAOC) {
    Write-Output "=== [2/3] Pushing Simplified Chinese AOC (14 ztCN_*.cpk, 5.61 GB) ==="
    Get-ChildItem "$prep\aoc_00B\files" -File | Sort-Object Length | ForEach-Object {
        Send-IfNeeded $_.FullName "game-d3/aoc_00B/$($_.Name)"
    }
}

if (-not $SkipRomFS) {
    Write-Output "=== [3/3] Pushing merged RomFS (17.14 GB) ==="
    Send-IfNeeded "$prep\romfs\romfs.bin" "game-d3/romfs.bin"
}

Write-Output "=== ALL FILES PUSHED AND VERIFIED ON MATE 80 PRO MAX! ==="
