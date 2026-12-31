"""Standalone SDK and operator tools for a paired NXBridge installation."""
import argparse
from hashlib import sha256
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

FILES = (
    "LICENSE","docs/setup.md","host/pair.py","docs/fast.md","docs/recognize.md",
    "NOTICES.txt","docs/lab.md","examples/smoke.cpp","sdk/nxbridge.h",
    "build/libnxbridge.a","build/crash.o","build/smoke.nro","build/reboot.nro","examples/reboot.cpp",
    "host/nx.py","host/lab.py","host/lan.py","host/wolog.py","host/regression.py","host/recognize.py","host/operator_client.py",
)


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--output",type=Path,default=Path(".."))
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[1]
    source=(root/"Makefile").read_text(encoding="utf-8")
    version=source.splitlines()[0].split()[-1]
    # Retain the same toolchain settings and libnx link order as the tested build.
    makefile=source[:source.index("SRCS :=")]+"\nall: build/smoke.nro build/reboot.nro\n\n"
    makefile+=source[source.index("build/smoke.o:"):source.index("-include build/target.d")]
    makefile+=source[source.index("build/smoke.elf:"):source.index("\nbuild:\n")]
    makefile+="\nbuild:\n\tmkdir -p build\n-include build/smoke.d\n"
    data={name:(root/name).read_bytes() for name in FILES}
    data["Makefile"]=makefile.encode()
    data["requirements.txt"]=(root/"requirements.txt").read_bytes()
    data[".gitignore"]=(root/".gitignore").read_bytes()
    target=data["build/smoke.nro"]
    if b"NXBridge.Target.v1\0" not in target or version.encode()+b"\0" not in target:
        raise ValueError("Build the matching SDK example first")
    data["SHA256SUMS"]="".join(f"{sha256(blob).hexdigest()}  {name}\n" for name,blob in data.items()).encode()
    path=args.output.resolve()/"release/switch/NXBridge"/f"NXBridge-{version}-sdk.zip"
    path.parent.mkdir(parents=True,exist_ok=True)
    with ZipFile(path,"w",compression=ZIP_DEFLATED) as out:
        for name,blob in data.items():
            out.writestr(name,blob)
    with ZipFile(path) as archive:
        if archive.testzip() or archive.namelist()!=list(data) or any(
                not name.isascii() or archive.read(name)!=blob for name,blob in data.items()):
            raise ValueError("SDK archive mismatch")
    print(sha256(path.read_bytes()).hexdigest(),path)


if __name__=="__main__":
    main()
