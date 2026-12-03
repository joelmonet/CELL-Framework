"""The JSFX packager must track its complete import set and keep it inside the source tree."""

from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from embed_jsfx import collect_sources


class JsfxImports(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name).resolve()
        self.root = self.base / "sources"
        self.root.mkdir()

    def write(self, relative_path, text):
        path = self.root / relative_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def test_nested_diamond_and_local_precedence(self):
        entry = self.write("fx/main.jsfx", "import common.inc\nimport layers/extra.inc\n@sample\nspl0 *= 0.5;\n")
        self.write("fx/common.inc", "@init\nlocal_gain = 0.5;\n")
        self.write("common.inc", "options:gmem=MustNotBeUsed\n")
        self.write("fx/layers/extra.inc", "import ../common.inc\nimport fallback.inc\n")
        self.write("fallback.inc", "@init\nfallback_gain = 1;\n")
        sources, names, _ = collect_sources(entry, self.root)
        self.assertEqual(list(names), [entry, self.root / "fx/common.inc",
                                      self.root / "fx/layers/extra.inc", self.root / "fallback.inc"])
        self.assertIn(b"local_gain", sources["import-1.jsfx-inc"])
        self.assertEqual(sources["import-2.jsfx-inc"], b"import import-1.jsfx-inc\nimport import-3.jsfx-inc\n")

    def test_rejects_unbundled_dependencies(self):
        (self.base / "external.inc").write_text("@init\n", encoding="utf-8")
        cases = {"../external.inc": "leaves the source root",
                 self.base.joinpath("external.inc").as_posix(): "local relative path",
                 "missing.inc": "missing import"}
        for name, message in cases.items():
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, message):
                collect_sources(self.write("main.jsfx", f"import {name}\n@sample\n"), self.root)

    def test_rejects_import_cycles(self):
        entry = self.write("main.jsfx", "import helper.inc\n@sample\n")
        self.write("helper.inc", "import main.jsfx\n")
        with self.assertRaisesRegex(ValueError, "cyclic import of main.jsfx"):
            collect_sources(entry, self.root)

    def test_rejects_restricted_dsp_in_an_import(self):
        entry = self.write("main.jsfx", "import helper.inc\n@sample\n")
        self.write("helper.inc", "@init\nhandle = file_open(0);\n")
        with self.assertRaisesRegex(ValueError, "helper.inc: file_open"):
            collect_sources(entry, self.root)

    def test_limits_serialization_to_the_project_stream(self):
        entry = self.write("main.jsfx", "import helper.inc\n@sample\n")
        for statement in ("file_var(0, gain);", "file_mem(0, 64, 2);", "file_avail(0);"):
            self.write("helper.inc", f"@serialize\n{statement}\n")
            with self.subTest(statement=statement):
                _, _, metadata = collect_sources(entry, self.root)
                self.assertTrue(metadata[-2])
        for statement in ("@serialize\nfile_var(handle, gain);", "@serialize\nfile_open(0);",
                          "@serialize\nfile_string(0, #label);", "@block\nfile_var(0, gain);",
                          "@serialize\rfile_open(0);"):
            self.write("helper.inc", statement)
            with self.subTest(statement=statement), self.assertRaisesRegex(ValueError, "portable DSP profile"):
                collect_sources(entry, self.root)

    def test_detects_midi_in_a_library(self):
        entry = self.write("main.jsfx", "import helper.inc\n@sample\n")
        self.write("helper.inc", "@block\nwhile (midirecv(offs, status, data)) (midisend(offs, status, data););\n")
        _, _, metadata = collect_sources(entry, self.root)
        self.assertEqual(metadata[-1], {"midirecv", "midisend"})

    def test_detects_buffered_midi(self):
        entry = self.write("main.jsfx", "@block\nn = midirecv_buf(offs, data, 1024);\n"
                           "midisend_buf(offs, data, n);\n@sample\n")
        _, _, metadata = collect_sources(entry, self.root)
        self.assertEqual(metadata[-1], {"midirecv_buf", "midisend_buf"})

    def test_rejects_midi_outside_the_profile(self):
        for statement in ("@block\nmidisyx(0, 10, 3);", "@block\nmidi_bus = 2;",
                          "@block\nmidisend_str(0, #data);", "@serialize\nmidirecv_buf(p, a, b);"):
            entry = self.write("main.jsfx", f"@sample\n{statement}\n")
            with self.subTest(statement=statement), self.assertRaisesRegex(ValueError, "portable DSP profile"):
                collect_sources(entry, self.root)

    def test_rejects_import_symlinks(self):
        external = self.base / "external.inc"
        external.write_text("@init\n", encoding="utf-8")
        try:
            (self.root / "alias.inc").symlink_to(external)
        except (OSError, NotImplementedError):
            self.skipTest("This host does not allow symbolic links")
        entry = self.write("main.jsfx", "import alias.inc\n@sample\n")
        with self.assertRaisesRegex(ValueError, "symbolic link in import"):
            collect_sources(entry, self.root)


if __name__ == "__main__":
    unittest.main()
