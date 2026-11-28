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


if __name__ == "__main__":
    main(sys.argv[1])
