"""Run a repeatable, silent Linux USB playback comparison against one direct ALSA PCM."""
import argparse
from copy import copy
import hashlib
import json
import math
from pathlib import Path
import platform
import re
import subprocess
import sys

from trace_scheduling import alsa_write_context


def summarize(report, args, threads):
    run, events = report["run"], report["events"]
    device = run["device"]
    coordinates = device["alsaHardware"]
    if (run["schema"] != "cell.graph-callback-trace.v1" or device["backend"] != "ALSA"
            or not coordinates or device["usbId"] != args.usb_id or device["requestedOutput"] != args.output
            or device["openedEndpoint"] != args.output
            or f'hw:{coordinates["card"]},{coordinates["device"]}' != args.output):
        raise ValueError("USB output identity was not verified")
    if (device["observedPeriodFrames"] != args.frames or device["requestedPeriodFrames"] != args.frames
            or type(device["observedBufferFrames"]) is not int or device["observedBufferFrames"] < args.frames
            or device["requestedPeriods"] != args.periods or run["blockFrames"] != args.frames
            or run["threads"] != threads or run["reserveUs"] != args.reserve_us
            or run["minFrames"] != min(256, args.frames)):
        raise ValueError("Unexpected playback settings")
    context = alsa_write_context(report)
    durations = []
    without_dispatch = slow = over = 0
    for e in events:
        duration = e["endNs"] - e["startNs"]
        durations.append(duration)
        if duration * run["sampleRate"] > e["callbackFrames"] * 1_000_000_000:
            over += 1
            without_dispatch += not e["parallelBatches"]
            slow += bool(e["slowJoins"])
    durations.sort()
    return dict(threads=threads, sampleRate=run["sampleRate"], frames=run["frames"],
                hardware=coordinates, periodFrames=device["observedPeriodFrames"],
                bufferFrames=device["observedBufferFrames"], planarSha256=run["planarSha256"],
                graphCallbacks=len(events), workerNodes=sum(e["workerNodes"] for e in events),
                parallelBatches=sum(e["parallelBatches"] for e in events),
                graphP999Ns=durations[math.ceil(.999 * len(events)) - 1],
                graphWorstNs=durations[-1], graphOverBudget=over,
                overBudgetWithoutDispatch=without_dispatch, overBudgetWithSlowJoins=slow,
                callbackOverruns=device["callbackOverruns"], maximumCallbackNs=device["maximumCallbackNs"],
                alsaWriteEpipeEvents=device["alsaWriteEpipeEvents"], writeContext=context)


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def validate(args):
    if not re.fullmatch(r"hw:[0-9]+,[0-9]+", args.output) or not re.fullmatch(r"[0-9a-f]{4}:[0-9a-f]{4}", args.usb_id):
        raise ValueError("Use --output hw:CARD,DEVICE and --usb-id VVVV:PPPP")
    if not (1 <= args.trials <= 20 and 1 <= args.periods <= 64 and 16 <= args.frames <= 4096
            and 0 <= args.reserve_us <= 1_000_000):
        raise ValueError("Invalid trials, frames, periods or reserve")


def measure(args):
    output = args.directory
    summary = dict(schema="cell.usb-playback-check.v1", passed=False, complete=False, platform=platform.platform(),
                   probeSha256=digest(args.probe), projectSha256=digest(args.project), output=args.output,
                   usbId=args.usb_id, requestedPeriods=args.periods, reserveUs=args.reserve_us,
                   requestedFrames=args.frames, minFrames=min(256, args.frames), trials=args.trials, sampled=args.sample_os, runs=[], failures=[])
    output.mkdir(parents=True, exist_ok=False)
    reference = None
    try:
        for trial in range(args.trials):
            for threads in ((1, 2, 4), (4, 1, 2), (2, 4, 1))[trial % 3]:
                name = f"trial-{trial + 1}-{threads}t"
                command = [str(args.probe.resolve()), "--alsa", str(args.project), str(threads), str(args.frames),
                           str(args.reserve_us), "--output", args.output, "--periods", str(args.periods),
                           "--min-frames", str(min(256, args.frames)), "--exact-period", "--require-usb", args.usb_id]
                if args.sample_os:
                    command = [sys.executable, str(Path(__file__).with_name("trace_scheduling.py")), *command]
                trace = output / (name + ".json")
                with trace.open("xb") as f:
                    proc = subprocess.run(command, stdout=f, stderr=subprocess.PIPE, timeout=90)
                if proc.returncode:
                    raise RuntimeError(f"{name} failed. " + proc.stderr.decode(errors="replace").strip()[-2000:])
                record = summarize(json.loads(trace.read_bytes()), args, threads)
                record.update(trial=trial + 1, trace=trace.name)
                summary["runs"].append(record)
                settings = {k: record[k] for k in ("hardware", "periodFrames", "bufferFrames", "sampleRate",
                                                   "frames", "planarSha256")}
                if reference is None:
                    reference = settings
                elif reference != settings:
                    raise ValueError(f"{name} changed output, PCM, or negotiated settings")
                prior = len(summary["failures"])
                if threads > 1 and not record["workerNodes"]:
                    summary["failures"].append(f"{name} no audio work ran on helpers")
                for key in ("graphOverBudget", "callbackOverruns", "alsaWriteEpipeEvents"):
                    if record[key]:
                        summary["failures"].append(f"{name} {key}={record[key]}")
                record["passed"] = len(summary["failures"]) == prior
        if digest(args.probe) != summary["probeSha256"] or digest(args.project) != summary["projectSha256"]:
            raise ValueError("Probe or project changed during the run")
        summary["complete"] = True
        summary["passed"] = not summary["failures"]
    except (ValueError, KeyError, TypeError, OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        summary["failures"].append(str(error))
    path = output / "summary.json"
    path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(path)
    return summary


def sweep(args):
    sizes = args.sweep
    if not 1 <= len(sizes) <= 8 or len(set(sizes)) != len(sizes):
        raise ValueError("Select one to eight distinct frame sizes")
    config = copy(args)
    for frames in sizes:
        config.frames = frames
        validate(config)
    result = dict(schema="cell.usb-playback-sweep.v1", passed=False, output=args.output,
                  usbId=args.usb_id, sampled=args.sample_os, trials=args.trials, periods=args.periods,
                  reserveUs=args.reserve_us, probeSha256=digest(args.probe), projectSha256=digest(args.project),
                  measurements=[], cleanConfigurations=[], failures=[])
    args.directory.mkdir(parents=True, exist_ok=False)
    reference = None
    clean = []
    try:
        for frames in sizes:
            config.frames = frames
            config.directory = args.directory / f"{frames}f"
            report = measure(config)
            result["measurements"].append(dict(requestedFrames=frames, passed=report["passed"],
                                               complete=report["complete"], summary=f"{frames}f/summary.json"))
            if not report["passed"]:
                result["failures"].append(f"{frames} frames: {report['failures'][0]}")
            if any(report[k] != result[k] for k in ("probeSha256", "projectSha256")):
                raise ValueError("Probe or project changed between sizes")
            for run in report["runs"]:
                identity = {k: run[k] for k in ("hardware", "sampleRate", "frames", "planarSha256")}
                if reference is None:
                    reference = identity
                elif reference != identity:
                    raise ValueError("Cannot compare different hardware, rates or rendered audio")
            if not report["complete"]:
                continue
            for threads in (1, 2, 4):
                runs = [r for r in report["runs"] if r["threads"] == threads]
                if len(runs) != args.trials or not all(r["passed"] for r in runs):
                    continue
                clean.append(dict(threads=threads, periodFrames=frames, bufferFrames=runs[0]["bufferFrames"],
                                  worstTrialP999Ns=max(r["graphP999Ns"] for r in runs),
                                  graphWorstNs=max(r["graphWorstNs"] for r in runs)))
        if digest(args.probe) != result["probeSha256"] or digest(args.project) != result["projectSha256"]:
            raise ValueError("Probe or project changed during the sweep")
        result["reference"] = reference
        result["cleanConfigurations"] = sorted(clean, key=lambda r: (r["bufferFrames"], r["periodFrames"], r["threads"]))
        result["passed"] = not result["failures"]
    except (ValueError, OSError) as error:
        result["failures"].append(str(error))
    path = args.directory / "summary.json"
    path.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(path)
    return result


def qualify(args):
    if getattr(args, "sweep", None) is not None:
        summary = sweep(args)
    else:
        validate(args)
        summary = measure(args)
    if not summary["passed"]:
        raise SystemExit(summary["failures"][0])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("directory", type=Path, help="new directory for raw traces and summary")
    parser.add_argument("--output", required=True)
    parser.add_argument("--usb-id", required=True, type=str.lower)
    sizes = parser.add_mutually_exclusive_group()
    sizes.add_argument("--frames", type=int, default=256)
    sizes.add_argument("--sweep", nargs="+", type=int, metavar="FRAMES",
                       help="compare up to eight distinct period sizes on the same interface")
    parser.add_argument("--periods", type=int, default=2)
    parser.add_argument("--reserve-us", type=int, default=150)
    parser.add_argument("--trials", type=int, default=3)
    parser.add_argument("--sample-os", action="store_true", help="include Linux scheduler sampling")
    try:
        qualify(parser.parse_args())
    except (ValueError, OSError) as error:
        parser.error(str(error))
