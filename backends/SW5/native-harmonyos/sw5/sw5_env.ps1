# Shared by the Samurai Warriors 5 phone scripts in this folder (dot-source: . "$PSScriptRoot\sw5_env.ps1"): the
# machine values of ohos_env.ps1 (hdc, -s / -t, $bundle, default nx2h.u000000.sw5, $port, $runs), this game's folders
# (docs/DESIGN-SW5.md S3: files/game-sw5, android/shaders/sw5196608) and the helpers the scripts share.
#   SW5_HDC    an hdc to use instead of ohos_env.ps1's, without -s / -t: the offline test double
#              (sw5\selftest\fake_hdc.ps1, run by sw5\selftest\run_selftest.ps1); never needed on a real phone
#   SW5_PREP   the prepared folder (default prepared\sw5, as sw5\sw5_seed.py reads it)
#   SW5_RUNS   where boot.ps1 / watch.ps1 / pull_log.ps1 write their runs (default ohos_env.ps1's artifacts\runs)
. "$PSScriptRoot\..\ohos_env.ps1"
if ($env:SW5_HDC) { $hdc = $env:SW5_HDC; $d = @() }
if ($env:SW5_RUNS) { $runs = $env:SW5_RUNS; New-Item -ItemType Directory -Force $runs | Out-Null }
$prep = if ($env:SW5_PREP) { $env:SW5_PREP } else { Join-Path $port 'prepared\sw5' }
$view = '/data/storage/el2/base/haps/entry/files'             # the app's own view (hdc file send / recv -b)
$real = "/data/app/el2/100/base/$bundle/haps/entry/files"     # the same folder for hdc shell
$gameDir = 'game-sw5'                                         # files/<gameDir>: RomFS, game data, fonts (totk_napi.c GAME_DATA_DIR)
$seedDir = 'android/shaders/sw5196608'                        # the seed (totk_napi.c GAME_DIR)
# the phone's key and the hdc server, for "is the phone still there" (Test-Device); none with the test double
$tgt = if ($env:SW5_HDC) { '' } else { "$env:TOTK_HDC_TARGET" }
$srv = @(); if (-not $env:SW5_HDC -and $env:TOTK_HDC_SERVER) { $srv = @('-s', $env:TOTK_HDC_SERVER) }

# hdc with stderr kept out of PowerShell's error stream (Windows PowerShell 5.1 under Stop turns a native program's
# stderr line into an exception): -Merge puts stderr into the output (a failed transfer says why there).
function Invoke-Hdc([string[]]$A, [switch]$Merge) {
    $ErrorActionPreference = 'Continue'
    if ($Merge) { & $script:hdc @A 2>&1 | ForEach-Object { "$_" } } else { & $script:hdc @A 2>$null }
}
function Sh([string]$c) { ((Invoke-Hdc ($script:d + @('shell', $c))) | Out-String).Trim() }
# pidof's numbers: none when the app is not running, and none when the call itself failed (a Wi-Fi hdc that dropped a
# call answers with no number either, so one empty answer is not "gone": Resolve-AppGone). pidof can list a second
# process of the same name (the crash dumper while the app dies): the app is the first. (Call it as @(Get-AppPids): a
# function's one-element array comes back as the element.)
function Get-AppPids { @(((Sh "pidof $script:bundle") -split '\s+') | Where-Object { $_ -match '^\d+$' }) }
function Get-AppPid { Get-AppPids | Select-Object -First 1 }
# Whether the phone still answers: listed by "hdc list targets" (the server's list; TOTK_HDC_TARGET when one is set) and
# a shell that echoes back. False is the link, not the app.
function Test-Device {
    $l = ((Invoke-Hdc ($script:srv + @('list', 'targets'))) | Out-String)
    $listed = if ($script:tgt) { $l -match [regex]::Escape($script:tgt) } else { $l -match '\S' -and $l -notmatch '\[Empty\]' }
    $listed -and ((Sh 'echo sw5-alive') -match 'sw5-alive')
}
# Waits up to s seconds for the phone to answer again (a Wi-Fi target, <ip>:<port>, is connected again with tconn, as
# keep_awake.ps1 does): true when it does.
function Wait-Device([int]$s) {
    $t0 = Get-Date
    while ($true) {
        if ($script:tgt -match '^\d+\.\d+\.\d+\.\d+:\d+$') { $null = Invoke-Hdc ($script:srv + @('tconn', $script:tgt)) }
        if (Test-Device) { return $true }
        if (((Get-Date) - $t0).TotalSeconds -ge $s) { return $false }
        Start-Sleep -Seconds 5
    }
}
# After a pidof answer without p (the app's pid, the answer's numbers in first): is the app really gone? pidof is asked
# twice more, 1.5 s apart, and with no number at all the phone is asked whether it still answers. State:
#   alive    p is there after all (the first answer was a failed call)
#   changed  another pid every time: the app started again (Pid)
#   gone     no pid, and the phone answers
#   lost     no pid, and the phone does not answer: the link (a Wi-Fi hdc that dropped), not the app
function Resolve-AppGone([string]$p, [string[]]$first) {
    $all = @($first | Where-Object { $_ })
    for ($k = 0; $k -lt 2 -and $all -notcontains $p; $k++) { Start-Sleep -Milliseconds 1500; $all = @(Get-AppPids) }
    if ($all -contains $p) { return [pscustomobject]@{ State = 'alive'; Pid = $p } }
    if ($all.Count) { return [pscustomobject]@{ State = 'changed'; Pid = $all[0] } }
    if (-not (Test-Device)) { return [pscustomobject]@{ State = 'lost'; Pid = '' } }
    [pscustomobject]@{ State = 'gone'; Pid = '' }
}
# The env-dev files in files/android (env-dev.txt and env-dev-*.txt: the runtime reads every one at start, totk_napi.c)
function Get-EnvDevFiles { @((Sh "ls $script:real/android") -split "`r?`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^env-dev.*\.txt$' } | Sort-Object) }
# a file or folder under files/ (the app's view) to a local path; the transfer's last line
function Receive-AppFile([string]$remote, [string]$local) {
    ((Invoke-Hdc ($script:d + @('file', 'recv', '-b', $script:bundle, "$script:view/$remote", $local)) -Merge) | Select-Object -Last 1)
}
# the whole hilog buffer to a file (hilog -x reads without clearing it)
function Save-Hilog([string]$path) { Sh 'hilog -x' | Set-Content -Encoding utf8 -LiteralPath $path }
# The first "Kill Reason:..." line of a hilog file that names pid p.
function Get-KillReason([string]$path, [string]$p) {
    if (-not $p -or -not (Test-Path -LiteralPath $path)) { return $null }
    $k = Select-String -LiteralPath $path -Pattern 'Kill Reason:[A-Za-z_]+.*' | Where-Object { $_.Line -match "pid $p\b" } | Select-Object -First 1
    if ($k) { $k.Matches[0].Value } else { $null }
}
# files/android/shader-requests (the variants the seed lacked, vk_shader.c) into <dir>\shader-requests; the number of
# requests there afterwards (fill_shaders_ohos.py --version sw5196608 --requests <dir>\shader-requests takes them offline)
function Receive-Requests([string]$dir) {
    $to = Join-Path $dir 'shader-requests'
    if (Test-Path -LiteralPath $to) { Remove-Item -LiteralPath $to -Recurse -Force }   # a pull is the phone's set now, not a merge
    $r = Receive-AppFile 'android/shader-requests' $dir
    $n = if (Test-Path -LiteralPath $to) { @(Get-ChildItem -LiteralPath $to -Filter *.json -File -Recurse).Count } else { 0 }
    [pscustomobject]@{ Count = $n; Transfer = "$r" }
}
# files/android/shots (vk_draw.c's TOTK_VK_SHOT_DIR, default shots in the android work folder: TOTK_VK_PASS_DUMP writes
# its passdump/ there) into <dir>\shots when the phone has that folder; the number of files there afterwards ($null:
# the phone has no such folder)
function Receive-Shots([string]$dir) {
    if ((Sh "[ -d $script:real/android/shots ] && echo present || echo absent") -notmatch 'present') { return $null }
    $to = Join-Path $dir 'shots'
    if (Test-Path -LiteralPath $to) { Remove-Item -LiteralPath $to -Recurse -Force }
    $r = Receive-AppFile 'android/shots' $dir
    $n = if (Test-Path -LiteralPath $to) { @(Get-ChildItem -LiteralPath $to -File -Recurse).Count } else { 0 }
    [pscustomobject]@{ Count = $n; Transfer = "$r" }
}
# A screenshot of the whole screen (snapshot_display) to <dir>\<name>.jpeg: its size and MD5, or Md5 '' and Why when no
# picture came back (snapshot_display or the transfer failed: "[Fail]" in the transfer's answer, no file, an empty one).
# The local file is deleted first: a failed pull must not leave the last picture there to pass for this one (the stall
# watch would see "the same picture" and call a running game frozen).
function Get-Shot([string]$dir, [string]$name) {
    $tmp = "/data/local/tmp/sw5-$name.jpeg"; $loc = Join-Path $dir "$name.jpeg"
    Remove-Item -LiteralPath $loc -Force -ErrorAction SilentlyContinue
    $snap = Sh "snapshot_display -f $tmp"
    $r = ((Invoke-Hdc ($script:d + @('file', 'recv', $tmp, $loc)) -Merge) | Out-String).Trim()
    $null = Sh "rm -f $tmp"
    $why = if ($r -match '\[Fail\]') { 'recv: ' + ($r -split "`r?`n")[-1] }
           elseif (-not (Test-Path -LiteralPath $loc)) { 'no file came back' }
           elseif ((Get-Item -LiteralPath $loc).Length -eq 0) { 'an empty file' } else { '' }
    if ($why) {
        Remove-Item -LiteralPath $loc -Force -ErrorAction SilentlyContinue
        return [pscustomobject]@{ Path = $loc; Bytes = 0; Md5 = ''; Why = "$why; snapshot_display: $(($snap -split "`r?`n")[-1])" }
    }
    [pscustomobject]@{ Path = $loc; Bytes = (Get-Item -LiteralPath $loc).Length; Md5 = (Get-FileHash -Algorithm MD5 -LiteralPath $loc).Hash; Why = '' }
}
# The stall watch (MKW's stall.ps1, PB 13.9: screenshot size plus a timeout), one per run. Feed it a shot every few
# seconds; it answers a reason once the screen has looked stuck for -StallS seconds:
#   frozen  the same picture (MD5) for StallS seconds: no present reached the screen (a hang; a static menu with no
#           animation at all would also count, so StallS is longer than any such screen is expected to stay)
#   dark    every picture under DarkKB KB for StallS seconds (a black screen or a loading curtain that never ends;
#           DarkKB 0 = off, as the size of SW5's own loading screens is not known yet)
#   noshot  no picture came back for StallS seconds (Get-Shot's Why): said once per such stretch and not a stall (the
#           screen was not seen, so nothing is known of it); the caller notes it and goes on
# A shot that did not come back is no evidence: it is not compared, and the chain of same pictures (and of dark ones)
# starts again with the next picture that does come back, so a gap in the pictures never makes a stall by itself.
function New-StallWatch([int]$StallS, [int]$DarkKB) {
    [pscustomobject]@{ StallS = $StallS; DarkKB = $DarkKB; Md5 = ''; Since = -1; DarkSince = -1; Misses = 0; MissSince = -1; MissSaid = $false }
}
function Test-Stall($w, $shot, [int]$t) {
    if ($w.StallS -le 0 -or -not $shot) { return $null }
    if (-not $shot.Md5) {
        $w.Md5 = ''; $w.DarkSince = -1
        if ($w.Misses -eq 0) { $w.MissSince = $t }
        $w.Misses++
        if (-not $w.MissSaid -and $t - $w.MissSince -ge $w.StallS) {
            $w.MissSaid = $true
            return "noshot: no screenshot came back $($w.Misses) times in a row since $($w.MissSince) s ($($shot.Why))"
        }
        return $null
    }
    $w.Misses = 0; $w.MissSaid = $false
    if ($shot.Md5 -ne $w.Md5) { $w.Md5 = $shot.Md5; $w.Since = $t }
    if ($w.DarkKB -gt 0 -and $shot.Bytes -lt $w.DarkKB * 1KB) { if ($w.DarkSince -lt 0) { $w.DarkSince = $t } } else { $w.DarkSince = -1 }
    if ($t - $w.Since -ge $w.StallS) { return "frozen: the same picture since $($w.Since) s ($([int]($shot.Bytes / 1KB)) KB)" }
    if ($w.DarkSince -ge 0 -and $t - $w.DarkSince -ge $w.StallS) { return "dark: every picture under $($w.DarkKB) KB since $($w.DarkSince) s" }
    $null
}
# The process's memory for the run's CSV: GL and Graph (hidumper --mem), RssAnon / RssFile / RssShmem (/proc/<pid>/status,
# docs/DESIGN-SW5.md 8.1: the seed's pages are RssFile), and the phone's MemAvailable; -1 where a value did not come back.
function Get-MemRow([string]$p) {
    $m = Invoke-Hdc ($script:d + @('shell', "hidumper --mem $p"))
    $gl = ($m | Select-String '^\s*GL\s+(\d+)' | Select-Object -First 1); $gr = ($m | Select-String '^\s*Graph\s+(\d+)' | Select-Object -First 1)
    $st = Sh "grep -E 'VmRSS|RssAnon|RssFile|RssShmem' /proc/$p/status 2>/dev/null"
    function kb([string]$name) { if ($st -match "$name\:\s*(\d+)") { [long]$Matches[1] } else { -1 } }
    $av = Sh 'grep MemAvailable /proc/meminfo'
    [pscustomobject]@{
        Gl = if ($gl) { [long]$gl.Matches[0].Groups[1].Value } else { -1 }
        Graph = if ($gr) { [long]$gr.Matches[0].Groups[1].Value } else { -1 }
        Anon = kb 'RssAnon'; File = kb 'RssFile'; Shmem = kb 'RssShmem'
        Avail = if ($av -match 'MemAvailable:\s*(\d+)') { [long]$Matches[1] } else { -1 }
    }
}
