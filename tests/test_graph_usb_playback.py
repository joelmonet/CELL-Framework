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
from trace_scheduling import alsa_write_context


def check_context():
    # Callbacks 1 and 2 process audio. The backend calls again with silence.
    run = dict(schema="cell.graph-callback-trace.v1", frames=6, sampleRate=1000000)
    device = run["device"] = dict(backend="ALSA", callbacks=3)
    events = [dict(firstFrame=i * 4, frames=count, callbackFrames=4, scheduledNs=None,
                   startNs=start, endNs=end, parallelBatches=i, workerNodes=i,
                   slowJoins=i, joinWaitNs=200 * i, callerCpuNs=None, deadlineFallbacks=0)
              for i, (count, start, end) in enumerate(((4, 1000, 5000), (2, 6000, 10001)))]
    report = dict(run=run, events=events)

    def analyze(points, total=None):
        device["alsaWriteEpipeEvents"] = len(points) if total is None else total
        device["alsaWriteEpipeTrace"] = [dict(atNs=t, callbacksCompleted=n) for t, n in points]
        return alsa_write_context(report)

    context = analyze([(500, 0), (5100, 1), (5200, 1), (11000, 2), (12000, 3)])
    start, middle, retry, last, silence = context["errors"]
    assert context["reported"] == 5 and context["unrecorded"] == 0
    assert start["previous"] is None and start["next"]["firstFrame"] == 0
    assert not middle["previous"]["overBudget"] and middle["next"]["overBudget"]
    assert middle["sincePreviousEndNs"] == 100 and middle["untilNextStartNs"] == 900
    assert retry["previous"] == middle["previous"] and retry["next"] == middle["next"]
    assert last["previous"]["joinWaitNs"] == 200 and last["next"] is None
    assert silence["previous"] is None and silence["next"] is None
    assert analyze([(5100, 1)] * 128, 135)["unrecorded"] == 7
    del device["alsaWriteEpipeTrace"]
    assert alsa_write_context(report) == dict(reported=135, unrecorded=135, errors=[])
    for points, total in (([(2000, 1)], 1), ([(7000, 1)], 1), ([(11000, 4)], 1),
                          ([(5200, 1), (5100, 1)], 2), ([], 1), ([], -1)):
        try:
            analyze(points, total)
        except ValueError:
            continue
        raise AssertionError("Accepted inconsistent write error trace")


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
        size = run["blockFrames"] = int(command[4])
        run["minFrames"] = int(command[command.index("--min-frames") + 1])
        run["device"].update(requestedPeriodFrames=size, observedPeriodFrames=size,
                             observedBufferFrames=640 if size == 128 else 512)
        if failure == "unsupported" and size == 128:
            return subprocess.CompletedProcess(command, 1, stderr=b"Exact period unavailable")
        if failure == "cross-digest" and size == 256:
            run["planarSha256"] = "0" * 64
        run["device"].update(alsaHardware=dict(card=99, device=0, subdevice=0),
                             usbId=args.usb_id, callbackOverruns=0, alsaWriteEpipeEvents=0)
        for index, event in enumerate(report["events"]):
            event["startNs"] = index * 10000
            event["endNs"] = event["startNs"] + 1000
            event["workerNodes"] = int(run["threads"] > 1 and failure != "idle")
            event["parallelBatches"] = event["workerNodes"]
        if (failure == "xrun" or (failure == "mixed" and size == 128)) and run["threads"] == 2:
            run["device"]["alsaWriteEpipeEvents"] = 1
            run["device"]["alsaWriteEpipeTrace"] = [dict(atNs=2000, callbacksCompleted=1)]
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
            for record in summary["runs"]:
                errors = record["writeContext"]["errors"]
                if record["threads"] == 2:
                    assert len(errors) == 1 and errors[0]["sincePreviousEndNs"] == 1000
                else:
                    assert not errors

    # The 128-frame request intentionally negotiates a larger buffer than
    # the 256-frame request. Rank on observation, not the requested period.
    for failure in ("clean", "mixed", "cross-digest", "unsupported"):
        args.sweep = [128, 256]
        args.directory = root / failure
        with patch("qualify_usb.subprocess") as child:
            child.run.side_effect = simulate
            child.TimeoutExpired = subprocess.TimeoutExpired
            try:
                qualify(args)
            except SystemExit:
                assert failure != "clean"
            else:
                assert failure == "clean"
        summary = json.loads((args.directory / "summary.json").read_text())
        assert summary["passed"] == (failure == "clean")
        pairs = [(r["periodFrames"], r["threads"]) for r in summary["cleanConfigurations"]]
        expected = [(size, t) for size in (256, 128) for t in (1, 2, 4)]
        if failure == "mixed":
            expected.remove((128, 2))
        if failure == "cross-digest":
            expected.clear()
        if failure == "unsupported":
            expected = expected[:3]
            assert not summary["measurements"][0]["complete"]
        assert pairs == expected, pairs

    for sizes in ([16, 16], [256, 0], list(range(20, 29))):
        args.sweep, args.directory = sizes, root / "invalid"
        try:
            qualify(args)
        except ValueError:
            assert not args.directory.exists()
            continue
        raise AssertionError("Accepted invalid period sweep")


def main(demo, probe, restart=None):
    check_context()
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
        if restart:
            subprocess.run([restart], env=env, check=True, timeout=15)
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
            assert device["alsaWriteEpipeTrace"] == []
        saved = root / "null.json"
        saved.write_bytes(data)
        observed = json.loads(subprocess.check_output(
            [sys.executable, examples / "trace_scheduling.py", "--analyze", saved]))
        assert observed["schema"] == "cell.alsa-write-context.v1"
        assert observed["writeContext"] == dict(reported=0, unrecorded=0, errors=[])
        missing = subprocess.run([*command, "cell_missing"], env=env, capture_output=True, timeout=5)
        assert missing.returncode and b"Output ID unavailable" in missing.stderr and not missing.stdout
        refused = subprocess.run([*command, "hw:99,0", "--require-usb", "0123:ABCD"],
                                 env=env, capture_output=True, timeout=5)
        assert refused.returncode and b"Cannot verify" in refused.stderr and not refused.stdout
        check_matrix(root, probe, archive, data)
    return 0


if __name__ == "__main__":
    sys.exit(main(*(Path(v).resolve() for v in sys.argv[1:])))
