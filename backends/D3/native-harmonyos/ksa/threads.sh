# per-thread CPU ticks of the running app: "tid name utime+stime last_cpu" (MKW's mkw/threads.sh; two of these taken some
# seconds apart and diffed give each thread's load). On the phone:
#   hdc ... file send native-harmonyos/ksa/threads.sh /data/local/tmp/threads.sh
#   hdc ... shell "sh /data/local/tmp/threads.sh <bundle>"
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
