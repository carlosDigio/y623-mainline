#!/bin/sh
# Host test of the person hooks and their retries (needs cc and python3).
set -e
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
C="${CC:-cc} -Wall -Wextra -Wno-unused-function -g -pthread"
$C -fsanitize=address,undefined -o "$t/hook" tools/test-hook.c
$C -fsanitize=thread -o "$t/hook-tsan" tools/test-hook.c
$C -DHOOK_KEEP_S=4 -o "$t/hook-short" tools/test-hook.c
python3 - "$t" <<'P'
import socket, subprocess, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
t = sys.argv[1]
got, codes = [], []

class H(BaseHTTPRequestHandler):
    def do_GET(self):
        code = codes.pop(0) if codes else 200
        if code == "hang":
            time.sleep(3); return
        got.append((self.path[-1], code))
        self.send_response(code); self.end_headers()
    def log_message(self, *a): pass

def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0)); return s.getsockname()[1]

def run(name, steps, want, late=0, answers=(), exe="hook", serve=True, log=""):
    got.clear(); codes[:] = answers
    port = free_port()
    p = subprocess.Popen([f"{t}/{exe}", f"http://127.0.0.1:{port}/h", *steps.split()],
                         stderr=subprocess.PIPE, text=True)
    time.sleep(late)
    if serve:
        srv = ThreadingHTTPServer(("127.0.0.1", port), H)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
    err = p.communicate(timeout=40)[1]
    if serve:
        srv.shutdown(); srv.server_close()
    seen = "".join(s for s, c in got if c == 200)
    assert p.returncode == 0 and seen == want and log in err, (name, p.returncode, got, err)
    print("ok", name)

run("delivered once each", "w500 1 w300 0 w500", "10", log="on hook: HTTP 200")
run("server down, then back", "1 w9000", "1", late=2, log="after retrying")
run("order kept after an outage", "1 w500 0 w9000", "10", late=2)
run("back before the server: one alert, no stale gone", "1 w300 0 w300 1 w9000", "1", late=2)
run("HTTP 503 retried", "w500 1 w5000", "1", answers=(503, 502))
run("no answer retried", "w500 1 w6000", "1", answers=("hang",))
run("gives up", "1 w6000", "", exe="hook-short", serve=False, log="given up")
run("data races", "1 w200 0 w200 1 w100 0 w9000", "10", late=2, exe="hook-tsan")
P
