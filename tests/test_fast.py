from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import ssl
import subprocess
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from host import nx
from host.operator_client import Client

PAD = b"16384 0 0 0 0 100 40"
SHOT = b"0 0 0 0 0 0 0"
JPEG = b"\xff\xd8fresh\xff\xd9"


class TestStep(unittest.TestCase):
    def setUp(self):
        self.relay = nx.Relay(dict(device="a"*64, operator="b"*64))
        self.session="1"*16
        self.op={"Authorization":"Bearer "+"b"*64,"X-NXB-Session":self.session}
        self.work = ThreadPoolExecutor(3)
        self.addCleanup(self.work.shutdown)
        self.poll()

    def poll(self, ack="-", outcome="ok", session=None, phase="armed", wait=False, native=False):
        session=session or self.session
        headers={"Authorization":"Bearer "+"a"*64, "X-NXB-Session":session, "X-NXB-Ack":ack,
                 "X-NXB-Protocol":"2", "X-NXB-Result":outcome, "X-NXB-Wait":"1" if wait else "0"}
        if native:
            headers["X-NXB-Step"]="1"
        report=dict(armed=phase=="armed",remaining=None,run=session,scope="sysmodule",
                    schema=1,complete=True,checks=[],phase=phase,authorization="local_session")
        return self.relay.dispatch("/v1/poll","POST",headers,json.dumps(report).encode())

    def frame(self, ack, observed=None):
        headers={"Authorization":"Bearer "+"a"*64,"X-NXB-Session":self.session,"X-NXB-Ack":ack}
        if observed is not None:
            headers["X-NXB-Observed"]=json.dumps(observed)
        return self.relay.dispatch("/v1/frame","POST",headers,JPEG)

    def step(self, pad=PAD):
        return self.relay.dispatch("/v1/step","POST",self.op,pad)

    def submit(self, pad=PAD):
        future=self.work.submit(self.step,pad)
        with self.relay.lock:
            self.assertTrue(self.relay.lock.wait_for(lambda:self.relay.pending, timeout=1))
        return future

    def test_wake_step_and_frame(self):
        waiting=self.work.submit(self.poll,wait=True)
        result=self.submit()
        command=waiting.result(1)[1].split()
        self.assertEqual(command[0],"input")
        self.assertEqual(self.step(),(409,dict(error="busy")))
        self.assertEqual(self.poll(),(200,"idle"))
        start=time.monotonic()
        capture, job=self.poll(command[1])[1].split()
        self.assertGreaterEqual(time.monotonic()-start,.035)
        self.assertEqual(capture,"screenshot")
        self.assertNotEqual(command[1],job)
        self.assertEqual(self.frame(command[1])[0],409)
        self.assertEqual(self.frame(job)[0],200)
        self.assertEqual(result.result(1),(200,JPEG))
        self.assertIsNone(self.relay.pending)
        new=self.submit(SHOT)
        next_job=self.poll()[1].split()[1]
        self.assertNotEqual(next_job,job)
        self.poll(next_job, "capture_failed")
        self.assertEqual(new.result(1),(502,dict(error="capture_failed")))

    def test_no_stale_or_duplicate_input(self):
        result=self.submit()
        ack=self.poll()[1].split()[1]
        self.poll(ack,"pad_readback")
        self.assertEqual(result.result(1),(502,dict(error="pad_readback")))
        self.assertEqual(self.poll()[1],"idle")
        result=self.submit()
        ack=self.poll()[1].split()[1]
        self.poll(session="2"*16)
        self.assertEqual(result.result(1),(409,dict(error="session_changed")))
        self.assertEqual(self.step()[0],409)
        self.assertEqual(self.frame(ack)[0],409)

    def test_cancel_during_settle(self):
        result=self.submit(b"1 0 0 0 0 100 1500")
        ack=self.poll()[1].split()[1]
        waiting=self.work.submit(self.poll,ack)
        with self.relay.lock:
            self.assertTrue(self.relay.lock.wait_for(lambda:self.relay.ready_at,timeout=1))
        self.poll(phase="stopped")
        self.assertEqual(waiting.result(1)[1],"idle")
        self.assertNotEqual(result.result(1)[0],200)
        self.assertIsNone(self.relay.pending)

    def test_timeouts_and_validation(self):
        self.assertEqual(self.relay.dispatch("/v1/step","POST",{},PAD)[0],401)
        for data in (b"",b"1 0 0 0 0 100 1501",SHOT+b" 0",b"1024 0 0 0 0 100 10"):
            self.assertEqual(self.step(data)[0],400)
        with patch.object(nx, "LIFETIME", .05), patch.object(nx,"POLL_WAIT",.03):
            self.assertEqual(self.poll(wait=True)[1],"waited")
            self.assertEqual(self.step()[0],504)
            self.assertEqual(self.poll()[1],"idle")
        self.poll(phase="no_application")
        self.assertEqual(self.step()[1]["error"],"local_unlock_required")

    def test_native_step_and_observation(self):
        batch=b"v2 1 30 60 2 16384 0 0 0 0 50 4096 0 0 0 0 50"
        self.assertEqual(self.step(batch)[0],409)
        self.poll(native=True)
        for body, params in ((batch,batch[3:]),(SHOT,b"0 0 0 0"),
                             (PAD,b"0 40 0 1 16384 0 0 0 0 100")):
            future=self.submit(body)
            job=self.relay.pending
            self.assertEqual(self.poll(native=True)[1],f"step {job} {params.decode()}")
            self.assertEqual(self.poll(native=True)[1],"idle")
            sample=dict(count=2,buttons=4096,axes=[0,0,0,0])
            self.assertEqual(self.frame(job,dict(sample,armed=False))[0],400)
            self.assertEqual(self.frame(job,dict(sample,buttons=1024))[0],400)
            self.assertEqual(self.frame(job,sample)[0],200)
            self.assertEqual(future.result(1),(200,JPEG))
            self.assertEqual(self.relay.report["hid"],sample)
            self.assertTrue(self.relay.report["armed"])
            self.assertEqual(self.frame(job,sample)[0],409)

    def test_native_limits_and_failure(self):
        self.poll(native=True)
        pad=b" 1 0 0 0 0 60"
        for data in (b"v2 2 0 0 0", b"v2 1 10 0 0", b"v2 0 0 39 2"+pad*2,
                     b"v2 1 0 60 9"+pad*9,b"v2 0 0 0 1 1 32768 0 0 0 50",
                     b"v2 1 0 0 1 1024 0 0 0 0 60", b"v2 1 0 0 1"+pad+b" ",
                     b"v2 0 1000 500 3"+b" 1 0 0 0 0 1500"*3):
            self.assertEqual(self.step(data)[0],400)
        future=self.submit(b"v2 1 0 40 2"+pad*2)
        job=self.poll(native=True)[1].split()[1]
        self.poll(job,"pad_neutral",native=True)
        self.assertEqual(future.result(1),(502,dict(error="pad_neutral")))
        self.assertEqual(self.poll(native=True)[1],"idle")
        future=self.submit(PAD)
        self.assertTrue(self.poll(native=True)[1].startswith("step "))
        self.poll(session="2"*16,native=True)
        self.assertEqual(future.result(1)[0],409)

    def test_sync_input_and_screenshot(self):
        op={**self.op,"X-NXB-Sync":"1"}
        for kind in ("input","screenshot"):
            body=PAD.rsplit(b" ",1)[0] if kind=="input" else b""
            future=self.work.submit(self.relay.dispatch,"/v1/"+kind,"POST",op,body)
            with self.relay.lock:
                self.assertTrue(self.relay.lock.wait_for(lambda:self.relay.pending,timeout=1))
            cmd=self.poll()[1].split()
            self.assertEqual(cmd[0],kind)
            if kind=="input":
                self.assertEqual(self.poll(cmd[1]),(200,"idle"))
            else:
                self.assertEqual(self.frame(cmd[1])[0],200)
            status,info=future.result(1)
            self.assertEqual(status,200)
            self.assertEqual(info["completed"],cmd[1])
            self.assertIsNone(info["pending"])

    @unittest.skipUnless(Path("build/preview.exe").is_file(), "requires make preview")
    def test_boot_and_cpp_https(self):
        # Real libcurl, C++ poll/ack/frame, Python operator and TLS on localhost.
        with tempfile.TemporaryDirectory() as tmp, nx.make_server(self.relay.tokens,0) as server:
            folder=Path(tmp)
            pem,key=folder/"cert.pem",folder/"key.pem"
            subprocess.run(["openssl","req","-x509","-newkey","rsa:2048","-nodes",
                            "-subj","/CN=127.0.0.1","-addext","subjectAltName=IP:127.0.0.1",
                            "-days","1","-out",pem,"-keyout",key],capture_output=True,check=True)
            ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(pem,key)
            server.socket=ctx.wrap_socket(server.socket,server_side=True)
            path=folder/"paired"
            nx.init(path,f"https://127.0.0.1:{server.server_port}",pem)
            conf=path/"remote.conf"
            server.relay=nx.Relay(json.loads((path/"relay.json").read_text()))
            client=json.loads((path/"operator.json").read_text())
            doc=subprocess.check_output(["build/preview.exe","--boot-test",conf,folder/"test.flag"])
            self.assertEqual(json.loads(doc)["startup"], "boot")
            self.assertFalse(json.loads(doc)["armed"])
            thread=threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            try:
                proc=self.work.submit(subprocess.run,["build/preview.exe",conf,"abc","-","--step"],
                                      timeout=8,check=True,capture_output=True)
                with server.relay.lock:
                    self.assertTrue(server.relay.lock.wait_for(lambda:server.relay.last,timeout=3))
                with Client(client,path) as operator:
                    frame=operator.step(PAD)
                    self.assertGreater(len(frame),16384)
                proc.result(2)
                self.assertEqual(server.relay.report["hid"]["buttons"],16384)
                proc=self.work.submit(subprocess.run,["build/preview.exe",conf,"def","-","--native"],
                                      timeout=8,check=True,capture_output=True)
                with server.relay.lock:
                    self.assertTrue(server.relay.lock.wait_for(lambda:server.relay.native,timeout=3))
                with Client(client,path) as operator:
                    frame=operator.step(b"v2 1 0 50 2 16384 0 0 0 0 60 4096 0 0 0 0 60")
                    from PIL import Image
                    from io import BytesIO
                    with Image.open(BytesIO(frame)) as image:
                        image.load()
                        self.assertEqual(image.size,(320,180))
                proc.result(2)
                self.assertEqual(server.relay.report["hid"],dict(count=2,buttons=4096,axes=[0]*4))
            finally:
                server.shutdown()
                thread.join()
