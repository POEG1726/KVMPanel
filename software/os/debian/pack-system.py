#!/usr/bin/python3
"""Build a full system bundle on the development machine."""
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tarfile
import tempfile

MARKER = "kvmpanel-system-v1"
SLOT_BYTES = 1536 * 1024 * 1024
CHUNK = 1024 * 1024


def copy_hash(src, dest):
    digest = hashlib.sha256()
    while chunk := src.read(CHUNK):
        digest.update(chunk)
        dest.write(chunk)
    return digest.hexdigest()


def pack(root, output):
    if root.stat().st_size != SLOT_BYTES:
        raise ValueError("root image must fit one system slot exactly")
    # Hard-link only the finished bundle so interruption never publishes a partial file.
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        payload = Path(directory) / "root.ext4.gz"
        with root.open("rb") as src, gzip.open(payload, "wb", compresslevel=1) as dest:
            digest = copy_hash(src, dest)
        manifest = json.dumps({"size": SLOT_BYTES, "sha256": digest}).encode()
        archive = Path(directory) / "bundle"
        with tarfile.open(archive, "w", format=tarfile.USTAR_FORMAT) as tar:
            header = tarfile.TarInfo(MARKER)
            header.size = len(manifest)
            tar.addfile(header, io.BytesIO(manifest))
            tar.add(payload, arcname=payload.name)
        if archive.stat().st_size > SLOT_BYTES:
            raise ValueError("compressed package exceeds the upload limit")
        os.link(archive, output)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: pack-system.py ROOT.ext4 OUTPUT.kvs")
    pack(Path(sys.argv[1]), Path(sys.argv[2]))
