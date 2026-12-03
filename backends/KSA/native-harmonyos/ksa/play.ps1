# Drive the running game through the shell's on-screen keys with the system's touch injector (MKW's mkw/play.ps1):
# uinput -T moves up to three fingers at once and keeps them down (-k, at most 60 s), so a key can be held while the
# stick is pushed. The key centres are read from the shell's own source on every run, so they follow its layout: each
# KeySpec's centre (fractions of the game area) times -Panel (the game area in pixels, default the whole 2848x1320
# landscape panel), the key named by its button bit (KeySpec's mask: A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT
# L3 R3; a key holding two buttons is named A_B).
#   -Layout custom    the default, the Kirby layout (setting touch_layout = custom): common/GameProfile.ets ACTION_KEYS,
#                     A B X Y L R MINUS PLUS
#   -Layout standard  the standard pad (touch_layout = standard): components/Controls/StandardKeys.ets, every button
# The left stick is PhoneControls.ets's in both. Give the layout the phone shows (the setting, or the game menu's key
# layout switch). -At replaces single keys, -Stick / -Push the left stick. The shell would move a key that crossed the area's
# edge back inside (PhoneControls.ets x / y); none of the current keys is that close. Check them on a screenshot
# (sh.ps1 -Shot) when the panel differs.
#   native-harmonyos\ksa\play.ps1 -Seq 'A,WAIT2,A,B'       taps (each key held -Hold ms, -Gap s after it)
#   native-harmonyos\ksa\play.ps1 -Seq 'HOLDA:2,SR1.5,X+Y' HOLD<key>:<s> holds a key; SU / SD / SL / SR push the left stick
#                                                          briefly, or for <s> seconds (SR1.5); X+Y presses keys together;
#                                                          WAIT<s> pauses
#   native-harmonyos\ksa\play.ps1 -Seq 'UP,ZR' -Layout standard
#   native-harmonyos\ksa\play.ps1 -Preset Continue -Run ksa-play1 -Shot map
#     NewGame   a fresh save: opening movie (46 s), A, A (File 1), about a minute of A every 1.5 s through the update
#               notices and the Dream Friends pages, then the second movie (84 s) and the map
#     Continue  a save past that: the title about 15 s after boot, A (7 s), A (12 s), four A, A closes the world card,
#               the stick right for 1.5 s reaches Green Gardens, A enters it
#     (nxnative's Kirby notes, dm/games/01007E3006DDA000/README.md:47-48; in a stage A jumps and floats, B attacks and
#     inhales, X throws a Friend Heart)
#   -At @{A = '2606,924'; B = @(2278, 1122)}   -Stick '427,1043' -Push 150   -Panel '2848,1320'
#   -Shot <name>: a screenshot after the sequence into artifacts\runs\<Run>\<name>.jpeg
param([string]$Seq = '', [ValidateSet('', 'NewGame', 'Continue')][string]$Preset = '', [double]$Gap = 1.0, [int]$Hold = 150,
      [ValidateSet('custom', 'standard')][string]$Layout = 'custom', [string]$Panel = '2848,1320',
      [hashtable]$At = @{}, [string]$Stick = '', [int]$Push = 150, [string]$Run = 'ksa-play', [string]$Shot = '')
. "$PSScriptRoot\..\ohos_env.ps1"
function Point($v) {
    $q = @(if ($v -is [string]) { $v.Split(',') } else { $v }) | ForEach-Object { [int]"$_".Trim() }
    if ($q.Count -ne 2) { throw "a key centre is 'x,y': $v" }
    , $q
}
$area = Point $Panel
$ets = Join-Path $port 'entry\src\main\ets'
$button = @{ 1 = 'A'; 2 = 'B'; 4 = 'X'; 8 = 'Y'; 16 = 'L3'; 32 = 'R3'; 64 = 'L'; 128 = 'R'; 256 = 'ZL'; 512 = 'ZR'
             1024 = 'PLUS'; 2048 = 'MINUS'; 4096 = 'LEFT'; 8192 = 'UP'; 16384 = 'RIGHT'; 32768 = 'DOWN' }   # nn::hid
function Read-Layout([string]$file, [string]$array) {
    # new KeySpec(label, icon, mask, x, y, ...) in the array's body (KeySpec.ets); x, y: the centre as fractions
    if (-not (Test-Path -LiteralPath $file)) { throw "no $file to read the $Layout layout from: give the keys with -At" }
    $m = [regex]::Match([IO.File]::ReadAllText($file), "export const $array\s*:\s*KeySpec\[\]\s*=\s*\[([\s\S]*?)\];")
    if (-not $m.Success) { throw "no $array in $file" }
    $body = $m.Groups[1].Value -replace '(?m)^\s*//.*$', ''
    $found = @{}
    foreach ($s in [regex]::Matches($body, "new KeySpec\(\s*'[^']*'\s*,\s*'[^']*'\s*,\s*(\d+)\s*,\s*([\d.]+)\s*,\s*([\d.]+)")) {
        $mask = [int]$s.Groups[1].Value
        $name = @($button.Keys | Sort-Object | Where-Object { $mask -band $_ } | ForEach-Object { $button[$_] }) -join '_'
        if ($name) { $found[$name] = @([int][math]::Round([double]$s.Groups[2].Value * $area[0]), [int][math]::Round([double]$s.Groups[3].Value * $area[1])) }
    }
    if (-not $found.Count) { throw "no KeySpec read from $array in $file" }
    $found
}
if ($Layout -eq 'standard') { $keys = Read-Layout (Join-Path $ets 'components\Controls\StandardKeys.ets') 'STANDARD_KEYS' }
else { $keys = Read-Layout (Join-Path $ets 'common\GameProfile.ets') 'ACTION_KEYS' }
foreach ($k in 'U=UP', 'D=DOWN', 'LT=LEFT', 'RT=RIGHT') { $a, $b = $k.Split('='); if ($keys.ContainsKey($b)) { $keys[$a] = $keys[$b] } }
foreach ($k in $At.Keys) { $keys["$k".ToUpper()] = Point $At[$k] }
if ($Stick) { $centre = Point $Stick }
else {   # TouchStick side 0's .position({ x: this.x(<fx>, ...), y: this.y(<fy>, ...) })
    $pc = Join-Path $ets 'components\Controls\PhoneControls.ets'
    if (-not (Test-Path -LiteralPath $pc)) { throw "no $pc to read the left stick from: give -Stick x,y" }
    # y is a number, or 'this.standard ? <standard pad> : <the game's own layout>'
    $sm = [regex]::Match([IO.File]::ReadAllText($pc), 'TouchStick\(\{\s*side:\s*0\b[\s\S]*?\.position\(\{\s*x:\s*this\.x\(([\d.]+)[\s\S]*?y:\s*this\.y\((?:this\.standard\s*\?\s*([\d.]+)\s*:\s*)?([\d.]+)')
    if (-not $sm.Success) { throw "no left stick position in ${pc}: give -Stick x,y" }
    $fy = if ($Layout -eq 'standard' -and $sm.Groups[2].Success) { $sm.Groups[2].Value } else { $sm.Groups[3].Value }
    $centre = @([int][math]::Round([double]$sm.Groups[1].Value * $area[0]), [int][math]::Round([double]$fy * $area[1]))
}
if ($Preset) {
    if (-not $PSBoundParameters.ContainsKey('Gap')) { $Gap = 0 }   # the presets carry their own waits
    $Seq = switch ($Preset) {
        'NewGame' { 'WAIT50,A,WAIT2,A,WAIT3,' + ((1..40 | ForEach-Object { 'A,WAIT1.5' }) -join ',') + ',WAIT90' }
        'Continue' { 'WAIT15,A,WAIT7,A,WAIT12,A,WAIT1.5,A,WAIT1.5,A,WAIT1.5,A,WAIT1.5,A,WAIT2,SR1.5,WAIT1,A' }
    }
}
if (-not $Seq) { throw 'usage: play.ps1 -Seq <keys> | -Preset NewGame|Continue [-Layout custom|standard]' }
function Fingers([int]$ms, [object[]]$moves) {
    # moves: @(x1, y1, x2, y2) per finger; each finger goes there in 120 ms and stays $ms
    $spec = ($moves | ForEach-Object { $_ -join ' ' }) -join ' '
    $null = & $hdc @d shell "uinput -T -m $spec -k $ms 120"
}
function Tap([string]$name) {
    $p = $keys[$name]
    if (-not $p) { throw "no key $name in the $Layout layout (it has $(@($keys.Keys | Sort-Object) -join ' '); -Layout standard has every button, -At adds one)" }
    , @($p[0], $p[1], $p[0], $p[1])
}
foreach ($k in $Seq.Split(',')) {
    $k = $k.Trim().ToUpper(); if (-not $k) { continue }
    if ($k -match '^WAIT(\d+(\.\d+)?)$') { Start-Sleep -Seconds ([double]$Matches[1]); continue }
    if ($k -match '^S([UDLR])(\d+(\.\d+)?)?$') {
        $dir = @{ 'U' = @(0, -1); 'D' = @(0, 1); 'L' = @(-1, 0); 'R' = @(1, 0) }[$Matches[1]]
        $ms = if ($Matches[2]) { [int]([double]$Matches[2] * 1000) } else { 250 }
        Fingers $ms @(, @($centre[0], $centre[1], ($centre[0] + $Push * $dir[0]), ($centre[1] + $Push * $dir[1])))
        "$k"; Start-Sleep -Seconds $Gap; continue
    }
    if ($k -match '^HOLD([A-Z0-9_]+):(\d+(\.\d+)?)$') {
        Fingers ([int]([double]$Matches[2] * 1000)) @(, (Tap $Matches[1]))
        "$k"; Start-Sleep -Seconds $Gap; continue
    }
    if ($k.Contains('+')) {   # a chord: up to three keys held together, e.g. L+R
        $moves = @($k.Split('+') | ForEach-Object { , (Tap $_) })
        if ($moves.Count -gt 3) { throw "at most three keys at once: $k" }
        Fingers ([math]::Max($Hold, 300)) $moves
        "$k"; Start-Sleep -Seconds $Gap; continue
    }
    Fingers $Hold @(, (Tap $k))
    "$k"; Start-Sleep -Seconds $Gap
}
if ($Shot) {
    $dir = Join-Path $runs $Run; New-Item -ItemType Directory -Force $dir | Out-Null
    $null = & $hdc @d shell "snapshot_display -f /data/local/tmp/ksa-$Shot.jpeg"
    $null = & $hdc @d file recv "/data/local/tmp/ksa-$Shot.jpeg" (Join-Path $dir "$Shot.jpeg")
    "shot: $(Join-Path $dir "$Shot.jpeg")"
}
