# per-thread CPU ticks of the running app: "tid name utime+stime last_cpu" (race.ps1 diffs two of these)
p=$(pidof "$1")
[ -n "$p" ] || exit 0
echo "pid $p"
cd /proc/$p/task || exit 1
for t in *; do
  read -r line < $t/stat 2>/dev/null || continue
  read -r name < $t/comm 2>/dev/null || name=?
  rest=${line#*) }
  set -- $rest
  shift 11; ut=$1; st=$2; shift 25; cpu=$1
  echo "$t ${name// /_} $((ut+st)) $cpu"
done
