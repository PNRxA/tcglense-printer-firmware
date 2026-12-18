#!/usr/bin/env python3
"""TCGLense printer device simulator (Python 3 stdlib only).

Speaks the same device protocol as the ATOM Printer firmware against a running
TCGLense API (or tools/mock_server.py), so the protocol can be proven end to
end without hardware:

  1. POST /api/printers/device/pair, print the user code + verification URL;
  2. poll POST /token every `interval` s until approved; store the tcgp_ token
     in --state-file (mode 0600). Only the server's 401 ends a pairing (then a
     new one starts) - the local `expires_in` countdown never does;
  3. long-poll GET /jobs/next?wait=N forever; for each job download the raster
     in offset/limit chunks, validate it, write it as PBM (+ PNG) into
     --dump-dir, print its sha256, and POST /ack.

Output is line-oriented and stable so runs can be diffed:

  PAIR code=ABCD-EFGH url=http://.../printers/pair?code=ABCD-EFGH expires_in=600 interval=5
  APPROVED printer_id=12 name="Desk printer"
  JOB id=7 width=384 height=620 size=29760 copies=1 sha256=<hex> file=dump/job-7.pbm
  ACK id=7 status=printed http=204

Exit codes: 0 done (--max-jobs reached / --exit-when-idle), 1 usage/network
give-up, 3 credential rejected and --no-repair given.

Examples:
  python3 tools/simulator.py --server http://localhost:8080 --dump-dir out/
  python3 tools/simulator.py --server http://localhost:8080 --fail-ack odd --fail-detail "paper jam"
"""
from __future__ import annotations

import argparse
import hashlib
import http.client
import json
import os
import random
import ssl
import struct
import sys
import time
import zlib
from urllib.parse import urlsplit

DEVICE = "/api/printers/device"
WIDTH = 384
ROW_BYTES = WIDTH // 8
MAX_HEIGHT = 1600
CHUNK = 16384
VERSION = "0.1.0-sim"


class Unauthorized(Exception):
    pass


class HttpError(Exception):
    def __init__(self, status, body=b"", retry_after=None):
        super().__init__(f"HTTP {status}")
        self.status = status
        self.body = body
        self.retry_after = retry_after


def log(*parts):
    print(*parts, flush=True)


def warn(msg):
    print(f"# {msg}", file=sys.stderr, flush=True)


# ----------------------------------------------------------------- raster files

def write_pbm(path, raster, height):
    with open(path, "wb") as f:
        f.write(f"P4\n{WIDTH} {height}\n".encode())
        f.write(raster)


def write_png(path, raster, height):
    """1-bit grayscale PNG. PNG gray 1 = white, the raster's 1 = black: invert."""
    inv = bytes(b ^ 0xFF for b in raster)
    rows = b"".join(b"\x00" + inv[y * ROW_BYTES:(y + 1) * ROW_BYTES] for y in range(height))

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", WIDTH, height, 1, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(rows, 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


# ----------------------------------------------------------------- HTTP client

class Client:
    """One keep-alive connection, re-opened on error - like the firmware."""

    def __init__(self, server, timeout=40.0):
        u = urlsplit(server.rstrip("/"))
        if u.scheme not in ("http", "https") or not u.hostname:
            raise SystemExit(f"--server must be http(s)://host[:port][/prefix], got {server!r}")
        self.https = u.scheme == "https"
        self.host = u.hostname
        self.port = u.port
        self.prefix = u.path.rstrip("/")
        self.timeout = timeout
        self.conn = None
        self.token = None

    def _connect(self):
        if self.https:
            ctx = ssl.create_default_context()  # verifies certificates
            return http.client.HTTPSConnection(self.host, self.port, timeout=self.timeout, context=ctx)
        return http.client.HTTPConnection(self.host, self.port, timeout=self.timeout)

    def request(self, method, path, body=None, auth=False, expect_json=True):
        url = self.prefix + DEVICE + path
        headers = {"User-Agent": f"tcglense-printer-sim/{VERSION}", "Accept": "application/json"}
        data = None
        if body is not None:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
        if auth:
            headers["Authorization"] = f"Bearer {self.token}"
        for attempt in (1, 2):
            if self.conn is None:
                self.conn = self._connect()
            try:
                self.conn.request(method, url, body=data, headers=headers)
                resp = self.conn.getresponse()
                raw = resp.read()
                break
            except (http.client.HTTPException, OSError):
                # A stale keep-alive connection: reconnect once, then give up.
                self.close()
                if attempt == 2:
                    raise
        if resp.getheader("Connection", "").lower() == "close":
            self.close()
        status = resp.status
        if status == 401:
            raise Unauthorized()
        if status == 429:
            raise HttpError(status, raw, resp.getheader("Retry-After"))
        if not 200 <= status < 300:
            raise HttpError(status, raw)
        if not expect_json:
            cl = resp.getheader("Content-Length")
            return raw, (int(cl) if cl is not None and cl.isdigit() else None)
        if status == 204 or not raw:
            return None
        return json.loads(raw)

    def close(self):
        if self.conn is not None:
            try:
                self.conn.close()
            except OSError:
                pass
        self.conn = None


def retry_after_seconds(value, fallback=5, cap=600):
    if value and value.strip().isdigit():
        return max(1, min(cap, int(value.strip())))
    return fallback


class Backoff:
    def __init__(self, base=1.0, cap=60.0):
        self.base, self.cap, self.n = base, cap, 0

    def next(self):
        d = min(self.cap, self.base * (2 ** self.n))
        self.n = min(self.n + 1, 32)
        return d / 2 + random.random() * d / 2

    def reset(self):
        self.n = 0


# ----------------------------------------------------------------- state file

def load_state(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save_state(path, state):
    tmp = path + ".tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(state, f, indent=2)
    os.replace(tmp, path)


# ----------------------------------------------------------------- the device

class Simulator:
    def __init__(self, args):
        self.args = args
        self.client = Client(args.server, timeout=args.wait + 15)
        self.state = load_state(args.state_file)
        self.jobs_done = 0
        self.backoff = Backoff(1.0, args.backoff_cap)

    def sleep(self, seconds):
        time.sleep(seconds)

    # -- pairing --
    def pair(self):
        attempts = 0
        while True:
            attempts += 1
            if self.args.max_pairings and attempts > self.args.max_pairings:
                warn("giving up: --max-pairings reached")
                sys.exit(1)
            try:
                p = self.client.request("POST", "/pair", {"model": self.args.model, "firmware": self.args.firmware})
            except HttpError as e:
                if e.status == 429:
                    s = retry_after_seconds(e.retry_after)
                    warn(f"/pair rate limited, retrying in {s}s")
                    self.sleep(s)
                    continue
                self.net_backoff(f"/pair failed: {e}")
                continue
            except (OSError, http.client.HTTPException) as e:
                self.net_backoff(f"/pair failed: {e}")
                continue
            except Unauthorized:
                self.net_backoff("/pair answered 401 (unexpected)")
                continue
            self.backoff.reset()
            for k in ("device_secret", "user_code", "verification_url"):
                if not isinstance(p.get(k), str) or not p[k]:
                    self.net_backoff(f"/pair response missing {k}")
                    break
            else:
                interval = max(1, min(60, int(p.get("interval") or 5)))
                expires = int(p.get("expires_in") or 600)
                log(f"PAIR code={p['user_code']} url={p['verification_url']} expires_in={expires} interval={interval}")
                if self.poll_token(p["device_secret"], interval, expires):
                    return

    def poll_token(self, secret, interval, expires):
        # Same rule as the firmware (tcgp::pairPollOutcome): only the server's
        # 401 ends a pairing. It re-arms the expiry when the user approves, so
        # `expires_in` counted locally only says whether the shown code is
        # still worth typing in - never a reason to stop polling.
        local_deadline = time.time() + expires
        said_expired = False
        while True:
            if not said_expired and time.time() >= local_deadline:
                said_expired = True
                log("CODE_EXPIRED_LOCALLY still polling until the server ends the pairing")
            self.sleep(interval)
            try:
                t = self.client.request("POST", "/token", {"device_secret": secret})
            except Unauthorized:
                warn("pairing expired or already used; starting a new one")
                return False
            except HttpError as e:
                if e.status == 429:
                    s = retry_after_seconds(e.retry_after)
                    log(f"RATE_LIMITED route=token retry_after={s}")
                    self.sleep(s)
                else:
                    self.net_backoff(f"/token failed: {e}")
                continue
            except (OSError, http.client.HTTPException) as e:
                self.net_backoff(f"/token failed: {e}")
                continue
            self.backoff.reset()
            status = t.get("status") if isinstance(t, dict) else None
            if status == "pending":
                continue
            if status == "approved":
                tok = t.get("token")
                if not isinstance(tok, str) or not tok.startswith("tcgp_") or len(tok) <= 5:
                    # Like the firmware: a bad answer is retried, never a restart.
                    self.net_backoff("/token approved without a tcgp_ token (protocol error)")
                    continue
                self.state = {
                    "server": self.args.server,
                    "token": tok,
                    "printer_id": t.get("printer_id"),
                    "name": t.get("name"),
                }
                save_state(self.args.state_file, self.state)
                log(f'APPROVED printer_id={t.get("printer_id")} name={json.dumps(t.get("name"))}')
                return True
            warn(f"unknown /token status {status!r}")

    def net_backoff(self, msg):
        d = self.backoff.next()
        if self.backoff.n > self.args.max_retries:
            warn(f"{msg}; giving up after {self.args.max_retries} retries")
            sys.exit(1)
        warn(f"{msg}; retrying in {d:.1f}s")
        self.sleep(d)

    # -- jobs --
    def jobs_loop(self):
        self.client.token = self.state["token"]
        while True:
            if self.args.max_jobs and self.jobs_done >= self.args.max_jobs:
                return
            try:
                r = self.client.request("GET", f"/jobs/next?wait={self.args.wait}", auth=True)
            except HttpError as e:
                if e.status == 429:
                    s = retry_after_seconds(e.retry_after)
                    log(f"RATE_LIMITED route=jobs/next retry_after={s}")
                    self.sleep(s)
                else:
                    self.net_backoff(f"/jobs/next failed: {e}")
                continue
            except (OSError, http.client.HTTPException) as e:
                self.net_backoff(f"/jobs/next failed: {e}")
                continue
            self.backoff.reset()
            job = r.get("job") if isinstance(r, dict) else None
            if job is None:
                if self.args.exit_when_idle:
                    log("IDLE")
                    return
                continue
            self.handle_job(job)
            self.jobs_done += 1

    def handle_job(self, job):
        jid = job.get("id")
        if not isinstance(jid, int) or jid <= 0:
            warn(f"job without a usable id: {job!r} - cannot ack")
            return
        width, height, size, copies = (job.get(k) for k in ("width", "height", "size", "copies"))
        copies = 1 if copies is None else copies
        problem = None
        if width != WIDTH:
            problem = f"width {width} != 384"
        elif not isinstance(height, int) or not 1 <= height <= MAX_HEIGHT:
            problem = f"height {height} out of range"
        elif size != ROW_BYTES * height:
            problem = f"size {size} != 48*height"
        elif not isinstance(copies, int) or not 1 <= copies <= 10:
            problem = f"copies {copies} out of range"
        raster = None
        if problem is None:
            try:
                raster = self.download(jid, size)
            except Unauthorized:
                raise
            except HttpError as e:
                if e.status == 404:
                    log(f"GONE id={jid} (404 while downloading; nothing to ack)")
                    return
                problem = f"download failed: HTTP {e.status}"
            except (OSError, http.client.HTTPException, ValueError) as e:
                problem = f"download failed: {e}"
        if self.args.corrupt and problem is None:
            problem = "simulated validation failure"
        if problem is not None:
            log(f"JOB id={jid} width={width} height={height} size={size} copies={copies} INVALID {json.dumps(problem)}")
            self.ack(jid, False, problem)
            return
        sha = hashlib.sha256(raster).hexdigest()
        fname = "-"
        if self.args.dump_dir:
            os.makedirs(self.args.dump_dir, exist_ok=True)
            fname = os.path.join(self.args.dump_dir, f"job-{jid}.pbm")
            write_pbm(fname, raster, height)
            if not self.args.no_png:
                write_png(os.path.join(self.args.dump_dir, f"job-{jid}.png"), raster, height)
        log(f"JOB id={jid} width={width} height={height} size={size} copies={copies} sha256={sha} file={fname}")
        if self.args.no_ack:
            log(f"NOACK id={jid} (simulating a device that died before acking)")
            return
        fail = self.should_fail(jid)
        self.ack(jid, not fail, self.args.fail_detail if fail else "")

    def download(self, jid, size):
        buf = bytearray()
        offset = 0
        while offset < size:
            want = min(self.args.chunk, size - offset)
            tries = 0
            while True:
                try:
                    data, clen = self.client.request(
                        "GET", f"/jobs/{jid}/raster?offset={offset}&limit={want}", auth=True, expect_json=False
                    )
                    break
                except HttpError as e:
                    if e.status == 429 and tries < 5:
                        tries += 1
                        self.sleep(retry_after_seconds(e.retry_after))
                        continue
                    raise
                except (OSError, http.client.HTTPException):
                    tries += 1
                    if tries > 3:
                        raise
                    self.sleep(self.backoff.next())
            if clen is None:
                raise ValueError(f"chunk at {offset}: no Content-Length")
            if len(data) != want or clen != want:
                raise ValueError(f"chunk at {offset}: got {len(data)} bytes, want {want}")
            buf += data
            offset += want
        return bytes(buf)

    def should_fail(self, jid):
        mode = self.args.fail_ack
        return mode == "all" or (mode == "odd" and jid % 2 == 1) or (mode == "even" and jid % 2 == 0)

    def ack(self, jid, printed, detail):
        body = {"status": "printed" if printed else "failed"}
        if detail:
            body["detail"] = detail[:200]
        for attempt in range(5):
            try:
                self.client.request("POST", f"/jobs/{jid}/ack", body, auth=True)
                log(f"ACK id={jid} status={body['status']} http=204" + (f" detail={json.dumps(detail)}" if detail else ""))
                return
            except Unauthorized:
                raise
            except HttpError as e:
                if e.status == 404:
                    log(f"ACK id={jid} status={body['status']} http=404 (job gone)")
                    return
                if e.status == 429:
                    self.sleep(retry_after_seconds(e.retry_after))
                    continue
                warn(f"ack failed: {e}")
            except (OSError, http.client.HTTPException) as e:
                warn(f"ack failed: {e}")
            self.sleep(self.backoff.next())
        warn(f"giving up acking job {jid}")

    # -- main loop --
    def run(self):
        while True:
            have = (
                not self.args.repair
                and self.state.get("server") == self.args.server
                and str(self.state.get("token", "")).startswith("tcgp_")
            )
            self.args.repair = False
            if not have:
                self.pair()
            try:
                self.jobs_loop()
                return 0
            except Unauthorized:
                log("UNAUTHORIZED credential rejected; wiping it")
                self.state = {}
                try:
                    os.remove(self.args.state_file)
                except OSError:
                    pass
                if self.args.no_repair:
                    return 3


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--server", default="http://localhost:8080", help="TCGLense base URL (default %(default)s)")
    ap.add_argument("--state-file", default=".printer-sim.json", help="where the tcgp_ token is kept (0600)")
    ap.add_argument("--dump-dir", default=None, help="write job-<id>.pbm/.png here")
    ap.add_argument("--no-png", action="store_true", help="only write PBM files")
    ap.add_argument("--repair", action="store_true", help="ignore a saved token and pair again")
    ap.add_argument("--no-repair", action="store_true", help="exit 3 instead of re-pairing after a 401")
    ap.add_argument("--wait", type=int, default=25, help="long-poll seconds for /jobs/next (0..25)")
    ap.add_argument("--chunk", type=int, default=CHUNK, help="raster bytes per request (default %(default)s)")
    ap.add_argument("--max-jobs", type=int, default=0, help="exit 0 after N jobs (0 = forever)")
    ap.add_argument("--exit-when-idle", action="store_true", help="exit 0 the first time /jobs/next is empty")
    ap.add_argument("--max-pairings", type=int, default=0, help="give up after N pairing attempts")
    ap.add_argument("--max-retries", type=int, default=20, help="consecutive network failures before giving up")
    ap.add_argument("--backoff-cap", type=float, default=60.0)
    ap.add_argument("--fail-ack", choices=("none", "all", "odd", "even"), default="none",
                    help="ack these job ids as failed (after downloading them)")
    ap.add_argument("--fail-detail", default="simulated failure", help="detail sent with a failed ack")
    ap.add_argument("--corrupt", action="store_true", help="treat every raster as invalid (ack failed, write nothing)")
    ap.add_argument("--no-ack", action="store_true", help="download but never ack (a device that died)")
    ap.add_argument("--model", default="atom-printer-sim")
    ap.add_argument("--firmware", default=VERSION)
    a = ap.parse_args(argv)
    a.wait = max(0, min(25, a.wait))
    if a.chunk < 1:
        ap.error("--chunk must be >= 1")
    a.server = a.server.rstrip("/")
    return a


def main(argv=None):
    args = parse_args(argv)
    try:
        return Simulator(args).run()
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
