#!/usr/bin/env bash
# scripts/check_env.sh: is this machine ready to build, run and benchmark Headroom?
#
# One line per check:
#   FAIL  a must-have is missing (the script exits with status 1)
#   WARN  works, but something is limited (e.g. no X11 session: no foreground detection)
#   INFO  recorded for the report (kernel, architecture, virtualization, CPU, RAM)
# Must-haves: Linux, cgroup v2 with the cpu controller, working schedstat, at least 2 CPUs,
# gcc and make. Needs no root. Works on x86_64 and aarch64.

set -u

fails=0
warns=0

ok() { printf '  OK    %-13s %s\n' "$1" "$2"; }
info() { printf '  INFO  %-13s %s\n' "$1" "$2"; }
warn() {
    printf '  WARN  %-13s %s\n' "$1" "$2"
    warns=$((warns + 1))
}
fail() {
    printf '  FAIL  %-13s %s\n' "$1" "$2"
    fails=$((fails + 1))
}

# Distribution from /etc/os-release; the target is Ubuntu 24.04 (Xubuntu reports the same IDs).
check_distro() {
    local id ver name
    if [ ! -r /etc/os-release ]; then
        warn "distro" "no /etc/os-release; target is Ubuntu 24.04"
        return
    fi
    id=$(. /etc/os-release && printf '%s' "${ID:-}")
    ver=$(. /etc/os-release && printf '%s' "${VERSION_ID:-}")
    name=$(. /etc/os-release && printf '%s' "${PRETTY_NAME:-unknown}")
    if [ "$id" = "ubuntu" ] && [ "$ver" = "24.04" ]; then
        ok "distro" "$name"
    else
        warn "distro" "$name (target is Ubuntu 24.04; results may differ)"
    fi
}

# Kernel version: EEVDF replaced CFS as the fair scheduler in 6.6 (matters for the report).
check_kernel() {
    local rel major rest minor
    rel=$(uname -r)
    major=${rel%%.*}
    rest=${rel#*.}
    minor=${rest%%.*}
    case "$major$minor" in
    *[!0-9]*)
        warn "kernel" "$rel (cannot parse version)"
        return
        ;;
    esac
    if [ "$major" -gt 6 ] || { [ "$major" -eq 6 ] && [ "$minor" -ge 6 ]; }; then
        ok "kernel" "$rel (EEVDF fair scheduler)"
    else
        warn "kernel" "$rel (older than 6.6: CFS, not EEVDF)"
    fi
}

check_arch_virt() {
    local arch virt
    arch=$(uname -m)
    case "$arch" in
    x86_64 | aarch64) info "arch" "$arch" ;;
    *) warn "arch" "$arch (only x86_64 and aarch64 are tested)" ;;
    esac
    if command -v systemd-detect-virt >/dev/null 2>&1; then
        virt=$(systemd-detect-virt 2>/dev/null)
        info "virt" "${virt:-none}"
    else
        info "virt" "unknown (systemd-detect-virt not found)"
    fi
}

# CPU count: the benchmark load is 2 x nCPU workers; core reservation needs 4 or more.
check_cpus() {
    local n model mem_kb
    n=$(nproc)
    model=$(lscpu 2>/dev/null | sed -n 's/^Model name:[[:space:]]*//p' | head -n 1)
    if [ "$n" -lt 2 ]; then
        fail "cpus" "$n CPU (need at least 2)"
    elif [ "$n" -lt 4 ]; then
        warn "cpus" "$n CPUs (4 or more recommended; --reserve-core needs 4)"
    else
        ok "cpus" "$n CPUs"
    fi
    info "cpu model" "${model:-unknown}"
    mem_kb=$(awk '/^MemTotal:/ {print $2}' /proc/meminfo)
    info "memory" "$((mem_kb / 1024)) MiB"
}

# cgroup v2 (unified hierarchy) with the cpu controller, for cpu.weight (SPEC F4).
check_cgroup() {
    local fstype
    fstype=$(stat -fc %T /sys/fs/cgroup 2>/dev/null)
    if [ "$fstype" != "cgroup2fs" ]; then
        fail "cgroup v2" "/sys/fs/cgroup is '${fstype:-missing}', need cgroup v2 (unified hierarchy)"
    elif grep -qw cpu /sys/fs/cgroup/cgroup.controllers 2>/dev/null; then
        ok "cgroup v2" "controllers: $(cat /sys/fs/cgroup/cgroup.controllers)"
    else
        fail "cgroup v2" "cpu controller not available in /sys/fs/cgroup/cgroup.controllers"
    fi
}

# /proc/[pid]/schedstat: on-CPU ns, run-queue wait ns, timeslices. The classifier depends on
# it. Reading it from the shell itself (the read builtin opens the file in this process) must
# show at least one timeslice, otherwise the kernel is not collecting scheduler statistics.
check_schedstat() {
    local run wait slices
    if [ ! -r /proc/self/schedstat ]; then
        fail "schedstat" "no /proc/self/schedstat (kernel built without CONFIG_SCHED_INFO)"
        return
    fi
    read -r run wait slices </proc/self/schedstat
    if [ "${slices:-0}" -gt 0 ] 2>/dev/null; then
        ok "schedstat" "working (this shell: run ${run} ns, wait ${wait} ns, ${slices} slices)"
    else
        fail "schedstat" "reads '${run:-} ${wait:-} ${slices:-}': scheduler statistics are off"
    fi
}

# Pressure stall information for CPU (shown in the GUI's system panel).
check_psi() {
    local line
    line=$(head -n 1 /proc/pressure/cpu 2>/dev/null)
    if [ -n "$line" ]; then
        ok "psi" "$line"
    else
        warn "psi" "/proc/pressure/cpu unreadable (PSI off; boot with psi=1); GUI shows no pressure"
    fi
}

# Desktop session type. Over SSH our own session is a tty, so ask logind about all sessions.
check_session() {
    local types="" s t
    if command -v loginctl >/dev/null 2>&1; then
        for s in $(loginctl list-sessions --no-legend 2>/dev/null | awk '{print $1}'); do
            t=$(loginctl show-session "$s" -p Type --value 2>/dev/null)
            case "$t" in
            x11 | wayland) types="$types $t" ;;
            esac
        done
    fi
    case "$types" in
    *x11*) ok "session" "X11 desktop session found (foreground detection works)" ;;
    *wayland*) warn "session" "Wayland only: foreground detection falls back to manual marking" ;;
    *) warn "session" "no graphical session logged in (fine for builds; GUI needs an X11 desktop)" ;;
    esac
}

# The clock behind clock_gettime(). Some virtual machines fall back to one that takes a trip to the
# hypervisor for every reading, which costs CPU time and blurs latency measurements.
check_clock() {
    local src
    src=$(cat /sys/devices/system/clocksource/clocksource0/current_clocksource 2>/dev/null)
    case "$src" in
    tsc* | kvm-clock | arch_sys_counter) ok "clock" "$src" ;;
    *) warn "clock" "${src:-unknown}: slow to read, see 'Clock' in docs/BENCHMARKING.md" ;;
    esac
}

# sched_ext is only needed for the phase 9 stretch goal.
check_sched_ext() {
    if [ -d /sys/kernel/sched_ext ]; then
        ok "sched_ext" "available (state: $(cat /sys/kernel/sched_ext/state 2>/dev/null))"
    elif grep -qs '^CONFIG_SCHED_CLASS_EXT=y' "/boot/config-$(uname -r)"; then
        warn "sched_ext" "enabled in the kernel config but /sys/kernel/sched_ext is missing"
    else
        warn "sched_ext" "not available (only needed for the phase 9 stretch goal)"
    fi
}

# CPU frequency governor: set it to performance for benchmarks if it exists (BENCHMARKING.md).
check_governor() {
    local gov_file=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
    if [ -r "$gov_file" ]; then
        info "governor" "$(cat "$gov_file") (benchmarks want 'performance')"
    else
        warn "governor" "no cpufreq governor (normal in a VM): benchmarks skip cpupower"
    fi
}

check_tools() {
    local t
    for t in gcc make; do
        if command -v "$t" >/dev/null 2>&1; then
            ok "$t" "$("$t" --version | head -n 1)"
        else
            fail "$t" "not found: run scripts/install_deps.sh"
        fi
    done
    for t in python3 clang-format valgrind; do
        if command -v "$t" >/dev/null 2>&1; then
            ok "$t" "$("$t" --version 2>&1 | head -n 1)"
        else
            warn "$t" "not found: run scripts/install_deps.sh"
        fi
    done
}

check_privilege() {
    if [ "$(id -u)" -eq 0 ]; then
        info "privilege" "root: the daemon would run in full mode"
    else
        info "privilege" "not root: the daemon runs in user mode unless started with sudo"
    fi
}

main() {
    echo "Headroom environment check ($(date '+%Y-%m-%d %H:%M'))"
    if [ "$(uname -s)" != "Linux" ]; then
        fail "os" "$(uname -s): Headroom needs Linux (procfs, sched_setattr, cgroup v2)"
        echo "check_env: not Linux, stopping"
        exit 1
    fi
    check_distro
    check_kernel
    check_arch_virt
    check_cpus
    check_cgroup
    check_schedstat
    check_psi
    check_clock
    check_session
    check_sched_ext
    check_governor
    check_tools
    check_privilege
    if [ "$fails" -gt 0 ]; then
        echo "check_env: $fails must-have(s) missing, $warns warning(s)"
        exit 1
    fi
    echo "check_env: ready ($warns warning(s))"
}

main "$@"
