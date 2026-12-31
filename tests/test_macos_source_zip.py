# SPDX-License-Identifier: Apache-2.0
"""Exercise local cross-build source archive staging."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from cell_macos import digest, stage_source


class MacOSSourceZip(unittest.TestCase):
    def archive(self, directory, name, rows):
        path = directory / name
        files = [{"path": file, "bytes": len(payload), "sha256": digest(payload)}
                 for file, payload, _ in rows]
        manifest = {"schema": "cell.framework-source.v1", "files": files}
        with zipfile.ZipFile(path, "w") as output:
            output.writestr("Cell-Framework/SOURCE-MANIFEST.json", json.dumps(manifest))
            for file, _, actual in rows:
                output.writestr(f"Cell-Framework/{file}", actual)
        return path

    def test_stages_by_digest_and_reuses_source(self):
        with TemporaryDirectory() as temporary:
            directory = Path(temporary)
            entries = [("framework/CMakeLists.txt", b"test source", b"test source")]
            source = self.archive(directory, "SDK package.zip", entries)
            root, work = stage_source(source, directory / "build field")
            build_file = root / "framework/CMakeLists.txt"
            original = build_file.stat().st_mtime_ns
            self.assertEqual(build_file.read_bytes(), b"test source")
            self.assertEqual(stage_source(source, directory / "build field"), (root, work))
            self.assertEqual(build_file.stat().st_mtime_ns, original)
            updated = self.archive(directory, "SDK package.zip", [("LICENSE", b"new", b"new")])
            self.assertNotEqual(stage_source(updated, directory / "build field")[1], work)

    def test_rejects_modified_and_unsafe_entries(self):
        with TemporaryDirectory() as temporary:
            directory = Path(temporary)
            invalid = (
                [("../outside", b"bad", b"bad")],
                [("tools/file", b"first", b"first"), ("tools/FILE", b"second", b"second")],
                [("LICENSE", b"expected", b"tampered")],
            )
            for index, entries in enumerate(invalid):
                with self.subTest(entries=entries):
                    source = self.archive(directory, f"source-{index}.zip", entries)
                    with self.assertRaises(ValueError):
                        stage_source(source, directory / "build")
            self.assertFalse(list((directory / "build").glob("*/Cell-Framework")))


if __name__ == "__main__":
    unittest.main()
