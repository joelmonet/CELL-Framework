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
