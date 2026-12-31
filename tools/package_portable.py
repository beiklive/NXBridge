"""Build the portable operator kit from the verified SDK and smoke references."""
import argparse
import hashlib
import json
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

from package_sdk import FILES


def main():
    root = Path(__file__).resolve().parents[1]
    version = (root / "Makefile").read_text().splitlines()[0].split()[-1]
    parser = argparse.ArgumentParser()
    parser.add_argument("--release-dir", type=Path, default=root.parent / "release/switch/NXBridge")
    parser.add_argument("--references", type=Path, default=root / "examples")
    args = parser.parse_args()
    base = args.release_dir / f"NXBridge-{version}"
    with ZipFile(f"{base}-sdk.zip") as sdk:
        files = {name: sdk.read(name) for name in (*FILES, "Makefile", "requirements.txt", ".gitignore")}
        if any(files[name] != (root / name).read_bytes() for name in FILES):
            raise ValueError("SDK and workspace differ. Rebuild the SDK before packaging.")
    with ZipFile(f"{base}-switch.zip") as switch:
        for name in ("NXBridge.nro","LICENSE","NOTICES.txt"):
            path="switch/NXBridge/"+name
            data=switch.read(path)
            expected=root / ("build" if name.endswith(".nro") else ".") / name
            if data!=expected.read_bytes():
                raise ValueError("Switch package does not match this build")
            files[path]=data
    files["START-HERE.md"]=(root/"docs/setup.md").read_bytes()
    files["agents/openai.yaml"]=(root/"skills/nxbridge-debug/agents/openai.yaml").read_bytes()
    files["SKILL.md"] = (root / "skills/nxbridge-debug/SKILL.md").read_bytes()
    files["AGENT.md"] = (root / "skills/nxbridge-debug/AGENT.md").read_bytes()
    files["examples/check.json"] = (args.references / "check.json").read_bytes()
    refs = json.loads(files["examples/check.json"])["references"]
    if refs != {"three": "regression/001.jpg", "four": "regression/002.jpg"}:
        raise ValueError("Expected the two NXBridge smoke reference frames")
    for name in refs.values():
        files[f"examples/{name}"] = (args.references / name).read_bytes()
    files["SHA256SUMS"] = "".join(
        f"{hashlib.sha256(data).hexdigest()}  {name}\n" for name, data in files.items()
    ).encode("ascii")
    output = Path(f"{base}-portable.zip")
    with ZipFile(output, "w", compression=ZIP_DEFLATED) as archive:
        for name, data in files.items():
            archive.writestr("nxbridge-debug/" + name, data)
    with ZipFile(output) as archive:
        if archive.testzip() or any(not name.isascii() or archive.read("nxbridge-debug/" + name) != data
                                    for name, data in files.items()):
            raise ValueError("Portable archive mismatch")
    print(hashlib.sha256(output.read_bytes()).hexdigest(), output)


if __name__ == "__main__":
    main()
