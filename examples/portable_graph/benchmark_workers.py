"""Repeatable CELL multicore benchmark. Pass the path to cell_graph_demo."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import statistics
import struct
import subprocess
import tempfile
import wave


def benchmark(cli, root, uneven=False, baseline=None, adaptive=False, cheap=False, minimum=None,
              previous_adaptive=None, large=False, trials=3, staggered=False, reverse=False,
              seconds=1, reserve=None, serial_cpu=False, paced=False, pack_only=None, layered=False):
    sizes = (256, 512, 1024, 2048) if large else (64, 128, 256, 512)
    def run(*args):
        return subprocess.check_output([cli, *map(str, args)], cwd=root, text=True)
    graph = dict(schema='cell.graph.v2', sampleRate=48000, nodes=[], connections=[], automation=[])
    if layered:
        # Three successive barriers. All four branches have the same cost,
        # so aligning branches cannot collapse the downstream work.
        for branch in range(4):
            source = 'input'
            for stage in range(3):
                node = f'b{branch}n{stage}'
                graph['nodes'].append(dict(id=node, type='saturator', driveDb=3, oversampling=8))
                graph['connections'].append({'from': source, 'to': node})
                source = node
            graph['connections'].append({'from': source, 'to': 'output'})
    elif staggered or reverse:
        # Four equally expensive branches with zero to three cheap stages.
        # Reversing puts all saturators at the earliest possible level.
        for branch in range(4):
            source = 'input'
            for stage in range(branch + 1):
                node = f'b{branch}n{stage}'
                if stage == (0 if reverse else branch):
                    graph['nodes'].append(dict(id=node, type='saturator', driveDb=6, oversampling=16))
                    graph['automation'].append(dict(sample=3073+branch*31, node=node, parameter='driveDb', value=12))
                else:
                    graph['nodes'].append(dict(id=node, type='gain', gainDb=0))
                graph['connections'].append({'from': source, 'to': node})
                source = node
            graph['connections'].append({'from': source, 'to': 'output'})
    else:
        factors = (1, 16, 8, 4, 2, 1, 1, 1) if uneven else (8,) * 8
        for i, factor in enumerate(factors):
            node = 'fx' + str(i)
            graph['nodes'].append(dict(id=node, type='gain', gainDb=-18) if cheap else
                                  dict(id=node, type='saturator', driveDb=3+i, oversampling=factor))
            graph['connections'] += [{'from': 'input', 'to': node}, {'from': node, 'to': 'output'}]
    (root / 'mix.json').write_text(json.dumps(graph))
    with wave.open(str(root / 'probe.wav'), 'wb') as f:
        f.setparams((2, 2, 48000, 0, 'NONE', ''))
        for offset in range(0, 48000 * seconds, 48000):
            f.writeframes(b''.join(struct.pack('<hh', (i*71)%500-250, (i*23)%700-350)
                                   for i in range(offset, offset+48000)))
    if pack_only is not None:
        run('pack', 'mix.json', 'probe.wav', pack_only.resolve())
        return
    run('pack', 'mix.json', 'probe.wav', 'test.cellgraph')
    builds = {'candidate': cli}
    if baseline:
        builds['baseline'] = baseline
    if adaptive:
        builds["adaptive"] = cli

    if previous_adaptive:
        builds = {"previousAdaptive": previous_adaptive, "adaptive": cli}

    def options(build, threads):
        return ["--threads", str(threads)] + (["--adaptive"] if build in ("previousAdaptive", "adaptive") else [])

    profile_options = ['--min-frames', str(minimum)] if minimum is not None else []
    if paced:
        profile_options.append('--paced')
    if serial_cpu:
        profile_options.append('--serial-cpu')
    if reserve is not None:
        profile_options.extend(['--reserve-us', str(reserve)])
    digests = set()
    for build, tool in builds.items():
        for n in (1, 2, 4):
            dest = root / f'{build}-{n}.wav'
            subprocess.check_output([tool, 'render-project', 'test.cellgraph', dest, *options(build, n)], cwd=root)
            digests.add(hashlib.sha256(dest.read_bytes()).hexdigest())
    if len(digests) != 1:
        raise RuntimeError('Different rendered WAVE files')
    runs = []
    orders = ((1, 2, 4), (4, 1, 2), (2, 4, 1))
    for round_index in range(trials):
        order = orders[round_index % len(orders)]
        for pos, n in enumerate(order):
            # Rotate the execution order to reduce thermal and load bias.
            for build in (list(builds) if (round_index + pos) % 2 else list(reversed(builds))):
                args = [builds[build], 'profile-project', 'test.cellgraph', *options(build, n),
                        *profile_options, *map(str, sizes)]
                output = subprocess.check_output(args, cwd=root)
                runs.extend(dict(r, build=build, trial=round_index) for r in json.loads(output)['runs'])
    summary = []
    for build in builds:
        for size in sizes:
            for threads in (1, 2, 4):
                group = [r for r in runs if r['build'] == build and r['threads'] == threads and r['blockFrames'] == size]
                ms = statistics.median(r['processingNanoseconds'] for r in group) / 1e6
                if threads == 1:
                    serial = ms
                if len(group) != trials:
                    raise RuntimeError("Incomplete profile report")
                widths = {}
                for r in group:
                    if "widthBatches" not in r or not r["adaptive"]:
                        continue
                    hist = r["widthBatches"]
                    if (any(not 1 <= int(k) <= min(threads, len(graph["nodes"])) for k in hist)
                            or r.get("recurringBackoffs", 0) > r.get("adaptiveBackoffs", 0)
                            or r.get("unassistedBackoffs", 0) > r.get("adaptiveBackoffs", 0)
                            or r.get("joinStallChecks", 0) > r.get("slowJoins", 0)
                            or r.get("joinStallRecoveries", 0) + r.get("joinStallBackoffs", 0)
                            > r.get("joinStallChecks", 0)
                            or r.get("adaptiveBackoffs", 0) > r["parallelBatches"]
                            or r.get("cooldownBatches", 0) > sum(hist.values())
                            or hist.get("1", 0) != r["adaptiveSerial"]
                            or sum(hist.values()) != r["adaptiveSerial"] + r["parallelBatches"]):
                        raise RuntimeError("Inconsistent adaptive width accounting")
                    for k, v in hist.items():
                        widths[k] = widths.get(k, 0) + v
                # Older baselines may not have recorded missed-block diagnostics.
                misses = {key: sum(r[key] for r in group) if all(key in r for r in group) else None
                          for key in ("overBudgetWithoutDispatch", "overBudgetWithSlowJoins",
                                      "overBudgetWithBusyFallbacks")}
                if paced:
                    samples = [r["pacing"] for r in group]
                    if any(s["deadlineMisses"] != s["lateStartOnly"] + r["overBudgetBlocks"]
                           or s["deadlineMisses"] > r["blocks"]
                           or max(s["expiredAtEntry"], s["longestMissRun"],
                                  s["missesWithSlowJoins"] + s["missesWithoutDispatch"]) > s["deadlineMisses"]
                           or bool(s["worstMiss"]) != bool(s["deadlineMisses"])
                           for s, r in zip(samples, group)):
                        raise RuntimeError("Inconsistent paced deadline accounting")
                    misses["pacing"] = {k: sum(s[k] for s in samples) for k in
                                        ("deadlineMisses", "lateStartOnly", "expiredAtEntry",
                                         "missesWithSlowJoins", "missesWithoutDispatch")}
                    for key in ("maxStartDelayNanoseconds", "longestMissRun"):
                        misses["pacing"][key] = max(s[key] for s in samples)
                if serial_cpu:
                    samples = [r["serialCpu"] for r in group]
                    if any(s["blocks"] > r["blocks"] or
                           max(s["overBudgetOnCpu"], s["overBudgetPartial"]) > r["overBudgetWithoutDispatch"]
                           for s, r in zip(samples, group)):
                        raise RuntimeError("Inconsistent serial CPU accounting")
                    misses["serialCpu"] = {k: sum(s[k] for s in samples) for k in
                                           ("blocks", "elapsedNanoseconds", "cpuNanoseconds",
                                            "overBudgetOnCpu", "overBudgetPartial")}
                summary.append(dict(**misses, widthBatches=widths, build=build, threads=threads, frames=size, medianMs=round(ms, 3),
                                    speedup=round(serial/ms, 3), overBudget=sum(r['overBudgetBlocks'] for r in group),
                                    medianP999Ms=round(statistics.median(r['p999Nanoseconds'] for r in group) / 1e6, 3),
                                    worstMs=round(max(r['slowestBlock']['nanoseconds'] for r in group) / 1e6, 3),
                                    recurringBackoffs=sum(r.get("recurringBackoffs", 0) for r in group),
                                    blocks=sum(r['blocks'] for r in group),
                                    skippedMeasurements=sum(r.get("skippedMeasurements", 0) for r in group),
                                    splitBatches=sum(r.get("splitBatches", 0) for r in group),
                                    slowJoins=sum(r.get("slowJoins", 0) for r in group),
                                    adaptiveSerial=sum(r.get("adaptiveSerial", 0) for r in group),
                                    joinWaitMs=round(sum(r.get("joinWaitNanoseconds", 0) for r in group) / 1e6, 3),
                                    joinStallChecks=sum(r.get("joinStallChecks", 0) for r in group),
                                    joinStallRecoveries=sum(r.get("joinStallRecoveries", 0) for r in group),
                                    joinStallBackoffs=sum(r.get("joinStallBackoffs", 0) for r in group),
                                    adaptiveBackoffs=sum(r.get("adaptiveBackoffs", 0) for r in group),
                                    unassistedBackoffs=sum(r.get("unassistedBackoffs", 0) for r in group),
                                    cooldownBatches=sum(r.get("cooldownBatches", 0) for r in group),
                                    adaptiveSwitches=sum(r.get("adaptiveSwitches", 0) for r in group),
                                    workerNodes=sum(r['workerNodes'] for r in group)))
    print(json.dumps(dict(machine=platform.machine(), system=platform.system(), graph=graph,
                          waveSha256=digests.pop(), seconds=seconds, reserveUs=reserve, paced=paced,
                          summary=summary, runs=runs), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path)
    workload = parser.add_mutually_exclusive_group()
    workload.add_argument('--cheap', action='store_true', help='eight parallel gain nodes')
    workload.add_argument('--layered', action='store_true', help='four parallel chains of three 8x saturators')
    workload.add_argument('--uneven', action='store_true', help='use 1x through 16x oversampling across branches')
    workload.add_argument('--staggered', action='store_true', help='16x saturators after unequal gain chains')
    workload.add_argument('--reverse', action='store_true', help='16x saturators before unequal gain chains')
    baseline = parser.add_mutually_exclusive_group()
    baseline.add_argument('--previous-adaptive', type=Path, help='run both builds in adaptive mode')
    baseline.add_argument('--baseline', type=Path, help='compare an earlier multicore cell_graph_demo build')
    parser.add_argument('--adaptive', action='store_true', help='also compare adaptive against fixed scheduling')
    parser.add_argument('--min-frames', type=int, help='override the profiler dispatch threshold')
    parser.add_argument('--pack-only', type=Path, help='save the benchmark project without running comparisons')
    parser.add_argument('--seconds', type=int, default=1, help='input duration in seconds (1-60)')
    parser.add_argument('--reserve-us', type=int, help='enable cutoff with this much time reserved per block')
    parser.add_argument('--paced', action='store_true', help='pace each profile pass at the source rate')
    parser.add_argument('--serial-cpu', action='store_true', help='measure caller CPU on undispatched blocks in both builds')
    parser.add_argument('--large', action='store_true', help='profile 256, 512, 1024 and 2048 frames')
    parser.add_argument('--trials', type=int, default=3, help='number of passes per configuration')
    args = parser.parse_args()
    if not 1 <= args.seconds <= 60:
        parser.error("--seconds must be between 1 and 60")
    if args.reserve_us is not None and not 0 <= args.reserve_us <= 1000000:
        parser.error("--reserve-us must be between 0 and 1000000")
    if args.trials < 1:
        parser.error("--trials must be positive")
    with tempfile.TemporaryDirectory() as directory:
        benchmark(args.cli.resolve(), Path(directory), args.uneven, args.baseline and args.baseline.resolve(),
                  args.adaptive, args.cheap, args.min_frames,
                  args.previous_adaptive and args.previous_adaptive.resolve(), args.large, args.trials,
                  args.staggered, args.reverse, args.seconds, args.reserve_us, args.serial_cpu, args.paced, args.pack_only, args.layered)
