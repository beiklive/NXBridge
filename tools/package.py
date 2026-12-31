"""Verify and package a build. Device pairing requires an explicit opt-in."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import ssl
import struct
import zipfile


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=Path("."))
    parser.add_argument("--paired", action="store_true", help="Include private device configuration")
    args = parser.parse_args()
    dest = args.output.resolve()
    root = Path(__file__).resolve().parents[1]
    build = root / "build"
    version = (root / "Makefile").read_text().splitlines()[0].split()[-1]
    nro = (build / "NXBridge.nro").read_bytes()
    require(nro[16:20] == b"NRO0", "NRO magic")
    base, = struct.unpack_from("<I", nro, 24)
    require(nro[base:base+4] == b"ASET", "NRO assets")
    off, size = struct.unpack_from("<QQ", nro, base+24)
    nacp = nro[base+off:base+off+size]
    require(size == 0x4000 and nacp == (build / "NXBridge.nacp").read_bytes(), "NACP")
    require(nacp.startswith(b"NXBridge Probe\0") and
            nacp[0x3060:0x3070].split(b"\0")[0].decode() == version, "name/version mismatch")
    suffix = "-paired" if args.paired else ""
    package = dest / "release/switch/NXBridge" / f"NXBridge-{version}-switch{suffix}.zip"
    debug = dest / "debug/switch/NXBridge"
    for path in (package.parent, debug):
        path.mkdir(parents=True, exist_ok=True)
    for ext in ("nro", "elf", "map"):
        shutil.copyfile(build / f"NXBridge.{ext}", debug / f"NXBridge.{ext}")
    payload = {"switch/NXBridge/NXBridge.nro": nro,
               "switch/NXBridge/LICENSE": (root / "LICENSE").read_bytes(),
               "switch/NXBridge/NOTICES.txt": (root / "NOTICES.txt").read_bytes()}
    if args.paired:
        folder = root / "private"
        device = (folder / "remote.conf").read_text(encoding="ascii")
        origin, token, option = device.splitlines()
        operator = json.loads((folder / "operator.json").read_text())
        relay = json.loads((folder / "relay.json").read_text())
        require(origin == operator["origin"] and origin.startswith("https://"), "origin mismatch")
        require(re.fullmatch("[a-f0-9]{64}", token) and token == relay["device"] and
                token != operator["operator"] == relay["operator"], "invalid pairing")
        require(option == "ca=bridge-ca.pem" and operator["custom_ca"], "expected private CA")
        ca = (folder / "bridge-ca.pem").read_bytes()
        ssl.create_default_context(cadata=ca.decode("ascii"))
        require(ca.count(b"-----BEGIN ") == 1 and b"PRIVATE KEY" not in ca, "invalid CA")
        payload["switch/NXBridge/remote.conf"] = device.encode("ascii")
        payload["switch/NXBridge/bridge-ca.pem"] = ca
        require(all(operator["operator"].encode() not in data for data in payload.values()), "operator token")
    with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in payload.items():
            require(name.isascii(), "non-ASCII filename")
            archive.writestr(name, data)
    with zipfile.ZipFile(package) as archive:
        require(archive.testzip() is None and archive.namelist() == list(payload), "bad archive")
        for name, data in payload.items():
            require(archive.read(name) == data, "archive mismatch")
    for path in (package, debug / "NXBridge.nro"):
        print(hashlib.sha256(path.read_bytes()).hexdigest(), path)


if __name__ == "__main__":
    main()
