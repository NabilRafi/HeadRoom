#!/usr/bin/env python3
"""For a benchmark in a virtual machine on a Mac: logs what the Mac does besides the machine.

    taskpolicy -b python3 scripts/host_log.py 30 host.log          (Ctrl+C ends it)

The virtual machine cannot see when macOS takes CPU time away from it, and a latency measurement is
spoiled by that. Each line covers one interval: for how long nobody has touched the keyboard or the
mouse, the speed limit that macOS has set for the CPU, the CPU time of the virtual machine and of
all other processes in % of one CPU, and the biggest of them. taskpolicy -b gives this script the
lowest priority, so that it does not disturb the measurement itself.
"""

import re
import subprocess
import sys
import time

VM = "QEMULauncher"  # the process of UTM that runs the virtual machine


def output_of(*command):
    return subprocess.run(command, capture_output=True, text=True, check=False).stdout


def first_number(pattern, text):
    found = re.search(pattern, text)
    return int(found.group(1)) if found else -1


def cpu_times():
    """{pid: (CPU seconds so far, name)} of all processes."""
    result = {}
    for line in output_of("ps", "-Ao", "pid=,time=,comm=").splitlines():
        pid, used, path = line.split(None, 2)
        seconds = 0.0
        for part in re.split("[:-]", used):  # [[hours:]minutes:]seconds
            seconds = seconds * 60 + float(part)
        result[pid] = (seconds, path.rsplit("/", 1)[-1])
    return result


def main():
    interval, path = float(sys.argv[1]), sys.argv[2]
    before, since = cpu_times(), time.time()
    with open(path, "a", buffering=1) as log:
        while True:
            time.sleep(interval)
            now, t = cpu_times(), time.time()
            used = {}
            for pid, (seconds, name) in now.items():
                seconds -= before.get(pid, (0, name))[0]
                used[name] = used.get(name, 0) + 100 * max(seconds, 0) / (t - since)
            vm = used.pop(VM, 0)
            biggest = sorted(used.items(), key=lambda item: -item[1])[:4]
            untouched = first_number(r'"HIDIdleTime" = (\d+)',
                                     output_of("ioreg", "-c", "IOHIDSystem", "-d", "4")) // 10**9
            limit = first_number(r"CPU_Speed_Limit\s*=\s*(\d+)", output_of("pmset", "-g", "therm"))
            log.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')}  untouched {untouched:5} s  "
                      f"CPU limit {limit}%  VM {vm:3.0f}%  others {sum(used.values()):5.1f}%: "
                      + ", ".join(f"{name} {share:.1f}" for name, share in biggest) + "\n")
            before, since = now, t


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
