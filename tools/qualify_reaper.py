#!/usr/bin/env python3
"""Save, reopen and render the reference CLAP, VST3 and JSFX in REAPER."""
import argparse
import hashlib
import io
import json
import math
import os
from pathlib import Path, PureWindowsPath
import platform
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import time
import wave
import zipfile

RATE = 48000
FRAMES = RATE // 2
GAIN_DB = -6
BANKED_PRESET = "Bank C / -28 dB Trim"
BANKED_GAIN_DB = -28
MAX_ERROR = 1e-6  # -120 dBFS peak tolerance for the complete DAW render path.
EXAMPLE = "Cell Gain Example"
AUTOMATION_STEPS = [
    {"frame": 0, "gain_db": GAIN_DB},
    {"frame": RATE * 16 // 100, "gain_db": 3},
    {"frame": RATE * 32 // 100, "gain_db": -12},
]
GUARD_FRAMES = RATE * 30 // 1000


def stage_stimulus(path, previous=None):
    """Use different signals on each channel to detect routing mistakes."""
    pcm = []
    for index in range(FRAMES):
        phase = 2 * math.pi * index / RATE
        pcm.extend((round(10000 * math.sin(phase * 701)),
                    round(7000 * math.cos(phase * 991))))
    reference = struct.pack(f"<{len(pcm)}h", *pcm)
    if previous is None:
        with wave.open(str(path), "wb") as stream:
            stream.setparams((2, 2, RATE, 0, "NONE", "not compressed"))
            stream.writeframes(reference)
    else:
        original = previous.read_bytes()
        with wave.open(io.BytesIO(original), "rb") as stream:
            shape = (stream.getnchannels(), stream.getsampwidth(), stream.getframerate(), stream.getnframes())
            if shape != (2, 2, RATE, FRAMES) or stream.readframes(FRAMES) != reference:
                raise ValueError(f"{previous} does not match the qualification stimulus")
        path.write_bytes(original)
    return pcm


def copy_project_for_render(original, destination):
    """Preserve the saved effect state while redirecting output to the copied project."""
    project = original.read_bytes()
    output = f'  RENDER_FILE "./{destination.stem}.wav"'.encode("ascii")
    staged, replacements = re.subn(rb"(?m)^  RENDER_FILE [^\r\n]*", output, project)
    if replacements != 1:
        raise ValueError(f"{original} has no unique REAPER render destination")
    destination.write_bytes(staged)
    return hashlib.sha256(project).hexdigest()


def stereo_pcm24(path):
    with wave.open(str(path), "rb") as render:
        actual = (render.getframerate(), render.getnchannels(), render.getsampwidth(), render.getnframes())
        if actual != (RATE, 2, 3, FRAMES):
            raise ValueError(f"{path.name}: expected {FRAMES} stereo PCM24 frames at {RATE} Hz, got {actual}")
        data = render.readframes(FRAMES)
    if len(data) != FRAMES * 6:
        raise ValueError(f"{path.name}: incomplete render")
    return data


def render_windows(automation, gain_db=GAIN_DB):
    # Avoid host scheduling and gain smoothing near the edges of each plateau.
    if not automation:
        return [(RATE // 10, FRAMES - RATE // 20, gain_db)]
    boundaries = [step["frame"] for step in AUTOMATION_STEPS[1:]] + [FRAMES]
    return [(step["frame"] + GUARD_FRAMES, end - GUARD_FRAMES, step["gain_db"])
            for step, end in zip(AUTOMATION_STEPS, boundaries)]


def verify_render(path, source, automation=False, gain_db=GAIN_DB):
    data = stereo_pcm24(path)
    windows = render_windows(automation, gain_db)
    segments = []
    for start, end, gain_db in windows:
        gain = 10 ** (gain_db / 20)
        errors = [0.0, 0.0]
        for sample in range(2 * start, 2 * end):
            offset = 3 * sample
            rendered = int.from_bytes(data[offset:offset + 3], "little", signed=True) / (1 << 23)
            expected = source[sample] * gain / (1 << 15)
            channel = sample % 2
            errors[channel] = max(errors[channel], abs(rendered - expected))
        if max(errors) > MAX_ERROR:
            raise ValueError(f"{path.name}: expected {gain_db} dB on both channels at frames {start}–{end - 1}, "
                             f"peak errors {errors}")
        segments.append({"start_frame": start, "end_frame": end, "gain_db": gain_db,
                         "peak_error_by_channel": errors})
    result = {
        "frames": FRAMES,
        "checked_frames": sum(end - start for start, end, _ in windows),
        "peak_error_by_channel": [max(segment["peak_error_by_channel"][channel] for segment in segments)
                                  for channel in range(2)],
    }
    if automation:
        result["automation_segments"] = segments
    return result


def compare_reopened_render(render, reference, automation, gain_db=GAIN_DB, *, full=False):
    current = stereo_pcm24(render)
    previous = stereo_pcm24(reference)
    errors = [0, 0]
    frames = 0
    windows = [(0, FRAMES, gain_db)] if full else render_windows(automation, gain_db)
    for start, end, _ in windows:
        frames += end - start
        for i in range(start * 6, end * 6, 6):
            for channel, offset in enumerate((i, i + 3)):
                a = int.from_bytes(current[offset:offset + 3], "little", signed=True)
                b = int.from_bytes(previous[offset:offset + 3], "little", signed=True)
                errors[channel] = max(errors[channel], abs(a - b))
    peak = [error / (1 << 23) for error in errors]
    if max(peak) > MAX_ERROR:
        raise ValueError(f"{render.name}: reopened project differs from its saved reference render by {peak}")
    return {"checked_frames": frames, "peak_error_by_channel": peak, "max_peak_error": MAX_ERROR}


def run_reaper(command, options, env, log):
    try:
        with log.open("w", encoding="utf-8") as output:
            process = subprocess.run([*command, *options], env=env, stdout=output, stderr=subprocess.STDOUT,
                                     timeout=45, check=False)
    except subprocess.TimeoutExpired as error:
        raise ValueError(f"REAPER timed out. See {log}") from error
    if process.returncode:
        raise ValueError(f"REAPER exited with status {process.returncode}. See {log}")


def map_host_paths(wine, paths):
    if wine is None:
        return {path: str(path) for path in paths}
    try:
        converted = subprocess.run([str(wine), "winepath", "-w", *(str(path) for path in paths)],
                                   capture_output=True, text=True, timeout=45, check=True)
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        raise ValueError(f"Wine could not translate the qualification paths: {error.stderr}") from error
    windows_paths = converted.stdout.splitlines()
    if len(windows_paths) != len(paths) or not all(PureWindowsPath(path).is_absolute() for path in windows_paths):
        raise ValueError(f"Unexpected winepath output: {converted.stdout!r}")
    return dict(zip(paths, windows_paths))


def find_binaries(build, windows):
    clap = build / "gain-example" / f"{EXAMPLE}.clap"
    vst3_dir = build / "VST3"
    vst3 = vst3_dir / "Release" / f"{EXAMPLE}.vst3"
    if windows:
        release_clap = clap.parent / "Release" / clap.name
        if release_clap.is_file():
            clap = release_clap
        bundled = vst3 / "Contents" / "x86_64-win" / vst3.name
        if not bundled.is_file() and not vst3.is_file():
            vst3 = vst3_dir / vst3.name
            bundled = vst3 / "Contents" / "x86_64-win" / vst3.name
        vst3_binary = vst3 if vst3.is_file() else bundled
    else:
        vst3_binary = vst3 / "Contents" / f"{platform.machine()}-linux" / f"{EXAMPLE}.so"
    for artifact in (clap, vst3_binary):
        if not artifact.is_file():
            raise ValueError(f"Missing {artifact}")
    return clap, vst3, vst3_binary


def run_project_script(name, executable, env, run, project, script, *, inspect, phase):
    env = dict(env, CELL_REAPER_FORMAT=name, CELL_REAPER_INSPECT="1" if inspect else "0",
               CELL_REAPER_REPORT_PHASE=phase)
    setup = run / f"{name}-{phase}.txt"
    setup_log = run / f"{name}-{phase}.log"
    run_reaper(executable, [project if inspect else "-new", script], env, setup_log)
    if not setup.is_file():
        raise ValueError(f"REAPER did not run the {phase} script. See {setup_log}")
    status, host, detail = setup.read_text(encoding="utf-8").split("\n", 2)
    if status != "PASS":
        raise ValueError(f"{name} {phase} failed. See {setup}\n{detail.strip()}")
    return host, detail.strip()


def qualify_format(name, artifact, executable, env, run, stimulus, host_paths, script, origin, automation,
                   gain_db=GAIN_DB, reopen_cycles=1):
    project = run / f"{name}.rpp"
    banked = bool(env.get("CELL_REAPER_BANKED_PRESET"))
    provenance = None
    if origin:
        prior_run, prior_report = origin
        prior_result = prior_report["formats"].get(name)
        if not isinstance(prior_result, dict) or not prior_result.get("passed"):
            raise ValueError(f"{prior_run} has no passing {name} qualification")
        provenance = {
            "runtime": prior_report.get("runtime"),
            "host": prior_result.get("host"),
            "artifact_sha256": prior_result.get("artifact_sha256"),
            "project_sha256": copy_project_for_render(prior_run / project.name, project),
        }
    started = time.monotonic()
    host, effect = run_project_script(name, executable, env, run, host_paths[project], host_paths[script],
                                      inspect=bool(origin), phase="setup")
    setup_seconds = time.monotonic() - started
    if not project.is_file():
        raise ValueError(f"Missing saved project {project}")
    started = time.monotonic()
    completed_cycles = int(bool(origin))
    if origin or automation or banked or reopen_cycles > 1:
        for cycle in range(completed_cycles + 1, reopen_cycles + 1):
            phase = "reopen" if cycle == 1 else f"reopen-{cycle:02}"
            host, effect = run_project_script(name, executable, env, run, host_paths[project], host_paths[script],
                                              inspect=True, phase=phase)
            completed_cycles += 1
    reopen_seconds = time.monotonic() - started
    started = time.monotonic()
    run_reaper(executable, ["-renderproject", host_paths[project]], env, run / f"{name}-render.log")
    measured = verify_render(run / f"{name}.wav", stimulus, automation, gain_db)
    action = "imported, reopened" if origin else "saved, reopened"
    print(f"{name}: {action} and rendered {measured['frames']} frames in REAPER {host}", flush=True)
    result = dict(measured, passed=True, effect=effect, host=host, reopen_quit_cycles=completed_cycles,
                  artifact_sha256=hashlib.sha256(artifact.read_bytes()).hexdigest(),
                  timings_seconds={"setup": round(setup_seconds, 3), "reopen": round(reopen_seconds, 3),
                                   "render_and_verify": round(time.monotonic() - started, 3)})
    if provenance:
        if prior_report.get("release"):
            provenance["release"] = prior_report["release"]
        prior_render = prior_run / f"{name}.wav"
        if prior_render.is_file():
            provenance["render_comparison"] = compare_reopened_render(
                run / f"{name}.wav", prior_render, automation, gain_db, full=banked)
        result["source"] = provenance
    return result


def qualification_origin(import_run, automation, gain_db=GAIN_DB):
    if import_run is None:
        return None, automation
    prior_report = json.loads((import_run / "report.json").read_text(encoding="utf-8"))
    if (not isinstance(prior_report, dict) or not isinstance(prior_report.get("formats"), dict)
            or prior_report.get("sample_rate_hz") != RATE or prior_report.get("gain_db") != gain_db):
        raise ValueError(f"{import_run} is not a compatible REAPER qualification run")
    saved_steps = prior_report.get("automation_steps")
    if (automation or saved_steps is not None) and saved_steps != AUTOMATION_STEPS:
        raise ValueError(f"{import_run} does not contain the expected automation steps")
    return (import_run, prior_report), saved_steps is not None


def qualify(reaper, build, run, wine=None, import_run=None, automation=False):
    script = Path(__file__).resolve().with_suffix(".lua")
    framework = script.parents[1]
    windows = sys.platform == "win32" or wine is not None
    clap, vst3, vst3_binary = find_binaries(build, windows)
    jsfx = framework / "examples/sdk_gain/Cell Gain.jsfx"
    for artifact in (reaper, script, jsfx):
        if not artifact.is_file():
            raise ValueError(f"Missing {artifact}")
    origin, automation = qualification_origin(import_run, automation)
    run.mkdir(parents=True)
    clap_dir = run / "clap"
    vst3_dir = run / "vst3"
    effects = run / "profile/Effects/Cell"
    for directory in (clap_dir, vst3_dir, effects):
        directory.mkdir(parents=True)
    # Render from one set of artifacts even if the SDK build is rebuilt during the run.
    staged_clap = Path(shutil.copy2(clap, clap_dir))
    if vst3.is_file():
        # A flat Windows module can be staged in the standard x64 bundle layout.
        contents = vst3_dir / vst3.name / "Contents" / "x86_64-win"
        contents.mkdir(parents=True)
        staged_vst3_binary = Path(shutil.copy2(vst3_binary, contents))
    else:
        staged_vst3 = Path(shutil.copytree(vst3, vst3_dir / vst3.name))
        staged_vst3_binary = staged_vst3 / vst3_binary.relative_to(vst3)
    staged_jsfx = Path(shutil.copy2(jsfx, effects))
    profile = run / "profile/reaper.ini"
    artifacts = (("clap", staged_clap), ("vst3", staged_vst3_binary), ("jsfx", staged_jsfx))
    projects = tuple(run / f"{name}.rpp" for name, _ in artifacts)
    host_paths = map_host_paths(wine, (run, profile, script, clap_dir, vst3_dir, *projects))
    # REAPER can service parameter edits without physical audio hardware in Dummy Audio mode.
    if windows:
        settings = f"[audioconfig]\nmode=4\ndummy_srate={RATE}\n\n[REAPER]\n"
        vst_path_key = "vstpath64"
    else:
        settings = f"[REAPER]\nlinux_audio_mode=2\nlinux_audio_srate={RATE}\n"
        vst_path_key = "vstpath"
    profile.write_text(settings + f"{vst_path_key}={host_paths[vst3_dir]}\nclap_path={host_paths[clap_dir]}\n",
                       encoding="utf-8")
    executable = [str(wine)] if wine is not None else []
    executable.extend((str(reaper), "-newinst", "-nosplash", "-ignoreerrors", "-cfgfile", host_paths[profile]))
    env = dict(os.environ, CLAP_PATH=host_paths[clap_dir], CELL_REAPER_RUN=host_paths[run],
               CELL_REAPER_RATE=str(RATE), CELL_REAPER_DURATION=str(FRAMES / RATE), CELL_REAPER_GAIN_DB=str(GAIN_DB))
    env["CELL_REAPER_AUTOMATION"] = (
        ",".join(f"{step['frame']}:{step['gain_db']}" for step in AUTOMATION_STEPS) if automation else ""
    )
    stimulus = stage_stimulus(run / "input.wav", import_run / "input.wav" if origin else None)
    runtime = "wine" if wine is not None else sys.platform
    report = {"runtime": runtime, "mode": "import" if origin else "create", "sample_rate_hz": RATE, "gain_db": GAIN_DB,
              "max_peak_error": MAX_ERROR, "formats": {}}
    if automation:
        report.update(automation_steps=AUTOMATION_STEPS, automation_guard_frames=GUARD_FRAMES)
    for name, artifact in artifacts:
        try:
            result = qualify_format(name, artifact, executable, env, run, stimulus, host_paths, script,
                                    origin, automation)
        except (OSError, ValueError, wave.Error) as error:
            print(f"{name}: {error}", file=sys.stderr, flush=True)
            result = {"passed": False, "error": str(error)}
        report["formats"][name] = result
    report_path = run / "report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if not all(result["passed"] for result in report["formats"].values()):
        raise ValueError(f"REAPER qualification failed. See {report_path}")


def qualify_linux_vst3(reaper, bundle, processor_uid, run, automation, reopen_cycles=1):
    """Exercise the supplied Cell Gain VST3 in a native Linux REAPER process."""
    script = Path(__file__).resolve().with_suffix(".lua")
    module = bundle / "Contents" / f"{platform.machine()}-linux" / f"{bundle.stem}.so"
    if bundle.suffix != ".vst3" or not module.is_file() or not reaper.is_file():
        raise ValueError("Supply native REAPER and a Cell Gain VST3 bundle for this Linux architecture")
    before = hashlib.sha256(module.read_bytes()).hexdigest()
    run.mkdir(parents=True)
    staged = Path(shutil.copytree(bundle, run / "vst3" / bundle.name)) / module.relative_to(bundle)
    profile = run / "reaper.ini"
    profile.write_text(f"[REAPER]\nlinux_audio_mode=2\nlinux_audio_srate={RATE}\nvstpath={staged.parents[3]}\n",
                       encoding="utf-8")
    executable = [str(reaper), "-newinst", "-nosplash", "-ignoreerrors", "-cfgfile", str(profile)]
    env = dict(os.environ, CELL_REAPER_RUN=str(run), CELL_REAPER_RATE=str(RATE),
               CELL_REAPER_DURATION=str(FRAMES / RATE), CELL_REAPER_GAIN_DB=str(GAIN_DB),
               CELL_REAPER_PLUGIN_MODULE=str(staged), CELL_REAPER_AUTOMATION=(
                   ",".join(f"{step['frame']}:{step['gain_db']}" for step in AUTOMATION_STEPS) if automation else ""))
    stimulus = stage_stimulus(run / "input.wav")
    project = run / "vst3.rpp"
    result = qualify_format("vst3", staged, executable, env, run, stimulus,
                            map_host_paths(None, (project, script)), script, None, automation,
                            reopen_cycles=reopen_cycles)
    ids = saved_plugin_ids("vst3", project.read_text(encoding="utf-8"))
    if ids != [processor_uid.upper()] or result["artifact_sha256"] != before:
        raise ValueError("REAPER saved the wrong VST3 processor UID or the staged bytes changed")
    report = dict(result, architecture=platform.machine(), processor_uid=ids[0],
                  sample_rate_hz=RATE, max_peak_error=MAX_ERROR, runtime=sys.platform)
    (run / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


def saved_plugin_ids(format_name, project):
    if format_name == "clap":
        return re.findall(r'^\s*<CLAP "[^"]*" (\S+)', project, re.MULTILINE)
    # REAPER quotes a bundle filename only when its value requires quoting.
    uids = re.findall(r'^\s*<VST "VST3:[^"]*" (?:"[^"]*"|[^\s"]+) [^\r\n]*?\{([0-9A-Fa-f]{32})\}',
                      project, re.MULTILINE)
    return [uid.upper() for uid in uids]


def qualify_macos(reaper, package, expected_sha, run, automation, profile_source, import_run=None, banked=False,
                  reopen_cycles=1):
    from cell_macos import extract_package

    run.mkdir(parents=True)
    staging = run / "artifact"
    receipt = extract_package(package, expected_sha, staging)
    return qualify_staged_macos(reaper, staging, receipt, run, automation, profile_source, import_run, banked,
                               {"artifact_zip_sha256": expected_sha.lower()}, reopen_cycles)


def qualify_staged_macos(reaper, staging, receipt, run, automation, profile_source, import_run, banked,
                        distribution, reopen_cycles):
    from cell_macos import digest, packaged_module

    if not reaper.is_file():
        raise ValueError(f"REAPER executable not found: {reaper}")
    bundle, module = packaged_module(staging, receipt)
    if "artifact_zip_sha256" in distribution:
        module.chmod(0o755)
    elif not os.access(module, os.X_OK):
        raise ValueError("The signed package contains a non-executable VST3 module")
    arch = platform.machine()
    translated = subprocess.run(["/usr/sbin/sysctl", "-in", "sysctl.proc_translated"],
                                capture_output=True, text=True, check=False)
    if translated.stdout.strip() == "1":
        raise ValueError("Run the qualification command in a native terminal instead of Rosetta")
    slice_sha = receipt["slice_sha256"].get(arch)
    if not slice_sha:
        raise ValueError(f"Package has no {arch} slice for this Mac")
    # Verify the slice selected by the native architecture from the exact staged executable.
    archs = subprocess.check_output(["lipo", "-archs", module], text=True).split()
    if set(archs) != receipt["slice_sha256"].keys():
        raise ValueError("Mach-O architectures differ from the build receipt")
    if len(archs) > 1:
        thin = run / f"verified-{arch}.macho"
        subprocess.run(["lipo", module, "-thin", arch, "-output", thin], check=True)
        if digest(thin.read_bytes()) != slice_sha:
            raise ValueError(f"The packaged {arch} slice differs from the build receipt")
        thin.unlink()
    elif receipt["module_sha256"] != slice_sha:
        raise ValueError("The thin executable differs from the slice digest")

    return qualify_macos_bundle(reaper, bundle, module, receipt, arch, run, automation, profile_source,
                                import_run, banked, dict(distribution, slice_sha256=slice_sha), reopen_cycles)


def qualify_native_vst3(reaper, bundle, processor_uid, run, automation, profile_source, banked):
    from cell import bundle_module
    from cell_macos import digest

    if bundle.suffix != ".vst3" or not re.fullmatch(r"[0-9A-Fa-f]{32}", processor_uid or ""):
        raise ValueError("Supply a native .vst3 bundle and its 32-digit --processor-uid")
    if not reaper.is_file():
        raise ValueError(f"REAPER executable not found: {reaper}")
    module = bundle_module(bundle)
    with (bundle / "Contents/Info.plist").open("rb") as stream:
        plugin_id = plistlib.load(stream)["CFBundleIdentifier"]
    arch = platform.machine()
    if arch not in subprocess.check_output(["lipo", "-archs", module], text=True).split():
        raise ValueError(f"Native VST3 baseline has no {arch} slice")
    run.mkdir(parents=True)
    receipt = {"format": "vst3", "plugin_id": plugin_id, "processor_uid": processor_uid,
               "module_sha256": digest(module.read_bytes())}
    return qualify_macos_bundle(reaper, bundle, module, receipt, arch, run, automation, profile_source,
                                None, banked)


def qualify_macos_bundle(reaper, bundle, module, receipt, arch, run, automation, profile_source,
                         import_run, banked, distribution=None, reopen_cycles=1):
    format_name = receipt["format"]
    if banked and format_name != "vst3":
        raise ValueError("--banked qualifies the VST3 BankedTrim reference")
    gain_db = BANKED_GAIN_DB if banked else GAIN_DB
    origin, automation = qualification_origin(import_run, automation, gain_db)
    if banked and origin:
        report = origin[1]
        if (report.get("architecture") != arch or "artifact_zip_sha256" in report or "artifact_dmg_sha256" in report
                or report.get("factory_preset") != BANKED_PRESET or report.get("plugin_id") != receipt["plugin_id"]
                or report.get("processor_uid") != receipt["processor_uid"].upper()
                or not (import_run / "vst3.wav").is_file()):
            raise ValueError("Expected a matching BankedTrim baseline with a native reference render")
    staging = bundle.parent
    profile = run / "profile/reaper.ini"
    profile.parent.mkdir()
    settings = (profile_source.read_text(encoding="utf-8") if profile_source else
                "[REAPER]\ncoreaudiobs=512\ncoreaudioindevnew=<none>\ncoreaudiooutdevnew=<none>\nuserewire=0\n")
    # Retain the selected audio device if the caller supplied a working Mac profile.
    scan_keys = ("clap_path",) if format_name == "clap" else ("vstpath", "vstpath64", "vstpath_arm64")
    for key in scan_keys:
        settings = re.sub(rf"(?im)^{key}=.*\n?", "", settings)
    scan_paths = "".join(f"\n{key}={staging}" for key in scan_keys)
    settings, replacements = re.subn(r"(?im)^\[REAPER\][ \t]*$", lambda match: (
        match[0] + scan_paths), settings, count=1)
    if not replacements:
        raise ValueError("REAPER profile is missing its [REAPER] section")
    profile.write_text(settings, encoding="utf-8")
    script = Path(__file__).resolve().with_suffix(".lua")
    project = run / f"{format_name}.rpp"
    paths = map_host_paths(None, (run, profile, script, project))
    executable = ["/usr/bin/arch", f"-{arch}", str(reaper), "-newinst", "-nosplash",
                  "-ignoreerrors", "-cfgfile", paths[profile]]
    generated_name = bundle.stem
    vendor = "Cell SDK Example" if receipt["plugin_id"] == "com.example.cell.gain" else "Cell Project"
    env = dict(os.environ, CLAP_PATH=str(staging), CELL_REAPER_RUN=str(run),
               CELL_REAPER_RATE=str(RATE), CELL_REAPER_DURATION=str(FRAMES / RATE),
               CELL_REAPER_GAIN_DB=str(gain_db), CELL_REAPER_PLUGIN_NAME=f"{format_name.upper()}: {generated_name} ({vendor})",
               CELL_REAPER_PLUGIN_MODULE=str(module),
               CELL_REAPER_OFFLINE_SETUP="0" if profile_source else "1",
               CELL_REAPER_AUTOMATION=",".join(
                   f"{step['frame']}:{step['gain_db']}" for step in AUTOMATION_STEPS) if automation else "")
    if banked:
        env["CELL_REAPER_BANKED_PRESET"] = BANKED_PRESET
    stimulus = stage_stimulus(run / "input.wav", import_run / "input.wav" if origin else None)
    result = qualify_format(format_name, module, executable, env, run, stimulus, paths, script, origin, automation, gain_db, reopen_cycles)
    saved_project = project.read_text(encoding="utf-8")
    if banked and re.findall(r'^\s*PRESETNAME "([^"\r\n]*)"', saved_project, re.MULTILINE) != [BANKED_PRESET]:
        raise ValueError("The REAPER project did not preserve the recalled BankedTrim preset")
    ids = saved_plugin_ids(format_name, saved_project)
    expected_id = receipt["processor_uid"].upper() if format_name == "vst3" else receipt["plugin_id"]
    if ids != [expected_id] or result["artifact_sha256"] != receipt["module_sha256"]:
        raise ValueError("REAPER saved the wrong plug-in ID or the plug-in bytes changed")
    report = dict(result, architecture=arch, plugin_id=receipt["plugin_id"],
                  runtime=sys.platform, sample_rate_hz=RATE, gain_db=gain_db,
                  max_peak_error=MAX_ERROR, formats={format_name: result})
    if distribution:
        report.update(distribution)
    if format_name == "vst3":
        report["processor_uid"] = ids[0]
    if banked:
        report["factory_preset"] = BANKED_PRESET
    if automation:
        report.update(automation_steps=AUTOMATION_STEPS, automation_guard_frames=GUARD_FRAMES)
    (run / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reaper", type=Path, required=True, help="Native REAPER executable")
    parser.add_argument("--wine", type=Path, help="Wine loader for running Windows REAPER on Linux")
    artifacts = parser.add_mutually_exclusive_group(required=True)
    artifacts.add_argument("--build-dir", type=Path, help="Cell SDK Release build with the gain examples")
    artifacts.add_argument("--linux-vst3", type=Path, help="Qualify a native Linux Cell Gain VST3 bundle")
    artifacts.add_argument("--macos-package", type=Path, help="Load the exact headless macOS package")
    artifacts.add_argument("--macos-dmg", type=Path, help="Load a verified, notarized macOS distribution image")
    artifacts.add_argument("--macos-vst3-baseline", type=Path, help="Save a reference session with a native VST3 build")
    parser.add_argument("--processor-uid", help="Processor class UID for the native VST3 baseline")
    parser.add_argument("--banked", action="store_true", help="Qualify BankedTrim and its native factory preset")
    parser.add_argument("--sha256", help="Expected SHA-256 of the macOS package")
    parser.add_argument("--source-zip-sha256", help="Original build ZIP digest recorded in the signed disk image")
    parser.add_argument("--reopen-cycles", type=int, default=1, help="Require this many clean reopen and quit cycles")
    parser.add_argument("--macos-profile", type=Path, help="Copy device settings from an existing reaper.ini")
    parser.add_argument("--import-run", type=Path, help="previous qualification directory with saved REAPER projects")
    parser.add_argument("--automation", action="store_true", help="qualify a saved three-step gain envelope")
    parser.add_argument("--output-dir", type=Path, required=True, help="new directory for projects, renders and logs")
    args = parser.parse_args()
    if not 1 <= args.reopen_cycles <= 25:
        parser.error("--reopen-cycles must be between 1 and 25")
    if args.reopen_cycles != 1 and not (args.linux_vst3 or args.macos_package or args.macos_dmg):
        parser.error("--reopen-cycles requires a native VST3 bundle or a macOS package")
    if args.source_zip_sha256 and not args.macos_dmg:
        parser.error("--source-zip-sha256 belongs to --macos-dmg")
    if args.linux_vst3:
        if (not sys.platform.startswith("linux") or not os.environ.get("DISPLAY") or args.wine
                or args.sha256 or args.import_run or args.banked or args.macos_profile
                or not re.fullmatch(r"[A-Fa-f0-9]{32}", args.processor_uid or "")):
            parser.error("--linux-vst3 requires native Linux, an X11 display and --processor-uid")
        try:
            qualify_linux_vst3(args.reaper.resolve(), args.linux_vst3.resolve(), args.processor_uid,
                              args.output_dir.resolve(), args.automation, args.reopen_cycles)
        except (OSError, ValueError, wave.Error, subprocess.CalledProcessError) as error:
            parser.exit(1, f"{error}\n")
        return
    if args.macos_dmg:
        if (sys.platform != "darwin" or not args.sha256 or not args.import_run or not args.banked or args.wine
                or args.processor_uid or not re.fullmatch(r"[a-fA-F0-9]{64}", args.source_zip_sha256 or "")):
            parser.error("--macos-dmg requires native macOS, --banked, --sha256, --source-zip-sha256 and --import-run")
        try:
            from macos_release import stage_image

            output = args.output_dir.resolve()
            output.mkdir(parents=True)
            staging = output / "artifact"
            receipt, distribution = stage_image(args.macos_dmg.resolve(), args.sha256, args.source_zip_sha256, staging)
            qualify_staged_macos(args.reaper.resolve(), staging, receipt, output, args.automation,
                                 args.macos_profile, args.import_run.resolve(), True, distribution, args.reopen_cycles)
        except (OSError, ValueError, KeyError, wave.Error, subprocess.CalledProcessError) as error:
            parser.exit(1, f"{error}\n")
        return
    if args.macos_vst3_baseline:
        if sys.platform != "darwin" or args.sha256 or args.wine or args.import_run:
            parser.error("--macos-vst3-baseline creates a new session on a native Mac")
        try:
            qualify_native_vst3(args.reaper.resolve(), args.macos_vst3_baseline.resolve(), args.processor_uid,
                                args.output_dir.resolve(), args.automation, args.macos_profile, args.banked)
        except (OSError, ValueError, wave.Error, subprocess.CalledProcessError) as error:
            parser.exit(1, f"{error}\n")
        return
    if args.processor_uid or (args.banked and not args.macos_package):
        parser.error("--processor-uid is for the native VST3 baseline and --banked requires a macOS VST3")
    if args.macos_package:
        if sys.platform != "darwin" or not args.sha256 or args.wine:
            parser.error("--macos-package requires a native Mac and --sha256")
        try:
            qualify_macos(args.reaper.resolve(), args.macos_package.resolve(), args.sha256,
                          args.output_dir.resolve(), args.automation, args.macos_profile,
                          args.import_run.resolve() if args.import_run else None, args.banked,
                          args.reopen_cycles)
        except (OSError, ValueError, KeyError, wave.Error, subprocess.CalledProcessError, zipfile.BadZipFile) as error:
            parser.exit(1, f"{error}\n")
        return
    if args.sha256 or args.macos_profile:
        parser.error("--sha256 and --macos-profile are only used with --macos-package")
    linux = sys.platform.startswith("linux")
    if (linux and not os.environ.get("DISPLAY")) or (not linux and (sys.platform != "win32" or args.wine)):
        parser.error("Run on Windows or on Linux with an X11 display. --wine requires Linux.")
    try:
        qualify(args.reaper.resolve(), args.build_dir.resolve(), args.output_dir.resolve(),
                args.wine.absolute() if args.wine else None,
                args.import_run.resolve() if args.import_run else None, args.automation)
    except (OSError, ValueError, wave.Error) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
