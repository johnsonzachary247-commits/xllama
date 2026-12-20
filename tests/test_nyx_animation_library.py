"""The bundled Roxy animation library: catalog, files and generated header
agree, starters are present with natural arms, poses never loop."""

import json
import re
import unittest
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ANIM = ROOT / "uwp" / "Assets" / "animations"
HEADER = ROOT / "include" / "xllama" / "nyx_animation_catalog.h"


class NyxAnimationLibraryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.catalog = json.loads((ANIM / "catalog.json").read_text())
        cls.clips = cls.catalog["clips"]
        cls.by_id = {c["id"]: c for c in cls.clips}

    def test_catalog_matches_files(self):
        self.assertEqual(self.catalog["count"], len(self.clips))
        self.assertGreater(len(self.clips), 100)
        self.assertEqual(len(self.by_id), len(self.clips))
        on_disk = {p.name: p.stat().st_size for p in ANIM.glob("*.glb")}
        self.assertEqual(set(on_disk), {c["file"] for c in self.clips})
        for clip in self.clips:
            self.assertEqual(on_disk[clip["file"]], clip["bytes"], clip["id"])

    def test_generated_header_matches_catalog(self):
        text = HEADER.read_text()
        header_ids = re.findall(r'^\s*\{"([^"]+)",', text, re.M)
        self.assertEqual(header_ids, sorted(self.by_id))

    def test_starters_present_and_natural(self):
        for starter in (
            "idle", "wave", "celebrate", "shy-sway", "think", "pose",
            "dance", "sit", "walk", "talk", "look-around",
        ):
            self.assertIn(starter, self.by_id)
            self.assertTrue(self.by_id[starter]["starter"], starter)
        # Arms hang/swing naturally: median hand well below shoulder height
        # (1.05 on this rig) and not stuck out front.
        for starter in ("idle", "shy-sway", "look-around", "walk", "talk", "think"):
            clip = self.by_id[starter]
            limit = 1.0 if starter == "think" else 0.85  # folded arms
            self.assertLess(clip["hand_y_med"], limit, starter)
            self.assertLess(clip["hand_z_med"], 0.18, starter)

    def test_poses_hold_and_steps_are_bounded(self):
        kinds = Counter(c["kind"] for c in self.clips)
        self.assertGreater(kinds["pose"], 50)
        self.assertGreater(kinds["animation"], 100)
        for clip in self.clips:
            if clip["kind"] == "pose":
                self.assertFalse(clip["loop"], clip["id"])
            self.assertLessEqual(clip["max_step_deg"], 90, clip["id"])
            self.assertIn(clip["intensity"], (0, 1, 2), clip["id"])


if __name__ == "__main__":
    unittest.main()
