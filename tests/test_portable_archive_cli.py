"""Exercise the shipped archive fixture through the graph CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def main(cli):
    fixture = Path(__file__).resolve().parents[1] / "examples" / "portable_graph" / "make_archive.py"

    def report(*args):
        return json.loads(subprocess.check_output([cli, *map(str, args)], text=True))

    with tempfile.TemporaryDirectory(prefix="cell-archive-test-") as folder:
        root = Path(folder)
        one = root / "one.cellgraph"
        two = root / "two.cellgraph"
        for archive in (one, two):
            subprocess.run([sys.executable, fixture, cli, archive, "--revision", "archival-fixture-test"], check=True)
        assert one.read_bytes() == two.read_bytes(), "Identical inputs must yield the same archive"
        manifest = report("manifest", one)
        render = manifest["render"]
        assert render["frames"] == 24675 and render["sampleRate"] == 48000 and render["channels"] == 2
        assert render["referenceSha256"] == manifest["aliases"]["reference"]
        comparison = report("check-reference", one)
        assert comparison["matches"] and comparison["frames"] == render["frames"]
        assert comparison["tolerance"] == render["tolerance"]["maximumAbsolute"] == 1e-6
        assert comparison["maximumRmsTolerance"] == render["tolerance"]["maximumRms"] == 1e-7
        serial = root / "serial.wav"
        concurrent = root / "concurrent.wav"
        subprocess.run([cli, "render-project", one, serial], check=True)
        subprocess.run([cli, "render-project", one, concurrent, "--threads", "3"], check=True)
        assert concurrent.read_bytes() == serial.read_bytes()
        runs = report("profile-project", one, "--threads", 3, 128, 512)["runs"]
        assert all(r["threads"] == 3 and r["busyFallbacks"] == 0 for r in runs)
        assert runs[0]["parallelBatches"] == runs[0]["workerNodes"] == 0
        assert runs[1]["parallelBatches"] > 0
        assert not any(r["adaptive"] or r["adaptiveSerial"] or r["adaptiveSwitches"] for r in runs)
        learned = report("profile-project", one, "--threads", 3, "--adaptive", 128, 512)["runs"]
        assert all(r["adaptive"] for r in learned)
        assert learned[0]["adaptiveSerial"] == learned[0]["parallelBatches"] == 0
        assert learned[1]["adaptiveSerial"] >= 3
        assert learned[0]["widthBatches"] == runs[1]["widthBatches"] == {}
        assert all(not r["adaptiveBackoffs"] and not r["cooldownBatches"] for r in runs)
        for r in [*runs, *learned]:
            assert 0 <= r["joinWaitNanoseconds"] <= r["processingNanoseconds"]
            assert r["joinStallRecoveries"] + r["joinStallBackoffs"] <= r["joinStallChecks"] <= r["slowJoins"]
            assert r["joinStallBackoffs"] <= r["adaptiveBackoffs"]
            if not r["adaptive"]:
                assert r["joinWaitNanoseconds"] == r["joinStallChecks"] == 0
        assert learned[1]["recurringBackoffs"] <= learned[1]["adaptiveBackoffs"]
        assert learned[1]["unassistedBackoffs"] <= learned[1]["adaptiveBackoffs"] <= learned[1]["parallelBatches"]
        assert learned[1]["cooldownBatches"] <= learned[1]["parallelBatches"] + learned[1]["adaptiveSerial"]
        assert learned[1]["skippedMeasurements"] <= learned[1]["adaptiveSerial"]
        assert learned[1]["splitBatches"] <= learned[1]["parallelBatches"]
        widths = learned[1]["widthBatches"]
        assert widths["1"] == learned[1]["adaptiveSerial"]
        assert all(1 <= int(k) <= 3 for k in widths)
        assert sum(widths.values()) == learned[1]["parallelBatches"] + learned[1]["adaptiveSerial"]
        adaptive = root / "adaptive.wav"
        subprocess.run([cli, "render-project", one, adaptive, "--threads", "3", "--adaptive"], check=True)
        assert adaptive.read_bytes() == serial.read_bytes()
        expired = report("profile-project", one, "--threads", 2, "--min-frames", 32,
                         "--reserve-us", 1000000, 64)["runs"][0]
        assert expired["deadlineFallbacks"] > 0 and expired["minFrames"] == 32
        assert expired["parallelBatches"] == expired["workerNodes"] == expired["slowJoins"] == 0
        assert expired["reserveUs"] == 1000000 and not expired["audioPriority"]
        assert runs[1]["reserveUs"] is None and runs[1]["elevatedWorkers"] == 0
        # At 64 frames the fixture's only automation event lands on a
        # boundary. A one-frame threshold includes the short final blocks.
        single = report("profile-project", one, "--threads", 3, "--min-frames", 1, 64)["runs"][0]
        assert single["parallelBatches"] == single["blocks"] > 1
        assert single["slowestBlock"]["parallelBatches"] == 1
        assert single["slowestBlock"]["workerNodes"] <= 1
        assert single["overBudgetWithoutDispatch"] == 0
        assert single["serialCpu"] is None and single["pacing"] is None
        paced = report("profile-project", one, "--threads", 3, "--min-frames", 1, "--paced",
                       "--serial-cpu", "--reserve-us", 0, 64)["runs"][0]
        timing = paced["pacing"]
        missed = timing["deadlineMisses"]
        assert paced["blocks"] == single["blocks"] and paced["frames"] == single["frames"]
        assert missed == timing["lateStartOnly"] + paced["overBudgetBlocks"] <= paced["blocks"]
        assert 0 <= timing["expiredAtEntry"] <= missed
        assert 0 <= timing["longestMissRun"] <= missed
        assert timing["missesWithoutDispatch"] + timing["missesWithSlowJoins"] <= missed
        worst = timing["worstMiss"]
        assert bool(worst) == bool(missed) == bool(timing["longestMissRun"])
        if worst:
            assert 0 <= worst["startDelayNanoseconds"] <= timing["maxStartDelayNanoseconds"]
            assert worst["callerCpuNanoseconds"] >= 0 and worst["lateNanoseconds"] > 0
            expected = worst["startDelayNanoseconds"] + worst["nanoseconds"] - 1e9 * worst["frames"] / paced["sampleRate"]
            assert abs(expected - worst["lateNanoseconds"]) < 1e-5
        # CPU diagnostics count undispatched blocks only. Avoid timing thresholds
        # because the per-thread clock resolution is platform dependent.
        measured = report("profile-project", one, "--serial-cpu", 64)["runs"][0]
        cpu = measured["serialCpu"]
        assert cpu["blocks"] == measured["blocks"]
        assert cpu["elapsedNanoseconds"] == measured["processingNanoseconds"]
        assert cpu["cpuNanoseconds"] >= cpu["slowestBlock"]["cpuNanoseconds"] >= 0
        assert cpu["slowestBlock"]["firstFrame"] == measured["slowestBlock"]["firstFrame"]
        assert cpu["slowestBlock"]["nanoseconds"] == measured["slowestBlock"]["nanoseconds"]
        assert 0 <= cpu["overBudgetOnCpu"] <= measured["overBudgetWithoutDispatch"]
        assert 0 <= cpu["overBudgetPartial"] <= measured["overBudgetWithoutDispatch"]
        assert cpu["peakBudgetPercent"] == measured["peakBudgetPercent"]
        peak = cpu["peakBudgetBlock"]
        expected = peak["nanoseconds"] * measured["sampleRate"] / (1e7 * peak["frames"])
        assert abs(expected - cpu["peakBudgetPercent"]) < 1e-6
        partial = report("profile-project", one, "--serial-cpu", 32768)["runs"][0]
        assert partial["serialCpu"]["overBudgetPartial"] == partial["overBudgetBlocks"]
        dispatched = report("profile-project", one, "--threads", 3, "--min-frames", 1,
                            "--serial-cpu", 64)["runs"][0]["serialCpu"]
        assert dispatched == dict(blocks=0, cpuNanoseconds=0, elapsedNanoseconds=0,
                                  overBudgetOnCpu=0, overBudgetPartial=0, peakBudgetPercent=0,
                                  peakBudgetBlock=None, slowestBlock=None)
        local = report("profile-project", one, "--threads", 3, "--min-frames", 1, "--serial-cpu",
                       "--reserve-us", 1000000, 64)["runs"][0]
        assert local["serialCpu"]["blocks"] == local["blocks"] and local["deadlineFallbacks"]
        for stats in [*runs, *learned, expired, single]:
            slow = stats["slowestBlock"]
            for key in ("parallelBatches", "workerNodes", "slowJoins", "busyFallbacks",
                        "deadlineFallbacks", "joinWaitNanoseconds"):
                assert 0 <= slow[key] <= stats[key]
            assert slow["joinWaitNanoseconds"] <= slow["nanoseconds"]
            assert slow["slowJoins"] <= slow["parallelBatches"]
            assert stats["overBudgetWithSlowJoins"] + stats["overBudgetWithoutDispatch"] <= stats["overBudgetBlocks"]
            assert stats["overBudgetWithBusyFallbacks"] <= stats["overBudgetBlocks"]
            if not stats["parallelBatches"]:
                assert stats["overBudgetWithoutDispatch"] == stats["overBudgetBlocks"]
            assert 0 <= stats["p99Nanoseconds"] <= stats["p999Nanoseconds"] <= stats["slowestBlock"]["nanoseconds"]
            assert stats["slowJoins"] <= stats["parallelBatches"]
        for flag, value in [("--reserve-us", "1000001"), ("--min-frames", "0"), ("--bad", "1")]:
            assert subprocess.run([cli, "profile-project", one, flag, value], capture_output=True).returncode != 0
        for invalid in ("0", "65", "4294967298", "no"):
            bad = subprocess.run([cli, "profile-project", one, "--threads", invalid], capture_output=True)
            assert bad.returncode != 0
        receipt = root / "trusted.json"
        receipt.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        assert report("check-reference", one, "--manifest", receipt)["matches"]

        # An independently valid archive can claim looser tolerances. It must
        # fail against the receipt retained from the original archive.
        graph = root / "graph.json"
        subprocess.run([cli, "extract-graph", one, graph], check=True)
        for name, digest in manifest["aliases"].items():
            subprocess.run([cli, "extract-asset", one, digest, root / name], check=True)
        replacement = root / "replacement.cellgraph"
        args = [cli, "pack", graph, root / "source", replacement,
                "--revision", manifest["producerRevision"], "--tolerance", "0.5"]
        for name in manifest["aliases"].keys() - {"source"}:
            args.extend(["--asset", f"{name}={root / name}"])
        subprocess.run(args, check=True)
        changed = report("manifest", replacement)
        assert changed["render"].pop("tolerance") != manifest["render"].pop("tolerance")
        assert changed == manifest, "The replacement must differ only in comparison tolerances"
        assert report("check-reference", replacement)["matches"]
        rejected = subprocess.run([cli, "check-reference", replacement, "--manifest", receipt],
                                  capture_output=True, text=True, check=False)
        assert rejected.returncode != 0 and "differs from the trusted manifest" in rejected.stderr


if __name__ == "__main__":
    main(sys.argv[1])
