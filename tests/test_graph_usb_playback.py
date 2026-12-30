"""Exercise Linux playback diagnostics against isolated ALSA null PCMs."""
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from unittest.mock import patch

examples = Path(__file__).resolve().parents[1] / "examples" / "portable_graph"
sys.path.insert(0, str(examples))
from make_archive import pack
from qualify_usb import qualify


def check_matrix(root, probe, archive, template):
    # Synthetic successful reports exercise the comparison policy only.
    # The real virtual PCM below must never pass hardware verification.
    args = SimpleNamespace(probe=probe, project=archive, directory=root / "reports",
                           output="hw:99,0", usb_id="0123:abcd", periods=2, frames=256,
                           reserve_us=150, trials=3, sample_os=False)

    def simulate(command, stdout, **kwargs):
        report = json.loads(template)
        run = report["run"]
        run["threads"] = int(command[3])
        run["device"].update(alsaHardware=dict(card=99, device=0, subdevice=0),
                             usbId=args.usb_id, callbackOverruns=0, alsaWriteEpipeEvents=0)
        for event in report["events"]:
            event["endNs"] = event["startNs"] + 1000
            event["workerNodes"] = int(run["threads"] > 1 and failure != "idle")
            event["parallelBatches"] = event["workerNodes"]
        if failure == "xrun" and run["threads"] == 2:
            run["device"]["alsaWriteEpipeEvents"] = 1
        if failure == "buffer" and run["threads"] == 4:
            run["device"]["observedBufferFrames"] += 1
        if failure == "digest" and run["threads"] == 4:
            run["planarSha256"] = "0" * 64
        stdout.write(json.dumps(report).encode())
        return subprocess.CompletedProcess(command, 0)

    for failure in ("none", "xrun", "buffer", "digest", "idle"):
        args.directory = root / failure
        with patch("qualify_usb.subprocess") as child:
            child.run.side_effect = simulate
            child.TimeoutExpired = subprocess.TimeoutExpired
            try:
                qualify(args)
            except SystemExit:
                assert failure != "none"
            else:
                assert failure == "none"
        summary = json.loads((args.directory / "summary.json").read_text())
        assert summary["passed"] == (failure == "none")
        if failure == "none":
            assert [v["threads"] for v in summary["runs"]] == [1, 2, 4, 4, 1, 2, 2, 4, 1]
        elif failure == "xrun":
            assert len(summary["failures"]) == 3 and len(summary["runs"]) == 9


def main(demo, probe):
    try:
        ctypes.CDLL("libasound.so.2")
    except OSError:
        return 77
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        archive = root / "test.cellgraph"
        pack(demo, archive, "usb-test")
        config = root / "alsa.conf"
        config.write_text("""
namehint.showall on
pcm.cell_first { type null hint { show on description "Test first" } }
pcm.cell_second { type null hint { show on description "Test second" } }
pcm.hw {
    @args [ CARD DEV ]
    @args.CARD { type integer }
    @args.DEV { type integer }
    type null
}
namehint.pcm.0 "hw:99,0|Test virtual route"
""")
        env = dict(os.environ, ALSA_CONFIG_PATH=str(config))
        listing = json.loads(subprocess.check_output([probe, "--list-outputs", "--alsa"], env=env))
        assert listing["backend"] == "ALSA"
        assert {"cell_first", "cell_second", "hw:99,0", ":99,0"} <= {v["id"] for v in listing["outputs"]}
        command = [probe, "--alsa", archive, "4", "256", "150", "--periods", "2", "--exact-period", "--output"]
        for key in ("cell_second", "hw:99,0"):
            data = subprocess.check_output([*command, key], env=env, timeout=5)
            device = json.loads(data)["run"]["device"]
            assert device["requestedOutput"] == device["openedEndpoint"] == key
            assert device["alsaHardware"] is None and device["usbId"] is None
            assert device["observedPeriodFrames"] == 256 and device["observedBufferFrames"] == 512
            assert device["alsaWriteEpipeEvents"] == 0 and device["serverPlaybackUnderruns"] is None
        missing = subprocess.run([*command, "cell_missing"], env=env, capture_output=True, timeout=5)
        assert missing.returncode and b"Output ID unavailable" in missing.stderr and not missing.stdout
        refused = subprocess.run([*command, "hw:99,0", "--require-usb", "0123:ABCD"],
                                 env=env, capture_output=True, timeout=5)
        assert refused.returncode and b"Cannot verify" in refused.stderr and not refused.stdout
        check_matrix(root, probe, archive, data)
    return 0


if __name__ == "__main__":
    sys.exit(main(*(Path(v).resolve() for v in sys.argv[1:])))
