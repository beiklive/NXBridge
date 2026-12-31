import hmac
import json
from pathlib import Path
import socket
import tempfile
import unittest
from unittest.mock import patch, Mock
from host import lan, nx, lab


class LanTests(unittest.TestCase):
    def test_private_only(self):
        for ip in ("10.0.0.1","172.16.0.1","172.31.255.254","192.168.1.7"):
            self.assertEqual(lan.local_ip(ip),ip)
        for ip in ("localhost","127.0.0.1","8.8.8.8","172.32.0.1","169.254.1.1","::1"):
            with self.assertRaises(ValueError):
                lan.local_ip(ip)

    def test_find_rejects_forged_and_stale_replies(self):
        nonce=bytes(range(16))
        challenge=b"NXBLAN01"+nonce
        token="a"*64
        reply=challenge+hmac.digest(token[:32].encode(),challenge,"sha256")
        peer=("192.168.1.17",lan.PORT)
        with patch.object(lan,"credentials",return_value={"device":token}), \
             patch.object(lan,"discovery_addresses",return_value=["0.0.0.0"]), \
             patch("secrets.token_bytes",return_value=nonce), \
             patch.object(socket,"socket") as mock,patch("select.select") as select:
            sock=mock.return_value.__enter__.return_value
            select.return_value=([sock],[],[])
            sock.recvfrom.side_effect=[(reply,("10.0.0.1",1)),(reply[1:],peer),
                                       (challenge+bytes(32),peer),(reply,peer)]
            self.assertEqual(lan.discover(),peer[0])
            self.assertEqual(sock.recvfrom.call_count,4)
            sock.sendto.assert_called_with(challenge,("255.255.255.255",lan.PORT))

    def test_device_socket_rejects_operator_routes(self):
        handler=object.__new__(lan.DeviceHandler)
        handler.send_error=Mock()
        with patch.object(nx.Handler,"handle_request") as dispatch:
            handler.path="/v1/status"
            handler.do_GET()
            handler.path="/v1/work"
            handler.do_POST()
            dispatch.assert_not_called()
            self.assertEqual(handler.send_error.call_count,2)
            handler.path="/v1/poll"
            handler.do_POST()
            dispatch.assert_called_once()

    def test_local_status_and_roles(self):
        relay=lan.LanRelay({"device":"a"*64,"operator":"b"*64})
        relay.peer="192.168.1.8"
        device={"Authorization":"Bearer "+"a"*64,"X-NXB-Protocol":"2",
                "X-NXB-Session":"c"*16,"X-NXB-Ack":"-"}
        op={"Authorization":"Bearer "+"b"*64}
        status=lambda headers:relay.dispatch("/v1/status","GET",headers,b"")
        self.assertEqual(status(device)[0],401)
        self.assertIsNone(status(op)[1]["lan_peer"])
        body=json.dumps(dict(schema=1,scope="foreground_nro",complete=True,transport="lan",
                             run="x",checks=[],workspace=1)).encode()
        self.assertEqual(relay.dispatch("/v1/poll","POST",device,body)[0],200)
        self.assertEqual(status(op)[1]["lan_peer"],relay.peer)
        self.assertIn("workspace",status(op)[1]["features"])

    def test_no_cloud_fallback(self):
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/"config.json"
            path.write_text(json.dumps(dict(origin="https://example.org",custom_ca=True)))
            with patch.object(lan,"CONFIG",path),self.assertRaises(ValueError):
                lan.credentials()

    def test_sdk_must_understand_lan(self):
        w=object.__new__(lab.Workspace)
        w.session="a"*16
        w.status=lambda:dict(online=True,session=w.session,report=dict(transport="lan",target_sdk=1))
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/"old.nro"
            path.write_bytes(b"NXBridge.Target.v1\0")
            with self.assertRaisesRegex(ValueError,"Rebuild"):
                w.launch(path,Path(root)/"unused.key")

    def test_forwarding(self):
        for cmd in ("input","watch","step","step HOME","app","upgrade","probe","test","logs","metrics","reboot"):
            with patch("sys.argv",["lan",*cmd.split()]) as argv, \
                 patch.object(lan,"credentials"),patch.object(lab,"main"):
                lan.main()
                self.assertEqual(argv[argv.index("--config")+1],str(lan.CONFIG))
                self.assertEqual(argv.index("--config")==1,cmd.split()[0] not in lab.COMMANDS)
