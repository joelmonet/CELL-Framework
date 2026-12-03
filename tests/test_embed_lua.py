"""Compile the numeric Lua profile through the shared JSFX metadata reader."""

from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from embed_jsfx import parse
from embed_lua import compile_lua


class LuaProfile(unittest.TestCase):
    def test_bank_keeps_midi_and_session_state(self):
        bank = ROOT / "examples/jsfx_effect/CellSysExBank.lua"
        converted = compile_lua(bank.read_text(encoding="utf-8")).encode()
        _, _, _, sliders, state, midi = parse(converted, None)
        self.assertEqual(sliders[0], (1, ("Trim", 1.0, 0.0, 2.0, 0.015625, ())))
        self.assertTrue(state)
        self.assertEqual(midi, {"midirecv_buf", "midisend_buf"})

    def test_numeric_names_remain_case_sensitive(self):
        output = compile_lua("function process_sample() Gain = 2 gain = 1 audio.left = Gain + gain end")
        self.assertIn("(lua_4761696e + lua_6761696e)", output)

    def test_parenthesizes_lua_operator_precedence(self):
        output = compile_lua("function process_sample() audio.left = 1 + 2 * 3 & 7 end")
        self.assertIn("((1 + (2 * 3)) & 7)", output)

    def test_rejects_unsupported_calls_and_implicit_conditions(self):
        scripts = ("os.execute(7)", "audio.left = os.time()", "if 1 then audio.left = 2 end",
                   "if audio.left then audio.left = 2 end", "audio.left = 1 < 2",
                   "slider1 = 5", "audio.right = math.min(1, 2, 3)")
        for body in scripts:
            with self.subTest(body=body), self.assertRaisesRegex(ValueError, "line 1"):
                compile_lua(f"function process_sample() {body} end")

    def test_diagnoses_invalid_storage(self):
        with self.assertRaisesRegex(ValueError, "line 2"):
            compile_lua("-- @state field\n-- @memory field 4\nfunction process_sample() end")
        with self.assertRaisesRegex(ValueError, "line 1"):
            compile_lua("-- @memory field 4096\nfunction process_sample() end")
        with self.assertRaisesRegex(ValueError, "exceeds its declared length"):
            compile_lua("-- @memory field 4\nfunction process_sample() audio.left = field[4] end")


if __name__ == "__main__":
    unittest.main()
