"""Exercise preloaded callback playback and scheduler correlation without hardware."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


examples = Path(__file__).resolve().parents[1] / "examples" / "portable_graph"
sys.path.insert(0, str(examples))
from make_archive import pack
from trace_scheduling import changes, correlate, paced_recovery


def test_windows():
    window = changes((0, 2, {0: 5, 1: 1}, 0), (9, 10, {0: 6, 1: 1}, 1))
    assert window == dict(fromNs=0, toNs=10, stealTicks={"0": 1}, throttledPeriods=1)
    assert changes((1, 2, {0: 5}, None), (5, 6, {0: 5}, None)) is None
    # Use a 1 ns budget to exercise interval boundaries without sleeping.
    def block(frame, start, cpu):
        return dict(firstFrame=frame, callbackFrames=1, scheduledNs=None, startNs=start, endNs=start + 3,
                    cpuStart=0, cpuEnd=cpu, parallelBatches=0, joinWaitNs=0, callerCpuNs=None)

    report = dict(run=dict(sampleRate=10**9, device=dict(underrunWindows=[dict(fromNs=6, toNs=7)])),
                  events=[block(0, 5, 0), block(1, 8, 1), block(2, 10, 0)])
    correlate(report, [window], {0, 1}, True)
    s = report["scheduling"]
    assert s["overBudget"] == 3 and s["pacedMisses"] is None
    assert s["overBudgetSameCpuStealWindow"] == s["overBudgetSameCpuUnknown"] == 1
    assert [e["sameCpuStealWindow"] for e in s["worst"]] == [True, None, False]
    assert [e["throttleWindow"] for e in s["worst"]] == [True, True, False]
    assert [e["serverUnderrunWindow"] for e in s["worst"]] == [True, False, False]


def test_recovery():
    # Ten frames per period at 1 MHz. The first callback fits exactly.
    # Two long calls cause a third miss, then a clean finish and a late
    # wakeup. The final partial callback still gets the full period.
    run = dict(schema="cell.graph-callback-trace.v1", sampleRate=1000000,
               blockFrames=10, frames=61, device=None)

    def block(i, start, end):
        return dict(firstFrame=i * 10, frames=min(10, 61 - i * 10), callbackFrames=10,
                    startNs=start, endNs=end, scheduledNs=i * 10000,
                    parallelBatches=int(i == 2), slowJoins=int(i == 2))

    events = [block(0, 0, 10000), block(1, 10000, 24000), block(2, 24000, 40000),
              block(3, 40000, 41000), block(4, 41000, 49000),
              block(5, 60000, 61000), block(6, 61000, 70000)]
    trace = dict(run=run, events=events)
    result = paced_recovery(trace)
    assert result["deadlineMisses"] == 4 and result["overBudget"] == result["lateStartOnly"] == 2
    assert result["overBudgetWithoutDispatch"] == result["overBudgetWithSlowJoins"] == 1
    assert result["expiredAtEntry"] == result["previousCallbackActiveAtRelease"] == 2
    assert result["longestMissRun"] == 3 and result["missRuns"] == 2 and result["unrecoveredMisses"] == 0
    first, second = result["worstRuns"]
    assert first["first"]["firstFrame"] == 10 and first["peak"]["firstFrame"] == 20
    assert first["peak"]["processingNs"] == 16000 and first["maxLatenessNs"] == 10000
    assert first["recoveredAtFrame"] == 40 and first["timeToOnTimeFinishNs"] == 39000
    assert second["first"]["startDelayNs"] == 10000 and second["overBudget"] == 0
    assert "processingNs" not in events[1]
    events[-1]["endNs"] += 1
    tail = paced_recovery(trace)
    assert tail["unrecoveredMisses"] == 2 and tail["worstRuns"][1]["recoveredAtFrame"] is None
    assert tail["worstRuns"][1]["timeToOnTimeFinishNs"] is None
    repeated = [dict(block(i, i * 10000 + 1, (i + 1) * 10000 + int(i % 2 == 0)), frames=10)
                for i in range(37)]
    many = paced_recovery(dict(run=dict(run, frames=370), events=repeated))
    assert many["missRuns"] == 19 and many["unrecoveredMisses"] == 1
    assert [s["first"]["firstFrame"] for s in many["worstRuns"]] == list(range(0, 320, 20))
    clean = paced_recovery(dict(run=dict(run, frames=10), events=events[:1]))
    assert clean["deadlineMisses"] == clean["longestMissRun"] == 0 and not clean["worstRuns"]
    for bad in (dict(run=dict(run, device={}), events=events), dict(run=run, events=events[:-1]),
                dict(run=run, events=events[:2] + events[3:]),
                dict(run=run, events=[dict(events[0], scheduledNs=None), *events[1:]])):
        try:
            paced_recovery(bad)
        except ValueError:
            continue
        raise AssertionError("Accepted invalid paced callback data")


def main(demo, probe, pulse=False):
    test_recovery()
    if sys.platform == "linux":
        test_windows()
    with tempfile.TemporaryDirectory() as folder:
        archive = Path(folder) / "test.cellgraph"
        pack(Path(demo).resolve(), archive, "trace-test")
        hashes = set()
        for mode, threads in [("--paced", 1), ("--paced", 4)] + ([("--pulse", 4)] if pulse else []):
            command = [probe, mode, str(archive), str(threads), "256", "150"]
            if threads == 4:
                command.extend(["--min-frames", "128"])
            if mode == "--pulse":
                listing = json.loads(subprocess.check_output([probe, "--list-outputs", mode]))
                selected = next(v for v in listing["outputs"] if v["default"])
                command.extend(["--output", selected["id"], "--periods", "2"])
            if sys.platform == "linux" and threads == 4:
                command = [sys.executable, str(examples / "trace_scheduling.py"), *command]
            report = json.loads(subprocess.check_output(command, timeout=20))
            run, events = report["run"], report["events"]
            assert run["schema"] == "cell.graph-callback-trace.v1" and run["threads"] == threads
            assert run["blockFrames"] == 256 and run["reserveUs"] == 150
            assert run["minFrames"] == (128 if threads == 4 else 256)
            hashes.add(run["planarSha256"])
            offset = end = over = 0
            for e in events:
                assert e["firstFrame"] == offset and 0 < e["frames"] <= e["callbackFrames"]
                assert e["endNs"] >= e["startNs"] >= end
                assert 0 <= e["slowJoins"] <= e["parallelBatches"]
                assert e["workerNodes"] >= 0
                if not e["parallelBatches"] or threads == 1:
                    assert not e["workerNodes"]
                assert 0 <= e["joinWaitNs"] <= e["endNs"] - e["startNs"]
                assert (e["scheduledNs"] is None) == (mode != "--paced")
                if mode == "--paced":
                    assert abs(e["scheduledNs"] - events[0]["scheduledNs"] - offset * 1e9 / 48000) <= 2
                else:
                    assert e["involuntarySwitches"] is None
                over += (e["endNs"] - e["startNs"]) * 48000 > e["callbackFrames"] * 10**9
                offset += e["frames"]
                end = e["endNs"]
            assert offset == run["frames"] == 24675
            if mode == "--paced":
                assert run["device"] is None and len(events) == 97
            else:
                device = run["device"]
                assert device["backend"] == "PulseAudio" and device["callbacks"] >= len(events)
                assert isinstance(device["experimentalPulseRemainders"], bool)
                assert device["openedEndpoint"] == device["requestedOutput"] == selected["id"]
                assert device["selectedName"] == selected["name"] and device["requestedPeriods"] == 2
                assert device["observedBufferFrames"] >= device["observedPeriodFrames"] > 0
                assert device["alsaWriteEpipeEvents"] is None and device["usbId"] is None
                assert device["alsaWriteEpipeTrace"] is None
                assert device["serverPlaybackUnderruns"] == sum(w["count"] for w in device["underrunWindows"])
            if "scheduling" in report:
                assert report["scheduling"]["overBudget"] == over
                if mode == "--paced":
                    recovery = report["scheduling"]["recovery"]
                    assert recovery["deadlineMisses"] == report["scheduling"]["pacedMisses"]
                    assert recovery["overBudget"] == over
                    saved = Path(folder) / "saved.json"
                    saved.write_text(json.dumps(report), encoding="utf-8")
                    replay = json.loads(subprocess.check_output(
                        [sys.executable, examples / "trace_scheduling.py", "--analyze", saved]))
                    assert replay["recovery"] == recovery and replay["run"] == run
                else:
                    assert "recovery" not in report["scheduling"]
        assert len(hashes) == 1
        workload = Path(folder) / "workload.cellgraph"
        subprocess.run([sys.executable, examples / "benchmark_workers.py", demo,
                        "--reverse", "--pack-only", workload], check=True)
        assert workload.stat().st_size > 0
        layered = Path(folder) / "layered.cellgraph"
        subprocess.run([sys.executable, examples / "benchmark_workers.py", demo,
                        "--layered", "--pack-only", layered], check=True)
        # A deliberately expired cutoff makes every parallel level visible,
        # even on a runner with only one physical CPU.
        profile = json.loads(subprocess.check_output(
            [demo, "profile-project", layered, "--threads", "4", "--adaptive",
             "--min-frames", "1", "--reserve-us", "1000000", "256"]))
        run = profile["runs"][0]
        assert run["deadlineFallbacks"] == 3 * run["blocks"] and not run["parallelBatches"]
        for args in (["--paced", archive, "0", "256"], ["--paced", archive, "2", "0"],
                     ["--invalid", archive, "2", "256"]):
            result = subprocess.run([probe, *args], capture_output=True)
            assert result.returncode != 0 and result.stderr and not result.stdout


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], sys.argv[3:] == ["--pulse"])
