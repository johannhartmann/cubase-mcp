# SPDX-License-Identifier: Apache-2.0
"""Bounded reads from the real stdio bridge, including Windows pipes."""
import json
import queue
import subprocess
import threading
import time


class Bridge:
    def __init__(self, executable, port, env=None):
        self.p = subprocess.Popen([executable, "--port", str(port)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, bufsize=0, env=env)
        self.buf = b""
        # Windows select() can only wait on sockets. Read the anonymous pipe
        # in a thread so the same timeout and buffering checks work everywhere.
        self.chunks = queue.Queue()
        self.received = set()
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        while True:
            data = self.p.stdout.read(65536)
            self.chunks.put(data)
            if not data:
                return

    def send(self, msg):
        self.p.stdin.write((json.dumps(msg) + "\n").encode())

    def read(self, timeout=10):
        end = time.time() + timeout
        while b"\n" not in self.buf:
            left = end - time.time()
            if left <= 0:
                return None
            try:
                chunk = self.chunks.get(timeout=left)
            except queue.Empty:
                return None
            if not chunk:
                return None
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        msg = json.loads(line)
        self.received.add(msg.get("id"))
        return msg

    def request(self, msg, timeout=10):
        self.send(msg)
        while True:
            m = self.read(timeout)
            if m is None or m.get("id") == msg["id"]:
                return m

    def close(self):
        self.p.stdin.close()
        try:
            return self.p.wait(5)
        except subprocess.TimeoutExpired:
            self.p.kill()
            return None
