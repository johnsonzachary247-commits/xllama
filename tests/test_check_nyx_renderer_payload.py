"""The signed MSIX must carry the Roxy renderer files (1.15.9.18 did not)."""

import sys
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import check_nyx_renderer_payload as check


class NyxRendererPayloadTests(unittest.TestCase):
    def pack(self, members):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = Path(temp.name) / "package.msix"
        with ZipFile(path, "w") as archive:
            for name, content in members.items():
                archive.writestr(name, content)
        return path

    def test_complete_payload_passes(self):
        path = self.pack({name: b"x" for name in check.REQUIRED})
        self.assertEqual(check.missing_payload(path), [])
        self.assertEqual(check.main(["prog", str(path)]), 0)

    def test_missing_and_empty_files_fail(self):
        members = {name: b"x" for name in check.REQUIRED}
        del members["Assets/nyx-model.glb"]
        members["Assets/nyx3d.html"] = b""
        path = self.pack(members)
        self.assertEqual(
            check.missing_payload(path),
            ["Assets/nyx3d.html", "Assets/nyx-model.glb"],
        )
        self.assertEqual(check.main(["prog", str(path)]), 1)


if __name__ == "__main__":
    unittest.main()
