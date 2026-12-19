#!/usr/bin/env python3
# Copyright (c) 2024 Gianluca Mazza
# SPDX-License-Identifier: MIT
"""Fetch the one bundled model (Nyx fork): whisper-base-cpu-fp32.

Upstream ships no model in the MSIX; this fork bundles Whisper base (CPU)
so dictation works with no download. The weights are not committed to git:
this script downloads the catalogue entry's files from its pinned release
URL into uwp/models/whisper-base-cpu-fp32/ (gitignored) and verifies every
file against the SHA-256 pinned in uwp/models/manifest.json. Files already
present with a matching hash are kept, so re-runs are cheap.
"""

import hashlib
import json
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODEL = "whisper-base-cpu-fp32"
DEST = ROOT / "uwp" / "models" / MODEL


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    manifest = json.loads((ROOT / "uwp" / "models" / "manifest.json").read_text())
    entry = next((m for m in manifest["models"] if m["name"] == MODEL), None)
    if entry is None:
        print(f"{MODEL} not in catalogue", file=sys.stderr)
        return 1
    DEST.mkdir(parents=True, exist_ok=True)
    for spec in entry["files"]:
        target = DEST / spec["filename"]
        if target.exists() and sha256(target) == spec["sha256"]:
            print(f"ok (cached) {spec['filename']}")
            continue
        url = f"{entry['hf_base_url']}/{spec['remote']}"
        print(f"downloading {url}")
        tmp = target.with_suffix(target.suffix + ".part")
        with urllib.request.urlopen(url) as response, tmp.open("wb") as out:
            while chunk := response.read(1 << 20):
                out.write(chunk)
        if sha256(tmp) != spec["sha256"]:
            tmp.unlink()
            print(f"SHA-256 mismatch for {spec['filename']}", file=sys.stderr)
            return 1
        tmp.replace(target)
        print(f"ok {spec['filename']} ({target.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
