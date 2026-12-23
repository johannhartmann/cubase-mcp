#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Hostile and broken input must never end the server: in Cubase that would end Cubase.

    python3 tests/robustness_test.py build/bin/Release/cubase-mcp-testhost 7803
    python3 tests/robustness_test.py --attach 7720    # the extension in a running Cubase, with a disposable project

Starts its own test host (which, like Cubase, does not ignore SIGPIPE) and sends malformed JSON-RPC, invalid
headers, broken chunked bodies, deep nesting, clients that vanish mid-answer, more connections than the server
serves and audio files that lie about their size. After each group the host must still answer. Standard library only.
--attach sends the same input to a server that already runs: the only way to test the Windows transport, which has no
test host. It leaves out the blocked main thread, which needs the test host.
"""
import json
import os
import socket
import struct
import subprocess
import sys
import time
import tmpdirs  # removes its temp folders at exit

ATTACH = "--attach" in sys.argv
args = [a for a in sys.argv[1:] if a != "--attach"]
HOST_BIN = None if ATTACH else args.pop(0) if args else "build/bin/Release/cubase-mcp-testhost"
PORT = int(args[0]) if args else 7720 if ATTACH else 7803
# SO_LINGER takes two ints, on Windows two shorts
LINGER_RESET = struct.pack("hh" if os.name == "nt" else "ii", 1, 0)
failures = 0


def check(name, cond, detail=""):
    global failures
    failures += not cond
    print(f"{'ok  ' if cond else 'FAIL'} {name}{': ' + str(detail)[:160] if detail else ''}")


def raw(data, timeout=5.0):
    """send raw bytes, return the whole answer (b'' if the server closed without one)"""
    s = socket.create_connection(("127.0.0.1", PORT), timeout=timeout)
    try:
        s.sendall(data)
        out = b""
        while True:
            try:
                chunk = s.recv(65536)
            except socket.timeout:
                break
            except (ConnectionResetError, ConnectionAbortedError):  # Windows reports the refused connection as aborted
                return out or b"RESET"
            if not chunk:
                break
            out += chunk
        return out
    finally:
        s.close()


def post(body, headers=None):
    if isinstance(body, (dict, list)):
        body = json.dumps(body).encode()
    elif isinstance(body, str):
        body = body.encode()
    h = {"Host": f"127.0.0.1:{PORT}", "Content-Type": "application/json", "Content-Length": str(len(body))}
    h.update(headers or {})
    head = "POST /mcp HTTP/1.1\r\n".encode() + b"".join(
        (k.encode() if isinstance(k, str) else k) + b": " + (v.encode() if isinstance(v, str) else v) + b"\r\n"
        for k, v in h.items()) + b"\r\n"
    return raw(head + body)


def status(answer):
    try:
        return int(answer.split(b" ", 2)[1])
    except Exception:
        return None


def alive(after):
    a = post({"jsonrpc": "2.0", "id": 1, "method": "ping"})
    check(f"still answering after {after}", status(a) == 200 and (ATTACH or proc.poll() is None), a[:60])


def blocked_main_thread():
    """Cubase's main thread blocked (a plug-in waiting for itself): status still answers, calls are refused at once"""
    global PORT
    stalled = subprocess.Popen([HOST_BIN, str(PORT + 10)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               env=dict(os.environ, CUBASE_MCP_TEST_MAIN_SILENT_MS="42000"))
    try:
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", PORT + 10), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        main_port, PORT = PORT, PORT + 10
        try:
            t0 = time.time()
            a = post({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "cubase_status", "arguments": {}}})
            body = a.split(b"\r\n\r\n", 1)[-1].decode(errors="replace")
            st = json.loads(json.loads(body)["result"]["content"][0]["text"])
            check("blocked main thread: cubase_status answers at once and says so",
                  status(a) == 200 and time.time() - t0 < 3 and st["main_thread"] == {"responding": False, "silent_s": 42}
                  and "42 s" in st["note"], body[:300])
            t0 = time.time()
            a = post({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "project_overview", "arguments": {}}})
            body = a.split(b"\r\n\r\n", 1)[-1].decode(errors="replace")
            check("blocked main thread: a call that needs Cubase is refused at once, nothing changed",
                  time.time() - t0 < 3 and "has not answered" in body and "nothing was changed" in body, body[:300])
        finally:
            PORT = main_port
    finally:
        stalled.terminate()
        stalled.wait(timeout=5)


proc = None if ATTACH else subprocess.Popen([HOST_BIN, str(PORT)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
try:
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT), timeout=0.2).close()
            break
        except OSError:
            time.sleep(0.1)

    # 1. JSON-RPC fields of the wrong type: each one used to end the process
    bad = [
        {"jsonrpc": 2, "id": 1, "method": "ping"},
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": 1}},
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "clientInfo": "x"}},
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "clientInfo": {"name": 5}}},
        {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": 5, "arguments": {}}},
        {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "transfer_groove", "arguments": {"dry_run": "yes"}}},
        {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "run_command", "arguments": {"check_only": 1}}},
        [{"jsonrpc": "2.0", "id": 1, "method": "ping"}, {"jsonrpc": 7}],
    ]
    codes = [status(post(b)) for b in bad]
    check("wrong-typed JSON-RPC fields get an HTTP answer", all(c is not None for c in codes), codes)
    alive("wrong-typed fields")

    modern = {"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/call", "Mcp-Name": "x", "Accept": "application/json"}
    m = {"jsonrpc": "2.0", "id": 1, "method": "tools/call",
         "params": {"name": 5, "_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28"}}}
    check("2026-07-28 tools/call with a numeric name", status(post(m, modern)) is not None)
    e = {"jsonrpc": "2.0", "id": 1, "method": "events/poll",
         "params": {"name": "project.edited", "maxEvents": "a", "_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28"}}}
    check("events/poll with maxEvents as text",
          status(post(e, dict(modern, **{"Mcp-Method": "events/poll", "Mcp-Name": "project.edited"}))) is not None)
    alive("2026-07-28 requests of the wrong type")

    # 2. a header that is not UTF-8 ends up in a JSON answer
    a = post({"jsonrpc": "2.0", "id": 1, "method": "ping"}, {"MCP-Protocol-Version": b"\xff\xfe"})
    check("invalid UTF-8 in MCP-Protocol-Version gets an answer", status(a) is not None, a[:60])
    a = post({"jsonrpc": "2.0", "id": 1, "method": "initialize",
              "params": {"protocolVersion": "2025-06-18", "clientInfo": {"name": "t", "version": "1"}}}, {"User-Agent": b"\xc3"})
    check("invalid UTF-8 in User-Agent gets an answer", status(a) is not None, a[:60])
    alive("invalid UTF-8")

    # 3. broken chunked bodies
    head = f"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{PORT}\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n".encode()
    check("chunk size beyond the limit: 413", status(raw(head + b"fffffffffffffffe\r\nx")) == 413)
    check("negative chunk size: 400", status(raw(head + b"-2\r\nx")) == 400)
    check("chunk-size line without end: 400", status(raw(head + b"1" * 5000, timeout=3)) == 400)
    body = b'{"jsonrpc":"2.0","id":1,"method":"ping"}'
    ok = raw(head + b"%x\r\n" % len(body) + body + b"\r\n0\r\n\r\n")
    check("a valid chunked request still works", status(ok) == 200, ok[:60])
    alive("broken chunked bodies")

    # 4. nesting deep enough to overflow a thread's stack in recursive copies
    deep = '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"analyze_audio","arguments":{"x":' + "[" * 200000 + "]" * 200000 + "}}}"
    check("200000 levels of nesting: 400", status(post(deep)) == 400)
    alive("deep nesting")

    # 5. clients that vanish while the answer is written (SIGPIPE ends a process that does not ignore it)
    big = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}).encode()
    req = (f"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{PORT}\r\nContent-Type: application/json\r\n"
           f"Content-Length: {len(big)}\r\n\r\n").encode() + big
    for _ in range(40):
        s = socket.create_connection(("127.0.0.1", PORT))
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        s.sendall(req)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, LINGER_RESET)  # close with RST
        s.close()
    time.sleep(0.5)
    alive("40 clients that reset the connection mid-answer")

    # 6. more connections than the server serves
    idle = []
    for _ in range(70):
        s = socket.create_connection(("127.0.0.1", PORT))
        s.sendall(b"POST /mcp HTTP/1.1\r\n")  # never finished
        idle.append(s)
    time.sleep(0.3)
    a = post({"jsonrpc": "2.0", "id": 1, "method": "ping"})
    check("beyond the connection limit: refused (503 or reset)", status(a) == 503 or a == b"RESET", a[:40])
    for s in idle:
        s.close()
    time.sleep(0.5)
    alive("70 idle connections")

    # 7. audio files that lie about their size
    d = tmpdirs.mkdtemp(prefix="cubase-mcp-robust-")
    liar = os.path.join(d, "liar.wav")
    with open(liar, "wb") as f:  # 16-bit stereo, claims 2 GiB of data, holds 8 bytes
        f.write(b"RIFF" + struct.pack("<I", 0x7FFFFFF0) + b"WAVE" + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, 48000, 192000, 4, 16)
                + b"data" + struct.pack("<I", 0x7FFFFFE0) + b"\0" * 8)
    t0 = time.time()
    a = post({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "analyze_audio", "arguments": {"file": liar}}})
    check("WAV header claiming 2 GiB: answered at once, without allocating it", status(a) == 200 and time.time() - t0 < 5, a[-120:])
    os.remove(liar)
    os.rmdir(d)
    alive("lying audio files")

    if not ATTACH:
        blocked_main_thread()
finally:
    if proc:
        proc.terminate()
        try:
            _, err = proc.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            _, err = proc.communicate()
        if failures:
            print(err.decode(errors="replace")[-2000:])

print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
