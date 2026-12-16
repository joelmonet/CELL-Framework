# SPDX-License-Identifier: Apache-2.0
"""Exercise explicit editor intent in the local macOS commands."""
import json
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import zipfile

CLI = Path(__file__).resolve().parents[1] / "tools/cell.py"
sys.path.insert(0, str(CLI.parent))
from cell_macos import TARGETS, digest, editor_dependencies, package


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
                    self.assertIn("native macOS editor needs --blend2d-sdk", result.stderr)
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
        expected = {
            "native": "native macOS editor needs --blend2d-sdk",
            "designer": "cannot package a designer editor",
        }
        for editor, diagnostic in expected.items():
            with self.subTest(editor=editor):
                result = self.cell("doctor", "--macos-cross", "--editor", editor, "--zig", "/missing-zig")
                self.assertEqual(result.returncode, 1)
                self.assertIn(diagnostic, result.stderr)

    def test_native_editor_dependencies_reject_wrong_or_mixed_archives(self):
        def member(arch):
            _, cpu, subtype = TARGETS[arch]
            payload = struct.pack("<8I", 0xFEEDFACF, cpu, subtype, 1, 0, 0, 0, 0)
            header = f"{'canvas.o/':16}{0:12}{0:6}{0:6}{644:8}{len(payload):10}`\n".encode()
            return header + payload

        with TemporaryDirectory() as directory:
            prefix = Path(directory).resolve()
            config = prefix / "lib/cmake/blend2d"
            config.mkdir(parents=True)
            (config / "blend2d-config.cmake").touch()
            archive = prefix / "lib/libblend2d.a"
            archive.write_bytes(b"!<arch>\n" + member("x86_64"))
            self.assertEqual(
                editor_dependencies("native", ["x86_64"], [("x86_64", prefix)]), {"x86_64": config})
            with self.assertRaisesRegex(ValueError, "Expected arm64 Darwin object members"):
                editor_dependencies("native", ["arm64"], [("arm64", prefix)])
            archive.write_bytes(b"!<arch>\n" + member("x86_64") + member("arm64"))
            with self.assertRaisesRegex(ValueError, "Expected x86_64 Darwin object members"):
                editor_dependencies("native", ["x86_64"], [("x86_64", prefix)])


    def test_package_existing_universal_app_preserves_identity_and_permissions(self):
        def executable(arch, platform=1, library=None):
            _, cpu, subtype = TARGETS[arch]
            build_version = struct.pack("<6I", 0x32, 24, platform, 0xF0000, 0, 0)
            commands = build_version
            if library:
                name = library.encode() + b"\0"
                name = name.ljust((len(name) + 7) & ~7, b"\0")
                commands += struct.pack("<6I", 0xC, 24 + len(name), 24, 0, 0, 0) + name
            return struct.pack("<8I", 0xFEEDFACF, cpu, subtype, 2,
                               2 if library else 1, len(commands), 0, 0) + commands

        with TemporaryDirectory() as directory, patch("cell_macos.runtimes", return_value={}):
            root = Path(directory)
            bundles, modules = {}, {}
            identity = "org.cell.test.app"
            for arch in TARGETS:
                bundle = root / arch / "Example.app"
                module = bundle / "Contents/MacOS/Example"
                module.parent.mkdir(parents=True)
                (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps({
                    "CFBundleIdentifier": identity, "CFBundleExecutable": "Example", "CFBundlePackageType": "APPL"
                }))
                module.write_bytes(executable(arch, library="/usr/lib/libSystem.B.dylib"))
                bundles[arch], modules[arch] = bundle, module
            output = root / "Example.zip"
            report = package(bundles, identity, output, None, "0.15.2", CLI.parents[1], "app")
            self.assertEqual(report["bundle_id"], identity)
            with zipfile.ZipFile(output) as archive:
                self.assertEqual(archive.getinfo(report["module"]).external_attr >> 16, 0o100755)
                payload = archive.read(report["module"])
                self.assertEqual(digest(payload), report["module_sha256"])
                self.assertEqual(struct.unpack_from(">II", payload), (0xCAFEBABE, 2))
            modules["arm64"].write_bytes(executable("arm64", platform=2))
            with self.assertRaisesRegex(ValueError, "target macOS 15.0"):
                package(bundles, identity, output, None, "0.15.2", CLI.parents[1], "app")
            modules["arm64"].write_bytes(executable("arm64", library="/build/local/libfoo.dylib"))
            with self.assertRaisesRegex(ValueError, "Link this dependency statically"):
                package(bundles, identity, output, None, "0.15.2", CLI.parents[1], "app")
            with zipfile.ZipFile(output) as archive:
                self.assertEqual(archive.read(report["module"]), payload)


if __name__ == "__main__":
    unittest.main()
