#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Qualify the packaged VST3 and standalone on a Raspberry Pi OS ARM64 system."""
import argparse
import json
import os
from pathlib import Path
import platform
import stat
import subprocess
import time

from qualify_reaper import qualify_linux_vst3


def check_target():
    issue = Path("/etc/rpi-issue")
    if platform.machine() != "aarch64" or not issue.is_file():
        raise ValueError("Run on 64-bit Raspberry Pi OS")
    return issue.read_text(encoding="utf-8").strip()


def physical_pcm(card, pcm):
    sound = Path(f"/sys/class/sound/card{card}/device")
    device = sound.resolve(strict=True)
    driver = (device / "driver").resolve(strict=True).name
    if driver.replace("-", "_") in {"snd_aloop", "snd_dummy", "snd_virmidi"} or "virtual" in device.parts:
        raise ValueError("Choose a physical ALSA audio interface")
    paths = {f"/dev/snd/pcmC{card}D{pcm}{direction}" for direction in ("p", "c")}
    if not all(stat.S_ISCHR(Path(path).stat().st_mode) for path in paths):
        raise ValueError("The selected ALSA endpoint must expose capture and playback device nodes")
    details = {"alsa_card": card, "alsa_device": pcm, "driver": driver}
    for parent in (device, *device.parents):
        if (parent / "idVendor").is_file() and (parent / "idProduct").is_file():
            details.update(usb_vendor=(parent / "idVendor").read_text().strip(),
                           usb_product=(parent / "idProduct").read_text().strip())
            break
    return paths, details


def check_audio(executable, output, card, pcm, seconds):
    paths, details = physical_pcm(card, pcm)
    config = output / "alsa-hardware.conf"
    config.write_text(f"</usr/share/alsa/alsa.conf>\npcm.!default {{ type hw card {card} device {pcm} }}\n",
                      encoding="ascii")
    env = dict(os.environ, ALSA_CONFIG_PATH=str(config))
    observed = set()
    with (output / "standalone.log").open("w+", encoding="utf-8") as log, \
         (output / "standalone-errors.log").open("w", encoding="utf-8") as errors:
        command = [executable, "duplex", "alsa", "-24", str(seconds), "--json"]
        with subprocess.Popen(command, stdout=log, stderr=errors, env=env) as process:
            deadline = time.monotonic() + seconds + 20
            try:
                while process.poll() is None and time.monotonic() < deadline:
                    for fd in Path(f"/proc/{process.pid}/fd").glob("*"):
                        try:
                            path = os.readlink(fd)
                        except FileNotFoundError:
                            continue
                        if path in paths:
                            observed.add(path)
                    time.sleep(.1)
                if process.poll() is None:
                    raise ValueError("Standalone audio timed out")
                if process.returncode:
                    raise ValueError("Standalone audio failed. See standalone-errors.log")
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
        log.seek(0)
        audio = json.load(log)
    if (observed != paths or audio["backend"] != "ALSA" or audio["interrupted"]
            or audio["input_channels"] != 2 or audio["output_channels"] != 2
            or not audio["callbacks"] or audio["frames"] < seconds * audio["sample_rate"] * .9
            or audio["missing_input_callbacks"] or audio["callback_overruns"]):
        raise ValueError("Standalone duplex failed the physical PCM or callback checks. See standalone.log")
    return dict(details, observed_pcm_nodes=sorted(observed), seconds=seconds, **audio)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reaper", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--alsa-card", required=True, type=int)
    parser.add_argument("--alsa-device", default=0, type=int)
    parser.add_argument("--seconds", default=30, type=int)
    args = parser.parse_args()
    if not os.environ.get("DISPLAY"):
        parser.error("Use the Pi desktop session or xvfb-run for REAPER")
    if min(args.alsa_card, args.alsa_device) < 0 or not 5 <= args.seconds <= 300:
        parser.error("Use nonnegative ALSA card/device numbers and a duration from 5 to 300 seconds")
    package = Path(__file__).resolve().parents[1]
    run = args.output_dir.resolve()
    try:
        issue = check_target()
        subprocess.run(["sha256sum", "--check", "--strict", "SHA256SUMS"], cwd=package, check=True)
        run.mkdir(parents=True)
        bundle = package / "Cell Gain Example.vst3"
        uid = (package / "vst3-processor-uid.txt").read_text(encoding="ascii").strip()
        qualify_linux_vst3(args.reaper.resolve(), bundle, uid, run / "reaper", True, reopen_cycles=2)
        audio = check_audio(package / "bin/cell_gain_standalone", run, args.alsa_card, args.alsa_device, args.seconds)
        report = {"schema": "cell.raspberry-pi-qualification.v1", "os_image": issue,
                  "kernel": platform.release(), "architecture": platform.machine(),
                  "reaper": json.loads((run / "reaper/report.json").read_text(encoding="utf-8")),
                  "standalone": audio}
        (run / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"Raspberry Pi OS qualification passed. Report: {run / 'report.json'}")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
