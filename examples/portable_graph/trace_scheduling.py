"""Analyze paced callback recovery or sample Linux scheduling counters during playback."""
import bisect
import heapq
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def throttle_count():
    # Only use the root file if this task actually belongs to the mounted root.
    try:
        if "0::/" not in Path("/proc/self/cgroup").read_text().splitlines():
            return None
        fields = dict(row.split() for row in Path("/sys/fs/cgroup/cpu.stat").read_text().splitlines())
        return int(fields["nr_throttled"]) if "nr_throttled" in fields else None
    except (OSError, ValueError):
        return None


def snapshot():
    start = time.monotonic_ns()
    steal = {}
    with open("/proc/stat", encoding="ascii") as stats:
        for row in stats:
            fields = row.split()
            if not fields[0].startswith("cpu"):
                break
            if fields[0][3:].isdigit() and len(fields) > 8:
                steal[int(fields[0][3:])] = int(fields[8])
    throttled = throttle_count()
    return start, time.monotonic_ns(), steal, throttled


def changes(previous, current):
    start, _, old_cpu, old_count = previous
    _, end, cpu, count = current
    ticks = {str(i): v - old_cpu[i] for i, v in cpu.items() if i in old_cpu and v > old_cpu[i]}
    times = count - old_count if old_count is not None and count is not None and count >= old_count else None
    if ticks or times:
        return dict(fromNs=start, toNs=end, stealTicks=ticks, throttledPeriods=times)
    return None


def correlate(report, windows, sampled_cpus, throttle_available):
    run = report["run"]
    events = report["events"]
    device = run["device"]
    underruns = device and device["underrunWindows"]
    rate = run["sampleRate"]
    ends = [w["toNs"] for w in windows]
    underrun_ends = [w["toNs"] for w in underruns or []]
    over = late = 0
    peaks = []
    for e in events:
        start, end = e["startNs"], e["endNs"]
        scheduled = e["scheduledNs"]
        budget = e["callbackFrames"] * 1_000_000_000
        too_long = (end - start) * rate > budget
        missed = scheduled is not None and (end - scheduled) * rate > budget
        over += too_long
        late += missed
        if not (too_long or missed):
            continue
        first = scheduled if scheduled is not None else start
        entry = dict(firstFrame=e["firstFrame"], processingNs=end - start,
                     startDelayNs=start - scheduled if scheduled is not None else None,
                     overBudget=too_long, parallelBatches=e["parallelBatches"],
                     joinWaitNs=e["joinWaitNs"], callerCpuNs=e["callerCpuNs"])
        cpu = e["cpuStart"]
        # Equal endpoints cannot rule out migrating away and returning.
        same = cpu is not None and cpu == e["cpuEnd"] and cpu in sampled_cpus
        ticks = 0
        throttled = False
        i = bisect.bisect_right(ends, start)
        while i < len(windows) and windows[i]["fromNs"] < end:
            w = windows[i]
            ticks += w["stealTicks"].get(str(cpu), 0)
            throttled |= bool(w["throttledPeriods"])
            i += 1
        entry["sameCpuStealWindow"] = bool(ticks) if same else None
        entry["throttleWindow"] = throttled if throttle_available else None
        j = bisect.bisect_right(underrun_ends, first)
        entry["serverUnderrunWindow"] = (j < len(underrun_ends) and underruns[j]["fromNs"] < end
                                          if underruns is not None else None)
        peaks.append(entry)
    # Preserve the raw events. Limit the extra summary to the longest calls.
    report["scheduling"] = dict(
        ticksPerSecond=os.sysconf("SC_CLK_TCK"), windows=windows,
        throttleAvailable=throttle_available, observedCpus=sorted(sampled_cpus),
        overBudget=over, pacedMisses=late if device is None else None,
        overBudgetWithoutDispatch=sum(e["overBudget"] and not e["parallelBatches"] for e in peaks),
        overBudgetSameCpuStealWindow=sum(e["overBudget"] and e["sameCpuStealWindow"] is True for e in peaks),
        overBudgetSameCpuUnknown=sum(e["overBudget"] and e["sameCpuStealWindow"] is None for e in peaks),
        worst=sorted(peaks, key=lambda e: e["processingNs"], reverse=True)[:16])


def paced_recovery(report):
    """Group consecutive missed releases without inventing a device clock."""
    run, events = report["run"], report["events"]
    if (run["schema"] != "cell.graph-callback-trace.v1" or run["device"] is not None
            or not events or len(events) > 65536):
        raise ValueError("Expected a nonempty paced callback trace")
    rate, quantum, total = run["sampleRate"], run["blockFrames"], run["frames"]
    if not all(type(n) is int and n > 0 for n in (rate, quantum, total)):
        raise ValueError("Invalid sample rate, block size or frame count")
    # The last, possibly partial, block still has a full callback period.
    budget = quantum * 1_000_000_000
    origin = events[0]["scheduledNs"]
    previous_end = None
    frames = misses = over = carried = expired = 0
    no_dispatch = slow = runs = 0
    worst = []
    active = None

    def retain(streak):
        # A sequence number breaks ties without comparing event dictionaries.
        entry = (streak["misses"], streak["maxLatenessNs"], -runs, streak)
        if len(worst) < 16:
            heapq.heappush(worst, entry)
        else:
            heapq.heappushpop(worst, entry)

    for event in events:
        start, end, release = event["startNs"], event["endNs"], event["scheduledNs"]
        count = min(quantum, total - frames)
        # Allow 1 us for platform clock precision in the release grid.
        if (not all(type(t) is int for t in (start, end, release, event["firstFrame"],
                                             event["frames"], event["callbackFrames"]))
                or type(event["parallelBatches"]) is not int or type(event["slowJoins"]) is not int
                or not 0 <= event["slowJoins"] <= event["parallelBatches"]
                or event["firstFrame"] != frames or event["callbackFrames"] != quantum
                or count <= 0 or event["frames"] != count or end < start or start < release
                or (previous_end is not None and start < previous_end)
                or abs((release - origin) * rate - frames * 1_000_000_000) > 1000 * rate):
            raise ValueError("Invalid paced callback timeline")
        frames += count
        processing = end - start
        late = (end - release) * rate - budget
        prior_running = previous_end is not None and previous_end > release
        previous_end = end
        if late <= 0:
            if active is not None:
                active["recoveredAtFrame"] = event["firstFrame"]
                active["timeToOnTimeFinishNs"] = end - active["first"]["scheduledNs"]
                retain(active)
                active = None
            continue
        misses += 1
        too_long = processing * rate > budget
        over += too_long
        no_dispatch += too_long and not event["parallelBatches"]
        slow += too_long and bool(event["slowJoins"])
        carried += prior_running
        expired += (start - release) * rate >= budget
        if active is None:
            active = dict(first=event, peak=event, misses=0, overBudget=0,
                          maxLatenessNs=0, recoveredAtFrame=None, timeToOnTimeFinishNs=None)
            runs += 1
        active["misses"] += 1
        active["overBudget"] += too_long
        active["maxLatenessNs"] = max(active["maxLatenessNs"], (late + rate - 1) // rate)
        peak = active["peak"]
        if processing > peak["endNs"] - peak["startNs"]:
            active["peak"] = event
    if frames != total:
        raise ValueError("Incomplete paced callback trace")
    # Retain the open run length even if it falls outside the top sixteen.
    if active is not None:
        retain(active)
    ranked = [entry[-1] for entry in sorted(worst, reverse=True)]
    for streak in ranked:
        for key in ("first", "peak"):
            e = streak[key]
            streak[key] = dict(e, processingNs=e["endNs"] - e["startNs"],
                               startDelayNs=e["startNs"] - e["scheduledNs"])
    return dict(deadlineMisses=misses, overBudget=over, lateStartOnly=misses - over,
                overBudgetWithoutDispatch=no_dispatch, overBudgetWithSlowJoins=slow,
                expiredAtEntry=expired, previousCallbackActiveAtRelease=carried, missRuns=runs,
                longestMissRun=ranked[0]["misses"] if ranked else 0,
                unrecoveredMisses=active["misses"] if active else 0, worstRuns=ranked)


def alsa_write_context(report):
    """Locate reported write errors between actual callbacks, without a release grid."""
    run, events = report["run"], report["events"]
    device, rate = run["device"], run["sampleRate"]
    if (run["schema"] != "cell.graph-callback-trace.v1" or not device or device["backend"] != "ALSA"
            or type(rate) is not int or rate <= 0 or not events or len(events) > 65536):
        raise ValueError("Expected an ALSA playback trace")
    callbacks, total = device["callbacks"], device["alsaWriteEpipeEvents"]
    if type(total) is not int or total < 0:
        raise ValueError("ALSA write error monitoring unavailable")
    if type(callbacks) is not int or callbacks < len(events):
        raise ValueError("Incomplete device callback count")
    frames = 0
    last_end = None
    for event in events:
        start, end = event["startNs"], event["endNs"]
        if (not all(type(event[k]) is int for k in ("firstFrame", "frames", "callbackFrames", "startNs", "endNs"))
                or event["scheduledNs"] is not None or event["firstFrame"] != frames
                or not 0 < event["frames"] <= event["callbackFrames"] or end < start
                or (last_end is not None and start < last_end)):
            raise ValueError("Invalid ALSA callback timeline")
        frames += event["frames"]
        last_end = end
    if frames != run["frames"]:
        raise ValueError("Incomplete ALSA callback trace")

    def describe(event):
        duration = event["endNs"] - event["startNs"]
        return dict(firstFrame=event["firstFrame"], processingNs=duration,
                    overBudget=duration * rate > event["callbackFrames"] * 1_000_000_000,
                    parallelBatches=event["parallelBatches"], workerNodes=event["workerNodes"],
                    slowJoins=event["slowJoins"], joinWaitNs=event["joinWaitNs"],
                    callerCpuNs=event["callerCpuNs"], deadlineFallbacks=event["deadlineFallbacks"])

    # A pre-tracing probe may have only the counter. Never guess the time.
    records = device.get("alsaWriteEpipeTrace")
    if records is None:
        return dict(reported=total, unrecorded=total, errors=[])
    if not isinstance(records, list) or len(records) != min(total, 128):
        raise ValueError("Invalid ALSA write error count")
    errors = []
    last_time, last_count = None, 0
    for entry in records:
        at, count = entry["atNs"], entry["callbacksCompleted"]
        if (type(at) is not int or type(count) is not int or not last_count <= count <= callbacks
                or (last_time is not None and at < last_time)):
            raise ValueError("Invalid ALSA write error timeline")
        # Device callbacks can continue with silence after the graph ends.
        # Do not attach those writes to the last measured graph callback.
        before = events[count - 1] if 0 < count <= len(events) else None
        after = events[count] if count < len(events) else None
        if ((count and events[min(count, len(events)) - 1]["endNs"] > at)
                or (after and at > after["startNs"])):
            raise ValueError("ALSA write timestamp disagrees with callback count")
        errors.append(dict(atNs=at, callbacksCompleted=count,
                           previous=describe(before) if before else None,
                           next=describe(after) if after else None,
                           sincePreviousEndNs=at - before["endNs"] if before else None,
                           untilNextStartNs=after["startNs"] - at if after else None))
        last_time, last_count = at, count
    return dict(reported=total, unrecorded=total - len(errors), errors=errors)


def capture(command):
    if sys.platform != "linux":
        raise SystemExit("The external scheduler sampler requires Linux /proc/stat")
    windows = []
    with tempfile.TemporaryFile() as output:
        previous = snapshot()
        first = previous[0]
        cpus = set(previous[2])
        available = previous[3] is not None
        max_gap = 0
        with subprocess.Popen(command, stdout=output) as process:
            try:
                while True:
                    done = process.poll() is not None
                    if not done:
                        time.sleep(.004)
                    current = snapshot()
                    cpus.intersection_update(current[2])
                    available &= current[3] is not None and previous[3] is not None and current[3] >= previous[3]
                    max_gap = max(max_gap, current[1] - previous[0])
                    window = changes(previous, current)
                    if window:
                        windows.append(window)
                    previous = current
                    if done:
                        break
                    if current[1] - first > 75_000_000_000:
                        raise TimeoutError("Probe exceeded 75 seconds")
            finally:
                if process.poll() is None:
                    process.kill()
            if process.returncode:
                raise SystemExit("Callback probe failed")
        output.seek(0)
        report = json.load(output)
    events = report["events"]
    if (report["run"]["schema"] != "cell.graph-callback-trace.v1" or not events
            or events[0]["startNs"] < first or events[-1]["endNs"] > previous[1]):
        raise ValueError("Probe does not share the Linux monotonic clock")
    correlate(report, windows, cpus, available)
    report["scheduling"]["maxSampleWindowNs"] = max_gap
    if report["run"]["device"] is None:
        report["scheduling"]["recovery"] = paced_recovery(report)
    return report


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--analyze":
        try:
            with open(sys.argv[2], encoding="utf-8") as source:
                report = json.load(source)
            if report["run"]["device"] is None:
                result = dict(schema="cell.paced-recovery.v1", run=report["run"], recovery=paced_recovery(report))
            else:
                result = dict(schema="cell.alsa-write-context.v1", run=report["run"],
                              writeContext=alsa_write_context(report))
        except (OSError, KeyError, ValueError, TypeError, IndexError) as error:
            raise SystemExit(f"Cannot analyze callback trace: {error}") from error
    elif len(sys.argv) >= 6 and sys.argv[1] != "--analyze":
        result = capture(sys.argv[1:])
    else:
        raise SystemExit("Usage: trace_scheduling.py --analyze TRACE.json or "
                         "trace_scheduling.py PROBE MODE PROJECT THREADS FRAMES [RESERVE_US] [DEVICE OPTIONS]")
    json.dump(result, sys.stdout, separators=(",", ":"))
    print()
