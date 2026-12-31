from pathlib import Path
from hashlib import sha256
import json
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from host import nx, wolog


class TestLogs(unittest.TestCase):
    @unittest.skipUnless(Path("build/wolog_test.exe").exists(),"build wolog_test first")
    def test_native(self):
        with tempfile.TemporaryDirectory() as directory:
            subprocess.run([Path("build/wolog_test.exe").resolve()],cwd=directory,check=True)

    def test_request_boundary(self):
        for body in (b"wolog list\n", b"wolog hash frontend.log 0\n",
                     b"wolog read gba/mgba.log.previous 0 65536\n",b"wolog read 3ds/azahar-rf.log 65536 1\n"):
            self.assertTrue(nx.log_request(body))
        for body in (b"wolog list",b"wolog read ../a.log 0 1\n",b"wolog read a/b/c.log 0 1\n",
                     b"wolog read migration.log 0 1\n",b"wolog read x.log 0 65537\n",
                     b"wolog hash x.log 2097153\n",b"wolog read a.log 0 1\nhome\n",
                     b"wolog read a.log 0 1\x00\n",b"wolog read x.log.previous.bak 0 1\n"):
            self.assertFalse(nx.log_request(body))

    def test_armed_gate(self):
        relay=nx.Relay(dict(device="a"*64,operator="b"*64))
        relay.protocol=2
        relay.report=dict(scope="sysmodule",armed=False,wolog=1)
        self.assertNotIn("wolog",relay._status(True)["features"])
        self.assertEqual(relay._work(b"wolog list\n")[0],409)
        relay.report["armed"]=True
        self.assertIn("wolog",relay._status(True)["features"])
        self.assertEqual(relay._work(b"wolog read ../x.log 0 1\n")[0],400)
        self.assertEqual(relay._work(b"put other 0\n")[0],409)
        self.assertNotIn("workspace",relay._status(True)["features"])
        relay.report=dict(scope="foreground_nro",workspace=1,wolog=1)
        self.assertIn("wolog",relay._status(True)["features"])
        relay.report["target"]="a"*64
        self.assertNotIn("wolog",relay._status(True)["features"])

    def test_append_and_rotation(self):
        log=object.__new__(wolog.Logs)
        data=b"a"*65536+b"b"
        with patch.object(log,"request",side_effect=[data[:-1],data[-1:],sha256(data).hexdigest().encode()]):
            self.assertEqual(log.snapshot("frontend.log",len(data)),data)
        with patch.object(log,"request",side_effect=[data[:-1],b"c",sha256(data).hexdigest().encode()]):
            with self.assertRaisesRegex(RuntimeError,"log_changed"):
                log.snapshot("frontend.log",len(data))

    @patch("host.wolog.time.sleep")
    def test_wait_for_exit(self,sleep):
        def state(pid,sid):
            return dict(online=True,session=sid,features=["wolog"],
                        report=dict(scope="sysmodule",pid=pid,transport="lan"))
        with tempfile.TemporaryDirectory() as directory,patch("host.wolog.nx.call") as call:
            config=Path(directory)/"cfg.json"
            config.write_text("{}")
            running=state(217,"old")
            closed=state(0,"new")
            call.side_effect=[running,running,dict(online=False),closed,closed,b"+"]
            client=wolog.Logs(config,10)
            self.assertEqual(client.session,"new")
            self.assertEqual(client.listing(),{})
            self.assertTrue(all(c.args[1]=="status" for c in call.call_args_list[:-1]))
            self.assertEqual(call.call_args.kwargs["sync_session"],"new")
            call.side_effect=[running,state(218,"another")]
            with self.assertRaisesRegex(RuntimeError,"Another application"):
                wolog.Logs(config,10)

    def test_wait_timeout_does_not_read(self):
        with tempfile.TemporaryDirectory() as directory,patch("host.wolog.nx.call") as call, \
             patch("host.wolog.time.monotonic",side_effect=[0,5]):
            config=Path(directory)/"cfg.json"
            config.write_text("{}")
            call.return_value=dict(online=True,session="old",features=["wolog"],
                                   report=dict(scope="sysmodule",pid=217))
            with self.assertRaises(TimeoutError):
                wolog.Logs(config,3)
            self.assertEqual(call.call_count,1)

    def test_pull_platform(self):
        with tempfile.TemporaryDirectory() as directory, patch("host.wolog.nx.call") as call:
            config=Path(directory)/"config.json"
            config.write_text("{}")
            dest=Path(directory)/"logs"
            args=type("Args",(),dict(config=config,output=dest,names=[],all=False,previous=True,
                                      operation="pull",platform="gba"))
            digest=b"+"+sha256(b"hi").hexdigest().encode()
            call.side_effect=[dict(online=True,features=["wolog"],session="1"*16,
                                   report=dict(scope="sysmodule",pid=100)),
                              b"+frontend.log 2 0\ngba/mgba.log 2 1\ngba/mgba.log.previous 2 2\nnds/test.log 2 1\n",
                              b"+hi",digest,b"+hi",digest,b"+hi",digest]
            with patch("builtins.print"):
                wolog.run(args)
            result=json.loads((dest/"snapshot.json").read_text())
            self.assertEqual(result["pid"],100)
            self.assertEqual(set(result["files"]),{"frontend.log","gba/mgba.log","gba/mgba.log.previous"})
            self.assertEqual((dest/"gba/mgba.log.previous").read_bytes(),b"hi")
            for item in call.call_args_list[1:]:
                self.assertEqual(item.kwargs["sync_session"],"1"*16)
