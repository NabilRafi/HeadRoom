"""The web bridge, HTTP side: the page, its events, its requests, and the results of the benchmarks.

docs/WEB_API.md describes every address. The events are Server-Sent Events: one HTTP response that does
not end, with one event after the other. Each request runs in a thread of its own.

The bridge listens on 127.0.0.1 only; another computer sees the page through an SSH tunnel
(scripts/web_gui.sh). Only the page itself may send requests that change something, not another web site
in the same browser: the Host and the Origin must be this computer, and the body must be JSON.
"""

import json
import queue
import re
import traceback
from concurrent.futures import TimeoutError as Late
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

from headroom_gui import live

from .controller import Refused, Unknown
from .hub import encode

KEEPALIVE_S = 15  # a comment line this often keeps tunnels and proxies from closing the events
RETRY_MS = 2000  # the browser connects again this soon after the events have broken off
MAX_BODY = 1024
LOCAL = {"localhost", "127.0.0.1", "::1"}
FIGURES = (  # as in headroom_gui/views/bench_view.py, in this order
    ("percentiles", "Under full load: how late is the interactive program?"),
    ("cdf", "The same, all frames"),
    ("timeline", "Switching the optimizer on and off during a run"),
    ("scenarios", "Other kinds of background load"),
    ("parts", "Which part of the optimizer helps, and what does it cost?"),
)
FILES = {"summary.json": "application/json", "env.json": "application/json",
         "tables.md": "text/markdown; charset=utf-8"}
FOLDER = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")


def headline(folder):
    """The sentence about the scenario 'loaded' in tables.md, if there is one (as in bench_view.py)."""
    try:
        lines = (folder / "tables.md").read_text().splitlines()
    except OSError:
        return ""
    return next((line for line in lines if line.startswith("p99 lateness went from")), "")


def list_results():
    """The benchmarks in bench/results/: the official one first, then the newest (as in bench_view.py)."""
    found = sorted((path.parent for path in live.RESULTS.glob("*/summary.json")),
                   key=lambda path: (path.name == "final", path.stat().st_mtime), reverse=True)
    return [{"name": folder.name, "official": folder.name == "final", "headline": headline(folder),
             "files": [name for name in FILES if (folder / name).exists()],
             "figures": [{"name": name, "title": title,
                          "url": f"/api/results/{folder.name}/figures/{name}.png"}
                         for name, title in FIGURES if (folder / "figures" / f"{name}.png").exists()]}
            for folder in found]


class Server(ThreadingHTTPServer):
    daemon_threads = True  # a page that still listens does not keep the bridge alive

    def __init__(self, port, hub, pages):
        super().__init__(("127.0.0.1", port), Handler)
        self.hub = hub
        self.pages = pages  # address -> file, e.g. "/" -> gui/web/index.html
        self.controller = None  # set once the daemon has been started


class Handler(BaseHTTPRequestHandler):
    server_version = "headroom-web"

    def log_message(self, *_):
        pass  # a line for each request would hide the messages that matter

    # ---- who asks ----

    def _from_here(self):
        """The page has been loaded from this computer (or through a tunnel to it), and not from a web
        site whose name has been made to point here (DNS rebinding)."""
        try:
            return urlsplit("//" + self.headers.get("Host", "")).hostname in LOCAL
        except ValueError:
            return False

    def _same_origin(self):
        """Browsers name the page that sends a request. Programs such as curl do not, and may."""
        origin = self.headers.get("Origin")
        return origin is None or origin == f"http://{self.headers.get('Host')}"

    # ---- GET: the page, the state, the events, the results ----

    def do_GET(self):
        if not self._from_here():
            return self._error(HTTPStatus.FORBIDDEN, "only for pages loaded from this computer")
        path = urlsplit(self.path).path
        parts = path.split("/")
        if path in self.server.pages:
            self._file(self.server.pages[path], "text/html; charset=utf-8")
        elif path == "/api/state":
            self._json(self.server.hub.snapshot())
        elif path == "/api/events":
            self._events()
        elif path == "/api/results":
            self._json(list_results())
        elif parts[:3] == ["", "api", "results"] and len(parts) in (5, 6):
            self._result(parts[3:])
        elif path == "/favicon.ico":
            self._send(HTTPStatus.NO_CONTENT, b"", "text/plain")
        else:
            self._error(HTTPStatus.NOT_FOUND, f"there is nothing at {path}")

    def _result(self, parts):
        """/api/results/<folder>/<file> or /api/results/<folder>/figures/<figure>.png"""
        folder = parts[0]
        if FOLDER.fullmatch(folder):
            base = live.RESULTS / folder
            if len(parts) == 2 and parts[1] in FILES:
                return self._file(base / parts[1], FILES[parts[1]])
            figures = {f"{name}.png" for name, _ in FIGURES}
            if len(parts) == 3 and parts[1] == "figures" and parts[2] in figures:
                return self._file(base / "figures" / parts[2], "image/png")
        self._error(HTTPStatus.NOT_FOUND, "no such result")

    def _events(self):
        """Server-Sent Events: first the whole state, then each change, until the page goes away."""
        hub = self.server.hub
        listener, first = hub.listen()
        try:
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(f"retry: {RETRY_MS}\n\n".encode())
            self._event("snapshot", first)
            while not listener.dropped:
                try:
                    name, text = listener.queue.get(timeout=KEEPALIVE_S)
                except queue.Empty:  # nothing new for a while
                    self.wfile.write(b": still here\n\n")
                    continue
                if name is None:  # the bridge ends
                    break
                self._event(name, text)
        except (BrokenPipeError, ConnectionResetError):
            pass  # the page has gone
        finally:
            hub.leave(listener)

    def _event(self, name, text):
        self.wfile.write(f"event: {name}\ndata: {text}\n\n".encode())

    # ---- POST: requests that change something ----

    def do_POST(self):
        if not (self._from_here() and self._same_origin()):
            return self._error(HTTPStatus.FORBIDDEN, "only for the page of this bridge")
        path = urlsplit(self.path).path
        if not path.startswith("/api/"):
            return self._error(HTTPStatus.NOT_FOUND, f"there is nothing at {path}")
        if not self.headers.get("Content-Type", "").startswith("application/json"):
            return self._error(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, "the body must be JSON")
        try:
            length = int(self.headers.get("Content-Length", ""))
        except ValueError:
            length = -1
        if not 0 < length <= MAX_BODY:
            return self._error(HTTPStatus.BAD_REQUEST, f"the body must be 1 to {MAX_BODY} bytes")
        try:
            body = json.loads(self.rfile.read(length))
        except ValueError:
            return self._error(HTTPStatus.BAD_REQUEST, "the body is not JSON")
        self._ask(path.removeprefix("/api/"), body)

    def _ask(self, action, body):
        controller = self.server.controller
        if controller is None:
            return self._error(HTTPStatus.SERVICE_UNAVAILABLE, "the bridge is starting")
        try:
            controller.ask(action, body)
        except Unknown as error:
            self._error(HTTPStatus.NOT_FOUND, str(error))
        except ValueError as error:
            self._error(HTTPStatus.BAD_REQUEST, str(error))
        except Refused as error:
            self._error(HTTPStatus.CONFLICT, str(error))
        except Late:
            self._error(HTTPStatus.SERVICE_UNAVAILABLE, "the bridge is busy, try again")
        except Exception as error:  # a mistake of ours: the page hears of it, the terminal gets details
            traceback.print_exception(error)
            self._error(HTTPStatus.INTERNAL_SERVER_ERROR, f"{type(error).__name__}: {error}")
        else:
            self._json({"ok": True})

    # ---- answers ----

    def _send(self, code, body, kind):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _file(self, path, kind):
        try:
            body = Path(path).read_bytes()
        except OSError:
            return self._error(HTTPStatus.NOT_FOUND, f"{Path(path).name} is missing")
        self._send(HTTPStatus.OK, body, kind)

    def _json(self, data, code=HTTPStatus.OK):
        self._send(code, encode(data).encode(), "application/json")

    def _error(self, code, text):
        self._json({"error": text}, code)
