#!/usr/bin/env python3
"""A tiny stand-in for the TCGLense printer *device* API (Python 3 stdlib only).

It implements the device protocol the firmware speaks, so the firmware and
tools/simulator.py can be developed without a TCGLense instance:

    POST /api/printers/device/pair
    POST /api/printers/device/token
    GET  /api/printers/device/jobs/next?wait=0..25
    GET  /api/printers/device/jobs/{id}/raster?offset=&limit=
    POST /api/printers/device/jobs/{id}/ack

plus a few /mock/* admin routes that play the part of the signed-in user:

    POST /mock/approve   {"code": "ABCD-EFGH", "name": "Desk printer"}
    POST /mock/jobs      {"height": 200, "copies": 1, "title": "..."}           (test pattern)
                         {"height": 2, "raster": "<base64 of 96 bytes>"}       (exact bytes)
    POST /mock/revoke    {}  -> every printer token stops working (401)
    GET  /mock/state     -> pairings, printers, jobs (with sha256) and acks

It is NOT the real server: no database, no per-user anything, one shared queue
per printer token, and only the validation the device can observe. The real
contract lives in TCGLense's docs/api-contracts.md (thermal-printer device
protocol section).

Choices this mock makes where the contract lets the server pick:
  * an out-of-range raster offset answers 416;
  * a raster request with no offset/limit returns the whole raster.

Run:  python3 tools/mock_server.py --port 8080 --auto-approve 3 --demo-jobs 2
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import re
import secrets
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
WIDTH = 384
ROW_BYTES = WIDTH // 8
MAX_HEIGHT = 1600
CHUNK_CAP = 16384
DEVICE = "/api/printers/device"


def norm_code(code: str) -> str:
    return re.sub(r"[-\s]", "", code or "").upper()


def test_pattern(job_id: int, height: int) -> bytes:
    """Deterministic 384-wide raster: a border, a diagonal, and per-job stripes."""
    rows = []
    for y in range(height):
        row = bytearray(ROW_BYTES)

        def put(x):
            if 0 <= x < WIDTH:
                row[x >> 3] |= 0x80 >> (x & 7)

        if y < 2 or y >= height - 2:
            for x in range(WIDTH):
                put(x)
        put(0), put(1), put(WIDTH - 2), put(WIDTH - 1)
        put(int(y * (WIDTH - 1) / max(1, height - 1)))
        # stripes whose width encodes the job id, so jobs differ visibly
        if (y // (4 + job_id % 8)) % 2 == 0:
            for x in range(16, 16 + 8 * (1 + job_id % 6)):
                put(x)
        rows.append(bytes(row))
    return b"".join(rows)


class State:
    def __init__(self, args):
        self.args = args
        self.lock = threading.Condition()
        self.pairings = {}  # sha256(secret) -> dict
        self.printers = {}  # sha256(token) -> dict(id, name, revoked)
        self.jobs = {}  # id -> dict
        self.next_printer_id = 1
        self.next_job_id = 1
        self.token_polls = 0
        self.log = []

    # ---- helpers (call with lock held) ----
    def printer_for(self, auth_header):
        if not auth_header or not auth_header.startswith("Bearer "):
            return None
        tok = auth_header[len("Bearer "):].strip()
        if not tok.startswith("tcgp_"):
            return None
        p = self.printers.get(hashlib.sha256(tok.encode()).hexdigest())
        if not p or p["revoked"]:
            return None
        return p

    def approve(self, code, name="Mock printer"):
        want = norm_code(code)
        now = time.time()
        for pr in self.pairings.values():
            if pr["code"] == want and not pr["approved"] and not pr["consumed"] and pr["expires"] > now:
                pr["approved"] = True
                pr["name"] = name
                # Like the server: approval re-arms the expiry (the device's
                # exchange window), so a late approval can still be collected.
                pr["expires"] = now + self.args.pair_ttl
                self.lock.notify_all()
                return True
        return False

    def add_job(self, printer_id, height, copies=1, title="test", raster=None):
        jid = self.next_job_id
        self.next_job_id += 1
        if raster is None:
            raster = test_pattern(jid, height)
        self.jobs[jid] = {
            "id": jid,
            "printer_id": printer_id,
            "title": title,
            "width": WIDTH,
            "height": height,
            "size": len(raster),
            "copies": copies,
            "raster": raster,
            "sha256": hashlib.sha256(raster).hexdigest(),
            "status": "queued",
            "detail": None,
            "created": time.time(),
        }
        self.lock.notify_all()
        return jid


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"  # keep-alive, like the real server
    server_version = "tcglense-mock/0.1"

    @property
    def st(self) -> State:
        return self.server.state  # type: ignore[attr-defined]

    def log_message(self, fmt, *a):
        if not self.server.quiet:  # type: ignore[attr-defined]
            sys.stderr.write("mock: " + (fmt % a) + "\n")

    # ---- response helpers ----
    def send_json(self, code, obj, headers=None):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def send_empty(self, code, headers=None):
        self.send_response(code)
        self.send_header("Content-Length", "0")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()

    def unauthorized(self):
        self.send_json(401, {"error": "unauthorized"})

    def not_found(self):
        self.send_json(404, {"error": "not found"})

    def read_json(self):
        n = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(n) if n else b""
        if not raw:
            return {}
        try:
            v = json.loads(raw)
            return v if isinstance(v, dict) else None
        except ValueError:
            return None

    # ---- routing ----
    def do_POST(self):
        url = urlparse(self.path)
        path = url.path
        body = self.read_json()
        if body is None:
            return self.send_json(400, {"error": "bad json"})
        if path == DEVICE + "/pair":
            return self.pair(body)
        if path == DEVICE + "/token":
            return self.token(body)
        m = re.fullmatch(DEVICE + r"/jobs/(\d+)/ack", path)
        if m:
            return self.ack(int(m.group(1)), body)
        if path == "/mock/approve":
            with self.st.lock:
                ok = self.st.approve(body.get("code", ""), body.get("name", "Mock printer"))
            return self.send_json(200 if ok else 404, {"approved": ok})
        if path == "/mock/jobs":
            return self.mock_add_job(body)
        if path == "/mock/revoke":
            with self.st.lock:
                for p in self.st.printers.values():
                    p["revoked"] = True
            return self.send_json(200, {"revoked": True})
        return self.not_found()

    def do_GET(self):
        url = urlparse(self.path)
        q = parse_qs(url.query)
        if url.path == DEVICE + "/jobs/next":
            return self.next_job(q)
        m = re.fullmatch(DEVICE + r"/jobs/(\d+)/raster", url.path)
        if m:
            return self.raster(int(m.group(1)), q)
        if url.path == "/mock/state":
            return self.mock_state()
        return self.not_found()

    # ---- device routes ----
    def pair(self, body):
        st = self.st
        model = str(body.get("model", ""))[:40]
        firmware = str(body.get("firmware", ""))[:40]
        secret = secrets.token_hex(32)
        code = "".join(secrets.choice(ALPHABET) for _ in range(8))
        shown = code[:4] + "-" + code[4:]
        with st.lock:
            st.pairings[hashlib.sha256(secret.encode()).hexdigest()] = {
                "code": code,
                "model": model,
                "firmware": firmware,
                "expires": time.time() + st.args.pair_ttl,
                "approved": False,
                "consumed": False,
                "name": None,
            }
            st.log.append(("pair", shown))
        if st.args.auto_approve is not None:
            t = threading.Timer(st.args.auto_approve, lambda: self._auto_approve(shown))
            t.daemon = True
            t.start()
        self.send_json(
            200,
            {
                "device_secret": secret,
                "user_code": shown,
                "verification_url": f"{st.args.public_url}/printers/pair?code={shown}",
                "expires_in": st.args.advertised_ttl if st.args.advertised_ttl is not None else st.args.pair_ttl,
                "interval": st.args.interval,
            },
        )

    def _auto_approve(self, code):
        with self.st.lock:
            self.st.approve(code, "Auto-approved printer")

    def token(self, body):
        st = self.st
        secret = str(body.get("device_secret", ""))
        with st.lock:
            st.token_polls += 1
            if st.args.rate_limit_every and st.token_polls % st.args.rate_limit_every == 0:
                return self.send_json(429, {"error": "slow down"}, {"Retry-After": "1"})
            pr = st.pairings.get(hashlib.sha256(secret.encode()).hexdigest())
            if not pr or pr["consumed"] or pr["expires"] <= time.time():
                return self.unauthorized()
            if not pr["approved"]:
                return self.send_json(200, {"status": "pending"})
            pr["consumed"] = True
            token = "tcgp_" + secrets.token_urlsafe(32)
            pid = st.next_printer_id
            st.next_printer_id += 1
            st.printers[hashlib.sha256(token.encode()).hexdigest()] = {
                "id": pid,
                "name": pr["name"],
                "revoked": False,
                "last_seen": None,
            }
            st.log.append(("approved", pid))
            for _ in range(st.args.demo_jobs):
                st.add_job(pid, st.args.demo_height, title="demo")
        self.send_json(200, {"status": "approved", "token": token, "printer_id": pid, "name": pr["name"]})

    def next_job(self, q):
        st = self.st
        try:
            wait = int((q.get("wait") or ["0"])[0])
        except ValueError:
            return self.send_json(400, {"error": "bad wait"})
        wait = max(0, min(25, wait))
        deadline = time.time() + wait
        with st.lock:
            p = st.printer_for(self.headers.get("Authorization"))
            if not p:
                return self.unauthorized()
            p["last_seen"] = time.time()
            while True:
                if p["revoked"]:
                    return self.unauthorized()
                queued = sorted(
                    (j for j in st.jobs.values() if j["printer_id"] == p["id"] and j["status"] == "queued"),
                    key=lambda j: j["id"],
                )
                if queued:
                    j = queued[0]
                    j["status"] = "sent"  # claimed: delivered at most once
                    meta = {k: j[k] for k in ("id", "width", "height", "size", "copies")}
                    return self.send_json(200, {"job": meta})
                left = deadline - time.time()
                if left <= 0:
                    return self.send_json(200, {"job": None})
                st.lock.wait(timeout=min(left, 1.0))

    def raster(self, jid, q):
        st = self.st
        with st.lock:
            p = st.printer_for(self.headers.get("Authorization"))
            if not p:
                return self.unauthorized()
            j = st.jobs.get(jid)
            if not j or j["printer_id"] != p["id"] or j["status"] != "sent":
                return self.not_found()
            data = j["raster"]
        try:
            offset = int((q.get("offset") or ["0"])[0])
            limit = int((q.get("limit") or [str(len(data))])[0])
        except ValueError:
            return self.send_json(400, {"error": "bad range"})
        if "limit" in q:
            limit = min(limit, st.args.chunk_cap)
        if offset < 0 or limit < 0:
            return self.send_json(400, {"error": "bad range"})
        if offset >= len(data) and len(data) > 0:
            return self.send_empty(416)
        chunk = data[offset : offset + limit]
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(chunk)))
        self.end_headers()
        self.wfile.write(chunk)

    def ack(self, jid, body):
        st = self.st
        status = body.get("status")
        detail = body.get("detail")
        if status not in ("printed", "failed") or (detail is not None and not isinstance(detail, str)):
            return self.send_json(422, {"error": "bad ack"})
        if detail is not None and len(detail) > 200:
            return self.send_json(422, {"error": "detail too long"})
        with st.lock:
            p = st.printer_for(self.headers.get("Authorization"))
            if not p:
                return self.unauthorized()
            j = st.jobs.get(jid)
            if not j or j["printer_id"] != p["id"]:
                return self.not_found()
            if j["status"] == status:  # idempotent repeat
                return self.send_empty(204)
            if j["status"] != "sent":
                return self.not_found()
            j["status"] = status
            j["detail"] = detail
            j["raster"] = b""  # dropped on ack, like the real server
            st.log.append(("ack", jid, status, detail))
        self.send_empty(204)

    # ---- mock admin ----
    def mock_add_job(self, body):
        st = self.st
        raster = None
        if "raster" in body:
            try:
                raster = base64.b64decode(body["raster"], validate=True)
            except (ValueError, TypeError):
                return self.send_json(422, {"error": "bad base64"})
        height = int(body.get("height", 0) or (len(raster) // ROW_BYTES if raster else 0))
        copies = int(body.get("copies", 1))
        if not (1 <= height <= MAX_HEIGHT) or not (1 <= copies <= 10):
            return self.send_json(422, {"error": "bad height/copies"})
        if raster is not None and len(raster) != ROW_BYTES * height:
            return self.send_json(422, {"error": "size mismatch"})
        with st.lock:
            pid = body.get("printer_id")
            if pid is None:
                if not st.printers:
                    return self.send_json(409, {"error": "no printer paired yet"})
                pid = max(p["id"] for p in st.printers.values())
            jid = st.add_job(int(pid), height, copies, str(body.get("title", "test")), raster)
            sha = st.jobs[jid]["sha256"]
        self.send_json(201, {"id": jid, "sha256": sha})

    def mock_state(self):
        st = self.st
        with st.lock:
            out = {
                "pairings": [
                    {k: v for k, v in pr.items() if k != "expires"} for pr in st.pairings.values()
                ],
                "printers": [{k: v for k, v in p.items()} for p in st.printers.values()],
                "jobs": [{k: v for k, v in j.items() if k != "raster"} for j in st.jobs.values()],
                "token_polls": st.token_polls,
            }
        self.send_json(200, out)


def make_server(args) -> ThreadingHTTPServer:
    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    srv.daemon_threads = True
    srv.state = State(args)  # type: ignore[attr-defined]
    srv.quiet = args.quiet  # type: ignore[attr-defined]
    if not args.public_url:
        args.public_url = f"http://{args.host}:{srv.server_address[1]}"
    return srv


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080, help="0 = pick a free port (printed on start)")
    ap.add_argument("--public-url", default="", help="base for verification_url (default http://host:port)")
    ap.add_argument("--pair-ttl", type=int, default=600, help="pairing lifetime, seconds (contract: 600)")
    ap.add_argument("--advertised-ttl", type=int, default=None, metavar="SECONDS",
                    help="expires_in told to the device (default: --pair-ttl); set it lower to model an "
                         "approval landing after the device's own countdown ran out")
    ap.add_argument("--interval", type=int, default=5, help="/token poll interval the device is told")
    ap.add_argument("--auto-approve", type=float, default=None, metavar="SECONDS",
                    help="approve every pairing this many seconds after /pair")
    ap.add_argument("--demo-jobs", type=int, default=0, help="queue N test-pattern jobs when a printer is approved")
    ap.add_argument("--demo-height", type=int, default=240)
    ap.add_argument("--rate-limit-every", type=int, default=0, metavar="N",
                    help="answer every Nth /token poll with 429 + Retry-After: 1")
    ap.add_argument("--chunk-cap", type=int, default=CHUNK_CAP, help="cap on raster `limit` (contract: 16384)")
    ap.add_argument("--quiet", action="store_true")
    return ap.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    srv = make_server(args)
    print(f"mock TCGLense printer API on http://{args.host}:{srv.server_address[1]}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
