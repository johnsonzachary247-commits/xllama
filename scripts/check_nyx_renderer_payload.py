#!/usr/bin/env python3
"""Fail if the Roxy/Nyx 3D renderer files are missing from a signed MSIX.

1.15.9.18 shipped without Assets/nyx3d.html, three.min.js, GLTFLoader.js
and nyx-model.glb: bare <Content> items in uwp/xllama.vcxproj are not
deployed into the package, so every WebView navigation route failed on
console with WebErrorStatus 18 (UnexpectedStatusCode) and Roxy stayed a
picture. The vcxproj now uses DeploymentContent; this check keeps a
packaging regression from shipping silently again.
"""

from __future__ import annotations

import sys
import zipfile
from pathlib import Path

REQUIRED = (
    "Assets/nyx3d.html",
    "Assets/three.min.js",
    "Assets/GLTFLoader.js",
    "Assets/nyx-model.glb",
)


def missing_payload(msix: Path) -> list[str]:
    with zipfile.ZipFile(msix) as archive:
        present = {
            entry.filename: entry.file_size
            for entry in archive.infolist()
            if not entry.is_dir()
        }
    return [name for name in REQUIRED if present.get(name, 0) <= 0]


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("usage: check_nyx_renderer_payload.py <package.msix>", file=sys.stderr)
        return 2
    missing = missing_payload(Path(argv[1]))
    if missing:
        print(
            "MSIX is missing Roxy renderer payload: " + ", ".join(missing),
            file=sys.stderr,
        )
        return 1
    print("Roxy renderer payload present: " + ", ".join(REQUIRED))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
