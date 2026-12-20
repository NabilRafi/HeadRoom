"""What the web bridge knows, and the events for the pages that listen (Ch6: producer and consumers).

The Qt thread is the only producer: publish() keeps the newest state and puts the event into the queue
of every page that listens. Each page has an HTTP thread of its own, the consumer, that takes the events
out of its queue and sends them. The queues are bounded: a page that stops reading is dropped, so that it
can never make the producer wait. One mutex protects the set of listeners and the state.
"""

import json
import queue
import threading
from collections import deque

QUEUE_EVENTS = 300  # about a minute of events for one page
KEEP_POINTS = 240  # the latency points of the last minute, with room to spare
KEEP_MESSAGES = 20
STATE = ("status", "processes", "tools", "demo")  # events whose newest value is the state


def encode(data):
    """One line of JSON. NaN is not JSON, so it is an error here and not in the browser."""
    return json.dumps(data, separators=(",", ":"), allow_nan=False)


class Listener:
    """A page that listens: its queue, and whether the hub has given up on it."""

    def __init__(self):
        self.queue = queue.Queue(QUEUE_EVENTS)
        self.dropped = False


class Hub:
    def __init__(self):
        self._lock = threading.Lock()  # Ch6: protects everything below
        self._listeners = set()
        self._state = {"latency": {}}
        self._points = deque(maxlen=KEEP_POINTS)
        self._messages = deque(maxlen=KEEP_MESSAGES)

    def publish(self, name, data):
        """For the Qt thread: a new event. It never waits for a page."""
        text = encode(data)  # once, and not once for each page
        with self._lock:
            self._remember(name, data)
            for listener in list(self._listeners):
                try:
                    listener.queue.put_nowait((name, text))
                except queue.Full:  # this page has stopped reading
                    listener.dropped = True
                    self._listeners.discard(listener)

    def _remember(self, name, data):
        if name in STATE:
            self._state[name] = data
        elif name == "latency_reset":
            self._state["latency"] = data
            self._points.clear()
        elif name == "latency_point":
            self._points.append(data)
        elif name == "message":
            self._messages.append(data)

    def snapshot(self):
        """Everything a page needs to draw itself now."""
        with self._lock:
            return self._snapshot()

    def _snapshot(self):
        state = dict(self._state)
        state["latency"] = dict(state["latency"], points=list(self._points))
        state["messages"] = list(self._messages)
        return state

    def listen(self):
        """A new page: its listener, and the state as JSON, which it must know first. Both are taken
        under the lock, so the page gets every later event exactly once."""
        listener = Listener()
        with self._lock:
            self._listeners.add(listener)
            return listener, encode(self._snapshot())

    def leave(self, listener):
        with self._lock:
            self._listeners.discard(listener)

    def close(self):
        """The bridge ends: every page that listens gets an end mark."""
        with self._lock:
            for listener in self._listeners:
                listener.dropped = True
                try:
                    listener.queue.put_nowait((None, None))
                except queue.Full:
                    pass  # it will see dropped
            self._listeners.clear()
