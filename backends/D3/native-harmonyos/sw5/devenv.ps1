# Send diagnostics environment lines to the phone for the next start, as a new files/android/env-dev-<time>.txt (the app
# reads every env-dev-*.txt in name order, a later one winning, ohos/totk_napi.c; a file hdc rewrites is not seen by the
# app at once, so every call writes a new name). Kirby's ksa\devenv.ps1, plus -List and -Remove (ARC:683: env files go
# once their run is over; boot.ps1 -Env removes its own). KEY= sets the variable empty, which is not removing it:
# load_env_file calls setenv with the empty value, so a reader that checks only whether it is set still sees it, and the
# defaults the app sets only for an unset variable (setenv(..., 0) after the env files) then do not apply. To really
# remove a setting, remove the file that sent it (-Remove <name>) and start the app again.
#   native-harmonyos\sw5\devenv.ps1 'TOTK_OHOS_PSO_STATS=1' 'TOTK_MEM_LOG=1'
#   native-harmonyos\sw5\devenv.ps1 -List                 the env-dev files on the phone, with their lines
#   native-harmonyos\sw5\devenv.ps1 -Remove <name> | all  delete one env-dev file, or every env-dev-*.txt and env-dev.txt
[CmdletBinding(PositionalBinding = $false)]   # the KEY=VALUE lines are the only positional arguments
param([switch]$List, [string]$Remove = '', [Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Lines)
. "$PSScriptRoot\sw5_env.ps1"
$dir = "$real/android"
if ($List) {
    $names = @((Sh "ls $dir") -split "`r?`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^env-dev.*\.txt$' } | Sort-Object)
    if (-not $names.Count) { "no env-dev files on the phone for $bundle" }
    foreach ($n in $names) { "${n}:"; (Sh "cat $dir/$n") -split "`r?`n" | ForEach-Object { "  $_" } }
    return
}
if ($Remove) {
    if ($Remove -eq 'all') { $null = Sh "rm -f $dir/env-dev-*.txt $dir/env-dev.txt"; "removed every env-dev file of $bundle"; return }
    if ($Remove -notmatch '^env-dev[A-Za-z0-9._-]*\.txt$') { throw "-Remove: an env-dev*.txt name (see -List), or all: '$Remove'" }
    $null = Sh "rm -f $dir/$Remove"
    if ((Sh "stat -c %s $dir/$Remove 2>/dev/null") -match '^\d+$') { throw "$Remove is still on the phone" }
    "removed $Remove"; return
}
if (-not $Lines) { throw "usage: devenv.ps1 'KEY=VALUE' ['KEY=' sets it empty] ... | -List | -Remove <name>|all" }
foreach ($l in $Lines) { if ($l -notmatch '^[A-Za-z_][A-Za-z0-9_]*=') { throw "not KEY=VALUE: '$l'" } }
$name = "env-dev-$(Get-Date -Format 'yyyyMMddHHmmssfff').txt"
$tmp = Join-Path $env:TEMP $name
[IO.File]::WriteAllText($tmp, (($Lines -join "`n") + "`n"))   # UTF-8 without BOM, LF
Invoke-Hdc ($d + @('file', 'send', '-b', $bundle, $tmp, "$view/android/$name")) -Merge | Select-Object -Last 1
Remove-Item $tmp
"$name`: $($Lines -join ' ')"
