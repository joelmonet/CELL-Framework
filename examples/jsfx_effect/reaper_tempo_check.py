#!/usr/bin/env python3
"""Compare native JSFX and converted plug-ins after reopening projects in REAPER."""

import argparse
import configparser
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import wave


RATE = 48_000
FRAMES = 4 * RATE
IMPULSES = ((RATE // 4, 0.5, -0.25), (5 * RATE // 2, -0.5, 0.25))
PEAK_LIMIT = 2e-6
RMS_LIMIT = 2e-7


def write_input(path):
    samples = bytearray(4 * FRAMES)
    for frame, left, right in IMPULSES:
        struct.pack_into("<hh", samples, 4 * frame, round(left * 32768), round(right * 32768))
    with wave.open(str(path), "wb") as file:
        file.setparams((2, 2, RATE, FRAMES, "NONE", "not compressed"))
        file.writeframes(samples)


def read_render(path):
    with wave.open(str(path), "rb") as file:
        if (file.getnchannels(), file.getsampwidth(), file.getframerate(), file.getnframes()) != (2, 3, RATE, FRAMES):
            raise ValueError(f"Unexpected render format in {path}")
        raw = file.readframes(FRAMES)
    return [int.from_bytes(raw[i:i + 3], "little", signed=True) / 8388608.0
            for i in range(0, len(raw), 3)]


def compare(expected, actual, context):
    errors = [abs(a - b) for a, b in zip(expected, actual, strict=True)]
    peak = max(errors)
    rms = math.sqrt(math.fsum(error * error for error in errors) / len(errors))
    print(f"{context}: peak={peak:.9g}, RMS={rms:.9g}")
    if not (peak <= PEAK_LIMIT and rms <= RMS_LIMIT):
        raise ValueError(f"{context} exceeded the declared render tolerances")


def expected_render():
    samples = [0.0] * (FRAMES * 2)
    for (frame, left, right), bpm, mix in zip(IMPULSES, (120, 90), (0.625, 0.375), strict=True):
        delay = round(RATE * 60 / bpm)
        samples[2 * frame:2 * frame + 2] = [left * (1 - mix), right * (1 - mix)]
        echo = frame + delay
        samples[2 * echo:2 * echo + 2] = [left * mix * 0.5, right * mix * 0.75]
    return samples


def invoke(command, log, environment):
    try:
        with log.open("w") as output:
            subprocess.run(command, env=environment, stdout=output, stderr=subprocess.STDOUT,
                           timeout=45, check=True)
    except (subprocess.SubprocessError, OSError) as error:
        detail = log.read_text(errors="replace")[-2000:] if log.exists() else ""
        raise RuntimeError(f"REAPER command failed for {log.stem}: {error}\n{detail}") from error


def qualify(stage, options):
    source = Path(__file__).resolve().parent
    profile = stage / "profile"
    effects = profile / "Effects"
    plugins = stage / "plugins"
    effects.mkdir(parents=True)
    plugins.mkdir()
    shutil.copy2(source / "CellTempoDelay.jsfx", effects)
    shutil.copytree(source / "delay", effects / "delay")
    config = profile / "reaper.ini"
    seed = options.profile_ini.read_text(encoding="utf-8") if options.profile_ini else "[reaper]\n"
    # Preserve the key names from the optional seed INI.
    settings = configparser.ConfigParser(interpolation=None, strict=False)
    settings.optionxform = str
    settings.read_string(seed)
    section_name = next((name for name in settings.sections() if name.lower() == "reaper"), "reaper")
    if not settings.has_section(section_name):
        settings.add_section(section_name)
    settings[section_name].update({
        "lastproject": "", "projecttab1": "", "numrecent": "0", "linux_audio_mode": "2",
        "clap_path": str(plugins), "vstpath": str(plugins), "vstpath64": str(plugins),
        "renderclosewhendone": "4",
    })
    with config.open("w") as file:
        settings.write(file, space_around_delimiters=False)

    for plugin in [options.clap, options.vst3]:
        if plugin and plugin.is_dir():
            shutil.copytree(plugin, plugins / plugin.name)
        elif plugin:
            shutil.copy2(plugin, plugins)

    write_input(stage / "input.wav")
    environment = dict(os.environ, CELL_JSFX_QUALIFICATION_DIR=str(stage), CLAP_PATH=str(plugins))
    command = [str(options.reaper), "-newinst", "-cfgfile", str(config), "-nosplash"]
    reference = expected_render()
    results = {}
    for format_name in ["JS", "CLAP"] + (["VST3"] if options.vst3 else []):
        environment["CELL_JSFX_QUALIFICATION_FORMAT"] = format_name
        invoke(command + ["-new", str(source / "reaper_tempo_setup.lua")],
               stage / f"{format_name}-setup.log", environment)
        status = (stage / f"{format_name}.setup").read_text().strip()
        if status != "PASS":
            raise ValueError(f"Could not save the {format_name} project: {status}")
        project = stage / f"{format_name}.rpp"
        # Render in a fresh REAPER process using only the saved project.
        invoke(command + ["-renderproject", str(project)], stage / f"{format_name}-render.log", environment)
        results[format_name] = read_render(stage / f"{format_name}.wav")
        compare(reference, results[format_name], f"{format_name} reopened project vs expected impulses")
        if format_name != "JS":
            compare(results["JS"], results[format_name], f"{format_name} vs native JSFX")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("reaper", "clap", "vst3", "profile-ini", "work-dir"):
        parser.add_argument(f"--{argument}", type=Path, required=argument in ("reaper", "clap"))
    options = parser.parse_args()
    for key, value in vars(options).items():
        if value:
            setattr(options, key, value.resolve())
    if options.work_dir:
        options.work_dir.mkdir()
        qualify(options.work_dir, options)
    else:
        with tempfile.TemporaryDirectory(prefix="cell-jsfx-reaper-") as path:
            qualify(Path(path), options)


if __name__ == "__main__":
    main()
