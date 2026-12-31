"""Sign the verified local NXBridge NRO with the offline development key."""
from pathlib import Path
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
import argparse
import hashlib
import struct


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--key", type=Path, default=root/"private/update.key")
    args = parser.parse_args()
    build = root / "build"
    version = (root / "Makefile").read_text().splitlines()[0].split()[-1]
    data = (build / "NXBridge.nro").read_bytes()
    base, = struct.unpack_from("<I", data, 24)
    offset, size = struct.unpack_from("<QQ", data, base+24)
    nacp = data[base+offset:base+offset+size]
    if (data[16:20] != b"NRO0" or data[base:base+4] != b"ASET" or size != 16384
            or len(data) > 16 << 20 or not nacp.startswith(b"NXBridge Probe\0")
            or nacp[0x3060:0x3070].split(b"\0")[0].decode() != version
            or nacp != (build / "NXBridge.nacp").read_bytes()):
        raise ValueError("Build metadata mismatch")
    key = Ed25519PrivateKey.from_private_bytes(args.key.read_bytes())
    public = key.public_key().public_bytes_raw().hex()
    header = root / "private/developer.hpp"
    if not header.exists():
        header = root / "device/update_key.hpp"
    if f'"{public}"' not in header.read_text() or public.encode() not in data:
        raise ValueError("Signing identity mismatch")
    desc = f"NXBridge {version} {len(data)} {hashlib.sha256(data).hexdigest()}".encode()
    signature = key.sign(desc)
    key.public_key().verify(signature, desc)
    (build / "manifest.txt").write_bytes(desc + b" " + signature.hex().encode())
    print(desc.decode())


if __name__ == "__main__":
    main()
