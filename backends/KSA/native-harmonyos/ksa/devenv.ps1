# Send diagnostics environment lines to the device for the next start, as a new files/android/env-dev-<time>.txt (the app
# reads every env-dev-*.txt in name order, a later one winning, ohos/totk_napi.c; a file hdc rewrites is not seen by the
# app at once, so every call writes a new name). KEY= sets the variable empty, which is not removing it: load_env_file
# calls setenv with the empty value, so a reader that checks only whether it is set still sees it, and the defaults the
# app sets only for an unset variable (setenv(..., 0) after the env files, e.g. TOTK_PROFILE_DIR) then do not apply.
# The files stay until deleted, so to really remove a setting delete the file that sent it (the name this script prints)
# and start the app again:
#   native-harmonyos\ksa\sh.ps1 -Cmd "ls /data/app/el2/100/base/<bundle>/haps/entry/files/android"
#   native-harmonyos\ksa\sh.ps1 -Cmd "rm /data/app/el2/100/base/<bundle>/haps/entry/files/android/env-dev-<time>.txt"
# From LZA's za/devenv.ps1; the name has milliseconds, so two calls in one second do not overwrite each other.
#   native-harmonyos\ksa\devenv.ps1 'TOTK_VK_PASS_DUMP=2600,0' 'TOTK_LOG_SVC='
param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Lines)
. "$PSScriptRoot\..\ohos_env.ps1"
if (-not $Lines) { throw "usage: devenv.ps1 'KEY=VALUE' ['KEY=' sets it empty] ..." }
foreach ($l in $Lines) { if ($l -notmatch '^[A-Za-z_][A-Za-z0-9_]*=') { throw "not KEY=VALUE: '$l'" } }
$name = "env-dev-$(Get-Date -Format 'yyyyMMddHHmmssfff').txt"
$tmp = Join-Path $env:TEMP $name
[IO.File]::WriteAllText($tmp, (($Lines -join "`n") + "`n"))   # UTF-8 without BOM, LF
& $hdc @d file send -b $bundle $tmp "/data/storage/el2/base/haps/entry/files/android/$name" | Select-Object -Last 1
Remove-Item $tmp
"$name`: $($Lines -join ' ')"
