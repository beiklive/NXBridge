import json
from pathlib import Path
from tempfile import TemporaryDirectory
import ssl
import unittest
from cryptography import x509
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from host import pair
from tools import developer_key


class FirstRun(unittest.TestCase):
    def test_fresh_pairing(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp) / "private"
            pair.create(root)
            sd = root / "sdcard/switch/NXBridge"
            self.assertEqual({f.name for f in sd.iterdir()}, {"remote.conf", "lan.mode", "bridge-ca.pem"})
            self.assertEqual((sd/"remote.conf").read_bytes(), (root/"remote.conf").read_bytes())
            self.assertFalse((root/"server.key").exists())
            before = (root/"lan.json").read_bytes()
            with self.assertRaises(FileExistsError):
                pair.create(root)
            self.assertEqual(before, (root/"lan.json").read_bytes())
            self.assertNotEqual(json.loads(before)["operator"], json.loads((root/"relay.json").read_bytes())["operator"])
            developer_key.create(root)
            with self.assertRaises(FileExistsError):
                developer_key.create(root)
            public = Ed25519PrivateKey.from_private_bytes((root/"update.key").read_bytes()).public_key()
            self.assertIn(public.public_bytes_raw().hex(), (root/"developer.hpp").read_text())

    def test_optional_relay(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)/"private"
            with self.assertRaises(ValueError):
                pair.create(root,"http://example.org")
            pair.create(root,"https://example.org:9444")
            ca = x509.load_pem_x509_certificate((root/"bridge-ca.pem").read_bytes())
            for name in ("lan","server"):
                cert = x509.load_pem_x509_certificate((root/(name+".pem")).read_bytes())
                cert.verify_directly_issued_by(ca)
                ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER).load_cert_chain(root/(name+".pem"),root/(name+".key"))
            self.assertEqual(cert.extensions.get_extension_for_class(x509.SubjectAlternativeName).value[0].value,"example.org")
