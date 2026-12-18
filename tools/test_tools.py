#!/usr/bin/env python3
"""End-to-end tests: tools/simulator.py against tools/mock_server.py.

    python3 -m unittest tools/test_tools.py -v      (stdlib only)
"""
import base64
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mock_server  # noqa: E402

SIM = os.path.join(HERE, "simulator.py")


class MockFixture:
    def __init__(self, *extra):
        self.args = mock_server.parse_args(["--port", "0", "--quiet", "--interval", "1", *extra])
        self.srv = mock_server.make_server(self.args)
        self.url = f"http://127.0.0.1:{self.srv.server_address[1]}"
        self.thread = threading.Thread(target=self.srv.serve_forever, daemon=True)
        self.thread.start()

    def post(self, path, body):
        req = urllib.request.Request(self.url + path, data=json.dumps(body).encode(), method="POST",
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req) as r:
            return json.loads(r.read() or b"null")

    def state(self):
        with urllib.request.urlopen(self.url + "/mock/state") as r:
            return json.loads(r.read())

    def stop(self):
        self.srv.shutdown()
        self.srv.server_close()


def run_sim(url, tmp, *extra, timeout=60):
    cmd = [sys.executable, SIM, "--server", url, "--state-file", os.path.join(tmp, "state.json"),
           "--dump-dir", os.path.join(tmp, "dump"), "--wait", "1", "--max-retries", "3", *extra]
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def lines(out, prefix):
    return [l for l in out.splitlines() if l.startswith(prefix)]


class EndToEnd(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory(prefix="tcgp-sim-")
        self.tmp = self._td.name
        self.addCleanup(self._td.cleanup)

    def test_pair_download_ack(self):
        m = MockFixture("--auto-approve", "0.5", "--demo-jobs", "2", "--demo-height", "700")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--max-jobs", "2", "--chunk", "16384")
            self.assertEqual(rc, 0, err)
            self.assertEqual(len(lines(out, "PAIR ")), 1)
            self.assertEqual(len(lines(out, "APPROVED ")), 1)
            st = m.state()
            jobs = {j["id"]: j for j in st["jobs"]}
            for l in lines(out, "JOB "):
                f = dict(kv.split("=", 1) for kv in l.split()[1:])
                j = jobs[int(f["id"])]
                self.assertEqual(f["sha256"], j["sha256"])
                self.assertEqual(int(f["size"]), 48 * 700)  # 33600 bytes = 3 chunks
                with open(f["file"], "rb") as fh:
                    pbm = fh.read()
                self.assertTrue(pbm.startswith(b"P4\n384 700\n"))
                self.assertEqual(hashlib.sha256(pbm[len(b"P4\n384 700\n"):]).hexdigest(), j["sha256"])
                self.assertTrue(os.path.exists(f["file"][:-4] + ".png"))
            self.assertEqual(sorted(j["status"] for j in st["jobs"]), ["printed", "printed"])
            # Token kept with 0600 and reused on the next run (no new pairing).
            sf = os.path.join(self.tmp, "state.json")
            self.assertEqual(os.stat(sf).st_mode & 0o777, 0o600)
            raw = bytes(range(96))
            m.post("/mock/jobs", {"height": 2, "raster": base64.b64encode(raw).decode()})
            rc, out, err = run_sim(m.url, self.tmp, "--max-jobs", "1", "--fail-ack", "all", "--fail-detail", "jam")
            self.assertEqual(rc, 0, err)
            self.assertEqual(lines(out, "PAIR "), [])
            self.assertIn(f"sha256={hashlib.sha256(raw).hexdigest()}", out)
            failed = [j for j in m.state()["jobs"] if j["status"] == "failed"]
            self.assertEqual(len(failed), 1)
            self.assertEqual(failed[0]["detail"], "jam")
        finally:
            m.stop()

    def test_small_chunks_and_idle_exit(self):
        m = MockFixture("--auto-approve", "0.2", "--demo-jobs", "1", "--demo-height", "100")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--chunk", "1000", "--exit-when-idle")
            self.assertEqual(rc, 0, err)
            self.assertEqual(len(lines(out, "JOB ")), 1)
            self.assertIn("IDLE", out)
        finally:
            m.stop()

    def test_corrupt_acks_failed_and_writes_nothing(self):
        m = MockFixture("--auto-approve", "0.2", "--demo-jobs", "1")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--max-jobs", "1", "--corrupt")
            self.assertEqual(rc, 0, err)
            self.assertIn("INVALID", out)
            self.assertFalse(os.path.exists(os.path.join(self.tmp, "dump")))
            self.assertEqual(m.state()["jobs"][0]["status"], "failed")
        finally:
            m.stop()

    def test_revoked_token_repairs_or_exits(self):
        m = MockFixture("--auto-approve", "0.2")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--exit-when-idle")
            self.assertEqual(rc, 0, err)
            m.post("/mock/revoke", {})
            rc, out, err = run_sim(m.url, self.tmp, "--exit-when-idle", "--no-repair")
            self.assertEqual(rc, 3)
            self.assertIn("UNAUTHORIZED", out)
            self.assertFalse(os.path.exists(os.path.join(self.tmp, "state.json")))
            rc, out, err = run_sim(m.url, self.tmp, "--exit-when-idle")
            self.assertEqual(rc, 0, err)
            self.assertEqual(len(lines(out, "APPROVED ")), 1)
        finally:
            m.stop()

    def test_rate_limited_token_poll(self):
        m = MockFixture("--auto-approve", "2.5", "--rate-limit-every", "2")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--exit-when-idle")
            self.assertEqual(rc, 0, err)
            self.assertTrue(lines(out, "RATE_LIMITED route=token retry_after=1"))
            self.assertEqual(len(lines(out, "APPROVED ")), 1)
        finally:
            m.stop()

    def test_expired_pairing_restarts(self):
        m = MockFixture("--pair-ttl", "2")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--exit-when-idle", "--max-pairings", "2")
            self.assertEqual(rc, 1)
            self.assertEqual(len(lines(out, "PAIR ")), 2)
        finally:
            m.stop()

    def test_late_approval_after_local_expiry_still_pairs(self):
        # The device's countdown of expires_in runs out before the user approves;
        # the server's pairing is still alive, so the device keeps polling and pairs.
        m = MockFixture("--pair-ttl", "30", "--advertised-ttl", "1", "--auto-approve", "2.5")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--exit-when-idle", "--max-pairings", "1")
            self.assertEqual(rc, 0, err)
            self.assertTrue(lines(out, "CODE_EXPIRED_LOCALLY"))
            self.assertEqual(len(lines(out, "PAIR ")), 1)
            self.assertEqual(len(lines(out, "APPROVED ")), 1)
        finally:
            m.stop()

    def test_mock_contract_edges(self):
        m = MockFixture("--auto-approve", "0.2", "--demo-jobs", "1", "--demo-height", "10")
        try:
            rc, out, err = run_sim(m.url, self.tmp, "--max-jobs", "1", "--no-ack")
            self.assertEqual(rc, 0, err)
            with open(os.path.join(self.tmp, "state.json")) as fh:
                tok = json.load(fh)["token"]
            jid = m.state()["jobs"][0]["id"]

            def get(path, token=tok):
                req = urllib.request.Request(m.url + path, headers={"Authorization": f"Bearer {token}"})
                try:
                    with urllib.request.urlopen(req) as r:
                        return r.status, r.read(), r.headers
                except urllib.error.HTTPError as e:
                    return e.code, e.read(), e.headers

            s, body, h = get(f"/api/printers/device/jobs/{jid}/raster?offset=0&limit=100000")
            self.assertEqual((s, len(body), h["Content-Length"]), (200, 480, "480"))
            s, body, _ = get(f"/api/printers/device/jobs/{jid}/raster?offset=480&limit=10")
            self.assertEqual(s, 416)
            s, _, _ = get(f"/api/printers/device/jobs/{jid}/raster", token="tcgl_nope")
            self.assertEqual(s, 401)
            # Claimed jobs are never re-delivered.
            s, body, _ = get("/api/printers/device/jobs/next?wait=0")
            self.assertEqual(json.loads(body), {"job": None})
        finally:
            m.stop()


if __name__ == "__main__":
    unittest.main()
