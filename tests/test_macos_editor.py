# SPDX-License-Identifier: Apache-2.0
"""Exercise explicit editor intent in the local macOS commands."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

CLI = Path(__file__).resolve().parents[1] / "tools/cell.py"


class MacOSEditor(unittest.TestCase):
    def cell(self, *args):
        return subprocess.run([sys.executable, CLI, *args], capture_output=True, text=True)

    def test_build_preserves_native_editor_request_from_new_and_legacy_projects(self):
        with TemporaryDirectory() as directory:
            project = Path(directory) / "Edited"
            self.assertEqual(self.cell("new", "Edited", "--format", "vst3", "--ui", "--output", project).returncode, 0)
            manifest_path = project / "cell-project.json"
            manifest = json.loads(manifest_path.read_text())
            self.assertEqual(manifest["editor"], "native")
            for editor in ("native", "default", None):
                with self.subTest(editor=editor):
                    if editor is None:
                        del manifest["editor"]
                    else:
                        manifest["editor"] = editor
                    manifest_path.write_text(json.dumps(manifest))
                    result = self.cell("build-macos", project, "--format", "vst3")
                    self.assertEqual(result.returncode, 1)
                    self.assertIn("cannot package a native editor", result.stderr)
                    self.assertFalse(list(project.glob("*.zip")))
                    override = self.cell("build-macos", project, "--format", "vst3", "--editor", "headless")
                    self.assertEqual(override.returncode, 1)
                    self.assertIn("Supply --vst3-sdk", override.stderr)

    def test_build_preserves_explicit_designer_export(self):
        with TemporaryDirectory() as directory:
            project = Path(directory) / "Designed"
            editor = CLI.parents[1] / "examples/sdk_banked"
            created = self.cell("new", "Designed", "--format", "clap", "--designer-dir", editor, "--output", project)
            self.assertEqual(created.returncode, 0, created.stderr)
            result = self.cell("build-macos", project)
            self.assertEqual(result.returncode, 1)
            self.assertIn("cannot package a designer editor", result.stderr)
            self.assertFalse(list(project.glob("*.zip")))

    def test_doctor_checks_editor_capability_before_toolchain(self):
        for editor in ("native", "designer"):
            with self.subTest(editor=editor):
                result = self.cell("doctor", "--macos-cross", "--editor", editor, "--zig", "/missing-zig")
                self.assertEqual(result.returncode, 1)
                self.assertIn(f"cannot package a {editor} editor", result.stderr)


if __name__ == "__main__":
    unittest.main()
