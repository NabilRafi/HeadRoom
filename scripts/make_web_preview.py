#!/usr/bin/env python3
"""scripts/make_web_preview.py: the preview data of the web page, from a recording of the web bridge.

    python3 scripts/make_web_preview.py bench/results/web-session-<date>-<time> preview_data.js

The web page shows it only when there is no bridge, e.g. while it is being designed, as a replay with a
"not live" banner (docs/WEB_API.md). It must stay small, so this keeps every event of the demo, the tools
and the latency graphs, and thins out the rest: status about every 4 s (and at every change of a setting),
one process list per scene with the busiest processes and two idle ones, and the official results without
the single runs. It changes no value: it only leaves events, processes and keys out.
"""

import gzip
import json
import sys
from datetime import datetime
from pathlib import Path

SETTINGS = ("running", "enabled", "dry_run", "active", "period_ms", "fg_pid", "mode")
KEEP_BUSY, KEEP_IDLE = 10, 2
STATUS_EVERY_S = 4
LOADED = {"lateness_us": ("p50", "p95", "p99"), "runq_us": ("p50", "p95", "p99"), "missed_pct": None,
          "cpu_units_per_s": None, "files_per_s": None, "daemon_cpu_pct": None, "workers_demoted": None}
OTHERS = {"lateness_us": ("p99",), "runq_us": ("p99",), "cpu_units_per_s": None, "files_per_s": None,
          "daemon_cpu_pct": None}


def processes(listed):
    """The busiest processes, the foreground app always among them, and the first two idle ones."""
    resting = ("IDLE", "UNKNOWN")
    busy = [p for p in listed if p["fg"] or p["cls"] not in resting]
    busy = sorted(busy, key=lambda p: (not p["fg"], -p["cpu"]))[:KEEP_BUSY]
    idle = sorted((p for p in listed if not p["fg"] and p["cls"] in resting),
                  key=lambda p: p["pid"])[:KEEP_IDLE]
    return sorted(busy + idle, key=lambda p: p["pid"])


def summary(full):
    """summary.json without the runs: in 'loaded' what the page's charts need, elsewhere p99 and cost."""
    scenarios = {}
    for name, modes in full["scenarios"].items():
        keep = LOADED if name == "loaded" else OTHERS
        scenarios[name] = {
            mode: {stat: {key: ({p: stats[stat][key][p] for p in parts} if parts else stats[stat][key])
                          for key, parts in keep.items() if key in stats[stat]}
                   for stat in ("median", "min", "max")}
            for mode, stats in modes.items()}
    return {"duration_s": full["duration_s"], "warmup_s": full["warmup_s"], "probe": full["probe"],
            "reaction_s": {key: full["reaction_s"][key] for key in ("median", "max")},
            "scenarios": scenarios}


def scenes(lines):
    """The process lists to keep: the first one 2.5 s after each request, and 8 s into each demo phase."""
    actions = [at for at, name, _ in lines if name == "action"]
    phases = [at for at, name, data in lines if name == "demo" and data["phase"] in ("off", "on")]
    lists = [at for at, name, _ in lines if name == "processes"]
    return {next(at for at in lists if at >= moment)
            for moment in [a + 2.5 for a in actions] + [p + 8 for p in phases]
            if any(at >= moment for at in lists)}


def thin(lines):
    wanted, events, last_status, kept_status = scenes(lines), [], None, None
    for at, name, data in lines:
        if name == "action":
            continue
        if name == "snapshot":
            data = dict(data, processes=dict(data["processes"], list=processes(data["processes"]["list"])))
            last_status, kept_status = at, data["status"]
        elif name == "status":
            changed = any(data.get(key) != kept_status.get(key) for key in SETTINGS)
            if not changed and at < last_status + STATUS_EVERY_S - 0.2:
                continue
            last_status, kept_status = at, data
        elif name == "processes":
            if at not in wanted:
                continue
            data = dict(data, list=processes(data["list"]))
        events.append([at, name, data])
    return events


def main():
    folder, out = Path(sys.argv[1]), Path(sys.argv[2])
    with gzip.open(folder / "session.jsonl.gz", "rt") as session:
        lines = [json.loads(line) for line in session]
    saved = json.loads((folder / "results.json").read_text())
    recorded = datetime.strptime(folder.name, "web-session-%Y%m%d-%H%M%S").strftime("%d %B %Y, %H:%M")
    events = thin(lines)
    demo = next(folder.glob("live-*"), None)
    preview = {
        "recorded": recorded,
        "about": "A real recording of Headroom, made through the web bridge in the Ubuntu VM "
                 f"(bench/results/{folder.name}): the system at rest, the background load, the "
                 "optimizer switched on and off, then the live demo"
                 + (f", whose frames are in its folder {demo.name}" if demo else "") + ". Shortened: "
                 "status about every 4 s, one process list per scene with only the busiest and two idle "
                 "processes, and the official results without the single runs and with fewer keys.",
        "duration_s": events[-1][0],
        "events": events,
        "results": saved["results"],
        "summaries": {"final": summary(saved["summaries"]["final"])},
    }
    text = json.dumps(preview, separators=(",", ":"))
    out.write_text("// preview_data.js: a real recording of Headroom for the preview mode of the web page.\n"
                   f"// Made by scripts/make_web_preview.py from bench/results/{folder.name}. "
                   "Do not edit by hand.\n"
                   f"window.PREVIEW_DATA = {text};\n")
    counts = {}
    for _, name, _ in events:
        counts[name] = counts.get(name, 0) + 1
    print(f"{out}: {len(text) / 1024:.1f} KiB, {preview['duration_s']:.0f} s, events: {counts}")


if __name__ == "__main__":
    main()
