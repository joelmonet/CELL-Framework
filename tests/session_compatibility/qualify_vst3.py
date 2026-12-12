#!/usr/bin/env python3
"""Compare a shipping VST3 with a separately installed SDK reference build."""
import argparse
import json
from pathlib import Path
import sys

from qualify import install_sdk, revision, run


def generate_project(source, work, args, reference):
    sdk = install_sdk(source, work, args)
    cell = (sys.executable, sdk / "bin" / ("cell.py" if sys.platform == "win32" else "cell"))
    project = work / reference["project"]
    run(*cell, "new", reference["project"], "--template", "banked", "--format", "vst3",
        "--id", reference["id"], "--output", project)
    return sdk, cell, project


def qualify(args):
    reference = json.loads((args.candidate / "tests/session_compatibility/vst3-baseline.json").read_text())
    previous_commit = revision(args.previous)
    candidate_commit = revision(args.candidate)
    if previous_commit != reference["commit"] or candidate_commit == previous_commit:
        raise RuntimeError("Build the pinned VST3 baseline and a separate candidate revision")

    previous = args.output / "previous"
    previous_sdk, _, previous_project = generate_project(args.previous, previous, args, reference)
    previous_build = previous / "build"
    flags = [f"-DCELL_PROJECT_VST3_SDK={args.vst3}", "-DCELL_PROJECT_DESIGNER=OFF",
             "-DSMTG_CREATE_MODULE_INFO=OFF"]
    run("cmake", "-S", previous_project, "-B", previous_build, "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_PREFIX_PATH={previous_sdk}", *flags)
    run("cmake", "--build", previous_build, "--config", "Release", "--parallel", str(args.jobs))
    run("ctest", "--test-dir", previous_build, "-C", "Release", "--output-on-failure")

    candidate = args.output / "candidate"
    _, cell, candidate_project = generate_project(args.candidate, candidate, args, reference)
    report = args.output / "vst3-release-report.json"
    run(*cell, "release", candidate_project, "--format", "vst3", "--build-dir", candidate / "build",
        "--previous", previous_build, "--previous-project", previous_project, "--report", report,
        "--jobs", str(args.jobs), *(f"--cmake-arg={flag}" for flag in flags))
    summary = {
        "schema": "cell.vst3-session-qualification.v1",
        "reference": reference,
        "candidate": candidate_commit,
        "qualification": json.loads(report.read_text(encoding="utf-8")),
    }
    (args.output / "report.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("previous", "candidate", "vst3", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--fast-float", type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    for name in ("previous", "candidate", "vst3", "output", "fast_float"):
        path = getattr(args, name)
        if path:
            setattr(args, name, path.resolve())
    qualify(args)
