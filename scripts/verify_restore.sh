#!/usr/bin/env bash
# scripts/verify_restore.sh: does headroomd leave every process as it found it?
#
#   sudo scripts/verify_restore.sh [seconds per part, default 20]
#
# Starts processes of all kinds, notes the settings of every thread on the machine, lets the daemon
# work, stops it and compares:
#   part 1: the daemon is ended with SIGTERM and has to clean up by itself;
#   part 2: the daemon is killed with SIGKILL, and "headroomd --restore" has to clean up.
# The daemon must really have changed something in between, otherwise the test would prove nothing.

set -u
cd "$(dirname "$0")/.." || exit 1
seconds=${1:-20}
daemon=build/headroomd
group=/sys/fs/cgroup/headroom
tmp=$(mktemp -d)
started=()
units=()
failures=0

if [ "$(id -u)" -ne 0 ]; then
    echo "run it with sudo: only root may raise priorities and use cgroups" >&2
    exit 2
fi
if [ ! -x $daemon ] || [ ! -x build/stressgen ] || [ ! -x build/latprobe ]; then
    echo "run make first" >&2
    exit 2
fi
if pgrep -x headroomd >/dev/null; then
    echo "headroomd is already running: stop it first" >&2
    exit 2
fi

clean_up() {
    local pid unit
    for pid in "${started[@]}"; do kill "$pid" 2>/dev/null; done
    for unit in "${units[@]}"; do systemctl stop "$unit" 2>/dev/null; done
    rm -rf "$tmp"
}
trap clean_up EXIT

check() { # check "what" command...: the command must succeed
    local what=$1
    shift
    if "$@"; then
        echo "  ok    $what"
    else
        echo "  FAIL  $what"
        failures=$((failures + 1))
    fi
}

# ---- the settings of every thread on the machine ----

# One line per thread: pid/tid/starttime nice policy real-time-priority CPUs cgroup
snapshot() {
    {
        grep -H '' /proc/[0-9]*/task/[0-9]*/stat
        grep -H '^Cpus_allowed_list' /proc/[0-9]*/task/[0-9]*/status
        grep -H '^0::' /proc/[0-9]*/task/[0-9]*/cgroup
    } 2>/dev/null | awk '
        {
            split($0, part, "/")
            id = part[3] "/" part[5]
            text = substr($0, index($0, ":") + 1)
        }
        part[6] ~ /^stat:/ {
            sub(/^.*\) /, "", text)     # the name may contain anything, also blanks and brackets
            split(text, f, " ")         # f[1] is field 3 of stat
            key[id] = id "/" f[20]
            fair[id] = f[17] " " f[39] " " f[38]
        }
        part[6] ~ /^status:/ { sub(/^.*:[ \t]*/, "", text); cpus[id] = text }
        part[6] ~ /^cgroup:/ { sub(/^0::/, "", text); home[id] = text }
        END { for (id in key) if (id in home) print key[id], fair[id], cpus[id], home[id] }' | sort
}

# settings_of snapshot tid: the settings of one thread without its key
settings_of() { awk -v tid="$2" 'split($1, id, "/") && id[2] == tid { $1 = ""; print substr($0, 2) }' "$1"; }

# differences before after: threads that are in both snapshots, but not with the same settings
differences() {
    awk 'NR == FNR { key = $1; $1 = ""; before[key] = $0; next }
         { key = $1; $1 = ""; if (key in before && before[key] != $0) print key ":" before[key] " ->" $0 }' "$1" "$2"
}

survivors() { awk 'NR == FNR { seen[$1]; next } $1 in seen { n++ } END { print n + 0 }' "$1" "$2"; }

# ---- the processes to work on ----

busy='while :; do :; done'
start() {
    "$@" >/dev/null 2>&1 &
    started+=($!)
    last=$!
}

start build/stressgen --workers 4 --duration 0
load=$last
start build/latprobe --duration 86400
probe=$last
start nice -n 5 sh -c "$busy"
niced=$last
start taskset -c 0,1 sh -c "$busy"
pinned=$last
# Starts short jobs all the time, 4 at once, like "make -j4" does.
start sh -c 'while :; do
    for k in 1 2 3 4; do sh -c "i=0; while [ \$i -lt 30000 ]; do i=\$((i + 1)); done" & done
    wait
done'
spawner=$last
# The main thread sleeps, three others compute (one with a nice value of its own), one is real-time.
start python3 -c '
import hashlib, os, signal, threading, time
def compute(nice):
    os.setpriority(os.PRIO_PROCESS, threading.get_native_id(), nice)
    while True:
        hashlib.sha256(bytes(1 << 20)).digest()
def realtime():
    os.sched_setscheduler(0, os.SCHED_FIFO, os.sched_param(1))
    while True:
        time.sleep(0.1)
for nice in (0, 0, 5):
    threading.Thread(target=compute, args=(nice,), daemon=True).start()
threading.Thread(target=realtime, daemon=True).start()
signal.pause()'
threads=$last
# An app with a cgroup of its own, which systemd removes as soon as the daemon has moved the app.
start systemd-run --quiet --scope --slice=user.slice --unit="hr-verify-$$" sh -c "$busy"
scoped=$last
# A system service: it must stay in its cgroup.
systemd-run --quiet --unit="hr-verify-service-$$" sh -c "$busy"
units+=("hr-verify-service-$$" "hr-verify-$$.scope")
sleep 2
service=$(systemctl show -p MainPID --value "hr-verify-service-$$")
worker=$(pgrep -P "$load" | head -n 1)
fifo=$(awk -v pid="$threads" 'index($1, pid "/") == 1 && $3 == 1 { split($1, id, "/"); print id[2] }' <(snapshot))
reniced=$(awk -v pid="$threads" 'index($1, pid "/") == 1 && $2 == 5 { split($1, id, "/"); print id[2] }' <(snapshot))

# is snapshot tid nice policy [cgroup]: does the thread have these settings?
is() {
    local now
    now=$(settings_of "$1" "$2")
    # shellcheck disable=SC2086
    set -- "$@" $now # nice policy rt-priority CPUs cgroup start at $6 or $5
    if [ $# -eq 10 ]; then
        [ "$3 $4 $5" = "$6 $7 ${10}" ] || { echo "        (thread $2: $now)"; return 1; }
    else
        [ "$3 $4" = "$5 $6" ] || { echo "        (thread $2: $now)"; return 1; }
    fi
}

check_changes() { # check_changes snapshot: the daemon is at work (policy 0: OTHER, 1: FIFO, 3: BATCH)
    check "a load worker is demoted" is "$1" "$worker" 10 3 /headroom
    check "the probe, as the foreground app, is boosted" is "$1" "$probe" -5 0
    check "a process with nice 5 goes to 15" is "$1" "$niced" 15 3 /headroom
    check "a pinned process is demoted" is "$1" "$pinned" 10 3 /headroom
    check "the parent of many short jobs is demoted" is "$1" "$spawner" 10 3 /headroom
    check "all threads of a program are demoted" is "$1" "$threads" 10 3 /headroom
    check "... each from its own nice value" is "$1" "$reniced" 15 3 /headroom
    check "... but not its real-time thread" is "$1" "$fifo" 0 1
    check "a service is demoted, but stays in its cgroup" is "$1" "$service" 10 3 \
        "/system.slice/hr-verify-service-$$.service"
}

is_gone() { [ ! -e "$1" ]; }

# ---- part 1 ----

echo "part 1: $seconds s of work, then SIGTERM"
snapshot >"$tmp/before"
$daemon --verbose --fg "$probe" 2>"$tmp/log" &
pid=$!
sleep "$seconds"
snapshot >"$tmp/during"
check_changes "$tmp/during"
kill -TERM $pid
wait $pid
check "the daemon ends without an error" [ $? -eq 0 ]
snapshot >"$tmp/after"
home=$(settings_of "$tmp/after" "$scoped" | awk '{ print $5 }')
check "the app whose cgroup was removed is in the root cgroup" [ "$home" = / ]
check "... and the log says so" grep -q "pid $scoped goes to the root cgroup" "$tmp/log"
differences "$tmp/before" "$tmp/after" | grep -v "^$scoped/" >"$tmp/diff"
check "all $(survivors "$tmp/before" "$tmp/after") threads that still exist have their own settings" \
    [ ! -s "$tmp/diff" ]
sed 's/^/        /' "$tmp/diff" | head -n 10
check "the cgroup is gone" is_gone $group
check "the state file is gone" is_gone /run/headroom/state

# ---- part 2 ----

echo "part 2: $seconds s of work, then SIGKILL and --restore"
snapshot >"$tmp/before"
$daemon --verbose --fg "$probe" 2>"$tmp/log" &
pid=$!
sleep "$seconds"
kill -KILL $pid
wait $pid 2>/dev/null
snapshot >"$tmp/during"
check_changes "$tmp/during"
check "the state file is there" [ -s /run/headroom/state ]
check "--restore reports no error" $daemon --restore
snapshot >"$tmp/after"
differences "$tmp/before" "$tmp/after" >"$tmp/diff"
check "all $(survivors "$tmp/before" "$tmp/after") threads that still exist have their own settings" \
    [ ! -s "$tmp/diff" ]
sed 's/^/        /' "$tmp/diff" | head -n 10
check "the cgroup is gone" is_gone $group
check "the state file is gone" is_gone /run/headroom/state

if [ $failures -eq 0 ]; then
    echo "verify_restore: passed"
else
    echo "verify_restore: $failures check(s) FAILED; the last log of the daemon:"
    tail -n 20 "$tmp/log"
    exit 1
fi
