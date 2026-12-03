# 星之卡比 新星同盟（鸿蒙版）数据推送：把本文件夹 data\ 下的文件推进手机上已安装的应用。
# 用法：双击“推送数据.cmd”；或在 PowerShell 里运行：
#   .\push.ps1                      自动找 hdc、手机和应用
#   .\push.ps1 -Hdc D:\工具\hdc.exe   用指定的 hdc（比如侧载工具自带的那个）
#   .\push.ps1 -Target <序列号>       连了多台设备时指定一台
#   .\push.ps1 -Bundle <包名>         侧载工具改过包名、又没被自动找到时指定
#   .\push.ps1 -Force                手机上已有的文件也全部重推
#   .\push.ps1 -DryRun               只检查、列出要推的文件
# 前提：手机已开开发者模式和 USB 调试，用数据线连着电脑；应用用“调试”方式签名安装，并打开过一次（第一次打开时才建好
# 数据目录）。推哪些文件以 data-files.txt 为准；data\ 里多出来的文件不推。推之前会关掉应用；每个文件推完会在手机上核对
# 大小。手机上已经有的文件：大小和内容（MD5）都一样就跳过（断点续推、换新文件后重推都只推变了的）；romfs.bin（3.9 GB）
# 只比大小，内容由游戏启动时按 SHA-256 校验。
param([string]$Hdc = '', [string]$Target = '', [string]$Bundle = '', [switch]$Force, [switch]$DryRun)
$ErrorActionPreference = 'Stop'
# hdc 输出的是 UTF-8；PS 5.1 默认按控制台代码页（GBK 等）解码，中文会乱
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }
$root = $PSScriptRoot
$data = Join-Path $root 'data'
$view = '/data/storage/el2/base/haps/entry/files'   # 应用自己看到的目录（hdc file send -b）
$default = 'nx2h.u000000.ksa'

function Say([string]$s) { Write-Host $s }
function Fail([string]$s) { Write-Host ''; Write-Host "出错：$s" -ForegroundColor Red; exit 1 }
# Windows PowerShell 5.1 在 Stop 下，原生程序往 stderr 写一行就抛异常（2>$null、2>&1 都会），所以 hdc 在这里局部用 Continue 调：
# 默认丢掉 stderr，-Merge 时并进输出（推送失败的原因要看）。传给 hdc 的参数里不要有双引号（PS 5.1 会弄乱）。
function Invoke-Hdc([string[]]$A, [switch]$Merge) {
    $ErrorActionPreference = 'Continue'
    if ($Merge) { & $script:Hdc @A 2>&1 | ForEach-Object { "$_" } } else { & $script:Hdc @A 2>$null }
}

# ---- hdc ----
if (-not $Hdc) {
    $cands = @((Join-Path $root 'hdc\hdc.exe'))
    $onPath = Get-Command hdc.exe -ErrorAction SilentlyContinue
    if ($onPath) { $cands += $onPath.Source }
    $cands += 'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\toolchains\hdc.exe'
    foreach ($c in $cands) { if ($c -and (Test-Path -LiteralPath $c)) { $Hdc = $c; break } }
}
if (-not $Hdc -or -not (Test-Path -LiteralPath $Hdc)) { Fail '找不到 hdc.exe：用 -Hdc 指定它的位置' }
Say "hdc：$Hdc"

# ---- 设备（collect.ps1 里是同一段）----
# 每行第一个字段是序列号；以 [ 开头的是 hdc 自己的提示（[Empty]、[Fail]…），没授权的设备行带 Unauthorized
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
$model = Sh 'param get const.product.model'
if (-not $model) { Fail "连不上 $Target：重新插拔数据线、在手机上点允许调试，再运行一次" }
Say "手机：$Target（$model）"

# ---- 应用（collect.ps1 里是同一段）----
# 候选：打开过一次、已经建好 files/game-ksa 的应用（一条 shell 命令查所有包；shell 列不了 base 目录，但能测具体路径），
# 没有就退到包名以 .ksa 结尾的
function Get-Candidates {
    $c = @((Sh 'for b in $(bm dump -a); do [ -d /data/app/el2/100/base/$b/haps/entry/files/game-ksa ] && echo $b; done') -split "`r?`n" |
        ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if ($c.Count -eq 0) { $c = @((Sh 'bm dump -a') -split "`r?`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '\.ksa$' }) }
    $c   # 逐个输出，调用处用 @() 收
}
if (-not $Bundle -and (Sh "bm dump -n $default") -match 'bundleName') { $Bundle = $default }
if ($Bundle) {
    $bi = Sh "bm dump -n $Bundle"
    if ($bi -notmatch 'bundleName') {
        $c = @(Get-Candidates)
        Fail ("手机上没有包名为 $Bundle 的应用（检查拼写）" + $(if ($c.Count) { "。可能是：`n  " + ($c -join "`n  ") } else { '' }))
    }
} else {
    $c = @(Get-Candidates)
    if ($c.Count -gt 1) { Fail ("手机上有多个可能的包，用 -Bundle 指定：`n  " + ($c -join "`n  ")) }
    if ($c.Count -eq 0) { Fail '手机上没找到卡比的应用：先用侧载工具装好 .hap，在手机上打开一次（等它进到首页）再运行。侧载工具改了包名的话，从工具里查到包名，用 -Bundle 指定' }
    $Bundle = $c[0]
    $bi = Sh "bm dump -n $Bundle"
}
if ($bi -match '"appProvisionType":\s*"release"') {
    Fail '这个应用是正式（release）签名，数据推不进去：回到侧载工具，用“调试”方式重新签名安装，再打开一次应用'
}
Say "应用：$Bundle"
$real = "/data/app/el2/100/base/$Bundle/haps/entry/files"   # 同一个目录在 hdc shell 里的路径

# ---- 计划：data-files.txt 列出的文件 ----
if (-not (Test-Path -LiteralPath $data -PathType Container)) { Fail "缺少 $data" }
$dataFull = (Get-Item -LiteralPath $data).FullName.TrimEnd('\')
$manifest = Join-Path $root 'data-files.txt'
if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) { Fail "缺少 $manifest：重新解压一次测试包" }
$want = @(Get-Content -LiteralPath $manifest -Encoding UTF8 | ForEach-Object { $_.Trim() } | Where-Object { $_ -and $_ -notmatch '^#' })
$plan = New-Object System.Collections.Generic.List[object]
foreach ($rel in $want) {
    if ($rel -notmatch '^[A-Za-z0-9._-]+(/[A-Za-z0-9._-]+)*$') { Fail "data-files.txt 里有不认识的路径：$rel" }
    $local = Join-Path $dataFull $rel.Replace('/', '\')
    if (-not (Test-Path -LiteralPath $local -PathType Leaf)) { Fail "缺少 data\$($rel.Replace('/', '\'))：重新解压一次测试包" }
    $plan.Add([pscustomobject]@{ Local = $local; Remote = $rel; Bytes = (Get-Item -LiteralPath $local).Length })
}
if ($plan.Count -eq 0) { Fail 'data-files.txt 是空的' }
$plan = @($plan | Sort-Object Bytes)
# data\ 里多出来的文件不推；多出来的着色器包多半是新下载的 seed.vkpack 被浏览器改了名
foreach ($x in @(Get-ChildItem -LiteralPath $dataFull -File -Recurse)) {
    $rel = $x.FullName.Substring($dataFull.Length + 1).Replace('\', '/')
    if ($want -contains $rel) { continue }
    if ($x.Extension -eq '.vkpack') { Fail "data\$($rel.Replace('/', '\')) 是多出来的文件：把它改名成 seed.vkpack，覆盖原来那个（同一个文件夹里），再运行" }
    Say "  注意：data\$($rel.Replace('/', '\')) 不是测试包里的文件，不推"
}

# 目标目录要在手机上已经存在（应用第一次打开时建）
foreach ($dir in @($plan | ForEach-Object { $_.Remote -replace '/[^/]+$', '' } | Sort-Object -Unique)) {
    if ((Sh "[ -d '$real/$dir' ] && echo present || echo absent") -notmatch 'present') {
        Fail "手机上还没有 files/$dir：先打开一次应用（等它进到首页），关掉，再运行本脚本"
    }
}

# 已经推过的文件：大小一样、内容也一样（MD5）就跳过；romfs.bin 只比大小（游戏启动时按 SHA-256 校验它）
$todo = New-Object System.Collections.Generic.List[object]
$replaced = [long]0
foreach ($p in $plan) {
    $s = Sh "stat -c %s '$real/$($p.Remote)' 2>/dev/null"
    if ($s -match '^\d+$') {
        $same = -not $Force -and [long]$s -eq $p.Bytes
        if ($same -and $p.Remote -ne 'game-ksa/romfs.bin') {
            $remote = ((Sh "md5sum '$real/$($p.Remote)'") -split '\s+')[0]
            $same = $remote -eq (Get-FileHash -Algorithm MD5 -LiteralPath $p.Local).Hash.ToLower()
        }
        if ($same) { Say ("  已有，跳过：{0}" -f $p.Remote); continue }
        $replaced += [long]$s
    }
    $todo.Add($p)
}
$need = [long]0; foreach ($p in $todo) { $need += $p.Bytes }

# 空间：要推的 + 1 GiB 余量（被替换的文件算可用）
$df = Sh 'df -k /data'
$dfRows = @($df -split "`r?`n" | Where-Object { $_ -and $_ -notmatch '^Filesystem' })
$cols = ($dfRows -join ' ').Trim() -split '\s+'
$pct = -1; for ($i = 0; $i -lt $cols.Count; $i++) { if ($cols[$i] -match '^\d+%$') { $pct = $i; break } }
if ($pct -lt 1 -or $cols[$pct - 1] -notmatch '^\d+$') { Fail "读不出手机剩余空间：`n$df" }
$avail = [long]$cols[$pct - 1] * 1KB
Say ("要推 {0} 个文件，共 {1:N0} MB；手机剩余 {2:N0} MB" -f $todo.Count, ($need / 1MB), ($avail / 1MB))
if ($need - $replaced + 1GB -gt $avail) { Fail ("手机空间不够：还需要 {0:N0} MB（含 1 GB 余量）" -f (($need - $replaced + 1GB) / 1MB)) }
if ($DryRun) { $todo | ForEach-Object { "  {0}（{1:N0} 字节）" -f $_.Remote, $_.Bytes }; exit 0 }

# 让系统的游戏服务把它当游戏（游戏性能模式，NX2Harmony 的 device.mark_game 也是这样）；每次运行都设一次，失败只提示
function Set-GameMark {
    $null = Invoke-Hdc ($script:d + @('shell', 'cem publish -e game.assistant.custom.deviceTemplate'))
    Start-Sleep -Milliseconds 500
    $m = ((Invoke-Hdc ($script:d + @('shell', "hidumper -s 66006 -a '-se $script:Bundle'")) -Merge) | Out-String)
    if ($m -notmatch 'isGame=1 success') { Write-Host '注意：没能把应用标成游戏（系统的游戏性能模式）。不影响玩，但帧率可能不稳；再运行一次本脚本会重试。' -ForegroundColor Yellow }
}
if ($todo.Count -eq 0) { Set-GameMark; Say '全部文件都已经在手机上了。'; exit 0 }

# ---- 推送 ----
$null = Sh "aa force-stop $Bundle"   # 应用会映射 romfs.bin 和着色器包，推之前关掉
$n = 0
foreach ($p in $todo) {
    $n++
    Say ("[{0}/{1}] {2}（{3:N0} MB）……" -f $n, $todo.Count, $p.Remote, ($p.Bytes / 1MB))
    $t0 = Get-Date
    $r = ((Invoke-Hdc ($d + @('file', 'send', '-b', $Bundle, $p.Local, "$view/$($p.Remote)")) -Merge) | Out-String).Trim()
    $sec = [math]::Max(0.001, ((Get-Date) - $t0).TotalSeconds)
    if ($r -match '\[Fail\]|E0051\d\d|Invalid bundle name|Operation not allowed') {
        $hint = if ($r -match 'E0051|Invalid bundle|not allowed|debug|permission|denied') { '（应用多半不是调试签名：侧载工具要用“调试”方式签名安装）' } else { '' }
        Fail "推送失败 $($p.Remote)$hint：$r"
    }
    $got = Sh "stat -c %s '$real/$($p.Remote)'"
    if ($got -ne "$($p.Bytes)") { Fail "files/$($p.Remote) 在手机上是 $got 字节，应为 $($p.Bytes)：$r" }
    Say ("      完成，{0:N0} 秒，{1:N1} MB/s" -f $sec, ($p.Bytes / 1MB / $sec))
}
Set-GameMark

Say ''
Write-Host '全部推送完成。打开应用就能玩：第一次启动会校验约 4 GB 的游戏数据，大约 45 秒。' -ForegroundColor Green
