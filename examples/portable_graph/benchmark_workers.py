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


def benchmark(cli, root, uneven=False, baseline=None):
    def run(*args):
        return subprocess.check_output([cli, *map(str, args)], cwd=root, text=True)
    graph = dict(schema='cell.graph.v2', sampleRate=48000, nodes=[], connections=[], automation=[])
    factors = (1, 16, 8, 4, 2, 1, 1, 1) if uneven else (8,) * 8
    for i, factor in enumerate(factors):
        node = 'fx' + str(i)
        graph['nodes'].append(dict(id=node, type='saturator', driveDb=3+i, oversampling=factor))
        graph['connections'] += [{'from': 'input', 'to': node}, {'from': node, 'to': 'output'}]
    (root / 'mix.json').write_text(json.dumps(graph))
    with wave.open(str(root / 'probe.wav'), 'wb') as f:
        f.setparams((2, 2, 48000, 0, 'NONE', ''))
        f.writeframes(b''.join(struct.pack('<hh', (i*71)%500-250, (i*23)%700-350) for i in range(48000)))
    run('pack', 'mix.json', 'probe.wav', 'test.cellgraph')
    builds = {'candidate': cli}
    if baseline:
        builds['baseline'] = baseline
    digests = set()
    for build, tool in builds.items():
        for n in (1, 2, 4):
            dest = root / f'{build}-{n}.wav'
            subprocess.check_output([tool, 'render-project', 'test.cellgraph', dest, '--threads', str(n)], cwd=root)
            digests.add(hashlib.sha256(dest.read_bytes()).hexdigest())
    if len(digests) != 1:
        raise RuntimeError('Different rendered WAVE files')
    runs = []
    for round_index, order in enumerate(((1, 2, 4), (4, 1, 2), (2, 4, 1))):
        for pos, n in enumerate(order):
            # Rotate the execution order to reduce thermal and load bias.
            for build in (list(builds) if (round_index + pos) % 2 else list(reversed(builds))):
                args = [builds[build], 'profile-project', 'test.cellgraph', '--threads', str(n),
                        '64', '128', '256', '512']
                output = subprocess.check_output(args, cwd=root)
                runs.extend(dict(r, build=build, trial=round_index) for r in json.loads(output)['runs'])
    summary = []
    for build in builds:
        for size in (64, 128, 256, 512):
            for threads in (1, 2, 4):
                group = [r for r in runs if r['build'] == build and r['threads'] == threads and r['blockFrames'] == size]
                ms = statistics.median(r['processingNanoseconds'] for r in group) / 1e6
                if threads == 1:
                    serial = ms
                summary.append(dict(build=build, threads=threads, frames=size, medianMs=round(ms, 3),
                                    speedup=round(serial/ms, 3), overBudget=sum(r['overBudgetBlocks'] for r in group),
                                    blocks=sum(r['blocks'] for r in group),
                                    workerNodes=sum(r['workerNodes'] for r in group)))
    print(json.dumps(dict(machine=platform.machine(), system=platform.system(), graph=graph,
                          waveSha256=digests.pop(), summary=summary, runs=runs), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cli', type=Path)
    parser.add_argument('--uneven', action='store_true', help='use 1x through 16x oversampling across branches')
    parser.add_argument('--baseline', type=Path, help='compare an earlier multicore cell_graph_demo build')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        benchmark(args.cli.resolve(), Path(directory), args.uneven, args.baseline and args.baseline.resolve())
