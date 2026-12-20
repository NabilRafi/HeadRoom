# Headroom web API (the web bridge)

The web bridge (`gui/headroom_web/`) lets a web page do everything the window (`gui/headroom_gui/`) does.
It starts `headroomd`, the latency probe, the background load and the live demo with the same Python
classes as the window. It turns what they report into events, and the page's clicks into commands for
the daemon. Like the window, the bridge and the page never change a priority themselves: only
`headroomd` does (docs/ARCHITECTURE.md, section 6).

```
browser (page) --HTTP--> headroom_web --stdin/stdout pipes--> headroomd
                                      --QProcess--> latprobe, stressgen
```

Start it in the VM, from the folder `gui/`:
```bash
../.venv/bin/python -m headroom_web      # then open http://localhost:8323 in a browser in the VM
```
Or from the Mac, so the page runs in the Mac's browser: `scripts/web_gui.sh` (it starts the bridge in
the VM over SSH and forwards port 8323 to the Mac).

Options: `--port N` (8323), `--page FILE` (the page at `/`; default `gui/web/index.html`, or
`gui/web/basic.html` if there is no `index.html`), `--results DIR` (`bench/results`), `--user` (do not
try to start `headroomd` as root). Ctrl+C, `kill` or the end of the SSH session ends the bridge, and
`headroomd` gives every process its own settings back.

## Addresses

| Method and path | What it is |
|---|---|
| `GET /` | the web page |
| `GET /basic` | the plain page `gui/web/basic.html` (a working example of everything below) |
| `GET /api/state` | everything the page needs to draw itself now: the same object as the `snapshot` event |
| `GET /api/events` | Server-Sent Events, see below |
| `POST /api/<request>` | a request, see below |
| `GET /api/results` | the benchmarks in `bench/results/` |
| `GET /api/results/<folder>/summary.json` | all numbers of one benchmark (`tables.md` and `env.json` too) |
| `GET /api/results/<folder>/figures/<figure>.png` | its figures, as drawn by `bench/plot.py` |

Only this computer may use the bridge: it listens on 127.0.0.1, and it refuses requests whose `Host` is
not `localhost`, `127.0.0.1` or `[::1]` (403). A `POST` must have `Content-Type: application/json`
(else 415), and if the browser names an `Origin`, it must be the bridge's own address (else 403). So
other web sites open in the same browser cannot send requests.

## Events: `GET /api/events`

Read them with `EventSource`:
```js
const events = new EventSource("/api/events");
events.addEventListener("status", e => { const status = JSON.parse(e.data); /* ... */ });
```
The first event is always `snapshot`. After that each event says what has changed. If the connection
breaks, the browser connects again after 2 s and gets a new `snapshot`. Every 15 s without events the
bridge sends a comment line, which `EventSource` ignores.

| Event | When | Data |
|---|---|---|
| `snapshot` | first | `{status, processes, tools, demo, latency: {window_s, visible_s, points: [...]}, messages: [...]}`: the newest value of each event below |
| `status` | once a second, and at once when a setting has changed or the daemon has started or ended | the daemon's state, below |
| `processes` | once a second | `{t, list: [process, ...]}`: **all** processes |
| `tools` | when the load, the probe or the demo starts or ends | `{load, probe, probe_pid, demo}` |
| `demo` | when a phase of the live demo begins | `{running, phase, phase_s, text, result}` |
| `latency_reset` | when the probe starts: clear the graphs | `{window_s: 2, visible_s: 60}` |
| `latency_point` | every 0.35 s or more while the probe runs | `{t, lateness_ms, wait_ms, on}` |
| `message` | a message of the daemon or an error | `{text, t}` |

### `status`
```json
{"running": true, "mode": "full", "enabled": true, "dry_run": false, "active": true,
 "period_ms": 200, "fg_pid": 46126, "fg_name": "latprobe (46126)", "reserved_cpu": -1,
 "changes": 42, "overhead_pct": 0.57, "dropped": 0, "skipped": 0,
 "cpus": [96.7, 96.4, 100.0, 100.0], "cpu_pressure": 3.26, "t": 1766106042.31}
```
- `running`: `headroomd` runs. If it is `false`, all other fields are `null` or empty: offer the request
  `daemon` ("Start headroomd").
- `mode`: `"full"` (root: every process can be changed) or `"user"` (no root: priorities can only be
  lowered, and only of the user's own processes).
- `enabled`: the optimizer is switched on. `dry_run`: it only reports what it would do.
  `active` = `enabled` and not `dry_run`: it is changing priorities now. Colour things by `active`.
- `period_ms`: one sample of all processes every so many ms (50, 100, 200, 500 or 1000).
- `fg_pid`, `fg_name`: the foreground app (`0` and `"none"` if there is none).
- `reserved_cpu`: the CPU kept free for the foreground app, `-1` if none (option `--reserve-core`).
- `changes`: system calls so far that changed the scheduling of a thread.
- `overhead_pct`: CPU time of `headroomd` itself, in % of one CPU, over the last 5 s; `null` in the
  first 5 s.
- `dropped`, `skipped`: samples the daemon was too slow for, and lines nobody read (normally 0).
- `cpus`: load of each CPU in %. `cpu_pressure`: share of the last 10 s in which some process had to
  wait for a CPU (`/proc/pressure/cpu`, `some avg10`), in %; `null` if the kernel has no PSI.
- `t`: time of the sample (Unix time in s, the VM's clock).

### A process in `processes.list`
```json
{"pid": 46126, "comm": "latprobe", "cls": "INTERACTIVE", "fg": true, "spawner": false, "denied": false,
 "cpu": 10.2, "run": 10.9, "tau_ms": 0.52, "vol_ratio": 0.99, "nice": -5, "policy": "OTHER",
 "cpu_last": 2, "act": "boost"}
```
| Field | Meaning | Show it as |
|---|---|---|
| `pid`, `comm` | process ID and name | PID, Name |
| `cls` | `INTERACTIVE`, `BATCH`, `IO_BOUND`, `IDLE` or `UNKNOWN` (not seen long enough yet) | Class, with its colour |
| `fg` | it is the foreground app, or one of its helpers | bold row |
| `cpu` | CPU time it got, in % of one CPU | CPU |
| `run` | CPU it wanted: running or waiting in the run queue, in % of one CPU | (tooltip) |
| `tau_ms` | predicted length of its next CPU burst: exponential average tau(n+1) = a t(n) + (1-a) tau(n), as in shortest-job-first scheduling | Burst |
| `vol_ratio` | share of its context switches that were voluntary (it waited for something), 0 to 1 | (tooltip) |
| `nice` | -20 (most weight) to 19 (least), read back from the kernel | Nice |
| `policy` | `OTHER` (normal) or `BATCH` (SCHED_BATCH); never a real-time policy | Policy |
| `cpu_last` | the CPU it ran on last | Core |
| `act` | what Headroom does with it: `"boost"`, `"demote"`, or `""` (its own settings) | Headroom: boosted / demoted / empty |
| `spawner` | a shell or terminal: what it starts is not part of the foreground app | (tooltip) |
| `denied` | Headroom never touches it (PID 1, kernel threads, the deny list) | (tooltip) |

The window hides `IDLE` and `UNKNOWN` processes unless "Show idle processes" is ticked (the foreground
app is always shown), and sorts by CPU, highest first. There are 100 to 300 processes.

Colours (the same as the figures, chosen so they can be told apart with colour blindness; always show
the name next to the colour): `INTERACTIVE` `#008a17`, `BATCH` `#f2a600`, `IO_BOUND` `#6a4ce2`,
`IDLE` `#c2c2c2`. Optimizer on (Headroom) `#257de0`, off (Linux default) `#f47230`, real-time floor
`#8f8f8f`.

### `tools`
```json
{"load": true, "probe": true, "probe_pid": 46126, "demo": false}
```
`load`: `stressgen` runs (2 CPU-bound processes per CPU). `probe`: `latprobe` runs: it stands for an
interactive program, wants to draw a frame every 5 ms, and is made the foreground app while it runs.
`demo`: the live demo runs; then only the request `demo` with `{"on": false}` (stop) makes sense.

### `demo`
```json
{"running": true, "phase": "off", "phase_s": 20, "text": "Demo: 20 s of Linux as it is ...", "result": null}
```
Phases, in this order: `"warmup"` (3 s: the load starts), `"off"` (20 s with the optimizer off),
`"on"` (20 s with Headroom), then `"done"` with the result, or `"stopped"` if the demo was stopped early
(by the user, or because the load, the probe or the daemon ended). `phase_s` is the length of the phase
in seconds (0 for `done` and `stopped`). `phase` is `null` before the first demo. `text` is the sentence
the window shows. The result (only with `"done"`):
```json
{"csv": "bench/results/live-20261218-152348/loaded/switching-1.csv",
 "lateness_ms": {"off": 276.6, "on": 115.0, "change_pct": -58.4},
 "wait_ms": {"off": 22.8, "on": 6.0, "change_pct": -73.7}}
```
p99 of the probe's frames in the 20 s without and the 20 s with Headroom, from the CSV file the probe
has written (`change_pct` is `null` if the first value is 0). Before the demo the bridge stops the load
and the probe and turns the dry run off; after it, the optimizer is as it was before.

### `latency_point`
```json
{"t": 23.45, "lateness_ms": 12.832, "wait_ms": 7.344, "on": true}
```
`t`: seconds since the probe started. `wait_ms`: p99 over the last 2 s of the time each frame waited in
the run queue for a CPU: the part the scheduler decides. `lateness_ms`: p99 over the last 2 s of how
much later than planned the probe woke up; besides the wait for a CPU it contains delays from outside,
e.g. when the Mac pauses the VM. `on`: the optimizer was changing priorities (`active`).

The window draws both as lines over the last 60 s (`visible_s`): orange where `on` is false, blue where
it is true, with a light blue band behind the periods in which it was on. A piece of line between two
points has the colour of the first point. The upper graph is the wait for a CPU, the lower one the
lateness.

## Requests: `POST /api/<request>`

```js
const answer = await fetch("/api/optimizer", {method: "POST",
  headers: {"Content-Type": "application/json"}, body: JSON.stringify({on: true})});
if (!answer.ok) showMessage((await answer.json()).error);   // e.g. 409 {"error": "not during the demo"}
```
A request only says that the command has been passed on: its effect arrives as an event, usually within
a fraction of a second. So the page shows what the events say, not what it has asked for.

| Request | Body | What happens | Refused (409) when |
|---|---|---|---|
| `daemon` | `{"on": true}` | starts `headroomd` if it does not run (as root if possible) | `{"on": false}`: it ends with the bridge |
| `optimizer` | `{"on": true}` or `false` | switches the optimizer on or off; off gives every process its own settings back | the daemon does not run; during the demo |
| `dry-run` | `{"on": true}` or `false` | only report what would be done | as above |
| `period` | `{"ms": 200}` (50, 100, 200, 500 or 1000) | sample period | as above |
| `foreground` | `{"pid": 1234}` or `{"pid": null}` | make this process the foreground app; `null`: follow the active window again | never |
| `load` | `{"on": true}` or `false` | start or stop the background load | during the demo |
| `probe` | `{"on": true}` or `false` | start or stop the latency probe; its frames go to `bench/results/live-<date>-<time>/probe.csv` | during the demo |
| `demo` | `{"on": true}` or `false` | start or stop the live demo (43 s) | `on` while it runs; the daemon does not run |

Answers: `200 {"ok": true}`; `400` wrong body; `404` no such request; `409` refused now; `503` the bridge
is busy (try again). Errors are `{"error": "<a sentence for the user>"}`.

## Results: `GET /api/results`

```json
[{"name": "final", "official": true,
  "headline": "p99 lateness went from 28.7 ms to 18.1 ms (-37%), while the background throughput changed by -1.1%.",
  "files": ["summary.json", "env.json", "tables.md"],
  "figures": [{"name": "percentiles", "title": "Under full load: how late is the interactive program?",
               "url": "/api/results/final/figures/percentiles.png"}]}]
```
The official results (`final`) come first, then the newest. `summary.json`:
```
{"duration_s": 20, "warmup_s": 5, "probe": {"period_us": 5000, "work_us": 500},
 "reaction_s": {"median": 0.162, "max": 0.413, "runs": [...]},
 "scenarios": {"<scenario>": {"<mode>": {"median": M, "min": M, "max": M, "runs": [M, ...]}}}}
```
Scenarios: `loaded` (2 CPU-bound jobs per CPU), `loaded-spare` (the same, 1 CPU left to the host),
`compile` (`make -j`), `mixed` (CPU-bound and file I/O jobs), `idle` (no other work). Modes: `default`
(Linux as it is), `optimized` (Headroom), `floor` (the probe as a real-time program, the daemon off: the
best a scheduler could do), and in `loaded` only also `nice-only`, `nice-batch`, `reserve-core` (parts
of the optimizer alone) and `switching` (the timeline run). `median`, `min` and `max` are over 15 runs.
Each `M` has:

| Key | Meaning |
|---|---|
| `lateness_us`, `runq_us`, `response_us` | `{p50, p95, p99, "p99.9", max}` in microseconds: lateness of a frame, its wait in the run queue, and lateness plus its work |
| `missed_pct` | frames more than one period (5 ms) late, in % |
| `cpu_units_per_s`, `io_units_per_s` | work the background load got done (throughput) |
| `files_per_s` | in `compile` (instead of the two above): files compiled per second |
| `daemon_cpu_pct`, `daemon_setter_calls` | modes with the daemon: its own CPU time in % of one CPU, and its system calls that changed a priority |
| `frames`, `workers`, `workers_demoted` | frames measured, background processes, and how many of them Headroom demoted |

Not every mode has every key: `default` and `floor` have no `daemon_*`, `idle` has no throughput, and
`switching` has no frames (the timeline figure is drawn from its raw CSV files).

Every number a page shows must come from these files or from the events: a page computes nothing of its
own and shows no example numbers as if they were measured.

## Preview data (when there is no bridge)

A page that cannot reach the bridge, for example while it is being designed in a tool that has no access
to the VM, may replay a real recording instead: `window.PREVIEW_DATA`, from the file `preview_data.js`.
`scripts/record_web_session.py` records it in the VM (the system at rest, the background load, the
optimizer on and off, then the live demo, about 75 s) into `bench/results/web-session-<date>-<time>/`,
and `scripts/make_web_preview.py` makes the file from that folder:
```
{"recorded": "19 December 2026, 01:39", "about": "<what was recorded, and how it was shortened>",
 "duration_s": 74.32,
 "events": [[0.006, "snapshot", {...}], [4.77, "status", {...}], [6.01, "tools", {...}], ...],
 "results": [<as GET /api/results answered>],
 "summaries": {"final": <summary.json, shortened>}}
```
Each event is `[seconds since the start, event, data]`, as the bridge sent it. To keep the file small,
it leaves things out but changes no value: status about every 4 s (and at every change of a setting),
one process list per scene with the foreground app, the busiest processes and two idle ones, and in
the summary no `runs`, only `median` and `max` of `reaction_s`, and only these keys: in `loaded`
`lateness_us` and `runq_us` (`p50`, `p95`, `p99`), `missed_pct`, `cpu_units_per_s`, `files_per_s`,
`daemon_cpu_pct` and `workers_demoted`; in the other scenarios `p99` of `lateness_us` and `runq_us`,
`cpu_units_per_s`, `files_per_s` and `daemon_cpu_pct`. Figures are not in it.

A page in preview mode says so all the time ("Preview: replay of a recording made on <recorded>. Not
live."), sends no requests, and feeds the events into the same code as live events. In live mode a page
never uses `PREVIEW_DATA`.
