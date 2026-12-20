#!/usr/bin/env python3
"""scripts/record_web_session.py: records what the web bridge sends while the real system works.

Run it in the VM with the venv's Python:  .venv/bin/python scripts/record_web_session.py
It starts the web bridge (full mode if sudo -n works), and for about 75 s: the system at rest, the
background load, the optimizer switched on and off, then the live demo. It writes the folder
bench/results/web-session-<date>-<time>/ with:
  session.jsonl.gz      every event the bridge sent, one line each: [seconds since the start, event,
                        data]; the requests are lines with the event "action";
  results.json          what the bridge answered about the benchmarks: the list and final/summary.json;
  live-<date>-<time>/   a copy of the demo's own folder: the probe's frames its numbers come from.
scripts/make_web_preview.py turns it into the preview data of the web page.
"""

import argparse
import gzip
import http.client
import json
import shutil
import signal
import subprocess
import sys
import threading
import time
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCENES = (  # seconds to wait, then the request
    (6, "load", {"on": True}),
    (7, "optimizer", {"on": True}),
    (8, "optimizer", {"on": False}),
    (0, "load", {"on": False}),
    (4, "demo", {"on": True}),
)


class Recorder:
    def __init__(self, port, out):
        self.port, self.out = port, out
        self.lock = threading.Lock()  # the reading thread and the main thread both write lines
        self.start = None

    def request(self, method, path, body=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        headers = {"Content-Type": "application/json"} if body is not None else {}
        connection.request(method, path, None if body is None else json.dumps(body), headers)
        answer = connection.getresponse()
        data = answer.read()
        connection.close()
        return answer.status, data

    def state(self):
        return json.loads(self.request("GET", "/api/state")[1])

    def write(self, name, data):
        line = json.dumps([round(time.monotonic() - self.start, 3), name, data], separators=(",", ":"))
        with self.lock:
            if self.out is not None:
                self.out.write(line + "\n")

    def close(self):
        with self.lock:
            self.out.close()
            self.out = None

    def listen(self):
        """Writes down every event, until the bridge ends the stream."""
        try:
            connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=60)
            connection.request("GET", "/api/events")
            response = connection.getresponse()  # kept: when it is collected, it closes the stream
            name = None
            for raw in response.fp:
                line = raw.decode()
                if line.startswith("event:"):
                    name = line.split(":", 1)[1].strip()
                elif line.startswith("data:") and name:
                    self.write(name, json.loads(line.split(":", 1)[1]))
                    name = None
        except (OSError, http.client.HTTPException):
            pass  # the bridge has ended

    def act(self, action, body):
        code, data = self.request("POST", f"/api/{action}", body)
        self.write("action", {"request": action, "body": body, "answer": code})
        print(f"{time.monotonic() - self.start:6.1f} s  {action} {body}: {code} {data.decode()}")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--port", type=int, default=18324)
    parser.add_argument("--results", type=Path, default=ROOT / "bench" / "results")
    args = parser.parse_args()
    results = args.results.resolve()
    folder = results / datetime.now().strftime("web-session-%Y%m%d-%H%M%S")
    folder.mkdir(parents=True)
    bridge = subprocess.Popen([sys.executable, "-m", "headroom_web", "--port", str(args.port),
                               "--results", str(results)], cwd=ROOT / "gui",
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    recorder = Recorder(args.port, gzip.open(folder / "session.jsonl.gz", "wt"))
    try:
        record(recorder, folder, results)
    finally:
        bridge.send_signal(signal.SIGINT)  # headroomd gives every process its own settings back
        print(bridge.communicate(timeout=30)[0].strip(), f"(bridge ended with {bridge.returncode})")
        recorder.close()  # only now: the stream goes on until the bridge ends
    print(f"written: {folder}")


def record(recorder, folder, results):
    end = time.monotonic() + 20
    while True:
        try:
            if recorder.state()["status"]["running"]:
                break
        except OSError:
            pass  # not listening yet
        assert time.monotonic() < end, "the bridge has not started headroomd"
        time.sleep(0.25)
    time.sleep(2)  # the first lines with all processes
    recorder.start = time.monotonic()
    threading.Thread(target=recorder.listen, daemon=True).start()
    for wait, action, body in SCENES:
        time.sleep(wait)
        recorder.act(action, body)
    end = time.monotonic() + 90
    while recorder.state()["demo"].get("phase") not in ("done", "stopped"):
        assert time.monotonic() < end, "the demo does not end"
        time.sleep(0.5)
    time.sleep(5)
    demo = recorder.state()["demo"]
    print("demo:", demo["text"])
    if demo["result"]:
        keep_demo(results.parent.parent / demo["result"]["csv"], folder)
    listed = json.loads(recorder.request("GET", "/api/results")[1])
    summary = json.loads(recorder.request("GET", "/api/results/final/summary.json")[1])
    (folder / "results.json").write_text(
        json.dumps({"results": listed, "summaries": {"final": summary}}) + "\n")


def keep_demo(csv_path, folder):
    """Copies the demo's folder (<live-...>/loaded/switching-1.csv) once its env.json is written."""
    live = csv_path.parents[1]
    end = time.monotonic() + 30
    while not (live / "env.json").exists():
        assert time.monotonic() < end, f"no env.json in {live}"
        time.sleep(0.5)
    shutil.copytree(live, folder / live.name)


if __name__ == "__main__":
    main()
