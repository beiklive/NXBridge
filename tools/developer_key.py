"""Create a local SDK/OTA signing identity for a private source build."""
from pathlib import Path
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey


def create(directory):
    key = directory / "update.key"
    header = directory / "developer.hpp"
    if not (directory / "remote.conf").is_file():
        raise ValueError("Run python -m host.pair first")
    if key.exists() or header.exists():
        raise FileExistsError("Existing signing identity. No files changed.")
    signer = Ed25519PrivateKey.generate()
    with key.open("xb") as stream:
        key.chmod(0o600)
        stream.write(signer.private_bytes_raw())
    public = signer.public_key().public_bytes_raw().hex()
    with header.open("x", encoding="ascii") as stream:
        stream.write(f'#pragma once\nconstexpr char ReleaseKey[] = "{public}";\n')
    print("Keep private/update.key on this computer. Rebuild with make -B all.")


if __name__ == "__main__":
    try:
        create(Path(__file__).resolve().parents[1] / "private")
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
