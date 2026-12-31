"""Local operator CLI and TLS endpoint. No cloud fallback."""
from datetime import datetime, timezone, timedelta
from hashlib import sha256
from ipaddress import IPv4Address, IPv4Network
import argparse
import hmac
import json
from pathlib import Path
import secrets
import select
from contextlib import ExitStack
import socket
import ssl
import sys
import threading
import time
from urllib.error import HTTPError
from . import lab, nx

ROOT=Path("private")
CONFIG=ROOT/"lan.json"
CONTROL="https://127.0.0.1:19444"
PORT=19445
NETS=tuple(map(IPv4Network,("192.168.0.0/16","10.0.0.0/8","172.16.0.0/12")))


def local_ip(value):
    address=IPv4Address(value)
    if not any(address in net for net in NETS):
        raise ValueError("Expected a private IPv4 address")
    return str(address)


def provision(root=ROOT):
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes,serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    from cryptography.x509.oid import ExtendedKeyUsageOID,NameOID
    ca=x509.load_pem_x509_certificate((root/"bridge-ca.pem").read_bytes())
    signer=serialization.load_pem_private_key((root/"pki/ca.key").read_bytes(),password=None)
    if signer.public_key().public_numbers()!=ca.public_key().public_numbers():
        raise ValueError("Pairing CA mismatch")
    secret=json.loads((root/"relay.json").read_bytes())["device"]
    if (root/"remote.conf").read_text().splitlines()[1]!=secret:
        raise ValueError("Pairing mismatch")
    device=sha256(("NXBridge.LAN.v1 "+secret).encode("ascii")).hexdigest()
    key=rsa.generate_private_key(public_exponent=65537,key_size=2048)
    now=datetime.now(timezone.utc)
    cert=(x509.CertificateBuilder()
          .subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,"NXBridge LAN")]))
          .issuer_name(ca.subject).public_key(key.public_key())
          .serial_number(x509.random_serial_number())
          .not_valid_before(now-timedelta(days=2)).not_valid_after(now+timedelta(days=365))
          .add_extension(x509.BasicConstraints(ca=False,path_length=None),critical=True)
          .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(signer.public_key()),critical=False)
          .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()),critical=False)
          .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]),critical=False)
          .add_extension(x509.SubjectAlternativeName([x509.IPAddress(IPv4Address("127.0.0.1"))]),critical=False)
          .sign(signer,hashes.SHA256()))
    files={
        "lan.key":key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()),
        "lan.pem":cert.public_bytes(serialization.Encoding.PEM),
        "lan-device.json":json.dumps(dict(device=device)).encode(),
        "lan.json":json.dumps(dict(origin=CONTROL,operator=secrets.token_hex(32),custom_ca=True)).encode()
    }
    if any((root/name).exists() for name in files):
        raise FileExistsError("LAN profile already exists")
    for name,data in files.items():
        path=root/name
        with path.open("xb") as f:
            path.chmod(0o600)
            f.write(data)


def credentials():
    config=json.loads(CONFIG.read_bytes())
    if config.get("origin")!=CONTROL or config.get("custom_ca") is not True:
        raise ValueError("LAN API must use the local TLS endpoint")
    return dict(operator=config["operator"],device=json.loads((ROOT/"lan-device.json").read_bytes())["device"])


def discovery_addresses():
    yield "0.0.0.0"
    try:
        addresses=socket.gethostbyname_ex(socket.gethostname())[2]
    except OSError:
        return
    for address in sorted(set(addresses)):
        if any(IPv4Address(address) in net for net in NETS):
            yield address


def discover(timeout=6):
    """One authenticated protocol reply identifies the paired console on this LAN."""
    key=credentials()["device"].encode("ascii")[:32]
    request=b"NXBLAN01"+secrets.token_bytes(16)
    expected=request+hmac.digest(key,request,"sha256")
    # Windows may route an unbound broadcast to a virtual adapter.
    with ExitStack() as stack:
        sockets=[]
        for address in discovery_addresses():
            sock=stack.enter_context(socket.socket(socket.AF_INET,socket.SOCK_DGRAM))
            try:
                sock.setsockopt(socket.SOL_SOCKET,socket.SO_BROADCAST,1)
                sock.bind((address,0))
                sock.setblocking(False)
                sockets.append(sock)
            except OSError:
                continue
        end=time.monotonic()+timeout
        while sockets and time.monotonic()<end:
            for sock in sockets:
                try:
                    sock.sendto(request,("255.255.255.255",PORT))
                except OSError:
                    continue
            for sock in select.select(sockets,[],[],.45)[0]:
                try:
                    response,peer=sock.recvfrom(128)
                except OSError:
                    continue
                if peer[1]==PORT and hmac.compare_digest(response,expected):
                    return local_ip(peer[0])
    raise TimeoutError("No paired LAN response. Specify the address on the NXBridge screen.")


class LanRelay(nx.Relay):
    peer=None

    def _status(self, online):
        return dict(super()._status(online),lan_peer=self.peer if online else None)


class DeviceHandler(nx.Handler):
    def handle_request(self):
        if self.path not in ("/v1/poll","/v1/receipt","/v1/frame","/v1/update","/v1/update/nro"):
            self.send_error(404)
            return
        super().handle_request()

    do_GET = do_POST = handle_request


def attach(server,context,address,stop):
    # The Switch accepts this TCP connection and starts TLS as the client.
    ip=address
    retry=time.monotonic()+12
    while not stop.is_set():
        if not ip or (not address and time.monotonic()>=retry):
            try:
                ip=discover(2)
            except TimeoutError:
                if not ip:
                    stop.wait(.5)
                    continue
            retry=time.monotonic()+12
        try:
            with socket.create_connection((ip,PORT),timeout=1) as raw:
                raw.settimeout(6)
                with context.wrap_socket(raw,server_side=True) as conn:
                    server.relay.peer=ip
                    DeviceHandler(conn,(ip,PORT),server)
                    retry=time.monotonic()+12
        except (OSError,ValueError):
            pass
        stop.wait(.16)


def serve(address,releases):
    context=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(ROOT/"lan.pem",ROOT/"lan.key")
    ip=local_ip(address) if address else None
    stop=threading.Event()
    with nx.Server(("127.0.0.1",19444),nx.Handler) as server:
        server.relay=LanRelay(credentials(),releases)
        server.socket=context.wrap_socket(server.socket,server_side=True,do_handshake_on_connect=False)
        thread=threading.Thread(target=attach,args=(server,context,ip,stop),daemon=True)
        thread.start()
        print(f"NXBridge LAN  {ip or 'auto'}:{PORT}  /  {CONTROL}",flush=True)
        try:
            server.serve_forever(.25)
        finally:
            stop.set()
            thread.join(1)


def main():
    action=sys.argv[1] if len(sys.argv)>1 else "--help"
    if action=="serve":
        parser=argparse.ArgumentParser(prog="lan serve")
        parser.add_argument("address",nargs="?",help="Switch IPv4 address, default paired LAN discovery")
        parser.add_argument("--releases",type=Path,default=Path("build"))
        args=parser.parse_args(sys.argv[2:])
        return serve(args.address,args.releases)
    if action=="init":
        provision()
        print("Created separate LAN credentials in private/")
        return
    if action=="find":
        credentials()
        try:
            state=nx.call(json.loads(CONFIG.read_bytes()),"status",ROOT)
        except OSError:
            state={}
        if state.get("online") and state.get("lan_peer"):
            print(local_ip(state["lan_peer"]))
            return
        print(discover())
        return
    if action in ("select","cloud"):
        credentials()
        source=ROOT/"operator.json" if action=="select" else CONFIG
        target="lan" if action=="select" else "cloud"
        w=lab.Workspace(source)
        current=w.status()
        if (current["report"].get("transport")!=("cloud" if target=="lan" else "lan") or
                "handoff" not in current["features"]):
            raise RuntimeError("Requires a connected NXBridge 0.0.24+ foreground")
        if w.request("route "+target)!=b"switching":
            raise RuntimeError("Route change not accepted")
        print("Requested",target,"- verify with doctor")
        return
    if action in ("-h","--help"):
        print("lan serve [SWITCH_IP] [--releases DIR] | find | select | cloud | init | <lab command>")
        return
    if any(arg.startswith("--config") for arg in sys.argv[1:]):
        raise ValueError("Use host.lab for other profiles")
    credentials()
    if action in lab.COMMANDS:
        sys.argv.extend(["--config",str(CONFIG)])
    else:
        sys.argv[1:1]=["--config",str(CONFIG)]
    return lab.main()


if __name__=="__main__":
    try:
        main()
    except HTTPError as exc:
        sys.exit(f"HTTP {exc.code} {exc.read(128)!r}")
    except (OSError,ValueError,RuntimeError,KeyError) as exc:
        sys.exit(str(exc))
