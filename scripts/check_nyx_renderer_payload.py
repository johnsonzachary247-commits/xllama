#!/usr/bin/env python3
"""Fail if the Roxy/Nyx 3D renderer or animation library is missing from a
signed MSIX.

1.15.9.18 shipped without Assets/nyx3d.html, three.min.js, GLTFLoader.js
and nyx-model.glb: bare <Content> items in uwp/xllama.vcxproj are not
deployed into the package, so every WebView navigation route failed on
console with WebErrorStatus 18 (UnexpectedStatusCode) and Roxy stayed a
picture. The vcxproj now uses DeploymentContent; this check keeps a
packaging regression from shipping silently again. It also verifies the
bundled animation library: Assets/animations/catalog.json inside the
package must list clips, and every clip file it names must be present and
non-empty (the wildcard DeploymentContent entry is the risk).
"""

from __future__ import annotations

import json
import sys
import zipfile
from pathlib import Path

REQUIRED = (
    "Assets/nyx3d.html",
    "Assets/three.min.js",
    "Assets/GLTFLoader.js",
    "Assets/nyx-model.glb",
    "Assets/animations/catalog.json",
)

CATALOG = "Assets/animations/catalog.json"
ANIM_PREFIX = "Assets/animations/"


def _members(msix: Path) -> dict[str, int]:
    with zipfile.ZipFile(msix) as archive:
        return {
            entry.filename: entry.file_size
            for entry in archive.infolist()
            if not entry.is_dir()
        }


def missing_payload(msix: Path) -> list[str]:
    present = _members(msix)
    return [name for name in REQUIRED if present.get(name, 0) <= 0]


def animation_payload(msix: Path) -> tuple[int, int, list[str]]:
    """(clip count, total clip bytes, missing clip paths) from the catalog
    inside the package. A missing/unparseable catalog is one missing entry
    naming the catalog itself."""
    present = _members(msix)
    if present.get(CATALOG, 0) <= 0:
        return 0, 0, [CATALOG]
    with zipfile.ZipFile(msix) as archive:
        try:
            catalog = json.loads(archive.read(CATALOG))
        except (ValueError, KeyError):
            return 0, 0, [CATALOG]
    clips = catalog.get("clips", [])
    missing = []
    total = 0
    for clip in clips:
        name = ANIM_PREFIX + str(clip.get("file", ""))
        size = present.get(name, 0)
        if size <= 0:
            missing.append(name)
        else:
            total += size
    if not clips:
        missing.append(CATALOG + " (no clips listed)")
    return len(clips), total, missing


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("usage: check_nyx_renderer_payload.py <package.msix>", file=sys.stderr)
        return 2
    msix = Path(argv[1])
    missing = missing_payload(msix)
    count, total, missing_clips = animation_payload(msix)
    if missing:
        print(
            "MSIX is missing Roxy renderer payload: " + ", ".join(missing),
            file=sys.stderr,
        )
        return 1
    if missing_clips:
        shown = ", ".join(missing_clips[:10])
        more = f" (+{len(missing_clips) - 10} more)" if len(missing_clips) > 10 else ""
        print(
            f"MSIX animation library incomplete: {len(missing_clips)} of "
            f"{count} catalog clips missing: {shown}{more}",
            file=sys.stderr,
        )
        return 1
    print("Roxy renderer payload present: " + ", ".join(REQUIRED))
    print(f"Roxy animation library present: {count} clips, {total} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
