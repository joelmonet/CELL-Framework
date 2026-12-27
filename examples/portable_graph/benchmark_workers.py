"""Repeatable CELL multicore benchmark. Pass the path to cell_graph_demo."""
import hashlib
import json
from pathlib import Path
import platform
import statistics
import struct
import subprocess
import sys
import tempfile
import wave


def benchmark(cli, root):
    def run(*args):
        return subprocess.check_output([cli, *map(str, args)], cwd=root, text=True)
    graph = dict(schema='cell.graph.v2', sampleRate=48000, nodes=[], connections=[], automation=[])
    for i in range(8):
        node = 'fx' + str(i)
        graph['nodes'].append(dict(id=node, type='saturator', driveDb=3+i, oversampling=8))
        graph['connections'] += [{'from': 'input', 'to': node}, {'from': node, 'to': 'output'}]
    (root / 'mix.json').write_text(json.dumps(graph))
    with wave.open(str(root / 'probe.wav'), 'wb') as f:
        f.setparams((2, 2, 48000, 0, 'NONE', ''))
        f.writeframes(b''.join(struct.pack('<hh', (i*71)%500-250, (i*23)%700-350) for i in range(48000)))
    run('pack', 'mix.json', 'probe.wav', 'test.cellgraph')
    def render(n):
        dest = root / ('mix-%d.wav' % n)
        run('render-project', 'test.cellgraph', dest, '--threads', n)
        return hashlib.sha256(dest.read_bytes()).hexdigest()
    digests = [render(n) for n in (1, 2, 4)]
    if len(set(digests)) != 1:
        raise RuntimeError('Different rendered WAVE files')
    runs = []
    for order in ((1, 2, 4), (4, 1, 2), (2, 4, 1)):
        for n in order:
            runs.extend(json.loads(run('profile-project', 'test.cellgraph', '--threads', n, 64, 128, 256, 512))['runs'])
    summary = []
    for size in (64, 128, 256, 512):
        for threads in (1, 2, 4):
            group = [r for r in runs if r['threads'] == threads and r['blockFrames'] == size]
            ms = statistics.median(r['processingNanoseconds'] for r in group) / 1e6
            if threads == 1:
                baseline = ms
            summary.append(dict(threads=threads, frames=size, medianMs=round(ms, 3),
                                speedup=round(baseline/ms, 3), overBudget=sum(r['overBudgetBlocks'] for r in group),
                                workerNodes=sum(r['workerNodes'] for r in group)))
    print(json.dumps(dict(machine=platform.machine(), system=platform.system(), graph=graph, waveSha256=digests[0], summary=summary, runs=runs), indent=2))


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        benchmark(Path(sys.argv[1]).resolve(), Path(directory))
