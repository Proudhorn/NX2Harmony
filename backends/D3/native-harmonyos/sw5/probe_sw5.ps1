# Samurai Warriors 5's single-capability probes Q1-Q5 on the phone in one go (docs/DESIGN-SW5.md section 10 P4, S19;
# ohos/sw5_probe.inc, sw5_probe_q1.inc, sw5_probe_q5.inc): no game data is needed or read. Each launch sends one new
# files/android/env-dev-<time>-probe.txt with SW5_PROBE and SW5_PROBE_RUN=<tag>-<time> (the runtime then runs the probes
# instead of the game, ohos/totk_napi.c; a run id runs once, so an env file left behind starts the game, not the probes),
# starts the app, waits for "end run=<id>" in files/android/probe/status.txt (or the process to go, or the time to run
# out), pulls what the probes wrote (and any *.tmp a killed process left, as tmp-<tag>-<name>), the runtime log and hilog,
# stops the app and deletes that env file, checking that it is gone:
#   A  q1 q2 q4   --ps command start  (Q1 phase a; Q2 sleeps; Q4 ETC2)                       up to 240 s
#   B  q1         --ps command start  (Q1 phase b: the same pipelines in a new process)      up to 120 s
#   C  q3         --ps command start  (memory: up to 3.2 GB of shared memory, a 6 GiB file;   up to 420 s
#                                      the system reclaims memory for it and may kill the
#                                      user's background apps, or the app itself, which is
#                                      why it goes on its own; the file is deleted after)
#   D  q5         --ps view game      (present cadence: the game page's window)              up to 150 s
#   D2 q5         as D with SW5_PROBE_Q5_GPU=0, only when D left no q5.json or one with an error (D's is kept as
#                 q5-D.json)
# Q1's two files are pulled after A and after B and checked: q1a.json phase a of A's run, q1b.json phase b of B's; before
# A every file in probe/ is deleted and the script stops if q1-state.txt is still there (A would run phase b).
# The results go to artifacts\runs\<Run> (default sw5-probe-<time>), then native-harmonyos\sw5\probe_sum_sw5.py writes
# summary.md / summary.json there and prints the summary. The app comes to the front for each launch: run it when nothing
# else uses the phone (the user's rule, docs/DESIGN-SW5.md section 10 P5). Nothing is left on the phone but files/android/
# probe/ (the results, q1-cache.bin): every env file this script sent is deleted, also when it stops on an error.
#   native-harmonyos\sw5\probe_sw5.ps1 [-Install <hap>] [-Run <name>] [-Skip q3,q5] [-Q3FileMB 6144] [-Extra 'K=V','K=V'] [-Q3Unsafe]
# -Extra lines go into every launch's env file (e.g. 'SW5_PROBE_Q1_N=100'). The runtime keeps Q3's own limits whatever
# they say (SW5_PROBE_Q3_MB at most 4096, SW5_PROBE_Q3_FLOOR_MB not under 1024); SW5_PROBE_Q3_UNSAFE=1, which lifts the
# second, is refused here unless -Q3Unsafe is given too.
#
# Offline self-test, no phone and no hdc at all (what tests/host/run_sw5_probe.py --fixture made on lavapipe):
#   native-harmonyos\sw5\probe_sw5.ps1 -SelfTest -From <results folder>
# runs the same flow against a stand-in hdc whose "phone" is a temporary folder and whose "app" answers each start with
# the results in -From, their run ids set to the launch's (and, once, a Q5 that dies with GPU work on, so the retry runs;
# a partial q3c.json.tmp; the backend's own fps lines in the Q5 log), then checks that every launch sent and deleted its
# env file, pulled its files, deleted the Q3 file, that Q1's phases were checked, and that the summary has its five
# sections and the backend's lines; then once more with a stand-in rm that leaves q1-state.txt: the script must stop
# before A.
param(
    [string]$Install = '',
    [string]$Run = '',
    [string]$Skip = '',
    [int]$Q3FileMB = 6144,
    [string[]]$Extra = @(),
    [switch]$Q3Unsafe,
    [switch]$SelfTest,
    [string]$From = ''
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\ohos_env.ps1"
if ($SelfTest) { $bundle = 'nx2h.u000000.sw5' }
if ($bundle -notmatch '\.sw5$') { throw "TOTK_OHOS_BUNDLE is $bundle; these are Samurai Warriors 5's probes (nx2h.u000000.sw5): set it (native-harmonyos\local.ohos.ps1)" }
foreach ($l in $Extra) {
    if ($l -notmatch '^[A-Za-z_][A-Za-z0-9_]*=') { throw "-Extra: not KEY=VALUE: '$l'" }
    if ($l -match '^SW5_PROBE_Q3_UNSAFE=' -and -not $Q3Unsafe) { throw "-Extra: $l lets Q3 take MemAvailable under 1 GB (the system then kills apps, maybe this one before it writes): add -Q3Unsafe if that is meant" }
    if ($l -match '^SW5_PROBE(_RUN)?=') { throw "-Extra: $l is the script's to set" }
}
$skipSet = @($Skip.Split(',') | ForEach-Object { $_.Trim().ToLower() } | Where-Object { $_ })
$real = "/data/app/el2/100/base/$bundle/haps/entry/files/android"
$sbox = '/data/storage/el2/base/haps/entry/files/android'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$script:Fake = $null
$script:sent = New-Object System.Collections.ArrayList
$script:log = New-Object System.Collections.ArrayList

# ---------------- the stand-in hdc (-SelfTest) ----------------
function FakePath([string]$p) {
    foreach ($pre in @($real, $sbox)) { if ($p.StartsWith($pre)) { return Join-Path $script:Fake.root ('android' + $p.Substring($pre.Length).Replace('/', '\')) } }
    return $null
}
function FakeEnv {
    $vars = @{}
    $dir = Join-Path $script:Fake.root 'android'
    $files = @(Get-ChildItem -LiteralPath $dir -Filter 'env-dev-*.txt' -File -ErrorAction SilentlyContinue | Sort-Object Name)
    foreach ($f in $files) {
        foreach ($line in [IO.File]::ReadAllLines($f.FullName)) { $i = $line.IndexOf('='); if ($i -gt 0) { $vars[$line.Substring(0, $i)] = $line.Substring($i + 1) } }
    }
    return $vars
}
function FakeCopy([string]$src, [string]$dir, [string]$runId) {   # a result as this launch's: its run id set
    $text = [IO.File]::ReadAllText($src) -replace '"run":\s*"[^"]*"', ('"run":"' + $runId + '"')
    [IO.File]::WriteAllText((Join-Path $dir (Split-Path $src -Leaf)), $text)
}
function FakeApp([string]$ps) {   # the app's start: what the runtime does with SW5_PROBE (ohos/sw5_probe.inc), from the fixture
    $vars = FakeEnv
    $probe = Join-Path $script:Fake.root 'android\probe'
    New-Item -ItemType Directory -Force $probe | Out-Null
    $list = @(); if ($vars['SW5_PROBE']) { $list = @($vars['SW5_PROBE'].Split(', ;'.ToCharArray()) | Where-Object { $_ }) }
    $runId = $vars['SW5_PROBE_RUN']
    $status = Join-Path $probe 'status.txt'
    $native = Join-Path $script:Fake.root 'android\totk-native.log'
    [IO.File]::WriteAllText($native, "[totk-ohos] start (stand-in)`n[sw5-probe] SW5_PROBE=$($vars['SW5_PROBE'])`n")
    [void]$script:Fake.starts.Add(@{ ps = $ps; probe = $vars['SW5_PROBE']; run = $runId; gpu = $vars['SW5_PROBE_Q5_GPU'] })
    if (-not $list) { $script:Fake.running = $true; return }   # the game would start: nothing for the probes
    [IO.File]::AppendAllText($status, "0.000 begin run=$runId probes=$($list -join ',')`n")
    foreach ($q in $list) {
        if ($q -eq 'q5' -and $ps -notmatch 'view game') { [IO.File]::AppendAllText($status, "0.001 q5 start`n"); continue }
        if ($q -eq 'q5' -and $vars['SW5_PROBE_Q5_GPU'] -ne '0' -and -not $script:Fake.q5died) {
            $script:Fake.q5died = $true; [IO.File]::AppendAllText($status, "0.001 q5 start`n"); $script:Fake.running = $false; return   # dies: no end line
        }
        [IO.File]::AppendAllText($status, "0.001 $q start`n")
        switch ($q) {
            'q1' {
                $state = Join-Path $probe 'q1-state.txt'
                if (Test-Path -LiteralPath $state) { FakeCopy (Join-Path $From 'q1b.json') $probe $runId; Move-Item -Force $state (Join-Path $probe 'q1-state.done.txt') }
                else { FakeCopy (Join-Path $From 'q1a.json') $probe $runId; [IO.File]::WriteAllText($state, "salt1=1 salt2=2 n=10`n"); [IO.File]::WriteAllBytes((Join-Path $probe 'q1-cache.bin'), [byte[]](1..32)) }
            }
            'q3' {
                foreach ($n in @('q3.json', 'q3a.json', 'q3b.json', 'q3c.json', 'q3a-progress.json', 'q3c-progress.json')) { if (Test-Path (Join-Path $From $n)) { FakeCopy (Join-Path $From $n) $probe $runId } }
                [IO.File]::WriteAllText((Join-Path $probe 'q3-file.bin'), 'x')
                [IO.File]::WriteAllText((Join-Path $probe 'q3c.json.tmp'), '{"probe":"q3c",')   # a part a killed process would leave
            }
            default { FakeCopy (Join-Path $From "$q.json") $probe $runId; if ($q -eq 'q2' -and (Test-Path (Join-Path $From 'q2-samples.csv'))) { Copy-Item (Join-Path $From 'q2-samples.csv') $probe } }
        }
        if ($q -eq 'q5') { [IO.File]::AppendAllText($native, "[nvn-vk] frame 300: 29.9 fps over the last 300, 0 draws`n[nvn-vk] window: 290 frames shown, 0 not shown (all buffers busy)`n") }
        [IO.File]::AppendAllText($status, "0.002 $q end rc=0 0.1 s`n")
    }
    [IO.File]::AppendAllText($status, "0.003 end run=$runId`n")
    $script:Fake.running = $true
}
function FakeHdc([string[]]$A) {
    [void]$script:log.Add(($A -join ' '))
    if ($A[0] -eq 'install') { return 'install bundle successfully.' }
    if ($A[0] -eq 'file') {
        $remote = if ($A[1] -eq 'send') { $A[5] } else { $A[4] }
        $local = if ($A[1] -eq 'send') { $A[4] } else { $A[5] }
        $fp = FakePath $remote
        if (-not $fp) { return "[Fail] stand-in: path outside the app: $remote" }
        if ($A[1] -eq 'send') { New-Item -ItemType Directory -Force (Split-Path $fp) | Out-Null; Copy-Item -LiteralPath $local $fp; return 'FileTransfer finish' }
        if (-not (Test-Path -LiteralPath $fp)) { return "[Fail]Error opening file: no such file or directory, path:$remote" }
        Copy-Item -LiteralPath $fp $local; return 'FileTransfer finish'
    }
    if ($A[0] -ne 'shell') { return "stand-in: unknown $($A -join ' ')" }
    $c = $A[1]
    if ($c -match '^bm dump -n ') { return '{"bundleName": "' + $bundle + '"}' }
    if ($c -match '^aa force-stop ') { $script:Fake.running = $false; return 'force stop process successfully.' }
    if ($c -match '^aa start .*--ps (command start|view game)') { FakeApp $Matches[0]; return 'start ability successfully.' }
    if ($c -match '^aa start ') { New-Item -ItemType Directory -Force (Join-Path $script:Fake.root 'android') | Out-Null; $script:Fake.running = $true; return 'start ability successfully.' }
    if ($c -match '^pidof ') { if ($script:Fake.running) { return '4242' } else { return '' } }
    if ($c -match '^hilog -r') { return '' }
    if ($c -match '^hilog -x') { return 'stand-in hilog' }
    if ($c -match '^ls -d (\S+)') { $fp = FakePath $Matches[1]; if ($fp -and (Test-Path -LiteralPath $fp)) { return $Matches[1] } else { return '' } }
    if ($c -match '^ls (\S+)') {
        $fp = FakePath $Matches[1]; if (-not ($fp -and (Test-Path -LiteralPath $fp))) { return '' }
        return (@(Get-ChildItem -LiteralPath $fp | ForEach-Object { $_.Name }) -join "`n")
    }
    if ($c -match '^cat (\S+)') { $fp = FakePath $Matches[1]; if ($fp -and (Test-Path -LiteralPath $fp)) { return [IO.File]::ReadAllText($fp) } else { return '' } }
    if ($c -match '^grep -l SW5_PROBE= (\S+)') {
        $fp = FakePath $Matches[1]; $dir = Split-Path $fp; $pat = Split-Path $fp -Leaf
        return (@(Get-ChildItem -LiteralPath $dir -Filter $pat -File -ErrorAction SilentlyContinue | Where-Object { (Get-Content -Raw $_.FullName) -match 'SW5_PROBE=' } | ForEach-Object { $_.Name }) -join "`n")
    }
    if ($c -match '^rm -f (.+)$') {
        foreach ($p in $Matches[1].Split(' ')) {
            if (-not $p) { continue }
            $fp = FakePath $p; if (-not $fp) { continue }
            $dir = Split-Path $fp; $leaf = Split-Path $fp -Leaf
            if (Test-Path -LiteralPath $dir) { Get-ChildItem -LiteralPath $dir -Filter $leaf -File -ErrorAction SilentlyContinue | Where-Object { -not ($script:Fake.rmBroken -and $_.Name -eq 'q1-state.txt') } | Remove-Item -Force }
        }
        return ''
    }
    return "stand-in: unknown shell $c"
}

# ---------------- hdc ----------------
function Hdc {
    if ($script:Fake) { return (FakeHdc $args) }
    return ((& $hdc @d @args 2>&1) | Out-String)
}
function Shell([string]$c) { return ("" + (Hdc shell $c)).Trim() }

function Pull([string]$remote, [string]$local) {
    $r = "" + (Hdc file recv -b $bundle $remote $local)
    return (Test-Path -LiteralPath $local)
}

function Launch([string]$tag, [string]$probes, [string[]]$more, [string]$view, [int]$timeout, [string[]]$want) {
    $runId = "$tag-$stamp"
    $null = Shell "aa force-stop $bundle"
    $null = Shell "rm -f $real/totk-native.log $real/probe/status.txt $real/probe/*.tmp"   # an earlier launch pulled its own
    $null = Shell "hilog -r"
    $envName = "env-dev-$(Get-Date -Format 'yyyyMMddHHmmssfff')-probe-$tag.txt"
    $lines = @("SW5_PROBE=$probes", "SW5_PROBE_RUN=$runId") + $Extra + $more
    $tmp = Join-Path ([IO.Path]::GetTempPath()) $envName
    [IO.File]::WriteAllText($tmp, (($lines -join "`n") + "`n"))   # UTF-8 without BOM, LF
    $null = Hdc file send -b $bundle $tmp "$sbox/$envName"
    Remove-Item -LiteralPath $tmp
    [void]$script:sent.Add($envName)
    try {
        $ps = if ($view) { '--ps view game' } else { '--ps command start' }
        $r = Shell "aa start -b $bundle -a EntryAbility $ps"
        if ($r -notmatch 'success') { throw "aa start ($tag): $r" }
        $t0 = Get-Date; $seen = ''; $state = 'timeout'
        while (((Get-Date) - $t0).TotalSeconds -lt $timeout) {
            if (-not $script:Fake) { Start-Sleep -Seconds 2 }
            $st = Shell "cat $real/probe/status.txt 2>/dev/null"
            if ($st -match ('end run=' + [regex]::Escape($runId))) { $state = 'done'; break }
            $p = (Shell "pidof $bundle")
            if ($p) { $seen = $p }
            elseif ($seen -or ((Get-Date) - $t0).TotalSeconds -gt 20 -or $script:Fake) { $state = 'gone'; break }   # never seen in 20 s, or seen and gone
        }
        $null = Pull "$sbox/probe/status.txt" (Join-Path $out "status-$tag.txt")
        foreach ($f in $want) { $null = Pull "$sbox/probe/$f" (Join-Path $out $f) }
        foreach ($n in @(("" + (Shell "ls $real/probe 2>/dev/null")) -split '\s+' | Where-Object { $_ -like '*.tmp' })) {   # a part a killed process left
            $null = Pull "$sbox/probe/$n" (Join-Path $out "tmp-$tag-$n")
        }
        $null = Pull "$sbox/totk-native.log" (Join-Path $out "totk-native-$tag.log")
        $hl = Shell "hilog -x"
        [IO.File]::WriteAllText((Join-Path $out "hilog-$tag.txt"), $hl)
        $got = @($want | Where-Object { Test-Path -LiteralPath (Join-Path $out $_) })
        $miss = @($want | Where-Object { $got -notcontains $_ -and $_ -notmatch '^q1[ab]\.json$' })   # Q1's two: CheckQ1 says
        $line = "$tag ($probes): $state after $([int]((Get-Date) - $t0).TotalSeconds) s; pulled $($got -join ', ')$(if ($miss) { '; missing ' + ($miss -join ', ') })"
        [IO.File]::AppendAllText((Join-Path $out 'launches.txt'), "$line`n")
        Write-Host $line
        return $state
    } finally {
        $null = Shell "aa force-stop $bundle"
        if (-not (RemoveChecked "$real/$envName")) { Note "WARNING ENV LEFT: $real/$envName is still on the phone (its run id $runId ran, so the game starts as usual, not the probes; delete it with hdc when the phone is back)" }
    }
}
function Note([string]$line) { [IO.File]::AppendAllText((Join-Path $out 'launches.txt'), "$line`n"); Write-Warning $line }
function RemoveChecked([string]$path) {   # rm, then ls: $true once it is gone
    for ($i = 0; $i -lt 3; $i++) {
        $null = Shell "rm -f $path"
        if ((Shell "ls $path 2>/dev/null") -eq '') { return $true }
        if (-not $script:Fake) { Start-Sleep -Seconds 1 }
    }
    return $false
}
function JsonOf([string]$path) { if (Test-Path -LiteralPath $path) { try { return ([IO.File]::ReadAllText($path) | ConvertFrom-Json) } catch { return $null } } return $null }
function CheckQ1 {   # q1a.json phase a written by A, q1b.json phase b written by B (a q1-state.txt left over would swap them)
    $msgs = @()
    foreach ($w in @(@('q1a.json', 'a', "A-$stamp"), @('q1b.json', 'b', "B-$stamp"))) {
        $j = JsonOf (Join-Path $out $w[0])
        if (-not $j) { $msgs += "no $($w[0])" }
        elseif ($j.phase -ne $w[1] -or $j.run -ne $w[2]) { $msgs += "$($w[0]) is phase $($j.phase) of run $($j.run), not phase $($w[1]) of $($w[2])" }
    }
    if ($msgs) { Note ("WARNING Q1 phases: " + ($msgs -join '; ')) }
    else { [IO.File]::AppendAllText((Join-Path $out 'launches.txt'), "q1: phase a from A-$stamp, phase b from B-$stamp`n") }
}

function Main {
    if ($Install) { (Hdc install -r $Install).Trim().Split("`n")[0] }
    if ((Shell "bm dump -n $bundle") -notmatch 'bundleName') { throw "$bundle is not installed on the phone" }
    New-Item -ItemType Directory -Force $out | Out-Null
    if ((Shell "ls -d $real") -eq '') {   # the launcher page makes files/android (pages/Launcher.ets checkData); hdc cannot
        $null = Shell "aa start -b $bundle -a EntryAbility"
        if (-not $script:Fake) { Start-Sleep -Seconds 4 }
        $null = Shell "aa force-stop $bundle"
        if ((Shell "ls -d $real") -eq '') { throw "no $real after opening the app once" }
    }
    $null = Shell "rm -f $real/probe/*"   # Q1 starts at phase a; no results of an earlier run
    $left = @(("" + (Shell "ls $real/probe 2>/dev/null")) -split '\s+' | Where-Object { $_ })
    if ($left -contains 'q1-state.txt') { throw "$real/probe/q1-state.txt is still on the phone after rm: launch A would run Q1's phase b; delete it by hand" }
    $null = Launch 'A' 'q1,q2,q4' @() '' 240 @('q1a.json', 'q1b.json', 'q2.json', 'q2-samples.csv', 'q4.json', 'q1-cache.bin')
    $null = Launch 'B' 'q1' @() '' 120 @('q1a.json', 'q1b.json')
    CheckQ1
    if ($skipSet -notcontains 'q3') {
        $null = Launch 'C' 'q3' @("SW5_PROBE_Q3_FILE_MB=$Q3FileMB") '' 420 @('q3.json', 'q3a.json', 'q3b.json', 'q3c.json', 'q3a-progress.json', 'q3c-progress.json')
        if (-not (RemoveChecked "$real/probe/q3-file.bin")) { Note "WARNING Q3 FILE LEFT: $real/probe/q3-file.bin (up to 6 GiB) is still on the phone" }   # also when the system killed the app in Q3
    }
    if ($skipSet -notcontains 'q5') {
        $null = Launch 'D' 'q5' @() 'game' 150 @('q5.json', 'q5-progress.json')
        $q5 = Join-Path $out 'q5.json'; $j = JsonOf $q5
        if (-not $j -or $j.error) {
            Write-Host "q5 left $(if ($j) { "an error ($($j.error))" } else { 'no result' }) with GPU work on: again without it (SW5_PROBE_Q5_GPU=0); D's files kept as q5-D.json, q5-progress-D.json"
            foreach ($n in @('q5', 'q5-progress')) { $f = Join-Path $out "$n.json"; if (Test-Path -LiteralPath $f) { Move-Item -Force -LiteralPath $f (Join-Path $out "$n-D.json") } }
            $null = Shell "rm -f $real/probe/q5.json $real/probe/q5-progress.json"   # D's, or D2's pull could take them for its own
            $null = Launch 'D2' 'q5' @('SW5_PROBE_Q5_GPU=0') 'game' 150 @('q5.json', 'q5-progress.json')
        }
    }
    $left = Shell "grep -l SW5_PROBE= $real/env-dev-*.txt 2>/dev/null"
    if ($left) { Note "WARNING ENV LEFT: env files on the phone still naming SW5_PROBE: $left (their run ids ran: the game starts as usual, not the probes; delete them)" }
}

if ($SelfTest) {
    if (-not $From -or -not (Test-Path -LiteralPath (Join-Path $From 'q1a.json'))) { throw "-SelfTest needs -From <a results folder with q1a.json ... q5.json> (tests/host/run_sw5_probe.py --fixture)" }
    $From = (Resolve-Path -LiteralPath $From).Path
    $root = Join-Path ([IO.Path]::GetTempPath()) "sw5-probe-selftest-$stamp"
    $script:Fake = @{ root = $root; running = $false; q5died = $false; starts = (New-Object System.Collections.ArrayList) }
    $out = Join-Path $root 'pulled'
    $fails = 0
    function Check([bool]$ok, [string]$text) { if ($ok) { "PASS $text" } else { "FAIL $text"; $script:fails++ } }
    Main
    $starts = $script:Fake.starts
    Check ($starts.Count -eq 5) "five starts of the app with the probes' env: A, B, C, D, D2 ($($starts.Count))"
    $probeStarts = @($starts | Where-Object { $_.probe })
    Check (($probeStarts | ForEach-Object { $_.probe }) -join ' ' -eq 'q1,q2,q4 q1 q3 q5 q5') "the probes of each launch: $(($probeStarts | ForEach-Object { $_.probe }) -join ' / ')"
    Check (@($probeStarts | Where-Object { $_.probe -eq 'q5' -and $_.ps -match 'view game' }).Count -eq 2) "q5 starts with the game page (--ps view game)"
    Check ($probeStarts[4].gpu -eq '0' -and $probeStarts[3].gpu -ne '0') "D2 retried q5 without GPU work after D left nothing"
    $ids = @($probeStarts | ForEach-Object { $_.run } | Select-Object -Unique)
    Check ($ids.Count -eq 5) "every launch has a run id of its own ($($ids -join ', '))"
    $envLeft = @(Get-ChildItem -LiteralPath (Join-Path $root 'android') -Filter 'env-dev-*.txt' -File -ErrorAction SilentlyContinue)
    Check ($script:sent.Count -eq 5 -and $envLeft.Count -eq 0) "five env files sent, none left on the phone ($($envLeft.Count))"
    Check (-not (Test-Path -LiteralPath (Join-Path $root 'android\probe\q3-file.bin'))) "the Q3 file deleted"
    foreach ($f in @('q1a.json', 'q1b.json', 'q2.json', 'q3.json', 'q3a.json', 'q3b.json', 'q3c.json', 'q4.json', 'q5.json', 'status-A.txt', 'status-B.txt', 'status-C.txt',
                     'status-D2.txt', 'totk-native-A.log', 'totk-native-D2.log', 'hilog-C.txt', 'launches.txt', 'tmp-C-q3c.json.tmp')) {
        Check (Test-Path -LiteralPath (Join-Path $out $f)) "pulled $f"
    }
    Check (-not (Test-Path -LiteralPath (Join-Path $out 'tmp-D-q3c.json.tmp'))) "a .tmp pulled once, by the launch that left it"
    $lt = [IO.File]::ReadAllText((Join-Path $out 'launches.txt'))
    Check ($lt -match 'D \(q5\): gone' -and $lt -match 'D2 \(q5\): done' -and $lt -match 'A \(q1,q2,q4\): done') "launches.txt: D gone, D2 and A done"
    Check ($lt -match "q1: phase a from A-$stamp, phase b from B-$stamp" -and $lt -notmatch 'WARNING') "Q1's phases checked: phase a from A, phase b from B; no warnings"
    $py = & python "$PSScriptRoot\probe_sum_sw5.py" $out --json-only 2>&1 | Out-String
    $sumRc = $LASTEXITCODE
    $md = if (Test-Path (Join-Path $out 'summary.md')) { [IO.File]::ReadAllText((Join-Path $out 'summary.md')) } else { '' }
    $secs = @(1..5 | Where-Object { $md -match "## Q$_ " })
    Check ($sumRc -eq 0 -and $secs.Count -eq 5) "probe_sum_sw5.py: exit $sumRc, sections Q$($secs -join ' Q')"
    if ($sumRc) { $py }
    $sum = JsonOf (Join-Path $out 'summary.json')
    $bl = @(if ($sum -and $sum.q5.backend_lines) { $sum.q5.backend_lines })
    Check ($bl.Count -eq 2 -and $bl[0] -match 'fps over the last 300') "summary.json: the backend's two lines from totk-native-D2.log ($($bl.Count))"
    Check ($sum -and @($sum.unfinished) -contains 'tmp-C-q3c.json.tmp') "summary.json: the unfinished q3c.json.tmp listed"
    # once more with an rm that leaves q1-state.txt: the script stops before A
    $root2 = Join-Path ([IO.Path]::GetTempPath()) "sw5-probe-selftest-$stamp-rm"
    $script:Fake = @{ root = $root2; running = $false; q5died = $false; rmBroken = $true; starts = (New-Object System.Collections.ArrayList) }
    New-Item -ItemType Directory -Force (Join-Path $root2 'android\probe') | Out-Null
    [IO.File]::WriteAllText((Join-Path $root2 'android\probe\q1-state.txt'), "salt1=1 salt2=2 n=10`n")
    $out = Join-Path $root2 'pulled'
    $stopped = ''
    try { Main } catch { $stopped = "$_" }
    Check ($stopped -match 'q1-state.txt is still on the phone' -and $script:Fake.starts.Count -eq 0) "an rm that leaves q1-state.txt: stopped before A ($(if ($stopped) { $stopped.Substring(0, [Math]::Min(60, $stopped.Length)) } else { 'not stopped' }))"
    Remove-Item -Recurse -Force $root2
    "($($script:log.Count) hdc calls, all to the stand-in)"
    Remove-Item -Recurse -Force $root
    "$(if ($fails) { "$fails failed" } else { 'all passed' }) (offline: the stand-in hdc, nothing sent to a phone)"
    if ($fails) { exit 1 }
    exit 0
}

$name = if ($Run) { $Run } else { "sw5-probe-$stamp" }
$out = Join-Path $runs $name
try {
    Main
} finally {
    foreach ($e in $script:sent) { $null = Shell "rm -f $real/$e" }   # once more, in case a launch stopped before its own
    $null = Shell "aa force-stop $bundle"
}
& python "$PSScriptRoot\probe_sum_sw5.py" $out
"results: $out"
