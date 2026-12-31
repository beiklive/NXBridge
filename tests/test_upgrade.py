"""Signed OTA trigger state and CLI. No external network, device or pairing required."""
from contextlib import redirect_stdout
import hashlib
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

from host import nx


class TestUpgrade(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.relay = nx.Relay(dict(operator="a" * 64, device="b" * 64), self.root)
        self.session = "1" * 16
        self.op = {"Authorization": "Bearer " + "a" * 64, "X-NXB-Session": self.session}
        self.dev = {"Authorization": "Bearer " + "b" * 64, "X-NXB-Session": self.session,
                    "X-NXB-Protocol": "2", "X-NXB-Ack": "-"}
        self.report = dict(schema=1, complete=True, scope="foreground_nro", run="test",
                           checks=[], remote_update=True, version="0.0.9")
        self.manifest = self.root / "manifest.txt"
        self.nro = self.root / "NXBridge.nro"
        self.nro.write_bytes(bytes(0x4000))
        self.sha = hashlib.sha256(self.nro.read_bytes()).hexdigest()
        self.params = f"0.0.14 {self.sha}"
        # Only the device checks the signature. The relay checks the envelope and hash.
        self.text = f"NXBridge 0.0.14 16384 {self.sha} " + "c" * 128
        self.manifest.write_bytes(self.text.encode())
        self.assertEqual(self.poll(), (200, "idle"))

    def poll(self, session=None, ack="-", result="ok", **fields):
        headers = {**self.dev, "X-NXB-Session": session or self.session, "X-NXB-Ack": ack,
                   "X-NXB-Result": result}
        body = json.dumps({**self.report, **fields}).encode()
        return self.relay.dispatch("/v1/poll", "POST", headers, body)

    def submit(self, params=None, headers=None):
        data = self.params.encode() if params is None else params
        return self.relay.dispatch("/v1/upgrade", "POST", headers or self.op, data)

    def status(self):
        return self.relay.dispatch("/v1/status", "GET", self.op, b"")[1]

    def deliver(self):
        code, job = self.submit()
        self.assertEqual(code, 202)
        self.assertEqual(job["state"], "queued")
        self.assertEqual(job, self.status()["upgrade"])
        request = job["request"]
        self.assertEqual(self.poll(), (200, f"upgrade {request} {self.params}"))
        self.assertEqual(self.status()["upgrade"]["state"], "delivered")
        self.assertEqual(self.poll(), (200, "idle"))
        self.assertEqual(self.submit()[0], 409)
        return request

    def test_role_capability_and_session(self):
        self.assertIn("signed_update", self.status()["features"])
        self.assertEqual(self.submit(headers=self.dev)[0], 401)
        for tag in ("", "2" * 16):
            self.assertEqual(self.submit(headers={**self.op, "X-NXB-Session": tag})[0], 409)
        for capability in (False, 1, "true", None):
            self.poll(remote_update=capability)
            self.assertNotIn("signed_update", self.status()["features"])
            self.assertEqual(self.submit()[0], 409)
        self.dev["X-NXB-Protocol"] = "1"
        self.poll()
        self.assertNotIn("signed_update", self.status()["features"])
        self.assertEqual(self.submit()[0], 409)
        self.dev["X-NXB-Protocol"] = "2"
        self.assertEqual(self.poll(scope="sysmodule", run=self.session, armed=True, remaining=None)[0], 200)
        self.assertNotIn("signed_update", self.status()["features"])
        self.assertEqual(self.submit()[0], 409)
        self.assertIsNone(self.status()["upgrade"])

    def test_target_must_match_newer_local_release(self):
        for bad in ("0.0.014", "0.14", "0.0.14.1", "0.0.14/evil"):
            self.assertEqual(self.submit(f"{bad} {self.sha}".encode())[0], 400)
        for bad in (b"", b"\xff", self.params.encode() + b"\n", self.params.upper().encode()):
            self.assertEqual(self.submit(bad)[0], 400)
        for current in ("0.0.14", "0.0.15", "0.1.0", "0.0.08", None):
            self.poll(version=current)
            self.assertEqual(self.submit()[0], 409)
        self.poll()
        self.assertEqual(self.submit(b"0.0.14 " + b"0" * 64)[0], 409)
        for text in (self.text[:-1], self.text.replace("16384", "16385"), self.text.replace(".14", ".15")):
            self.manifest.write_bytes(text.encode())
            self.assertEqual(self.submit()[0], 409)
        self.manifest.write_bytes(self.text.encode())
        self.nro.write_bytes(b"x" * 16384)
        self.assertEqual(self.submit()[0], 409)
        self.nro.unlink()
        self.assertEqual(self.submit()[0], 409)
        self.assertIsNone(self.status()["pending"])

    def test_resume_after_reload(self):
        with patch.object(nx.time, "monotonic") as clock:
            clock.return_value = 100
            self.poll()
            request = self.deliver()
            self.poll(ack=request)
            self.assertEqual(self.status()["upgrade"]["state"], "delivered")
            self.poll(ack=request, resumed_update=request, version="0.0.14")
            self.assertEqual(self.status()["upgrade"]["state"], "delivered")
            clock.return_value += 90
            self.assertFalse(self.status()["online"])
            self.assertEqual(self.status()["pending"], request)
            self.poll(session="2" * 16, resumed_update=request, version="0.0.14")
            status = self.status()
            self.assertIsNone(status["pending"])
            self.assertEqual(status["upgrade"], dict(request=request, version="0.0.14",
                                                     sha256=self.sha, state="completed"))
            self.assertEqual(self.relay.dispatch("/v1/screenshot", "POST", self.op, b"")[0], 202)

    def test_failure_and_wrong_resume(self):
        request = self.deliver()
        self.poll(ack=request, result="update_failed")
        self.assertEqual(self.status()["upgrade"]["error"], "update_failed")
        self.assertEqual(self.status()["upgrade"]["state"], "failed")
        self.assertIsNone(self.status()["pending"])
        request = self.deliver()
        self.poll(session="2" * 16, resumed_update=request, version="0.0.13")
        self.assertEqual(self.status()["upgrade"]["state"], "failed")
        self.assertIsNone(self.status()["pending"])
        self.poll()
        self.deliver()
        self.poll(session="3" * 16, version="0.0.14", resumed_update="bad")
        self.assertEqual(self.status()["upgrade"]["error"], "session_changed")

    def test_queue_and_delivery_deadlines(self):
        with patch.object(nx.time, "monotonic") as clock:
            clock.return_value = 200
            self.poll()
            self.assertEqual(self.submit()[0], 202)
            self.assertEqual(self.submit()[0], 409)
            self.assertEqual(self.relay.dispatch("/v1/screenshot", "POST", self.op, b"")[0], 409)
            clock.return_value += nx.LIVE
            self.assertEqual(self.poll(), (200, "idle"))
            self.assertEqual(self.status()["upgrade"]["state"], "expired")
            request = self.deliver()
            clock.return_value += nx.RELOAD_WAIT
            self.poll(session="2" * 16, resumed_update=request, version="0.0.14")
            self.assertEqual(self.status()["upgrade"]["state"], "expired")
            self.assertIsNone(self.status()["pending"])

    def test_cli_posts_once_and_waits(self):
        config = self.root / "operator.json"
        config.write_text("{}")
        boot = self.status()
        job = dict(request="f"*16, version="0.0.14", sha256=self.sha, state="queued")
        args = ["nx", "upgrade", "--config", str(config), "--manifest", str(self.manifest), "--wait"]
        output = StringIO()
        with patch.object(nx, "call") as call, patch.object(nx.time, "sleep"), \
                patch.object(sys, "argv", args), redirect_stdout(output):
            call.side_effect = [boot, job, {"online": False, "upgrade": dict(job, state="delivered")},
                                {"upgrade": dict(job, state="completed")}]
            nx.main()
            self.assertEqual(json.loads(output.getvalue())["state"], "completed")
            self.assertEqual([c.args[1] for c in call.call_args_list], ["status", "upgrade", "status", "status"])
            self.assertEqual(call.call_args_list[1].kwargs["sync_session"], self.session)
            self.assertEqual(call.call_args_list[1].args[-1], self.params.encode())
            call.reset_mock()
            call.side_effect = [boot, TimeoutError("lost response")]
            with self.assertRaises(TimeoutError):
                nx.main()
            self.assertEqual(call.call_count, 2)
