#!/usr/bin/env python3
"""Create an archival project with deterministic input and a desktop reference."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import wave


def pack(executable, destination, revision):
    graph = json.loads(Path(__file__).with_name("saturation.json").read_text(encoding="utf-8"))
    for node in graph["nodes"]:
        node["capabilityVersion"] = 1

    def run(*args):
        subprocess.run([str(executable), *map(str, args)], check=True)

    with tempfile.TemporaryDirectory(prefix="cell-portable-") as directory:
        root = Path(directory)
        document = root / "graph.json"
        document.write_text(json.dumps(graph), encoding="utf-8")
        source = root / "source.wav"
        reference = root / "reference.wav"
        notes = root / "notes.txt"
        notes.write_bytes(b"Generated stereo test signal. A 4x oversampled wet branch and latency-aligned dry "
                          b"branch are mixed together. Heat automation takes effect at sample 24000.\n")
        # Integer-only input generation keeps the PCM independent of host math libraries.
        frames = bytearray()
        for sample in range(24579):
            left = (sample * 701 % 16384) - 8192
            right = ((sample * 467 + 1003) % 13617) - 6808
            frames.extend(struct.pack("<hh", left, right))
        with wave.open(str(source), "wb") as audio:
            audio.setparams((2, 2, 48000, 0, "NONE", "not compressed"))
            audio.writeframes(frames)
        run("headless", document, source, reference)
        run("pack", document, source, destination, "--revision", revision,
            "--asset", f"reference={reference}", "--asset", f"notes={notes}",
            "--tolerance", "0.000001", "--rms-tolerance", "0.0000001")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("graph_demo", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("--revision", required=True, help="Source revision used to build graph_demo")
    args = parser.parse_args()
    pack(args.graph_demo.resolve(), args.project.resolve(), args.revision)
