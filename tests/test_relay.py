"""Tests the host and the same C++ HTTPS poller built by make preview."""
from pathlib import Path
import json
import os
import ssl
import subprocess
import tempfile
import threading
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

from host import nx


class TestRelay(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.path = Path(self.folder.name) / "private"
        nx.init(self.path, "https://localhost")
        self.tokens = json.loads((self.path / "relay.json").read_text())
        self.relay = nx.Relay(self.tokens)
        self.device = {"Authorization": "Bearer " + self.tokens["device"],
                       "X-NXB-Session": "0" * 16, "X-NXB-Ack": "-"}
        self.op = {"Authorization": "Bearer " + self.tokens["operator"]}
        self.data = dict(schema=1, run="one", checks=[], scope="foreground_nro", complete=True)

    def send(self, path, headers, report=None):
        body = json.dumps(report).encode() if report else b""
        return self.relay.dispatch("/v1/" + path, "GET" if path == "status" else "POST", headers, body)

    @unittest.skipUnless(Path("build/preview.exe").exists(),"Build the C++ harness first")
    def test_activity_notifications(self):
        lines=subprocess.check_output(["build/preview.exe","--awake"],timeout=5).splitlines()
        failed, state, stopped=map(json.loads,lines)
        self.assertEqual(failed,dict(active=False,reports=1,result=17))
        self.assertEqual(stopped,dict(active=False,reports=0,result=None))
        self.device.update({"X-NXB-Protocol":"2","X-NXB-Session":state["run"]})
        self.assertEqual(self.send("poll",self.device,state),(200,"idle"))
        self.assertEqual(self.send("status",self.op)[1]["report"]["keep_awake"],
                         dict(active=True,reports=2,result=0))

    def test_roles_and_input(self):
        for path in ("status", "probe"):
            self.assertEqual(self.send(path, self.device)[0], 401)
        self.assertEqual(self.send("poll", self.op)[0], 401)
        self.assertEqual(self.send("poll", self.device)[0], 400)
        self.assertEqual(self.send("poll", self.device, dict(self.data, complete=False))[0], 400)
        self.assertEqual(self.send("probe", self.op)[0], 409)
        self.assertEqual(self.send("probe", self.op, {"command": "shell"})[0], 400)
        self.assertEqual(self.send("reboot", self.op)[0], 404)
        for url in ["http://localhost", "https://a/b", "https://user@a", "https://a:0", "https://a:99999"]:
            with self.assertRaises(ValueError):
                nx.origin(url)
        with self.assertRaises(FileExistsError):
            nx.init(self.path, "https://localhost")

    def test_resident_unlock_and_handoff(self):
        self.device["X-NXB-Protocol"] = "2"
        session = self.device["X-NXB-Session"]
        module = dict(self.data, scope="sysmodule", armed=False, remaining=599, run=session)
        for invalid in (dict(armed=1), dict(remaining=-1), dict(run="different")):
            self.assertEqual(self.send("poll",self.device,dict(module,**invalid))[0],400)
        self.assertEqual(self.send("poll",self.device,module),(200,"idle"))
        self.assertEqual(self.send("screenshot",self.op)[1]["error"],"local_unlock_required")
        self.assertEqual(self.send("probe",self.op)[1]["error"],"foreground_only")
        keys = b"16384 0 0 0 0 120"
        def press():
            return self.relay.dispatch("/v1/input","POST",self.op,keys)
        self.assertEqual(press()[0],409)
        self.device["X-NXB-Session"] = "1"*16
        module.update(armed=True,run="1"*16)
        self.send("poll",self.device,module)
        job=press()[1]["request"]
        self.assertEqual(self.send("poll",self.device,module)[1],f"input {job} {keys.decode()}")
        self.device["X-NXB-Ack"]=job
        self.assertEqual(self.send("poll",self.device,module)[1],"idle")
        self.assertEqual(self.send("status",self.op)[1]["completed"],job)
        self.assertEqual(self.send("screenshot",self.op)[0],202)
        self.assertEqual(self.send("poll",self.device,dict(module,armed=False))[1],"idle")
        self.assertIsNone(self.send("status",self.op)[1]["pending"])
        self.assertEqual(self.send("poll",self.device,self.data)[1],"idle")
        self.assertEqual(self.send("probe",self.op)[0],202)

    @patch("host.nx.time.monotonic")
    def test_long_sessions(self, now):
        self.device["X-NXB-Protocol"] = "2"
        for scope in ("foreground_nro", "sysmodule"):
            with self.subTest(scope=scope):
                report = dict(self.data, scope=scope, run=self.device["X-NXB-Session"])
                if scope == "sysmodule":
                    report.update(armed=True, remaining=None)
                for second in range(0, 1206, 5):
                    now.return_value = second
                    if scope == "sysmodule":
                        report["uptime"] = second
                    self.assertEqual(self.send("poll", self.device, report), (200, "idle"))
                job = self.send("screenshot", self.op)[1]["request"]
                self.assertEqual(self.send("poll", self.device, report), (200, "screenshot " + job))
                now.return_value += 11
                self.assertFalse(self.send("status",self.op)[1]["online"])
                self.assertEqual(self.send("poll", self.device, report), (200, "idle"))
                self.assertEqual(self.relay.dispatch("/v1/input","POST",self.op,b"1 0 0 0 0 120")[0],202)
                if scope == "sysmodule":
                    self.assertEqual(self.send("poll",self.device,dict(report,armed=False)),(200,"idle"))
                    self.assertEqual(self.send("screenshot",self.op)[1]["error"],"local_unlock_required")

    def test_local_session_changes_target_and_stops(self):
        self.device["X-NXB-Protocol"] = "2"
        def report(tag, phase):
            session = tag * 16
            data = dict(self.data, scope="sysmodule", authorization="local_session", run=session,
                        armed=phase=="armed", phase=phase, remaining=None)
            return self.send("poll", dict(self.device, **{"X-NXB-Session": session}), data)
        for phase in ("handoff", "no_application"):
            self.assertEqual(report("1",phase),(200,"idle"))
            self.assertEqual(self.send("screenshot", self.op)[0],409)
        self.assertEqual(report("2","armed"),(200,"idle"))
        self.assertEqual(self.relay.dispatch("/v1/input","POST",self.op,b"16384 0 0 0 0 120")[0],202)
        self.assertEqual(report("3","armed"),(200,"idle"))
        self.assertIsNone(self.send("status",self.op)[1]["pending"])
        self.assertEqual(report("4","handoff"),(200,"idle"))
        self.assertEqual(self.send("screenshot", self.op)[0],409)
        self.assertEqual(report("5","armed"),(200,"idle"))
        self.assertEqual(report("3","stopped"),(200,"idle"))
        job = self.send("screenshot",self.op)[1]["request"]
        self.assertEqual(report("5","armed"),(200,"screenshot " + job))
        self.assertEqual(report("5","stopped"),(200,"idle"))
        status = self.send("status", self.op)[1]
        self.assertFalse(status["online"])
        self.assertIsNone(status["pending"])
        self.assertEqual(status["report"]["phase"], "stopped")
        self.assertEqual(report("5","armed")[0],409)
        self.assertEqual(self.send("screenshot",self.op)[0],409)
        self.assertEqual(report("6","armed"),(200,"idle"))

    def test_legacy_module_expiry(self):
        self.device["X-NXB-Protocol"] = "2"
        report = dict(self.data, scope="sysmodule", run=self.device["X-NXB-Session"], armed=True)
        self.assertEqual(self.send("poll",self.device,report)[0],400)
        for value in (False, 601, -1, "null", 1.5):
            self.assertEqual(self.send("poll",self.device,dict(report,remaining=value))[0],400)
        self.assertEqual(self.send("poll",self.device,dict(report,remaining=1)),(200,"idle"))
        self.assertEqual(self.send("screenshot",self.op)[0],202)
        self.assertEqual(self.send("poll",self.device,dict(report,remaining=0)),(200,"idle"))
        self.assertEqual(self.send("screenshot",self.op)[1]["error"],"local_unlock_required")

    def test_ip_pairing(self):
        for value, port in (("192.0.2.10", 9444), ("192.0.2.10:19443", 19443)):
            folder = self.path / str(port)
            nx.init(folder, value)
            expected = f"https://192.0.2.10:{port}"
            self.assertEqual((folder / "remote.conf").read_text().splitlines()[0], expected)
            self.assertEqual(json.loads((folder / "operator.json").read_text())["origin"], expected)
        for invalid in ("127.0.0.1:", "127.0.0.1:0", "127.0.0.1:65536", "999.0.0.1", "http://127.0.0.1"):
            with self.assertRaises(ValueError):
                nx.init(self.path / "invalid", invalid)

    def test_session_and_ack(self):
        self.assertEqual(self.send("poll", self.device, self.data), (200, "idle"))
        job = self.send("probe", self.op)[1]["request"]
        self.assertEqual(self.send("probe", self.op)[0], 409)
        self.device["X-NXB-Ack"] = job
        self.assertEqual(self.send("poll", self.device, self.data)[1], "probe " + job)
        self.assertEqual(self.send("poll", self.device, dict(self.data, run="two"))[1], "idle")
        self.assertEqual(self.send("status", self.op)[1]["completed"], job)
        self.send("probe", self.op)
        self.device["X-NXB-Session"] = "1" * 16
        self.assertEqual(self.send("poll", self.device, self.data)[1], "idle")
        self.assertIsNone(self.send("status", self.op)[1]["completed"])

    def test_input_constraints_and_legacy(self):
        self.send("poll", self.device, self.data)
        self.assertEqual(self.send("screenshot", self.op)[0], 409)
        self.device["X-NXB-Protocol"] = "2"
        self.send("poll", self.device, self.data)
        for command in (b"0 0 0 0 0 100", b"1024 0 0 0 0 100", b"1 0 0 0 0 1600",
                        b"1 -32768 0 0 0 120", b"1 0 0 0 0 120\n"):
            self.assertEqual(self.relay.dispatch("/v1/input", "POST", self.op, command)[0], 400)
        args = b"16385 12345 0 -32767 0 120"
        job = self.relay.dispatch("/v1/input", "POST", self.op, args)[1]["request"]
        self.assertEqual(self.send("poll", self.device, self.data)[1], f"input {job} {args.decode()}")
        self.device.update({"X-NXB-Ack":job, "X-NXB-Result":"pad_readback"})
        self.assertEqual(self.send("poll", self.device, self.data)[1], "idle")
        self.assertEqual(self.send("status", self.op)[1]["result"], "pad_readback")
        self.assertEqual(self.send("poll", self.device, self.data)[1], "idle")

    @patch("host.nx.time.monotonic")
    def test_frame_isolation(self, now):
        now.return_value = 10
        self.device["X-NXB-Protocol"] = "2"
        self.send("poll", self.device, self.data)
        job = self.send("screenshot", self.op)[1]["request"]
        jpeg = b"\xff\xd8" + bytes(160000) + b"\xff\xd9"
        path = "/v1/frame/"+job
        self.assertEqual(self.relay.dispatch("/v1/frame", "POST", self.device, jpeg)[0], 409)
        self.device["X-NXB-Ack"] = job
        self.assertEqual(self.relay.dispatch("/v1/frame", "POST", self.device, b"bad")[0], 400)
        self.assertEqual(self.relay.dispatch("/v1/frame", "POST", self.device, jpeg)[0], 200)
        self.assertEqual(self.relay.dispatch(path, "GET", self.device, b"")[0], 401)
        self.assertEqual(self.relay.dispatch(path, "GET", self.op, b""), (200, jpeg))
        self.assertEqual(self.relay.dispatch("/v1/frame","POST",self.device,jpeg)[0],409)
        now.return_value += 46
        self.assertEqual(self.relay.dispatch(path,"GET",self.op,b"")[0],404)

    @patch("host.nx.time.monotonic")
    def test_timeout(self, now):
        now.return_value = 100
        self.send("poll", self.device, self.data)
        self.send("probe", self.op)
        now.return_value += 8
        self.assertTrue(self.send("poll", self.device, self.data)[1].startswith("probe "))
        now.return_value += 8
        self.assertEqual(self.send("poll", self.device, self.data)[1], "idle")
        now.return_value += 11
        self.assertFalse(self.send("status", self.op)[1]["online"])

    @unittest.skipUnless(Path("build/preview.exe").is_file(), "requires make preview")
    def test_module_wire(self):
        report=json.loads(subprocess.check_output(["build/preview.exe", "--resident"]))
        self.device.update({"X-NXB-Session": report["run"], "X-NXB-Protocol":"2"})
        self.assertEqual(self.send("poll",self.device,report),(200,"idle"))
        self.assertEqual(report["hid"]["buttons"],16384)
        self.assertEqual(report["authorization"],"local_session")
        self.assertEqual(report["phase"],"armed")
        self.assertIsNone(report["remaining"])
        self.assertEqual(report["uptime"],86400)
        self.assertEqual(self.send("screenshot",self.op)[0],202)

    @unittest.skipUnless(Path("build/preview.exe").is_file(), "requires make preview")
    def test_https_roundtrip(self):
        pem = self.path / "cert.pem"
        key = self.path / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
                        "-days", "1", "-out", pem, "-keyout", key], check=True, capture_output=True)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(pem, key)
        paired = self.path / "paired"
        with nx.make_server(self.tokens, 0) as server:
            server.socket = ctx.wrap_socket(server.socket, server_side=True)
            url = f"https://127.0.0.1:{server.server_port}"
            nx.init(paired, url, pem)
            client = json.loads((paired / "operator.json").read_text())
            file = paired / "remote.conf"
            tokens = json.loads((paired / "relay.json").read_text())
            server.relay = nx.Relay(tokens, Path("build"))
            def call(action):
                return nx.call(client, action, paired)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()

            def poll(ack="-", seed="ABCDEF01234567", **kwargs):
                return subprocess.run(["build/preview.exe", file, seed, ack],
                                      capture_output=True, timeout=9, **kwargs)

            try:
                with patch.dict(os.environ, {"NO_PROXY": "localhost,127.0.0.1"}):
                    for seed in ("0", "FFFFFFFFFFFFFFFF", "1234567890ABCDEF"):
                        self.assertEqual(poll(seed=seed, check=True).stdout, b"")
                        self.assertEqual(server.relay.session, f"{int(seed, 16):016x}")
                    self.assertEqual(poll(check=True).stdout, b"")
                    self.assertEqual(server.relay.session, "00abcdef01234567")
                    result = call("status")
                    self.assertTrue(result["online"])
                    self.assertEqual(result["report"]["calls"][0]["detail"], '"\\\n')
                    job = call("probe")["request"]
                    self.assertEqual(poll(check=True).stdout.decode(), job)
                    self.assertEqual(poll(job, check=True).stdout, b"")
                    fresh = call("status")
                    self.assertEqual(fresh["completed"], job)
                    self.assertNotEqual(fresh["report"]["run"], result["report"]["run"])
                    def exercise():
                        return subprocess.run(["build/preview.exe",file,"ABCDEF01234567","-","--exercise"],
                                              capture_output=True,check=True,timeout=10).stdout.decode()
                    job = nx.call(client,"input",paired,b"16385 20000 0 0 -12000 120")["request"]
                    self.assertEqual(exercise(),job)
                    status = call("status")
                    self.assertEqual(status["completed"],job)
                    self.assertEqual(status["report"]["board"]["cell"],9)
                    self.assertEqual(status["report"]["board"]["marked"],256)
                    job = call("screenshot")["request"]
                    self.assertEqual(exercise(),job)
                    image = call("frame/"+job)
                    self.assertGreater(len(image), 16384)
                    self.assertEqual(image[:2]+image[-2:],b"\xff\xd8\xff\xd9")
                    if Path("build/manifest.txt").exists():
                        (paired/"NXBridge.nro").write_bytes(b"prior")
                        update = subprocess.run(["build/preview.exe","--fetch",file,paired],
                                                capture_output=True,timeout=16)
                        self.assertEqual(update.returncode,0,update.stdout)
                        self.assertEqual((paired/"NXBridge.nro").read_bytes(),Path("build/NXBridge.nro").read_bytes())
                        self.assertEqual((paired/"NXBridge.nro.bak").read_bytes(),b"prior")
                        self.assertFalse((paired/"NXBridge.nro.part").exists())
                    with self.assertRaises(HTTPError) as e:
                        nx.call(dict(client, operator=tokens["device"]), "status", paired)
                    self.assertEqual(e.exception.code, 401)
                    file.write_text(url + "\n" + "0" * 64 + "\nca=bridge-ca.pem\n")
                    self.assertEqual(poll().stdout, b"HTTP 401")
                    file.write_text(url.replace("127.0.0.1", "localhost") + "\n" + "1" * 64 + "\nca=bridge-ca.pem\n")
                    self.assertTrue(poll().stdout.startswith(b"curl "))
                    file.write_text(url + "\n" + tokens["device"] + "\nca=bridge-ca.pem\n")
                    (paired / "bridge-ca.pem").unlink()
                    self.assertNotEqual(poll().returncode, 0)
                    with self.assertRaises(FileNotFoundError):
                        call("status")
                    file.write_text("http://localhost\n" + "1" * 64)
                    self.assertEqual(poll().returncode, 2)
            finally:
                server.shutdown()
                thread.join()
