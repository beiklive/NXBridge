"""Create a new, independent NXBridge pairing without contacting a server."""
import argparse
from datetime import datetime, timedelta, timezone
from ipaddress import IPv4Address
from pathlib import Path
import shutil
import tempfile
from urllib.parse import urlsplit

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

from . import lan, nx


def name(label):
    return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, label)])


def save_key(path, key):
    with path.open("xb") as f:
        path.chmod(0o600)
        f.write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                  serialization.NoEncryption()))


def issue(key, signer, issuer, host=None):
    now = datetime.now(timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name("NXBridge TLS") if host else issuer)
            .issuer_name(issuer).public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now - timedelta(days=2))
            .not_valid_after(now + timedelta(days=365 if host else 3650))
            .add_extension(x509.BasicConstraints(ca=not host, path_length=None if host else 0), True)
            .add_extension(x509.KeyUsage(True, False, bool(host), False, False, not host, not host, False, False), True)
            .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), False)
            .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(signer.public_key()), False))
    if host:
        try:
            address = x509.IPAddress(IPv4Address(host))
        except ValueError:
            address = x509.DNSName(host)
        cert = (cert.add_extension(x509.SubjectAlternativeName([address]), False)
                .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), False))
    return cert.sign(signer, hashes.SHA256()).public_bytes(serialization.Encoding.PEM)


def create(root, server=None):
    if root.exists() or root.is_symlink():
        raise FileExistsError("Pairing already exists. Use the existing private/ directory.")
    origin = nx.origin(server or "https://127.0.0.1:19444")
    issuer = name("NXBridge pairing")
    ca = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    with tempfile.TemporaryDirectory(dir=root.parent, prefix=".pair-") as folder:
        stage = Path(folder) / "private"
        pem = Path(folder) / "ca.pem"
        pem.write_bytes(issue(ca, ca, issuer))
        nx.init(stage, origin, pem)
        (stage / "pki").mkdir(mode=0o700)
        save_key(stage / "pki/ca.key", ca)
        lan.provision(stage)
        if server:
            key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
            save_key(stage / "server.key", key)
            (stage / "server.pem").write_bytes(issue(key, ca, issuer, urlsplit(origin).hostname))
        switch = stage / "sdcard/switch/NXBridge"
        switch.mkdir(parents=True)
        for item in ("remote.conf", "bridge-ca.pem"):
            shutil.copyfile(stage / item, switch / item)
        (switch / "lan.mode").touch()
        stage.rename(root)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", help="Also provision a self-hosted relay, e.g. https://192.0.2.10:9444")
    args = parser.parse_args()
    create(Path("private"), args.server)
    print("Pairing saved. Copy only private/sdcard/switch/ to the root of the SD card.")
    print("Run python -m host.lan serve here. Keep all other files in private/ confidential.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
