# 星之卡比 新星同盟（鸿蒙版）问题收集：把运行日志、闪退记录、缺失着色器的记录和设置从手机拉下来，打成一个 zip 发回去。
# 用法：遇到闪退、画面不对、卡顿或某处东西没画出来后，先别重开游戏，双击“收集日志.cmd”；
#   或 .\collect.ps1 [-Hdc <hdc.exe>] [-Target <序列号>] [-Bundle <包名>]（和 push.ps1 的同名参数一样）
# 收集时手机上会打开一下应用的首页（让应用把系统记下的闪退记录存进它自己的目录），不会启动游戏、不会清掉日志。
# 生成的 卡比日志-<时间>.zip 在本文件夹里，里面有：本游戏的运行日志、闪退记录、着色器请求（着色器的编号和格式）、
# env.txt 和 settings.json（设置）、系统日志里带本应用包名的行、手机型号、系统版本和屏幕尺寸。
param([string]$Hdc = '', [string]$Target = '', [string]$Bundle = '')
$ErrorActionPreference = 'Stop'
# hdc 输出的是 UTF-8；PS 5.1 默认按控制台代码页（GBK 等）解码，系统日志里的中文会乱
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }
$root = $PSScriptRoot
$view = '/data/storage/el2/base/haps/entry/files'
$default = 'nx2h.u000000.ksa'
function Fail([string]$s) { Write-Host ''; Write-Host "出错：$s" -ForegroundColor Red; exit 1 }
# 同 push.ps1：Windows PowerShell 5.1 在 Stop 下原生程序写 stderr 会抛异常，hdc 在这里局部用 Continue 调；参数里不要有双引号
function Invoke-Hdc([string[]]$A, [switch]$Merge) {
    $ErrorActionPreference = 'Continue'
    if ($Merge) { & $script:Hdc @A 2>&1 | ForEach-Object { "$_" } } else { & $script:Hdc @A 2>$null }
}

if (-not $Hdc) {
    $cands = @((Join-Path $root 'hdc\hdc.exe'))
    $onPath = Get-Command hdc.exe -ErrorAction SilentlyContinue
    if ($onPath) { $cands += $onPath.Source }
    $cands += 'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\toolchains\hdc.exe'
    foreach ($c in $cands) { if ($c -and (Test-Path -LiteralPath $c)) { $Hdc = $c; break } }
}
if (-not $Hdc -or -not (Test-Path -LiteralPath $Hdc)) { Fail '找不到 hdc.exe：用 -Hdc 指定它的位置' }

# ---- 设备（同 push.ps1）----
$rows = @(Invoke-Hdc @('list', 'targets') | ForEach-Object { "$_".Trim() } | Where-Object { $_ -and $_ -notmatch '^\[' })
$unauth = @($rows | Where-Object { $_ -match 'Unauthorized' } | ForEach-Object { ($_ -split '\s+')[0] })
$list = @($rows | Where-Object { $_ -notmatch 'Unauthorized|Offline' } | ForEach-Object { ($_ -split '\s+')[0] })
$noAuth = '手机连上了但还没授权：解锁手机，在弹出的“是否允许 USB 调试”里点允许，然后再运行一次'
if ($Target) {
    if ($unauth -contains $Target) { Fail $noAuth }
    if ($list -notcontains $Target) {
        Fail ("没有连着序列号为 $Target 的设备。" + $(if ($list.Count) { "现在连着的：`n  " + ($list -join "`n  ") } else { '现在一台都没连上。' }))
    }
} else {
    if ($list.Count -eq 0) {
        if ($unauth.Count) { Fail $noAuth }
        Fail '没有连着的手机：检查数据线、开发者模式和 USB 调试，手机上弹出的“允许调试”要点允许。如果侧载工具开着，先关掉它再试，或者用 -Hdc 指定侧载工具自带的 hdc.exe'
    }
    if ($list.Count -gt 1) { Fail ("连着多台设备，用 -Target 指定一台：`n  " + ($list -join "`n  ")) }
    $Target = $list[0]
}
$d = @('-t', $Target)
function Sh([string]$c) {
    $o = ((Invoke-Hdc ($script:d + @('shell', $c))) | Out-String).Trim()
    if ($o -match '^\[(Fail|E\d+)\]') { Fail "和手机的连接出错：$o`n重新插拔数据线、在手机上点允许调试，再运行一次" }
    $o
}
if (-not (Sh 'param get const.product.model')) { Fail "连不上 $Target：重新插拔数据线、在手机上点允许调试，再运行一次" }

# ---- 应用（同 push.ps1）----
function Get-Candidates {
    $c = @((Sh 'for b in $(bm dump -a); do [ -d /data/app/el2/100/base/$b/haps/entry/files/game-ksa ] && echo $b; done') -split "`r?`n" |
        ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if ($c.Count -eq 0) { $c = @((Sh 'bm dump -a') -split "`r?`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '\.ksa$' }) }
    $c   # 逐个输出，调用处用 @() 收
}
if (-not $Bundle -and (Sh "bm dump -n $default") -match 'bundleName') { $Bundle = $default }
if ($Bundle) {
    if ((Sh "bm dump -n $Bundle") -notmatch 'bundleName') {
        $c = @(Get-Candidates)
        Fail ("手机上没有包名为 $Bundle 的应用（检查拼写）" + $(if ($c.Count) { "。可能是：`n  " + ($c -join "`n  ") } else { '' }))
    }
} else {
    $c = @(Get-Candidates)
    if ($c.Count -gt 1) { Fail ("手机上有多个可能的包，用 -Bundle 指定：`n  " + ($c -join "`n  ")) }
    if ($c.Count -eq 0) { Fail '手机上没找到卡比的应用：侧载工具改了包名的话，从工具里查到包名，用 -Bundle 指定' }
    $Bundle = $c[0]
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $root "ksa-logs-$stamp"   # 临时文件夹，打包后删掉
New-Item -ItemType Directory -Force $out | Out-Null
Write-Host "从 $Target 收集 $Bundle 的日志……"
$recv = New-Object System.Collections.Generic.List[string]
function Pull([string]$remote, [string]$local) {
    $r = (Invoke-Hdc ($script:d + @('file', 'recv', '-b', $script:Bundle, "$script:view/$remote", $local)) -Merge) -join ' '
    $script:recv.Add("$remote -> $r")
}
# 先拉运行日志和设置（游戏没在运行时它们就是出问题那一次的）
foreach ($f in 'android/totk-native.log', 'android/env.txt', 'android/settings.json') { Pull $f (Join-Path $out (Split-Path $f -Leaf)) }
Pull 'android/shader-requests' (Join-Path $out 'shader-requests')
# 闪退记录：应用打开时才把系统的闪退记录存进 files/native-faults.json。用 faults 命令打开应用首页（游戏在运行就只是切到前台，
# 不会重启），等它查完（系统查询最多 5 秒）再拉
$null = Invoke-Hdc ($d + @('shell', "aa start -b $Bundle -a EntryAbility --ps command faults"))
Start-Sleep -Seconds 8
Pull 'native-faults.json' (Join-Path $out 'native-faults.json')

# 屏幕：显示服务记下的最近几次屏幕变化（折叠屏的内外屏各有一行）。过滤放在电脑这边：
# PS 5.1 传给原生程序的参数里有双引号会被吃掉，在手机上 grep 的写法收不到东西
$disp = @((Sh 'hidumper -s DisplayManagerService -a -a') -split "`r?`n" | Where-Object { $_ -match 'width: \d+ height: \d+' } |
    Select-Object -Last 6 | ForEach-Object { '  ' + $_.Trim() })
$info = @(
    "model: $(Sh 'param get const.product.model')",
    "os: $(Sh 'param get const.product.software.version')",
    "bundle: $Bundle",
    "time: $stamp",
    'display:'
) + $disp
$info | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $out 'info.txt')
$recv | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $out 'recv.txt')
# 系统日志里带本应用包名的行（应用自己的、闪退时系统写的），最后 3000 行；不含别的应用的日志
(Sh "hilog -x | grep -F '$Bundle' | tail -n 3000") | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $out 'hilog-tail.txt')

$miss = @('totk-native.log', 'native-faults.json' | Where-Object { -not (Test-Path -LiteralPath (Join-Path $out $_)) })
# 用 .NET 逐个写条目：PS 5.1 的 Compress-Archive 把目标路径当通配符（文件夹名里有 [ ] 就失败），
# ZipFile.CreateFromDirectory 在 powershell.exe 里条目名用反斜杠；这里条目名统一用 /
$zip = Join-Path $root "卡比日志-$stamp.zip"
try {
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $base = (Get-Item -LiteralPath $out).FullName.TrimEnd('\')
    $fs = [IO.File]::Open($zip, [IO.FileMode]::CreateNew)
    try {
        $za = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($f in @(Get-ChildItem -LiteralPath $base -File -Recurse)) {
                $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($za, $f.FullName, $f.FullName.Substring($base.Length + 1).Replace('\', '/'))
            }
        } finally { $za.Dispose() }
    } finally { $fs.Dispose() }
} catch {
    Fail "打包没成功（$($_.Exception.Message)）。日志都在文件夹 $out 里，把这个文件夹整个压缩后发回来"
}
Remove-Item -LiteralPath $out -Recurse -Force
Write-Host ''
if ($miss.Count) { Write-Host ("注意：没拉到 {0}（应用没开过、或不是调试签名）。zip 里的 recv.txt 记着原因，一起发回来。" -f ($miss -join '、')) -ForegroundColor Yellow }
Write-Host "已生成：$zip，把它发回去就行。" -ForegroundColor Green
