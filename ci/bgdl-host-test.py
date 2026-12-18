#!/usr/bin/env python3
# Copyright (C) 2026 BrowserPS5 contributors
#
# This file is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# CI: bgdl (poc/bgdl), built for the PC (-DBGDL_HOST: the PC's libcurl, its folders from BGDL_DATA), against a
# server of this test's own that serves one file made of known bytes, by ranges. A map and a partial file are
# made as the browser leaves them (main.cpp, multi_map_text()); bgdl must bring exactly the missing bytes and put
# the file in its folder, give everything back on "stop" with a map that tells the truth, and leave alone what
# it should not touch.
#
#   bgdl-host-test.py <bgdl built for the PC>

import http.server
import os
import random
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

SIZE = (48 << 20) + 12345
DATA = random.Random(5).randbytes(SIZE)
NAME = "test file.bin"
failures = 0


def check(fine, what):
    global failures
    print(("PASS " if fine else "FAIL ") + what, flush=True)
    if not fine:
        failures += 1


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    mode = "ok"       # ok, slow, forbidden, noranges
    asked = 0


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        server = self.server
        server.asked += 1
        if server.mode == "forbidden":
            body = b"no"
            self.send_response(403)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        match = re.match(r"bytes=(\d+)-(\d*)$", self.headers.get("Range", ""))
        if not match or server.mode == "noranges":
            self.send_response(200)
            self.send_header("Content-Length", str(SIZE))
            self.end_headers()
            self.send_bytes(0, SIZE)
            return
        first = int(match.group(1))
        last = int(match.group(2)) if match.group(2) else SIZE - 1
        last = min(last, SIZE - 1)
        self.send_response(206)
        self.send_header("Content-Range", "bytes %d-%d/%d" % (first, last, SIZE))
        self.send_header("Content-Length", str(last - first + 1))
        self.end_headers()
        self.send_bytes(first, last + 1)

    def send_bytes(self, first, end):
        step = 64 << 10
        try:
            for at in range(first, end, step):
                while self.server.mode == "stall":  # (until the test says otherwise)
                    time.sleep(0.1)
                self.wfile.write(DATA[at:min(end, at + step)])
                if self.server.mode == "slow":
                    time.sleep(0.1)  # about 650 KB/s a connection
        except (BrokenPipeError, ConnectionResetError):
            pass


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Case:
    def __init__(self, server, missing, folder=True, have=None):
        self.root = tempfile.mkdtemp(prefix="bgdl-")
        self.data = os.path.join(self.root, "data")
        self.partial = os.path.join(self.data, "partial")
        self.dest = os.path.join(self.data, "downloads") if folder else ""
        os.makedirs(self.partial)
        self.file = os.path.join(self.partial, "7-1700000000.part.multi")
        self.map = os.path.join(self.partial, "7-1700000000.part.map")
        self.port = free_port()
        self.url = "http://127.0.0.1:%d/f.bin" % server.server_address[1]
        # the browser's file: what is not missing is there (written at its place: the file may be shorter)
        with open(self.file, "wb") as f:
            at = 0
            for a, b in sorted(missing) + [(SIZE, SIZE)]:
                if a > at:
                    f.seek(at)
                    f.write(DATA[at:a])
                at = b
        self.write_map(missing)

    def write_map(self, missing, path=None):
        have = SIZE - sum(b - a for a, b in missing)
        lines = ["bps5map 1", "total %d" % SIZE, "file %s" % (path or self.file), "name " + NAME, "kind file",
                 "dir " + self.dest, "host 127.0.0.1", "url " + self.url, "ask " + self.url]
        lines += ["miss %d %d" % m for m in missing]
        lines += ["have %d" % have, "end"]
        with open(self.map, "w") as f:
            f.write("\n".join(lines) + "\n")

    def ask(self, old=False):
        path = os.path.join(self.data, "bgdl-ask.txt")
        with open(path, "w") as f:
            f.write("bgdl 1\npids 0 0\nlang fr\nagent bgdl-test\nmap %s\nend\n" % self.map)
        if old:
            os.utime(path, (time.time() - 600, time.time() - 600))

    def start(self, seq=False):
        env = dict(os.environ, BGDL_DATA=self.data, BGDL_PORT=str(self.port))
        if seq:  # written in order into its folder (as on another drive), in pieces of a MiB and 3 bytes
            env.update(BGDL_SEQ="1", BGDL_SEQ_CHUNK=str((1 << 20) + 3))
        self.err = open(os.path.join(self.root, "stderr.txt"), "w")
        return subprocess.Popen([BGDL], env=env, stderr=self.err, stdout=self.err)

    def log(self):
        try:
            with open(os.path.join(self.data, "bgdl-log.txt")) as f:
                return f.read()
        except OSError:
            return ""

    def map_text(self):
        try:
            with open(self.map) as f:
                return f.read()
        except OSError:
            return None

    def file_bytes(self, path):
        with open(path, "rb") as f:
            got = f.read()
        return got + b"\0" * (SIZE - len(got))

    def map_truthful(self):
        text = self.map_text() or ""
        missing = [tuple(map(int, m)) for m in re.findall(r"^miss (\d+) (\d+)$", text, re.M)]
        have = re.search(r"^have (\d+)$", text, re.M)
        got = self.file_bytes(self.file)
        at, fine = 0, True
        for a, b in sorted(missing) + [(SIZE, SIZE)]:
            fine = fine and got[at:a] == DATA[at:a]
            at = b
        return (fine and "\nbg 1\n" in text and text.endswith("end\n") and have is not None
                and int(have.group(1)) == SIZE - sum(b - a for a, b in missing)), missing


def run(case, timeout=60, seq=False):
    p = case.start(seq)
    try:
        return p.wait(timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        return None


def main():
    global BGDL
    BGDL = os.path.abspath(sys.argv[1])
    server = Server(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    MiB = 1 << 20

    # 1. Three ranges missing, the last at the file's end (the file is shorter than its size): all in, in its folder.
    c = Case(server, [(3 * MiB + 17, 9 * MiB), (20 * MiB, 33 * MiB + 5), (40 * MiB, SIZE)])
    c.ask()
    code = run(c)
    final = os.path.join(c.dest, NAME)
    check(code == 0, "1: bgdl ends by itself (%s)" % code)
    check(os.path.exists(final) and c.file_bytes(final) == DATA, "1: the file in its folder is the server's, byte for byte")
    check(not os.path.exists(c.map) and not os.path.exists(c.file), "1: its map and its partial are gone")
    check("Téléchargement terminé" in c.log(), "1: the screen is told, in the browser's language")

    # 2. Its name is taken in the folder: "name (2).ext", the other one left alone.
    c = Case(server, [(0, SIZE)])
    os.makedirs(c.dest)
    with open(os.path.join(c.dest, NAME), "wb") as f:
        f.write(b"mine")
    c.ask()
    run(c)
    check(open(os.path.join(c.dest, NAME), "rb").read() == b"mine", "2: the file there before is left alone")
    other = os.path.join(c.dest, "test file (2).bin")
    check(os.path.exists(other) and c.file_bytes(other) == DATA, "2: the download is \"test file (2).bin\"")

    # 3. "stop" while it runs (the browser opens again): a map that says the truth, then a second bgdl ends it.
    server.mode = "slow"
    c = Case(server, [(1 * MiB, 30 * MiB), (31 * MiB, SIZE)])
    c.ask()
    p = c.start()
    for _ in range(100):
        if "go on" in c.log():
            break
        time.sleep(0.1)
    time.sleep(2.5)
    with socket.create_connection(("127.0.0.1", c.port), timeout=10) as s:
        s.sendall(b"stop\n")
        answer = s.recv(64)
    check(answer == b"stopped 1\n", "3: \"stop\" is answered \"stopped 1\" (%r)" % answer)
    try:
        code = p.wait(10)
    except subprocess.TimeoutExpired:
        p.kill()
        code = None
    check(code == 0, "3: bgdl leaves after \"stop\" (%s)" % code)
    fine, missing = c.map_truthful()
    left = sum(b - a for a, b in missing)
    check(fine, "3: every byte the map says is in is the server's, and it has \"bg 1\"")
    check(0 < left < SIZE - 2 * MiB, "3: some came, some are left (%d bytes missing)" % left)
    check(len(missing) <= 64, "3: at most 64 ranges in the map (%d)" % len(missing))
    server.mode = "ok"
    c.ask()
    code = run(c)
    final = os.path.join(c.dest, NAME)
    check(code == 0 and os.path.exists(final) and c.file_bytes(final) == DATA, "3: a second bgdl ends it, byte for byte")

    # 4. The server refuses it (403: the link wants the browser's cookies): left to the browser, untouched.
    server.mode = "forbidden"
    c = Case(server, [(5 * MiB, SIZE)])
    before = open(c.file, "rb").read()
    c.ask()
    code = run(c)
    fine, missing = c.map_truthful()
    check(code == 0, "4: bgdl ends (%s)" % code)
    check(fine and missing == [(5 * MiB, SIZE)], "4: its map is the same, with \"bg 1\" (%s)" % missing)
    check(open(c.file, "rb").read() == before, "4: its file is untouched")
    check("reprendra" in c.log(), "4: the screen says it goes on in the browser")

    # 5. A server that gives no ranges (200 for a part): the same.
    server.mode = "noranges"
    c = Case(server, [(5 * MiB, SIZE)])
    c.ask()
    code = run(c)
    fine, missing = c.map_truthful()
    check(code == 0 and fine and missing == [(5 * MiB, SIZE)], "5: no ranges: left to the browser as it was")
    server.mode = "ok"

    # 6. Its folder was still to be chosen: all in, the file stays a partial with a map that misses nothing.
    c = Case(server, [(0, 10 * MiB)], folder=False)
    c.ask()
    code = run(c)
    fine, missing = c.map_truthful()
    check(code == 0 and fine and missing == [] and c.file_bytes(c.file) == DATA,
          "6: no folder: all in, left with its map for the browser to place")

    # 7. An old request, one for a map outside the partials, a file outside them: nothing done.
    c = Case(server, [(0, SIZE)])
    c.ask(old=True)
    run(c)
    check(c.map_text() is not None and "bg 1" not in c.map_text() and server.asked >= 0, "7: an old request does nothing")
    c.write_map([(0, SIZE)], path="/etc/passwd.part.multi")
    c.ask()
    run(c)
    check("bg 1" not in (c.map_text() or ""), "7: a map whose file is elsewhere is left as it is")

    # 8. Only one bgdl: a second one does nothing while the first has its port.
    server.mode = "stall"
    c = Case(server, [(0, SIZE)])
    c.ask()
    p = c.start()
    time.sleep(1.0)
    q = subprocess.run([BGDL], env=dict(os.environ, BGDL_DATA=c.data + "-other", BGDL_PORT=str(c.port)),
                       capture_output=True, timeout=30)
    check(q.returncode == 1, "8: a second bgdl does nothing while the first runs (%s)" % q.returncode)
    with socket.create_connection(("127.0.0.1", c.port), timeout=10) as s:
        s.sendall(b"stop\n")
        s.recv(64)
    p.wait(10)
    server.mode = "ok"

    # 9. The browser opens while bgdl runs (seen on the console on 2026-12-07: taken back, the download went at a
    #    quarter of the speed and the screen nearly stopped): "held" names what bgdl goes on with, and it goes on.
    #    The browser leaves again with downloads of its own (a fresh request, this one in it too): the new bgdl
    #    tells the one running "stop", takes its port and ends the download.
    server.mode = "slow"
    c = Case(server, [(2 * MiB, SIZE)])
    c.ask()
    p = c.start()
    for _ in range(100):
        if "go on" in c.log():
            break
        time.sleep(0.1)
    time.sleep(1.5)
    answer = b""
    with socket.create_connection(("127.0.0.1", c.port), timeout=10) as s:
        s.sendall(b"held\n")
        while True:
            got = s.recv(4096)
            if not got:
                break
            answer += got
    check(answer == ("job %s\t%s\nend\n" % (c.map, c.file)).encode(), "9: \"held\" names its map and its file (%r)" % answer)
    time.sleep(1.0)
    check(p.poll() is None, "9: bgdl goes on after \"held\"")
    check("toujours en téléchargement" in c.log(), "9: the screen says it goes on, in the browser's language")
    c.ask()
    q = c.start()
    try:
        old = p.wait(20)
    except subprocess.TimeoutExpired:
        p.kill()
        old = None
    check(old == 0, "9: the bgdl before leaves when the new one takes over (%s)" % old)
    server.mode = "ok"
    try:
        code = q.wait(60)
    except subprocess.TimeoutExpired:
        q.kill()
        code = None
    final = os.path.join(c.dest, NAME)
    check(code == 0 and os.path.exists(final) and c.file_bytes(final) == DATA, "9: the new bgdl ends it, byte for byte (%s)" % code)
    check("a bgdl before was running" in c.log(), "9: the new bgdl says it took over")

    # 10. Its folder on another drive (2026-12-18: a 197 GB download filled the console's drive): written in order
    #     there, what the partial has copied from it, what it misses brought in pieces; then renamed into its
    #     folder, the partial, its map and the hidden folder gone.
    c = Case(server, [(3 * MiB + 17, 9 * MiB), (20 * MiB, 33 * MiB + 5), (40 * MiB, SIZE)])
    c.ask()
    code = run(c, seq=True)
    final = os.path.join(c.dest, NAME)
    near = os.path.join(c.dest, ".parcial")
    check(code == 0, "10: in order: bgdl ends by itself (%s)" % code)
    check(os.path.exists(final) and c.file_bytes(final) == DATA, "10: in order: the file in its folder is the server's, byte for byte")
    check(not os.path.exists(c.map) and not os.path.exists(c.file) and not os.path.exists(near),
          "10: in order: its partial, its map and the hidden folder are gone")
    check("written in order into" in c.log() and "Téléchargement terminé" in c.log(), "10: in order: said, and the screen told")

    # 11. In order, "stop" in the middle: the map says how far ("seq"), its "miss" lines and its partial are as they
    #     were, the file on the drive has exactly that much, the server's; a second bgdl goes on from there.
    server.mode = "slow"
    c = Case(server, [(1 * MiB, SIZE)])
    before = open(c.file, "rb").read()
    c.ask()
    p = c.start(seq=True)
    for _ in range(100):
        if "go on" in c.log():
            break
        time.sleep(0.1)
    time.sleep(3.0)
    with socket.create_connection(("127.0.0.1", c.port), timeout=10) as s:
        s.sendall(b"stop\n")
        answer = s.recv(64)
    try:
        code = p.wait(10)
    except subprocess.TimeoutExpired:
        p.kill()
        code = None
    check(answer == b"stopped 1\n" and code == 0, "11: in order: \"stop\" answered and bgdl leaves (%r, %s)" % (answer, code))
    text = c.map_text() or ""
    at = re.search(r"^seq (\d+)$", text, re.M)
    at = int(at.group(1)) if at else -1
    fine, missing = c.map_truthful()
    check(fine and missing == [(1 * MiB, SIZE)] and open(c.file, "rb").read() == before,
          "11: in order: its partial and its \"miss\" lines are as they were")
    seq_file = os.path.join(c.dest, ".parcial", "7-1700000000.bgdl")
    got = open(seq_file, "rb").read() if os.path.exists(seq_file) else b""
    check(1 * MiB < at < SIZE and got == DATA[:at], "11: in order: \"seq %d\", and the file on the drive has exactly that, the server's" % at)
    server.mode = "ok"
    c.ask()
    code = run(c, seq=True)
    final = os.path.join(c.dest, NAME)
    check(code == 0 and os.path.exists(final) and c.file_bytes(final) == DATA and not os.path.exists(c.file),
          "11: in order: a second bgdl ends it, byte for byte (%s)" % code)
    check(("from %d " % at) in c.log(), "11: in order: it went on from where it was")

    server.shutdown()
    print("bgdl-host-test: %s" % ("all passed" if not failures else "%d FAILED" % failures))
    sys.exit(1 if failures else 0)


main()
