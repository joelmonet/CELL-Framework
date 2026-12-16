#!/usr/bin/env python3
"""Measure an installed BankedTrim VST3 project from SDK install to REAPER render."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import sys
import time
import wave

from cell import artifact_path, run_stage, vst3_release_module
from qualify_reaper import (BANKED_GAIN_DB, BANKED_PRESET, FRAMES, MAX_ERROR, RATE,
                            map_host_paths, qualify_format, saved_plugin_ids, stage_stimulus)

PROJECT = "BankedTrim"
PLUGIN_ID = "org.cell.quickstart.bankedtrim"


def qualify_host(reaper, artifact, processor_uid, folder):
    if not reaper.is_file():
        raise ValueError(f"Supply the native REAPER executable with --reaper. File missing: {reaper}")
    if sys.platform.startswith("linux") and not os.environ.get("DISPLAY"):
        raise ValueError("REAPER needs an X11 display. Run the quickstart under xvfb-run or set DISPLAY.")

    staging = folder / "plugins"
    staging.mkdir(parents=True)
    if any(character in str(staging) for character in ";\r\n"):
        raise ValueError("REAPER's VST3 scan path cannot contain a semicolon or newline")
    bundle = staging / artifact.name
    if artifact.is_dir():
        shutil.copytree(artifact, bundle, symlinks=True)
    else:
        shutil.copy2(artifact, bundle)
    digest = hashlib.sha256(vst3_release_module(artifact).read_bytes()).hexdigest()
    module = vst3_release_module(bundle)

    profile = folder / "reaper.ini"
    if sys.platform == "darwin":
        settings = "[REAPER]\ncoreaudiobs=512\ncoreaudioindevnew=<none>\ncoreaudiooutdevnew=<none>\nuserewire=0\n"
    elif sys.platform == "win32":
        settings = f"[audioconfig]\nmode=4\ndummy_srate={RATE}\n\n[REAPER]\n"
    else:
        settings = f"[REAPER]\nlinux_audio_mode=2\nlinux_audio_srate={RATE}\n"
    scan_paths = "".join(f"{key}={staging}\n" for key in ("vstpath", "vstpath64", "vstpath_arm64"))
    profile.write_text(settings + scan_paths, encoding="utf-8")
    env = dict(os.environ, CELL_REAPER_RUN=str(folder),
               CELL_REAPER_RATE=str(RATE), CELL_REAPER_DURATION=str(FRAMES / RATE),
               CELL_REAPER_GAIN_DB=str(BANKED_GAIN_DB), CELL_REAPER_BANKED_PRESET=BANKED_PRESET,
               CELL_REAPER_PLUGIN_NAME=f"VST3: {PROJECT} (Cell Project)",
               CELL_REAPER_AUTOMATION="", CELL_REAPER_PRIME_PRESET="1", CELL_REAPER_OFFLINE_SETUP="1" if sys.platform == "darwin" else "0")
    env.pop("CELL_REAPER_PLUGIN_MODULE", None)
    if sys.platform != "win32":
        env["CELL_REAPER_PLUGIN_MODULE"] = str(module)
    executable = [str(reaper), "-newinst", "-nosplash", "-ignoreerrors", "-cfgfile", str(profile)]
    if sys.platform == "darwin":
        executable[:0] = ["/usr/bin/arch", f"-{platform.machine()}"]
    stimulus = stage_stimulus(folder / "input.wav")
    script = Path(__file__).with_name("qualify_reaper.lua").resolve()
    project = folder / "vst3.rpp"
    result = qualify_format("vst3", module, executable, env, folder, stimulus,
                            map_host_paths(None, (script, project)), script, None, False, BANKED_GAIN_DB)
    saved = project.read_text(encoding="utf-8")
    ids = saved_plugin_ids("vst3", saved)
    if ids != [processor_uid.upper()] or result["artifact_sha256"] != digest:
        raise ValueError("REAPER saved a different VST3 processor UID or the staged plug-in changed")
    if re.findall(r'^\s*PRESETNAME "([^"\r\n]*)"', saved, re.MULTILINE) != [BANKED_PRESET]:
        raise ValueError("REAPER did not save the recalled factory preset")
    return dict(result, plugin_id=PLUGIN_ID, processor_uid=ids[0], factory_preset=BANKED_PRESET,
                sample_rate_hz=RATE, peak_error_limit=MAX_ERROR)


def qualify(args):
    work = args.output_dir
    work.mkdir(parents=True)
    started = time.monotonic()
    stages = []
    report = {"schema": "cell.banked-quickstart.v1", "platform": platform.system(),
              "architecture": platform.machine(), "editor": "headless", "format": "vst3",
              "budget_seconds": args.budget_seconds, "stages": stages, "status": "failed"}
    sdk = work / "sdk"
    project = work / PROJECT
    build = work / "build"
    cell = [sys.executable, str(sdk / "bin" / ("cell.py" if sys.platform == "win32" else "cell"))]

    try:
        commands = [
            ("install", ["cmake", "--install", str(args.sdk_build), "--config", "Release", "--prefix", str(sdk)]),
            ("generate", [*cell, "new", PROJECT, "--template", "banked", "--format", "vst3",
                          "--id", PLUGIN_ID, "--output", str(project)]),
            ("build-and-test", [*cell, "run", str(project), "--build-only", "--build-dir", str(build),
                                "--jobs", str(args.jobs), "--cmake-arg=-DCELL_PROJECT_DESIGNER=OFF",
                                "--cmake-arg=-DSMTG_CREATE_MODULE_INFO=OFF",
                                f"--cmake-arg=-DCELL_PROJECT_VST3_SDK={args.vst3_sdk}"]),
        ]
        for name, command in commands:
            stage = run_stage(name, command, work, timeout=args.budget_seconds)
            stages.append(stage)
            print(f"{name}: {stage['status']} ({stage['elapsed_seconds']:.3f}s)", flush=True)
            log = work / stage["log"]
            if name == "build-and-test":
                receipts = list((project / ".cell-run").glob("run-*/report.json"))
                if len(receipts) == 1:
                    report["cell_run"] = json.loads(receipts[0].read_text(encoding="utf-8"))
                    failed = next((item for item in report["cell_run"]["stages"]
                                   if item["status"] == "failed"), None)
                    if failed:
                        log = receipts[0].with_name(failed["log"])
                elif stage["status"] == "passed":
                    raise ValueError("Expected one cell run timing report from the clean project")
            if stage["status"] != "passed":
                detail = log.read_text(encoding="utf-8", errors="replace")[-4000:]
                raise ValueError(f"{name} failed. See {log}\n{detail}")
        host_stage = {"name": "reaper", "status": "failed"}
        stages.append(host_stage)
        host_started = time.monotonic()
        try:
            uid = (build / "cell-artifacts/Release/vst3-processor-uid.txt").read_text(encoding="utf-8").strip()
            if not re.fullmatch(r"[0-9A-Fa-f]{32}", uid):
                raise ValueError("The VST3 build did not record a valid processor UID")
            report["reaper"] = qualify_host(args.reaper, artifact_path(build, "Release", "vst3"), uid, work / "reaper")
            host_stage["status"] = "passed"
        finally:
            host_stage["elapsed_seconds"] = round(time.monotonic() - host_started, 3)
        if time.monotonic() - started > args.budget_seconds:
            raise ValueError(f"Verified render exceeded the {args.budget_seconds:g}-second quickstart budget")
        report["status"] = "passed"
    except (OSError, ValueError, wave.Error) as error:
        report["error"] = str(error)
        print(error, file=sys.stderr, flush=True)
    finally:
        report["elapsed_seconds"] = round(time.monotonic() - started, 3)
        output = work / "report.json"
        output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"Quickstart {report['status']} in {report['elapsed_seconds']:.3f}s. Report: {output}", flush=True)
    return 0 if report["status"] == "passed" else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk-build", type=Path, required=True, help="Built desktop SDK with install rules")
    parser.add_argument("--vst3-sdk", type=Path, required=True, help="Complete official VST3 SDK checkout")
    parser.add_argument("--reaper", type=Path, required=True, help="Native REAPER executable")
    parser.add_argument("--output-dir", type=Path, required=True, help="New directory for the install, project, and evidence")
    parser.add_argument("--budget-seconds", type=float, default=300)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if not math.isfinite(args.budget_seconds) or args.budget_seconds <= 0 or args.jobs < 1:
        parser.error("Use a finite positive quickstart budget and at least one build job")
    for name in ("sdk_build", "vst3_sdk", "reaper", "output_dir"):
        setattr(args, name, getattr(args, name).resolve())
    try:
        return qualify(args)
    except OSError as error:
        print(f"Quickstart: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
