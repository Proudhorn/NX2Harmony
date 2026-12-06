# Send Samurai Warriors 5's prepared material to the phone (it stays in ignored folders on the PC and in the app's
# sandbox). Kirby's ksa\push_ksa.ps1 with this game's folders (docs/DESIGN-SW5.md S3, section 6 steps 8, 9, 14):
#   -GameData  prepared/sw5/game-data/{runtime-tables.bin,romfs-config.txt,shared-fonts.txt} -> files/game-sw5
#   -Fonts     prepared/sw5/shared-fonts/*.bfttf (six, 17 MB)                               -> files/game-sw5/fonts
#   -RomFS     prepared/sw5/romfs/{runtime-index.bin,romfs.bin} (9.9 GB, about 6.4 min)      -> files/game-sw5
#   -Seed      <build>/shaders/sw5196608/{sb-align.txt,seed.vkpack} (5.83 GiB)               -> files/android/shaders/sw5196608
#              <build>: the one prepared/sw5/seed-current.txt names (each fill round writes its new build there), else
#              SW5_SEED_BUILD, else prepared/sw5/seed-build (as fill_shaders_ohos.py --version sw5196608 picks its base);
#              but when neither names one and prepared/sw5 holds another seed-build* (seed-build-v2: a later translator,
#              which wants its own runtime), the push stops instead of guessing: the seed must be the installed HAP's
#   -Save      prepared/sw5/<backup>/user-data (account.uid + save/<id>/..., subfolders too) -> files/android/user-data
#   -All       -GameData -Fonts -RomFS -Seed
# A file already on the phone with the same size and the same content (MD5: md5sum on the phone, Get-FileHash here; the
# local MD5s are kept in prepared/sw5/push-md5.tsv by path, size and time, so the 9.9 GB RomFS is hashed here once) is
# skipped; -Force sends everything again. -SizeOnly compares and checks the files of -SizeOnlyMin bytes or more
# (default 256 MiB: the RomFS image and the seed, whose md5sum on the phone takes the time) by size only; smaller files
# (the game data, the fonts, sb-align.txt, runtime-index.bin) are always compared and checked by MD5 as well, since a
# change that keeps the size is the likely one there (runtime-tables.bin made again, romfs-config.txt with another
# SHA-256) and hashing them costs nothing. Every file sent is checked on the phone afterwards: its size, and its MD5
# unless -SizeOnly applies to it.
# Checks before anything is sent: every local file exists; the game data agrees with what is sent beside it
# (romfs-config.txt: romfs.bin's size and runtime-index.bin's SHA-256; shared-fonts.txt: each font's size and SHA-256;
# the runtime checks the same at start, runtime/game_data.h); every target folder exists on the phone (libtotk_ohos.so
# makes files/game-sw5, its fonts/ and android/shaders/sw5196608 at start, the launcher page makes them too; hdc file send
# cannot make folders); /data has room for what is sent plus 1 GiB (files being replaced count as free). The app is
# stopped before the RomFS, the seed or a save go (it maps the first two). A file of 256 MiB or more waits for
# ksa\heavy_gate.ps1 first (another project on this PC may be benchmarking).
#   -Offline   the local checks and the plan only (sizes, MD5s): no hdc at all, nothing on the phone is read
#   -DryRun    the phone's side too (folders, what is already there, room), then stop: nothing is sent
#   native-harmonyos\sw5\push_sw5.ps1 -All [-Force] [-SizeOnly [-SizeOnlyMin <bytes>]] [-DryRun | -Offline]
#   native-harmonyos\sw5\push_sw5.ps1 -Save <backup folder under prepared\sw5>
param([switch]$GameData, [switch]$Fonts, [switch]$RomFS, [switch]$Seed, [switch]$All, [string]$Save = '',
      [switch]$Force, [switch]$SizeOnly, [long]$SizeOnlyMin = 256MB, [switch]$DryRun, [switch]$Offline)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\sw5_env.ps1"
. "$PSScriptRoot\..\ksa\heavy_gate.ps1"
if ($All) { $GameData = $Fonts = $RomFS = $Seed = $true }
$big = 256MB

$plan = [System.Collections.Generic.List[object]]::new()
function Add-Send([string]$local, [string]$remote) {
    if (-not (Test-Path -LiteralPath $local -PathType Leaf)) { throw "missing $local" }
    $n = (Get-Item -LiteralPath $local).Length
    # Quick: compared and checked by size only (-SizeOnly, and only a file of -SizeOnlyMin bytes or more)
    $plan.Add([pscustomobject]@{ Local = (Get-Item -LiteralPath $local).FullName; Remote = $remote; Bytes = $n; Md5 = ''; Quick = [bool]($SizeOnly -and $n -ge $SizeOnlyMin) })
}
if ($GameData) { foreach ($f in 'runtime-tables.bin', 'romfs-config.txt', 'shared-fonts.txt') { Add-Send "$prep\game-data\$f" "$gameDir/$f" } }
if ($Fonts) {
    $set = @(Get-ChildItem "$prep\shared-fonts\*.bfttf")
    if ($set.Count -ne 6) { throw "$prep\shared-fonts has $($set.Count) .bfttf files, the runtime wants six" }
    $set | ForEach-Object { Add-Send $_.FullName "$gameDir/fonts/$($_.Name)" }
}
if ($RomFS) { foreach ($f in 'runtime-index.bin', 'romfs.bin') { Add-Send "$prep\romfs\$f" "$gameDir/$f" } }
$build = ''
if ($Seed) {
    $cur = Join-Path $prep 'seed-current.txt'
    $build = if ((Test-Path -LiteralPath $cur) -and (Get-Content -LiteralPath $cur -Raw).Trim()) { (Get-Content -LiteralPath $cur -Raw).Trim() }
             elseif ($env:SW5_SEED_BUILD) { $env:SW5_SEED_BUILD }
             else {
                 $others = @(Get-ChildItem -LiteralPath $prep -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^seed-build.' } | ForEach-Object { $_.Name })
                 if ($others.Count) {
                     throw "no seed-current.txt and no SW5_SEED_BUILD, and $prep holds $($others -join ', ') beside seed-build: name the build to send in seed-current.txt or SW5_SEED_BUILD (the seed must be the one the installed HAP's translator and runtime go with)"
                 }
                 Join-Path $prep 'seed-build'
             }
    $dir = Join-Path $build 'shaders\sw5196608'
    Add-Send (Join-Path $dir 'sb-align.txt') "$seedDir/sb-align.txt"
    Add-Send (Join-Path $dir 'seed.vkpack') "$seedDir/seed.vkpack"
}
if ($Save) {
    $src = Join-Path $prep "$Save\user-data"
    if (-not (Test-Path (Join-Path $src 'account.uid'))) { throw "no user-data backup at $src" }
    Add-Send (Join-Path $src 'account.uid') 'android/user-data/account.uid'
    if (-not (Test-Path -LiteralPath (Join-Path $src 'save') -PathType Container)) { throw "no save folder in $src" }
    $base = (Get-Item -LiteralPath (Join-Path $src 'save')).FullName.TrimEnd('\')
    Get-ChildItem -LiteralPath $base -Directory | ForEach-Object {   # save/<id>/..., every file at any depth
        Get-ChildItem -LiteralPath $_.FullName -File -Recurse | ForEach-Object {
            Add-Send $_.FullName ('android/user-data/save/' + $_.FullName.Substring($base.Length + 1).Replace('\', '/'))
        }
    }
}
if (-not $plan.Count) { 'nothing to send: give -All, -GameData, -Fonts, -RomFS, -Seed and/or -Save <backup>'; return }
$plan = [System.Collections.Generic.List[object]]@($plan | Sort-Object Bytes)   # small files first

# The game data against what goes beside it (runtime/game_data.h checks the same at start; a mismatch there stops the
# game): only for the sets sent in this call, as the phone may already hold the others.
function Read-Config([string]$path) {
    $h = @{}; foreach ($l in Get-Content -LiteralPath $path) { if ($l -match '^(\S+)\s+(\S+)$') { $h[$Matches[1]] = $Matches[2] } }; $h
}
$sha = { param($p) (Get-FileHash -Algorithm SHA256 -LiteralPath $p).Hash.ToLower() }
if ($GameData -and $RomFS) {
    $cfg = Read-Config "$prep\game-data\romfs-config.txt"
    $rom = (Get-Item -LiteralPath "$prep\romfs\romfs.bin").Length
    if ("$($cfg['ROMFS_IMAGE_SIZE'])" -ne "$rom") { throw "romfs-config.txt says ROMFS_IMAGE_SIZE $($cfg['ROMFS_IMAGE_SIZE']), romfs.bin is $rom bytes: run game_data_ohos.py again" }
    if ($cfg['ROMFS_INDEX_SHA256'] -ne (& $sha "$prep\romfs\runtime-index.bin")) { throw "romfs-config.txt's ROMFS_INDEX_SHA256 is not runtime-index.bin's: run game_data_ohos.py again" }
    "game data: romfs-config.txt agrees with romfs.bin's size and runtime-index.bin's SHA-256 (the image's own SHA-256 is checked by the game's first start)"
}
if ($GameData -and $Fonts) {
    $cfg = Read-Config "$prep\game-data\shared-fonts.txt"
    for ($i = 0; $i -lt 6; $i++) {
        $f = Join-Path "$prep\shared-fonts" "$($cfg["FONT${i}_FILE"])"
        if (-not $cfg["FONT${i}_FILE"] -or -not (Test-Path -LiteralPath $f)) { throw "shared-fonts.txt: font $i ($($cfg["FONT${i}_FILE"])) is not in $prep\shared-fonts" }
        if ("$((Get-Item -LiteralPath $f).Length)" -ne "$($cfg["FONT${i}_FILE_BYTES"])" -or (& $sha $f) -ne $cfg["FONT${i}_SHA256"]) { throw "shared-fonts.txt does not match $f (size or SHA-256)" }
    }
    "game data: shared-fonts.txt agrees with the six fonts (size and SHA-256)"
}

# Local MD5s, kept by path, size and time: hashing the RomFS takes about half a minute, once.
$cacheFile = Join-Path $prep 'push-md5.tsv'
$cache = @{}
if (Test-Path -LiteralPath $cacheFile) { foreach ($l in Get-Content -LiteralPath $cacheFile) { $c = $l -split "`t"; if ($c.Count -eq 4) { $cache["$($c[0])`t$($c[1])`t$($c[2])"] = $c[3] } } }
function Get-LocalMd5($p) {
    $i = Get-Item -LiteralPath $p.Local; $k = "$($i.FullName)`t$($i.Length)`t$($i.LastWriteTimeUtc.Ticks)"
    if (-not $script:cache.ContainsKey($k)) { $script:cache[$k] = (Get-FileHash -Algorithm MD5 -LiteralPath $i.FullName).Hash.ToLower() }
    $script:cache[$k]
}
if (@($plan | Where-Object { -not $_.Quick }).Count) {
    foreach ($p in $plan) { if (-not $p.Quick) { $p.Md5 = Get-LocalMd5 $p } }
    $cache.GetEnumerator() | Sort-Object Key | ForEach-Object { "$($_.Key)`t$($_.Value)" } | Set-Content -Encoding utf8 -LiteralPath $cacheFile
}
if ($SizeOnly) {
    $q = @($plan | Where-Object { $_.Quick })
    "-SizeOnly: {0} files of {1:N0} bytes or more by size only{2}; the other {3} by size and MD5" -f $q.Count, $SizeOnlyMin, $(if ($q.Count) { ' (' + (($q | ForEach-Object { Split-Path $_.Local -Leaf }) -join ', ') + ')' } else { '' }), ($plan.Count - $q.Count)
}
if ($Seed) { "seed: $build" }
if ($Offline) {
    "offline: {0} files, {1:N0} MiB; nothing on the phone was read" -f $plan.Count, (($plan | Measure-Object Bytes -Sum).Sum / 1MB)
    $plan | ForEach-Object { "  {0} -> files/{1} ({2:N0} bytes{3})" -f $_.Local, $_.Remote, $_.Bytes, $(if ($_.Md5) { ", md5 $($_.Md5)" } else { '' }) }
    return
}

# The target folders: present once an SW5 build of this bundle has started (or its launcher page was opened).
foreach ($dir in @($plan | ForEach-Object { $_.Remote -replace '/[^/]+$', '' } | Sort-Object -Unique)) {
    if ((Sh "[ -d $real/$dir ] && echo present || echo absent") -notmatch 'present') {
        if ($dir -like 'android/user-data*') {
            throw "files/$dir is not on the phone for ${bundle}: hdc cannot make folders, so start the game to the title and let it save once (it makes user-data/save/<id> and the save's own folders), then aa force-stop and send"
        }
        throw "files/$dir is not on the phone for ${bundle}: install the SW5 build and start it once (aa start -b $bundle -a EntryAbility), then aa force-stop"
    }
}
# What is there already: same size and same MD5 (same size for a Quick file) is skipped (unless -Force).
$todo = [System.Collections.Generic.List[object]]::new(); $replaced = [long]0; $skipped = 0
foreach ($p in $plan) {
    $s = Sh "stat -c %s $real/$($p.Remote) 2>/dev/null"
    if ($s -match '^\d+$') {
        $same = -not $Force -and [long]$s -eq $p.Bytes
        if ($same -and -not $p.Quick) { $same = ((Sh "md5sum $real/$($p.Remote)") -split '\s+')[0] -eq $p.Md5 }
        if ($same) { "  already there: files/$($p.Remote)"; $skipped++; continue }
        $replaced += [long]$s
    }
    $todo.Add($p)
}
# Room on /data: what is sent, less what it replaces, plus 1 GiB.
$need = [long]0; foreach ($p in $todo) { $need += $p.Bytes }
$df = Sh 'df -k /data'
# The phone reports /data under whatever mount the shell sees first, so the row is the first after the header with a
# numeric Available column, whatever its mount point; a long line may wrap.
$rows = @($df -split "`r?`n" | Where-Object { $_ -and $_ -notmatch '^Filesystem' })
$cols = ($rows -join ' ').Trim() -split '\s+'
$pct = [array]::FindIndex($cols, [Predicate[string]]{ param($c) $c -match '^\d+%$' })
if ($pct -lt 1 -or $cols[$pct - 1] -notmatch '^\d+$') { throw "df -k /data: no Available column in`n$df" }
$avail = [long]$cols[$pct - 1] * 1KB   # ... Available Use% Mounted-on
"{0} files to send, {1:N0} MiB ({2:N0} MiB replaced), {3} already there; /data has {4:N0} MiB free" -f $todo.Count, ($need / 1MB), ($replaced / 1MB), $skipped, ($avail / 1MB)
if ($need - $replaced + 1GB -gt $avail) { throw ("not enough room on /data: {0:N0} MiB needed with the 1 GiB margin" -f (($need - $replaced + 1GB) / 1MB)) }
if ($DryRun) { $todo | ForEach-Object { "  {0} -> files/{1} ({2:N0} bytes)" -f $_.Local, $_.Remote, $_.Bytes }; return }
if (-not $todo.Count) { 'everything is on the phone already'; return }

if (@($todo | Where-Object { $_.Remote -like "$gameDir/romfs.bin" -or $_.Remote -like "$seedDir/*" -or $_.Remote -like 'android/user-data/*' }).Count) {
    $null = Sh "aa force-stop $bundle"   # the app maps romfs.bin and the pack it opened
}
foreach ($p in $todo) {
    if ($p.Bytes -ge $big) { Wait-HeavyGate "push $(Split-Path $p.Local -Leaf)" }
    $t0 = Get-Date
    $r = ((Invoke-Hdc ($d + @('file', 'send', '-b', $bundle, $p.Local, "$view/$($p.Remote)")) -Merge) | Out-String).Trim()
    $sec = [math]::Max(0.001, ((Get-Date) - $t0).TotalSeconds)
    $last = ($r -split "`r?`n")[-1]
    if ($r -match '\[Fail\]') { throw "hdc file send $($p.Local): $r" }
    $got = Sh "stat -c %s $real/$($p.Remote)"
    if ($got -ne "$($p.Bytes)") { throw "files/$($p.Remote) is $got bytes on the phone, $($p.Bytes) here ($last)" }
    $check = 'size'
    if (-not $p.Quick) {
        $m = ((Sh "md5sum $real/$($p.Remote)") -split '\s+')[0]
        if ($m -ne $p.Md5) { throw "files/$($p.Remote): MD5 $m on the phone, $($p.Md5) here ($last)" }
        $check = 'size and MD5'
    }
    "{0} -> files/{1}: {2} ({3:N0} s, {4:N1} MB/s; {5} checked)" -f (Split-Path $p.Local -Leaf), $p.Remote, $last, $sec, ($p.Bytes / 1MB / $sec), $check
}
