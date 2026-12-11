# SPDX-License-Identifier: Apache-2.0
"""Exercise the report and render parity checks without launching REAPER."""
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from qualify_reaper import FRAMES, RATE, compare_reopened_render, saved_plugin_ids, verify_render


def write_render(path, pcm):
    with wave.open(str(path), "wb") as render:
        render.setparams((2, 3, RATE, 0, "NONE", "not compressed"))
        render.writeframes(pcm)


class ReaperRenderTest(unittest.TestCase):
    def test_saved_vst3_identity_with_or_without_quoted_filename(self):
        uid = "5F0BF42DF5D293C33D071876440F9182"
        for filename in ('CellGain.vst3', '"Cell Gain.vst3"'):
            project = f'      <VST "VST3: Cell Gain" {filename} 0 "" 1743637593{{{uid}}} ""\r\n'
            self.assertEqual(saved_plugin_ids("vst3", project), [uid])
        self.assertEqual(saved_plugin_ids("clap", '  <CLAP "CLAP: Cell Gain" org.example.gain ""'),
                         ["org.example.gain"])

    def test_render_report_and_guarded_parity(self):
        stimulus = [10000, -6000] * FRAMES
        steps = ((0, 7680, -6), (7680, 15360, 3), (15360, FRAMES, -12))
        with TemporaryDirectory() as path:
            reference = Path(path) / "reference.wav"
            candidate = Path(path) / "candidate.wav"
            for automated in (False, True):
                regions = steps if automated else ((0, FRAMES, -6),)
                payload = bytearray()
                for start, end, db in regions:
                    scale = 256 * 10 ** (db / 20)
                    for value in stimulus[start * 2:end * 2]:
                        payload += round(value * scale).to_bytes(3, "little", signed=True)
                write_render(reference, payload)
                # Startup samples are outside the measured windows.
                payload[0] ^= 0x40
                write_render(candidate, payload)
                frames = 15360 if automated else 16800
                self.assertEqual(verify_render(candidate, stimulus, automated)["checked_frames"], frames)
                delta = compare_reopened_render(candidate, reference, automated)
                self.assertEqual(delta["checked_frames"], frames)
                self.assertEqual(delta["peak_error_by_channel"], [0, 0])
                # A banked candidate must match the entire native render.
                payload[2] ^= 0x40
                write_render(candidate, payload)
                with self.assertRaisesRegex(ValueError, "differs from its saved reference render"):
                    compare_reopened_render(candidate, reference, automated, full=True)
                payload[2] ^= 0x40
                # A change inside the measured window must fail the gate.
                payload[6000 * 6] ^= 0x40
                write_render(candidate, payload)
                with self.assertRaisesRegex(ValueError, "differs from its saved reference render"):
                    compare_reopened_render(candidate, reference, automated)


if __name__ == "__main__":
    unittest.main()
