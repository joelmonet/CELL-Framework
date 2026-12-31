#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Sign, notarize, and verify a disk image made from an exact Cell build ZIP."""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile
import zipfile

from cell_macos import TARGETS, digest, extract_package, packaged_module, run, thin_header, verify_package_sha


SCHEMA = "cell.macos-release.v1"


def slice_digests(module, directory):
    arches = run(["/usr/bin/lipo", "-archs", module], "Inspect universal plug-in", capture=True).split()
    if len(arches) != 2 or set(arches) != TARGETS.keys():
        raise ValueError("Release checks require a universal macOS VST3 module")
    result = {}
    for arch in TARGETS:
        thin = directory / f"{arch}.macho"
        try:
            run(["/usr/bin/lipo", module, "-thin", arch, "-output", thin], f"Read {arch} slice")
            data = thin.read_bytes()
            thin_header(data, arch, {6, 8})
            result[arch] = digest(data)
        finally:
            thin.unlink(missing_ok=True)
    return result


def signature(path, *, developer_id, hardened=False):
    run(["/usr/bin/codesign", "--verify", "--strict", "--all-architectures", path], "Verify macOS signature")
    details = run(["/usr/bin/codesign", "--display", "--verbose=4", path],
                  "Read macOS signing identity", capture=True)
    fields = dict(line.split("=", 1) for line in details.splitlines() if "=" in line)
    team = fields.get("TeamIdentifier", "")
    if developer_id:
        authority = re.search(r"^Authority=Developer ID Application:", details, re.MULTILINE)
        if not authority or not re.fullmatch(r"[A-Z0-9]{10}", team) or not fields.get("Timestamp"):
            raise ValueError("Expected a timestamped Developer ID Application signature")
    if hardened and not re.search(r"flags=0x[0-9a-f]+\([^)]*\bruntime\b", details):
        raise ValueError("The signed plug-in must enable the hardened runtime")
    return team


def write_json(path, report):
    path.write_text(json.dumps(report, sort_keys=True, indent=2) + "\n", encoding="utf-8")


def sign(path, identity, keychain, *, hardened=False):
    command = ["/usr/bin/codesign", "--force", "--sign", identity]
    if keychain:
        command.extend(("--keychain", keychain))
    if identity != "-":
        command.append("--timestamp")
    if hardened:
        command.extend(("--options", "runtime"))
    run([*command, path], "Sign macOS artifact")


def create_image(package, source_sha, image, identity, keychain, version, work):
    """Assemble and sign a DMG. The caller handles notarization."""
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        raise ValueError("Use a three-part numeric release version, such as 0.1.0")
    staging = work / "contents"
    build = extract_package(package, source_sha, staging)
    bundle, module = packaged_module(staging, build)
    if (build.get("format") != "vst3" or build.get("editor") != "headless"
            or not re.fullmatch(r"[0-9a-fA-F]{32}", build.get("processor_uid", ""))):
        raise ValueError("Expected a headless macOS VST3 build with a stable processor UID")
    if slice_digests(module, work) != build.get("slice_sha256"):
        raise ValueError("Source executable slices differ from the build receipt")
    module.chmod(0o755)
    info = bundle / "Contents/Info.plist"
    with info.open("rb") as stream:
        fields = plistlib.load(stream)
    fields.update(CFBundleVersion=version, CFBundleShortVersionString=version)
    with info.open("wb") as stream:
        plistlib.dump(fields, stream)
    sign(bundle, identity, keychain, hardened=True)
    team = signature(bundle, developer_id=identity != "-", hardened=True)
    signed = dict(build, module_sha256=digest(module.read_bytes()), slice_sha256=slice_digests(module, work))
    report = {"schema": SCHEMA, "source_zip_sha256": source_sha.lower(), "version": version,
              "team_id": team, "source_build": build, "signed_build": signed}
    write_json(staging / "cell-macos-release.json", report)
    run(["/usr/bin/hdiutil", "create", "-quiet", "-srcfolder", staging, "-format", "UDZO",
         "-fs", "HFS+", "-volname", bundle.stem, image], "Create macOS distribution image")
    sign(image, identity, keychain)
    return report


@contextmanager
def mounted_image(image, mountpoint):
    mountpoint.mkdir()
    run(["/usr/bin/hdiutil", "attach", "-quiet", "-readonly", "-nobrowse",
         "-mountpoint", mountpoint, image], "Mount distribution image read-only")
    try:
        yield mountpoint
    finally:
        run(["/usr/bin/hdiutil", "detach", "-quiet", mountpoint], "Detach distribution image")


def stage_image(image, expected_sha, source_sha, staging, *, notarized=True):
    """Verify the exact distribution image and copy its sealed bundle for the DAW."""
    sha = verify_package_sha(image, expected_sha)
    team = signature(image, developer_id=notarized)
    if notarized:
        run(["/usr/bin/xcrun", "stapler", "validate", image], "Validate stapled notarization")
        run(["/usr/sbin/spctl", "--assess", "--type", "open", "--context", "context:primary-signature", image],
            "Assess disk image with Gatekeeper")
    with tempfile.TemporaryDirectory(prefix="cell-macos-image-") as directory:
        work = Path(directory).resolve()
        with mounted_image(image, work / "mount") as contents:
            report = json.loads((contents / "cell-macos-release.json").read_text(encoding="utf-8"))
            if (report.get("schema") != SCHEMA or report.get("team_id") != team
                    or report.get("source_zip_sha256") != source_sha.lower()):
                raise ValueError("Signed image has the wrong team, source ZIP digest, or release receipt")
            receipt = report["signed_build"]
            bundle, module = packaged_module(contents, receipt)
            if (receipt.get("format") != "vst3" or
                    signature(bundle, developer_id=notarized, hardened=True) != team):
                raise ValueError("Disk image and VST3 bundle must share the signing team")
            if slice_digests(module, work) != receipt["slice_sha256"]:
                raise ValueError("Signed slices differ from the release receipt")
            staging.mkdir()
            run(["/usr/bin/ditto", bundle, staging / bundle.name], "Stage the signed plug-in for REAPER")
    staged_bundle, _ = packaged_module(staging, receipt)
    if signature(staged_bundle, developer_id=notarized, hardened=True) != team:
        raise ValueError("Staged VST3 signature differs from the release receipt")
    return receipt, {"artifact_dmg_sha256": sha, "source_zip_sha256": source_sha.lower(),
                     "notarization_verified": notarized, "signing_team": team}


def publish_image(args):
    if args.identity == "-" or not args.identity.strip():
        raise ValueError("A release requires a Developer ID Application signing identity")
    output = args.output.resolve()
    report_path = output.with_suffix(".json")
    if output.suffix.lower() != ".dmg" or output.exists() or report_path.exists():
        raise ValueError("Use a new .dmg output path with no existing release report")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".cell-release-", dir=output.parent) as directory:
        work = Path(directory).resolve()
        image = work / output.name
        report = create_image(args.source_zip.resolve(), args.sha256, image, args.identity,
                              args.keychain, args.version, work)
        command = ["/usr/bin/xcrun", "notarytool", "submit", image, "--wait", "--output-format", "json",
                   "--keychain-profile", args.notary_profile]
        if args.keychain:
            command.extend(("--keychain", args.keychain))
        submitted = json.loads(run(command, "Submit disk image for Apple notarization", capture=True))
        if submitted.get("status") != "Accepted" or not submitted.get("id"):
            raise ValueError(f"Apple notarization status {submitted.get('status')} for submission {submitted.get('id')}")
        run(["/usr/bin/xcrun", "stapler", "staple", image], "Staple the accepted notarization")
        image_sha = digest(image.read_bytes())
        _, verified = stage_image(image, image_sha, args.sha256, work / "verified")
        report.update(verified, notarization_id=submitted["id"], notarization_status=submitted["status"])
        # Publish only the image that passed verification and never replace a previous release.
        release_report = work / report_path.name
        write_json(release_report, report)
        os.link(image, output)
        try:
            os.link(release_report, report_path)
        except OSError:
            output.unlink()
            raise
        print(f"{output}  SHA-256 {image_sha}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_zip", type=Path)
    parser.add_argument("--sha256", required=True, help="Expected SHA-256 of the original unsigned ZIP")
    parser.add_argument("--identity", required=True, help="Developer ID Application identity name or hash")
    parser.add_argument("--keychain", help="Keychain containing the signing identity and notary profile")
    parser.add_argument("--notary-profile", required=True, help="Stored xcrun notarytool keychain profile")
    parser.add_argument("--version", required=True, help="Three-part numeric bundle version")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("Run Developer ID signing and notarization on macOS")
    try:
        publish_image(args)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, zipfile.BadZipFile) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
