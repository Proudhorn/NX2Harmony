# Send Samurai Warriors 5's offline BC pack to the phone, and pull the runtime's list of the slices it lacked.
# The pack (overlay/android/gfx/vk_bcpack.h, TOTK_SW5_BCPACK): every BC texture slice converted on the PC into the bytes
# the phone's Vulkan image takes (the phone's GPU has no BC), found by content; it stays in ignored folders on the PC and
# in the app's sandbox, never in git.
#   prepared\sw5\bcpack\pack\sw5.bcpack (-Pack: another file)  ->  files/android/bcpack/sw5.bcpack
# The runtime keeps the pack open for the process's life (header and index copied in at load, payloads read with pread),
# so it is replaced only with the app stopped (a same-size rewrite in place would give wrong bytes silently): this script refuses
# while pidof finds the app (aa force-stop <bundle> first) instead of stopping it. Checks before anything is sent: the
# local file is an SW5 BC pack of version 1 whose header agrees with its size and whose index checksum (XXH64) is right;
# the phone answers; files/android/bcpack exists (libtotk_ohos.so makes it at the first BC texture, sw5-a11 on: start
# such a build once to the title, then aa force-stop; hdc cannot make folders in the app's sandbox); /data has room for it
# plus 1 GiB (the file it replaces counts as free). A pack already there with the same size and the same sampled ranges
# is not sent again (-Force sends it anyway). After the send: the size on the phone, and the MD5 of the header and index
# (up to 16 MiB) and of -Ranges more 1 MiB ranges spread over the file (dd | md5sum on the phone, the same bytes here);
# -FullMd5 checks the whole file instead (md5sum on the phone: about a minute per few GB). How long the send and the
# check took is printed. A pack of 256 MiB or more waits for ksa\heavy_gate.ps1 first (another project on this PC may be
# benchmarking).
#   -Offline   the local checks only (header, index checksum, sizes): no hdc at all
#   -DryRun    the phone's side too (the app stopped, the folder, what is there, room), then stop: nothing is sent
#   native-harmonyos\sw5\bcpack_push.ps1 [-Pack <file>] [-Force] [-FullMd5] [-Ranges 8] [-DryRun | -Offline]
#
# The miss list (-PullMiss <Tag>). With a pack in use the runtime lists each slice it did not find once, in
# files/android/bcpack-miss.tsv (columns: hash fmt w h kind path serial guest level slice src_bytes tex_w tex_h tex_d
# tex_levels blocks; appended across runs, one header line); TOTK_SW5_BCPACK_MISS_BLOCKS=1 (an env-dev-<time>.txt line,
# devenv.ps1 / boot.ps1 -Env) also writes each missed slice's packed BC rows to files/android/bcpack-miss/
# <fmt>-<w>x<h>-<hash>.bc (up to TOTK_SW5_BCPACK_MISS_MB, default 1024 MiB), so the PC can convert and add them to the
# pack without a RomFS lookup. Without a pack nothing is listed unless one of those two switches (or
# TOTK_SW5_BCPACK_MISS=<file>) asks; then every BC slice is listed (a full census run). After a run (the app may still
# run: the tsv is written line by line; a block file being written then may be partial, so pull after aa force-stop for
# a complete set):
#   native-harmonyos\sw5\bcpack_push.ps1 -PullMiss <Tag>
#   -> prepared\sw5\bcpack\miss\<Tag>\bcpack-miss.tsv and prepared\sw5\bcpack\miss\<Tag>\bcpack-miss\*.bc
# (game data: under prepared\, never artifacts\ or git). By hand, the same with hdc:
#   hdc file recv -b <bundle> /data/storage/el2/base/haps/entry/files/android/bcpack-miss.tsv <dir>
#   hdc file recv -b <bundle> /data/storage/el2/base/haps/entry/files/android/bcpack-miss <dir>
# The list keeps growing over runs; for a list of one run only, give that run its own names, e.g. -Env
# 'TOTK_SW5_BCPACK_MISS=bcpack-miss-<tag>.tsv','TOTK_SW5_BCPACK_MISS_DIR=bcpack-miss-<tag>' (relative to files/android;
# the runtime makes the folder), and pull those two with Receive-AppFile (sw5_env.ps1).
param([string]$Pack = '', [switch]$Force, [switch]$FullMd5, [int]$Ranges = 8, [switch]$DryRun, [switch]$Offline, [string]$PullMiss = '')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\sw5_env.ps1"
. "$PSScriptRoot\..\ksa\heavy_gate.ps1"
$remote = 'android/bcpack/sw5.bcpack'
$t0 = Get-Date

if ($PullMiss) {
    if ($PullMiss -notmatch '^[A-Za-z0-9._-]+$') { throw "-PullMiss: letters, digits, . _ - only: '$PullMiss'" }
    $dir = Join-Path $prep "bcpack\miss\$PullMiss"
    if (Test-Path -LiteralPath $dir) { throw "$dir exists already: pick another tag (a pull is one run's list, never merged into an older one)" }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $p = Get-AppPid; if ($p) { "note: the app runs (pid $p): a block file it is writing now may come back partial" }
    $r1 = Receive-AppFile 'android/bcpack-miss.tsv' $dir
    $tsv = Join-Path $dir 'bcpack-miss.tsv'
    $n = if (Test-Path -LiteralPath $tsv) { @(Get-Content -LiteralPath $tsv | Where-Object { $_ -and $_ -notmatch '^hash\t' }).Count } else { -1 }
    if ($n -lt 0) { "bcpack-miss.tsv: not on the phone ($r1): no slice was listed (a pack that had everything, or no list asked for)" }
    else { "bcpack-miss.tsv: $n missed slices listed ($r1)" }
    $has = (Sh "[ -d $real/android/bcpack-miss ] && echo present || echo absent") -match 'present'
    if ($has) {
        $r2 = Receive-AppFile 'android/bcpack-miss' $dir
        $blk = @(Get-ChildItem -LiteralPath (Join-Path $dir 'bcpack-miss') -Filter *.bc -File -ErrorAction SilentlyContinue)
        "bcpack-miss: {0} block files, {1:N1} MiB ($r2)" -f $blk.Count, (($blk | Measure-Object Length -Sum).Sum / 1MB)
    } else { 'bcpack-miss/: not on the phone (TOTK_SW5_BCPACK_MISS_BLOCKS=1 was not set)' }
    "-> $dir ({0:N0} s)" -f ((Get-Date) - $t0).TotalSeconds
    return
}

# ---- the local file ----
if (-not $Pack) { $Pack = Join-Path $prep 'bcpack\pack\sw5.bcpack' }
if (-not (Test-Path -LiteralPath $Pack -PathType Leaf)) { throw "no pack at $Pack (-Pack <file>)" }
$Pack = (Get-Item -LiteralPath $Pack).FullName
$size = (Get-Item -LiteralPath $Pack).Length
# XXH64 (seed 0) for the index checksum: the runtime refuses a pack whose index does not match (vk_bcpack.h bcpk_open)
Add-Type -TypeDefinition @'
// BCPK-XXH64-BEGIN
public static class Sw5BcpkXxh {
    const ulong P1 = 0x9E3779B185EBCA87UL, P2 = 0xC2B2AE3D27D4EB4FUL, P3 = 0x165667B19E3779F9UL, P4 = 0x85EBCA77C2B2AE63UL, P5 = 0x27D4EB2F165667C5UL;
    static ulong Rotl(ulong x, int r) { return (x << r) | (x >> (64 - r)); }
    static ulong Round(ulong acc, ulong v) { unchecked { acc += v * P2; acc = Rotl(acc, 31); return acc * P1; } }
    static ulong Merge(ulong acc, ulong v) { unchecked { acc ^= Round(0, v); return acc * P1 + P4; } }
    public static ulong Hash(byte[] d, int off, int n) {
        unchecked {
            int p = off, end = off + n; ulong h;
            if (n >= 32) {
                ulong v1 = P1 + P2, v2 = P2, v3 = 0, v4 = 0UL - P1;
                for (; p + 32 <= end; p += 32) {
                    v1 = Round(v1, System.BitConverter.ToUInt64(d, p)); v2 = Round(v2, System.BitConverter.ToUInt64(d, p + 8));
                    v3 = Round(v3, System.BitConverter.ToUInt64(d, p + 16)); v4 = Round(v4, System.BitConverter.ToUInt64(d, p + 24));
                }
                h = Rotl(v1, 1) + Rotl(v2, 7) + Rotl(v3, 12) + Rotl(v4, 18);
                h = Merge(h, v1); h = Merge(h, v2); h = Merge(h, v3); h = Merge(h, v4);
            } else h = P5;
            h += (ulong)n;
            for (; p + 8 <= end; p += 8) { h ^= Round(0, System.BitConverter.ToUInt64(d, p)); h = Rotl(h, 27) * P1 + P4; }
            if (p + 4 <= end) { h ^= (ulong)System.BitConverter.ToUInt32(d, p) * P1; h = Rotl(h, 23) * P2 + P3; p += 4; }
            for (; p < end; p++) { h ^= d[p] * P5; h = Rotl(h, 11) * P1; }
            h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
            return h;
        }
    }
}
// BCPK-XXH64-END
'@
function Read-Bytes([string]$path, [long]$off, [long]$len) {
    $fs = [IO.File]::OpenRead($path)
    try {
        $fs.Position = $off; $buf = New-Object byte[] $len; $got = 0
        while ($got -lt $len) { $r = $fs.Read($buf, $got, $len - $got); if ($r -le 0) { break }; $got += $r }
        if ($got -ne $len) { throw "${path}: $got of $len bytes at $off" }
        $buf
    } finally { $fs.Dispose() }
}
function Get-Md5([byte[]]$b) {
    $m = [Security.Cryptography.MD5]::Create()
    try { ([BitConverter]::ToString($m.ComputeHash($b)) -replace '-', '').ToLower() } finally { $m.Dispose() }
}
if ($size -lt 64) { throw "${Pack}: $size bytes, shorter than the 64-byte header" }
$hb = Read-Bytes $Pack 0 64
$H = [pscustomobject]@{
    Magic = [Text.Encoding]::ASCII.GetString($hb, 0, 8); Version = [BitConverter]::ToUInt32($hb, 8); Config = [BitConverter]::ToUInt32($hb, 12)
    Count = [BitConverter]::ToUInt64($hb, 16); IndexOff = [BitConverter]::ToUInt64($hb, 24); DataOff = [BitConverter]::ToUInt64($hb, 32)
    FileSize = [BitConverter]::ToUInt64($hb, 40); IndexXxh = [BitConverter]::ToUInt64($hb, 48); Tool = [BitConverter]::ToUInt32($hb, 56)
}
if ($H.Magic -ne 'SW5BCPK1' -or $H.Version -ne 1) { throw "${Pack}: not an SW5 BC pack of version 1 (magic '$($H.Magic)', version $($H.Version))" }
if ([decimal]$H.FileSize -ne $size -or $H.IndexOff -ne 64 -or [decimal]$H.Count * 32 + 64 -gt [decimal]$H.DataOff -or [decimal]$H.DataOff -gt $size) {
    throw "${Pack}: the header does not agree with the file (file_size $($H.FileSize), $size here; count $($H.Count), data_off $($H.DataOff)): a partial copy?"
}
if ([decimal]$H.Count * 32 -gt 1GB) { throw "${Pack}: $($H.Count) entries, an index over 1 GiB" }
$ix = Read-Bytes $Pack 64 ([long]$H.Count * 32)
$xxh = [Sw5BcpkXxh]::Hash($ix, 0, $ix.Length)
if ($xxh -ne $H.IndexXxh) { throw ("${Pack}: index checksum {0:x16}, the header says {1:x16}" -f $xxh, $H.IndexXxh) }
"pack: $Pack"
"  {0:N0} slices, {1:N1} MiB; ETC2 {2}, E5 {3}, ETC2 quality {4}, key hash {5}, tool {6}; index checksum {7:x16} right" -f `
    $H.Count, ($size / 1MB), ($H.Config -band 1), (($H.Config -shr 1) -band 1), (($H.Config -shr 8) -band 0xff), (($H.Config -shr 16) -band 0xff), $H.Tool, $xxh
if ((($H.Config -shr 16) -band 0xff) -ne 1) { throw "${Pack}: key hash $((($H.Config -shr 16) -band 0xff)), the runtime knows 1 (xxh64-tree-64k)" }

# The ranges checked after the send (and to see whether the phone has this pack already): MiB units; the header and the
# index (at most 16 MiB), -Ranges more spread over the file, and the last one.
$unit = 1MB; $units = [long][math]::Ceiling($size / $unit)
$head = [long][math]::Min(16, [math]::Max(1, [math]::Ceiling([decimal]$H.DataOff / $unit)))
$plan = [System.Collections.Generic.List[object]]::new()
$plan.Add([pscustomobject]@{ K = 0; N = [long][math]::Min($head, $units) })
for ($i = 1; $i -le $Ranges; $i++) { $k = [long][math]::Floor($i * ($units - 1) / ($Ranges + 1)); if ($k -ge $head) { $plan.Add([pscustomobject]@{ K = $k; N = 1 }) } }
if ($units - 1 -ge $head) { $plan.Add([pscustomobject]@{ K = $units - 1; N = 1 }) }
$plan = @($plan | Sort-Object K -Unique)
foreach ($r in $plan) {
    $off = [long]$r.K * $unit; $len = [math]::Min([long]$r.N * $unit, [long]$size - $off)   # both [long]: an int first argument picks Min(int, int)
    $r | Add-Member Off $off; $r | Add-Member Len $len; $r | Add-Member Md5 (Get-Md5 (Read-Bytes $Pack $off $len))
}
if ($Offline) { "offline: $($plan.Count) ranges ready ({0:N1} MiB); nothing on the phone was read" -f (($plan | Measure-Object Len -Sum).Sum / 1MB); return }

# ---- the phone ----
if (-not (Test-Device)) { throw 'the phone does not answer (hdc list targets / shell): connect it first' }
$pids = @(Get-AppPids)
if ($pids.Count) { throw "the app runs (pid $($pids -join ', ')): it keeps files/$remote open and reads it with pread, so replacing it under a running app gives wrong texture bytes or misses. Stop it first: hdc shell aa force-stop $bundle" }
if ((Sh "[ -d $real/android/bcpack ] && echo present || echo absent") -notmatch 'present') {
    throw "files/android/bcpack is not on the phone for ${bundle}: install sw5-a11 or later and start it once to the title (the runtime makes the folder at the first BC texture), then aa force-stop; hdc cannot make folders"
}
# dd | md5sum on the phone (toybox): 16 zero bytes must give their MD5; without it the whole file's MD5 is the check
$ddOk = (((Sh 'dd if=/dev/zero bs=16 count=1 2>/dev/null | md5sum') -split '\s+')[0]) -eq '4ae71336e44bf9bf79d2752e234818a5'
if (-not $ddOk -and -not $FullMd5) { 'note: dd | md5sum does not answer on the phone: the whole file''s MD5 is checked instead of ranges'; $FullMd5 = $true }
function Test-Ranges {   # the plan's ranges on the phone: the ones that differ (an answer that is no MD5 counts as differing)
    $bad = @()
    foreach ($r in $plan) {
        $m = ((Sh "dd if=$real/$remote bs=$unit skip=$($r.K) count=$($r.N) 2>/dev/null | md5sum") -split '\s+')[0]
        if ($m -ne $r.Md5) { $bad += ("MiB {0}+{1}: {2} on the phone, {3} here" -f $r.K, $r.N, $(if ($m -match '^[0-9a-f]{32}$') { $m } else { "no MD5 ('$m')" }), $r.Md5) }
    }
    , $bad
}
$have = Sh "stat -c %s $real/$remote 2>/dev/null"
$replaced = [long]0
if ($have -match '^\d+$') {
    $replaced = [long]$have
    if (-not $Force -and [long]$have -eq $size) {
        if ($ddOk) { $diff = Test-Ranges }
        else { $pm = ((Sh "md5sum $real/$remote") -split '\s+')[0]; $lm = (Get-FileHash -Algorithm MD5 -LiteralPath $Pack).Hash.ToLower(); $diff = @(if ($pm -ne $lm) { "MD5 $pm on the phone, $lm here" }) }
        if (-not $diff.Count) { "already there: files/$remote, same size and the same $(if ($ddOk) { "$($plan.Count) ranges" } else { 'MD5' }) (-Force sends it again)"; return }
        "files/$remote is there with the same size but other bytes ($($diff[0])): sent again"
    } else { "files/$remote is there ({0:N0} bytes): replaced" -f [long]$have }
}
$df = Sh 'df -k /data'
$rows = @($df -split "`r?`n" | Where-Object { $_ -and $_ -notmatch '^Filesystem' })
$cols = ($rows -join ' ').Trim() -split '\s+'
$pct = [array]::FindIndex($cols, [Predicate[string]]{ param($c) $c -match '^\d+%$' })
if ($pct -lt 1 -or $cols[$pct - 1] -notmatch '^\d+$') { throw "df -k /data: no Available column in`n$df" }
$avail = [long]$cols[$pct - 1] * 1KB
"{0:N0} MiB to send, {1:N0} MiB replaced; /data has {2:N0} MiB free" -f ($size / 1MB), ($replaced / 1MB), ($avail / 1MB)
if ($size - $replaced + 1GB -gt $avail) { throw ("not enough room on /data: {0:N0} MiB needed with the 1 GiB margin" -f (($size - $replaced + 1GB) / 1MB)) }
if ($DryRun) { "dry run: $Pack -> files/$remote ({0:N0} bytes); nothing sent" -f $size; return }

if ($size -ge 256MB) { Wait-HeavyGate 'push sw5.bcpack' }
$pids = @(Get-AppPids)   # again, right before: the app may have been started meanwhile
if ($pids.Count) { throw "the app runs (pid $($pids -join ', ')): stop it first (hdc shell aa force-stop $bundle)" }
$ts = Get-Date
$r = ((Invoke-Hdc ($d + @('file', 'send', '-b', $bundle, $Pack, "$view/$remote")) -Merge) | Out-String).Trim()
$send = [math]::Max(0.001, ((Get-Date) - $ts).TotalSeconds)
$last = ($r -split "`r?`n")[-1]
if ($r -match '\[Fail\]') { throw "hdc file send ${Pack}: $r" }
"sent: {0:N0} MiB in {1:N1} s ({2:N1} MB/s): {3}" -f ($size / 1MB), $send, ($size / 1MB / $send), $last
$tv = Get-Date
$got = Sh "stat -c %s $real/$remote"
if ($got -ne "$size") { throw "files/$remote is $got bytes on the phone, $size here ($last)" }
if ($FullMd5) {
    $lm = (Get-FileHash -Algorithm MD5 -LiteralPath $Pack).Hash.ToLower()
    $pm = ((Sh "md5sum $real/$remote") -split '\s+')[0]
    if ($pm -ne $lm) { throw "files/${remote}: MD5 $pm on the phone, $lm here" }
    $how = "size and the whole file's MD5 ($lm)"
} else {
    $diff = Test-Ranges
    if ($diff.Count) { throw "files/${remote}: $($diff.Count) of $($plan.Count) ranges differ: $($diff -join '; ')" }
    $how = "size and the MD5 of $($plan.Count) ranges ({0:N1} MiB: header and index, {1} spread, the end)" -f (($plan | Measure-Object Len -Sum).Sum / 1MB), ($plan.Count - 1)
}
"checked: $how in {0:N1} s" -f ((Get-Date) - $tv).TotalSeconds
"done: files/$remote in {0:N1} s in all (send {1:N1} s). The next start reads it: its log says '[bcpack] ...: N slices'" -f ((Get-Date) - $t0).TotalSeconds, $send
