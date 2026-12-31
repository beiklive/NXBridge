import json
from hashlib import sha256
from io import BytesIO
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch
from urllib.error import URLError
from PIL import Image
from host import lab, regression
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey


class Lab(unittest.TestCase):
    def setUp(self):
        temp=tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root=Path(temp.name)
        self.config=self.root/"operator.json"
        self.config.write_text('{"operator":"private-field"}')
        self.state=dict(features=["workspace"],online=True,session="a"*16,report=dict(
            version="0.0.22",target_sdk=1,resume=1,scope="foreground_nro"))
        with patch.object(lab.nx,"call",return_value=self.state):
            self.w=lab.Workspace(self.config)

    @patch("host.lab.time.sleep")
    def test_home_handoff_once(self,sleep):
        start=dict(self.state,features=["handoff"],pending=None)
        end=dict(self.state,session="c"*16,pending=None,features=["system_keys"],
                 report=dict(scope="sysmodule",pid=20,bridge_suspended=True,phase="armed"))
        with patch.object(lab,"read_status",side_effect=[start,start,end,end]), \
             patch.object(lab.nx,"call",side_effect=[b"+ready",b"+sent"]) as send:
            result=lab.navigate(self.config,"home")
        self.assertEqual(result["result"],"button_sent")
        self.assertEqual([(c.args[3],c.kwargs["sync_session"]) for c in send.call_args_list],
                         [(b"takeover\n",start["session"]),(b"home\n",end["session"])])
        end["report"]["bridge_suspended"]=False
        with patch.object(lab,"read_status",return_value=end),patch.object(lab.nx,"call") as send:
            with self.assertRaises(RuntimeError):
                lab.navigate(self.config,"foreground")
            send.assert_not_called()

    @patch("host.lab.time.sleep")
    def test_background_changes_pid_only_retries_image(self,sleep):
        start=dict(self.state,features=["handoff"],pending=None)
        leaving=dict(self.state,session="c"*16,pending=None,features=["system_keys"],
                     report=dict(scope="sysmodule",pid=20))
        desktop=dict(leaving,session="d"*16,report=dict(scope="sysmodule",pid=0))
        with patch.object(lab,"read_status",side_effect=[start,leaving,leaving,desktop]), \
             patch.object(lab.nx,"call",return_value=b"+ready") as send, \
             patch("host.operator_client.Client") as client:
            active=client.return_value.__enter__.return_value
            active.session=desktop["session"]
            active.step.return_value=b"test"
            result=lab.navigate(self.config,"background",self.root/"screen.jpg")
            self.assertEqual(result["pid"],0)
            self.assertEqual(result["screen_hint"],"unknown")
            self.assertEqual(client.call_count,2)
            active.step.assert_called_once()
            send.assert_called_once()

    @patch("host.lab.time.sleep")
    def test_home_timeout_no_replay(self,sleep):
        state=dict(self.state,pending=None,features=["system_keys"])
        with patch.object(lab,"read_status",return_value=state), \
             patch.object(lab.nx,"call",side_effect=TimeoutError) as send:
            with self.assertRaises(TimeoutError):
                lab.navigate(self.config,"home")
            send.assert_called_once()

    @patch("host.lab.time.sleep")
    def test_doctor_recovers_without_leaking(self, sleep):
        offline=dict(self.state,online=False)
        with patch.object(lab.nx,"call",side_effect=[URLError("retry"),offline,self.state]):
            status=lab.doctor(self.config,5)
            self.assertTrue(status["online"])
            self.assertNotIn("private-field",json.dumps(status))
            self.assertNotIn("session",status)

    def test_no_input_retry(self):
        with patch.object(lab.nx,"call",side_effect=TimeoutError) as call:
            with self.assertRaises(TimeoutError):
                self.w.request("restart "+"1"*16)
            self.assertEqual(call.call_count,1)

    def test_resume(self):
        path=self.root/"file"
        chunk=b"a"*lab.BLOCK
        path.write_bytes(chunk+b"z")
        digest=sha256(path.read_bytes()).hexdigest()
        for valid in (True,False):
            prefix=sha256(chunk).hexdigest() if valid else "f"*64
            self.w.request=Mock(side_effect=[f"{lab.BLOCK} {prefix}".encode()]+
                ([] if valid else [str(lab.BLOCK).encode()])+[digest.encode()])
            self.assertEqual(self.w.upload(path,"data/item"),digest)
            self.assertEqual(self.w.request.call_count,2 if valid else 3)
            self.w.request.assert_called_with(f"put data/item {lab.BLOCK} {lab.BLOCK+1} {digest}",b"z")

    def test_reject_bad_download(self):
        self.w.info=Mock(return_value=(1,"a"*64))
        self.w.request=Mock(return_value=b"x")
        with self.assertRaises(RuntimeError):
            self.w.download("data/item",self.root/"out")
        self.assertFalse((self.root/"out").exists())

    def test_exception(self):
        raw=struct.pack("<8sIIQQQQ",b"NXB-EX1",4,5,0xabcd,0x123,8,9)
        self.w.info=Mock(return_value=(48,sha256(raw).hexdigest()))
        self.w.request=Mock(return_value=raw)
        self.assertEqual(self.w.crash("1"*16)["pc"],"0xabcd")
        for data in (b"",raw[:-1],bytes(48)):
            with self.assertRaises(ValueError):
                lab.decode_crash(data)
        with self.assertRaises(ValueError):
            self.w.crash("../item")

    def test_session_bound_signature(self):
        self.w.status=Mock(return_value=self.state)
        key=Ed25519PrivateKey.generate()
        (self.root/"key").write_bytes(key.private_bytes_raw())
        blob=bytearray(256)
        blob[16:20]=b"NRO0"
        blob[24:28]=struct.pack("<I",256)
        path=self.root/"target.nro"
        path.write_bytes(blob)
        with self.assertRaises(ValueError):
            self.w.launch(path,self.root/"key")
        blob.extend(b"NXBridge.Target.v1\0")
        path.write_bytes(blob)
        digest=sha256(blob).hexdigest()
        self.w.info=Mock(return_value=(len(blob),digest))
        def accept(command):
            op,job,sha,sig=command.split()
            self.assertEqual((op,sha),("run",digest))
            key.public_key().verify(bytes.fromhex(sig),f"NXBridge.Dev.v1 {self.w.session} {job} {sha}".encode())
            return job.encode()
        self.w.request=accept
        self.assertEqual(self.w.launch(path,self.root/"key")[1],digest)
        self.state["session"]="b"*16
        with self.assertRaises(RuntimeError):
            self.w.launch(path,self.root/"key")

    def test_stall_and_log_gaps(self):
        r=self.state["report"]
        r.update(target="a"*64,run="b"*16,frames=14,lifecycle=1,responsive=False,
                 log_hex=b"3 100 alive\n4 110 right\n".hex())
        self.w.status=Mock(return_value=self.state)
        self.assertEqual([e["missed"] for e in self.w.log_events(0)],[2,0])
        with self.assertRaises(RuntimeError):
            self.w.control("restart")
        for frames in (14,15):
            with self.assertRaises(RuntimeError):
                regression.check_progress(self.state,self.w.session,r["run"],r["target"],frames)
        r["responsive"]=True
        regression.check_progress(self.state,self.w.session,r["run"],r["target"],13)
        with self.assertRaises(RuntimeError):
            regression.check_progress(self.state,"old",r["run"],r["target"],13)

    def test_selection_ambiguous(self):
        im=Image.new("RGB",(1280,720))
        for n in range(3):
            frame=BytesIO()
            im.save(frame,format="PNG")
            label=regression.smoke_selection(frame.getvalue())["label"]
            self.assertEqual(label,"1" if n==1 else None)
            im.putpixel((90+224*n,215),(0,180,180))

    def test_report_escaping(self):
        regression.save_report(self.root,dict(ok=False,version="test",elapsed_s=2,
            steps=[dict(image="001.jpg",step_ms=100,match=dict(label="<script>"))]))
        html=(self.root/"report.html").read_text(encoding="utf-8")
        self.assertIn("&lt;script&gt;",html)
        self.assertNotIn("<script>",html)
