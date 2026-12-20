#!/usr/bin/env python3
"""Validate the bundled Roxy animation library in uwp/Assets/animations/.

Independent of the converter's own metrics: parses every clip GLB, checks
catalog/file agreement, per-track max step and loop seam, and recomputes
hand FK on the shipped model skeleton for the starter clips whose arms
must hang/swing naturally (idle/shy-sway/look-around/walk/talk/think).
Exit 1 with one line per failure.
"""

from __future__ import annotations

import json
import math
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ANIM = ROOT / "uwp" / "Assets" / "animations"
MODEL = ROOT / "uwp" / "Assets" / "nyx-model.glb"
NATURAL_ARMS = ("idle", "shy-sway", "look-around", "walk", "talk", "think")


def load_glb(path: Path):
    data = path.read_bytes()
    if data[:4] != b"glTF":
        raise ValueError(f"{path.name}: not a GLB")
    ln = struct.unpack("<I", data[12:16])[0]
    doc = json.loads(data[20 : 20 + ln])
    off = 20 + ln
    bl = struct.unpack("<I", data[off : off + 4])[0]
    return doc, data[off + 8 : off + 8 + bl]


def accessor(doc, blob, idx):
    a = doc["accessors"][idx]
    bv = doc["bufferViews"][a["bufferView"]]
    n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
    base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    stride = bv.get("byteStride", 4 * n)
    return [
        struct.unpack_from("<" + "f" * n, blob, base + i * stride)
        for i in range(a["count"])
    ]


def qmul(a, b):
    x, y, z, w = a
    X, Y, Z, W = b
    return (
        w * X + x * W + y * Z - z * Y,
        w * Y - x * Z + y * W + z * X,
        w * Z + x * Y - y * X + z * W,
        w * W - x * X - y * Y - z * Z,
    )


def qrot(q, v):
    x, y, z, w = q
    cx = y * v[2] - z * v[1] + w * v[0]
    cy = z * v[0] - x * v[2] + w * v[1]
    cz = x * v[1] - y * v[0] + w * v[2]
    return (
        v[0] + 2 * (y * cz - z * cy),
        v[1] + 2 * (z * cx - x * cz),
        v[2] + 2 * (x * cy - y * cx),
    )


def qangle(a, b):
    d = abs(sum(x * y for x, y in zip(a, b)))
    return 2.0 * math.acos(max(-1.0, min(1.0, d)))


def clip_tracks(path: Path):
    doc, blob = load_glb(path)
    anim = doc["animations"][0]
    tracks = {}
    for ch in anim["channels"]:
        sampler = anim["samplers"][ch["sampler"]]
        node = doc["nodes"][ch["target"]["node"]].get("name", "")
        times = [v[0] for v in accessor(doc, blob, sampler["input"])]
        vals = accessor(doc, blob, sampler["output"])
        tracks[(node, ch["target"]["path"])] = (times, vals)
    return tracks


def hand_fk(clip_path: Path):
    """Median hand height/forward on the model skeleton, sampled at keys."""
    model, _ = load_glb(MODEL)
    nodes = model["nodes"]
    parent = {}
    for i, node in enumerate(nodes):
        for c in node.get("children", []):
            parent[c] = i
    human = {
        k: v["node"]
        for k, v in model["extensions"]["VRMC_vrm"]["humanoid"]["humanBones"].items()
    }
    tracks = clip_tracks(clip_path)
    name_to_node = {n.get("name", ""): i for i, n in enumerate(nodes)}

    def sample(node_name, path, t):
        ch = tracks.get((node_name, path))
        if not ch:
            return None
        times, vals = ch
        if t <= times[0]:
            return vals[0]
        if t >= times[-1]:
            return vals[-1]
        import bisect

        k = max(0, min(bisect.bisect_right(times, t) - 1, len(vals) - 2))
        span = times[k + 1] - times[k]
        f = 0 if span == 0 else (t - times[k]) / span
        if path == "rotation":
            a, b = vals[k], vals[k + 1]
            if sum(x * y for x, y in zip(a, b)) < 0:
                b = tuple(-x for x in b)
            q = tuple(a[i] + f * (b[i] - a[i]) for i in range(4))
            ln = math.sqrt(sum(x * x for x in q)) or 1
            return tuple(x / ln for x in q)
        return tuple(vals[k][i] + f * (vals[k + 1][i] - vals[k][i]) for i in range(3))

    duration = max(times[-1] for times, _ in tracks.values())
    hand_y, hand_z = [], []
    steps = 25
    for si in range(steps):
        t = duration * si / (steps - 1) if duration else 0
        world_q, world_p = {}, {}

        def solve(i):
            if i in world_q:
                return
            node = nodes[i]
            lr = sample(node.get("name", ""), "rotation", t) or tuple(
                node.get("rotation", (0, 0, 0, 1))
            )
            lt = sample(node.get("name", ""), "translation", t) or tuple(
                node.get("translation", (0, 0, 0))
            )
            if i in parent:
                solve(parent[i])
                world_q[i] = qmul(world_q[parent[i]], lr)
                off = qrot(world_q[parent[i]], lt)
                world_p[i] = tuple(world_p[parent[i]][k] + off[k] for k in range(3))
            else:
                world_q[i] = lr
                world_p[i] = lt

        for bone in ("leftHand", "rightHand"):
            solve(human[bone])
            pos = world_p[human[bone]]
            hand_y.append(pos[1])
            hand_z.append(pos[2])
    hand_y.sort()
    hand_z.sort()
    return hand_y[len(hand_y) // 2], hand_z[len(hand_z) // 2]


def main() -> int:
    failures = []
    catalog = json.loads((ANIM / "catalog.json").read_text())
    clips = catalog["clips"]
    if catalog["count"] != len(clips):
        failures.append(f"catalog count {catalog['count']} != {len(clips)} rows")
    ids = [c["id"] for c in clips]
    if len(set(ids)) != len(ids):
        failures.append("duplicate clip ids in catalog")
    on_disk = {p.name for p in ANIM.glob("*.glb")}
    listed = {c["file"] for c in clips}
    if on_disk != listed:
        failures.append(
            f"disk/catalog mismatch: only-disk={sorted(on_disk - listed)[:5]} "
            f"only-catalog={sorted(listed - on_disk)[:5]}"
        )
    for clip in clips:
        path = ANIM / clip["file"]
        if path.stat().st_size != clip["bytes"]:
            failures.append(f"{clip['id']}: size {path.stat().st_size} != {clip['bytes']}")
            continue
        tracks = clip_tracks(path)
        max_step = 0.0
        seam = 0.0
        for (node, path_name), (times, vals) in tracks.items():
            if path_name != "rotation":
                continue
            for i in range(1, len(vals)):
                # decimated keys: step per 1/30s frame equivalent
                dt = max(times[i] - times[i - 1], 1 / 30)
                step = qangle(vals[i], vals[i - 1]) / (dt * 30)
                max_step = max(max_step, step)
            if len(vals) > 2:
                seam = max(seam, qangle(vals[0], vals[-1]))
        if math.degrees(max_step) > 90:
            failures.append(
                f"{clip['id']}: max step {math.degrees(max_step):.1f} deg/frame"
            )
        if clip["loop"] and math.degrees(seam) > 70:
            failures.append(f"{clip['id']}: loop seam {math.degrees(seam):.1f} deg")
        if clip["kind"] == "pose" and clip["loop"]:
            failures.append(f"{clip['id']}: pose marked loop")
    for starter in NATURAL_ARMS:
        y, z = hand_fk(ANIM / f"{starter}.glb")
        print(f"{starter}: hand y median {y:.3f}, z median {z:.3f}")
        limit = 1.0 if starter == "think" else 0.85  # folded arms sit higher
        if y > limit or z > 0.18:
            failures.append(f"{starter}: arms not natural (hand y {y:.3f}, z {z:.3f})")
    print(f"{len(clips)} clips, {sum(c['bytes'] for c in clips)} bytes")
    if failures:
        for failure in failures[:40]:
            print("FAIL", failure, file=sys.stderr)
        return 1
    print("animation library OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
