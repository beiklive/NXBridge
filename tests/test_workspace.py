import json
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import tempfile
import unittest
from host import nx


class TestWorkspace(unittest.TestCase):
    @unittest.skipUnless(Path("build/workspace_test.exe").exists(),"build workspace tests first")
    def test_native(self):
        with tempfile.TemporaryDirectory() as root:
            subprocess.run(["build/workspace_test.exe",root],check=True)

    def setUp(self):
        self.relay=nx.Relay({"operator":"a"*64,"device":"b"*64})
        self.sid="3"*16
        self.op={"Authorization":"Bearer "+"a"*64,"X-NXB-Session":self.sid}
        self.dev={"Authorization":"Bearer "+"b"*64,"X-NXB-Session":self.sid,
                  "X-NXB-Ack":"-","X-NXB-Protocol":"2"}
        self.doc=dict(schema=1,scope="foreground_nro",complete=True,run="ok",checks=[],workspace=1)
        self.body=b"ls -\n"

    def send(self,endpoint,who,data):
        return self.relay.dispatch("/v1/"+endpoint,"POST",who,data)

    def poll(self):
        return self.send("poll",self.dev,json.dumps(self.doc).encode())

    def test_gate(self):
        self.assertEqual(self.send("work",self.op,self.body)[0],409)

    def test_resident_system_keys(self):
        self.doc=dict(schema=1,scope="sysmodule",complete=True,run=self.sid,checks=[],
                      authorization="local_session",remaining=None,phase="handoff",
                      armed=False,system_keys=1,extended_pad=1)
        self.poll()
        self.assertEqual(self.send("work",self.op,b"home\n")[0],409)
        self.doc.update(armed=True,phase="armed")
        self.poll()
        for body in (b"ls -\n",b"home\nfoo",b"takeover\n",b"restart\n"):
            self.assertEqual(self.send("work",self.op,body)[0],409)
        for body in (b"home\n",b"capture\n"):
            with ThreadPoolExecutor(1) as pool:
                result=pool.submit(self.send,"work",self.op,body)
                with self.relay.lock:
                    self.assertTrue(self.relay.lock.wait_for(lambda:self.relay.pending,1))
                ack=self.relay.pending
                self.assertEqual(self.poll()[1],f"work {ack} ".encode()+body)
                self.assertEqual(self.poll()[1],"idle")
                self.assertEqual(self.send("receipt",{**self.dev,"X-NXB-Ack":ack},b"+sent")[0],200)
                self.assertEqual(result.result(1),(200,b"+sent"))

    def test_extended_pad(self):
        for key in ("PLUS","MINUS"):
            mask=nx.BUTTONS[key]
            data=f"{mask} 0 0 0 0 120".encode()
            self.poll()
            self.assertEqual(self.send("input",self.op,data)[0],400)
            self.assertEqual(nx.input_args(data,True),data.decode())
            self.assertEqual(nx.observed_report(dict(self.doc,target="a"*64,extended_pad=1),
                json.dumps(dict(count=1,axes=[0]*4,buttons=mask)))["hid"]["buttons"],mask)
        with self.assertRaises(ValueError):
            nx.input_args(b"262144 0 0 0 0 110")

    def test_sdk_observation(self):
        axes=dict(axes=[0]*4,buttons=16384,count=1)
        self.assertEqual(nx.observed_report(dict(self.doc,target="a"*64),json.dumps(axes))["hid"],axes)
        with self.assertRaises(ValueError):
            nx.observed_report(self.doc,json.dumps(axes))

    def test_roles(self):
        self.poll()
        self.assertEqual(self.send("work",self.dev,self.body)[0],401)
        self.assertEqual(self.send("work",{**self.op,"X-NXB-Session":"f"*16},self.body)[0],409)
        del self.doc["workspace"]
        self.poll()
        self.assertEqual(self.send("work",self.op,self.body)[0],409)

    def test_delivery(self):
        self.poll()
        for change in (False, True):
            with ThreadPoolExecutor(1) as work:
                result=work.submit(self.send,"work",self.op,self.body)
                with self.relay.lock:
                    self.assertTrue(self.relay.lock.wait_for(lambda:self.relay.pending,1))
                ack=self.relay.pending
                self.assertEqual(self.poll()[1],f"work {ack} ".encode()+self.body)
                self.assertEqual(self.poll()[1],"idle")
                self.assertEqual(self.send("receipt",self.dev,b"x")[0],409)
                headers={**self.dev,"X-NXB-Ack":ack}
                if change:
                    self.dev["X-NXB-Session"]="4"*16
                    self.poll()
                    self.assertEqual(result.result(1)[0],409)
                else:
                    self.assertEqual(self.send("receipt",headers,b"+x\0")[0],200)
                    self.assertEqual(result.result(1),(200,b"+x\0"))
                self.assertIsNone(self.relay.receipt)
                self.assertEqual(self.send("receipt",headers,b"+x")[0],409)
