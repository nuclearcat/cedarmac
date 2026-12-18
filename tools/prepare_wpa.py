#!/usr/bin/env python3
"""Fetch a pinned upstream supplicant source release for CedarMAC."""
import hashlib
import io
import os
from pathlib import Path
import tarfile
import tempfile
import urllib.error
import urllib.request

RELEASE = "wpa_supplicant-2.12.2"
SHA256 = "69355cba5418b1beefbb0ab1dee8516ad863b19abab942b22535b6cd113012c5"
CACHE = Path(__file__).resolve().parents[1] / ".deps"


def prepare():
    root = CACHE / RELEASE
    if (root / ".sha256").is_file() and (root / ".sha256").read_text() == SHA256:
        return root / "src"
    CACHE.mkdir(exist_ok=True)
    archive = Path(os.environ.get("CEDARMAC_WPA_ARCHIVE", CACHE / (RELEASE + ".tar.gz")))
    if archive.is_file():
        data = archive.read_bytes()
    elif "CEDARMAC_WPA_ARCHIVE" in os.environ:
        raise SystemExit(f"CEDARMAC_WPA_ARCHIVE is not a file: {archive}")
    else:
        url = f"https://w1.fi/releases/{RELEASE}.tar.gz"
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                data = response.read()
        except (urllib.error.URLError, TimeoutError) as exc:
            raise SystemExit(f"Cannot fetch {url} ({exc}). Set CEDARMAC_WPA_ARCHIVE to a "
                             "local copy of the release tarball.") from exc
    if hashlib.sha256(data).hexdigest() != SHA256:
        raise SystemExit(f"Invalid SHA-256 for {RELEASE}")
    with tempfile.TemporaryDirectory(dir=CACHE) as temp:
        dest = Path(temp) / RELEASE
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tar:
            for entry in tar:
                if not entry.isfile() or not entry.name.startswith(RELEASE + "/src/"):
                    continue
                target = Path(temp) / entry.name
                if ".." in target.parts:
                    raise SystemExit("Invalid source path")
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(tar.extractfile(entry).read())
        (dest / ".sha256").write_text(SHA256)
        if not root.exists():
            dest.rename(root)
        elif not (root / ".sha256").is_file() or (root / ".sha256").read_text() != SHA256:
            raise SystemExit(f"Unexpected existing source directory {root}")
    return root / "src"


if __name__ == "__main__":
    print(prepare())
