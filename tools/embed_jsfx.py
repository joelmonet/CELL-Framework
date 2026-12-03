#!/usr/bin/env python3
"""Generate the source and host metadata for a portable JSFX processor."""

import argparse
import json
import math
from pathlib import Path
import subprocess
import re
import sys
import tempfile


NUMBER = r"[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?"
SLIDER = re.compile(
    rf"slider(\d+):\s*(?:[A-Za-z_][A-Za-z_0-9]*\s*=\s*)?({NUMBER})\s*"
    rf"<\s*({NUMBER})\s*,\s*({NUMBER})\s*,\s*({NUMBER})\s*(?:\{{([^}}]*)\}}\s*)?>\s*(.+)"
)
TOKENS = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"([^"\\]|\\.)*"|[A-Za-z_][A-Za-z_0-9]*')
SERIALIZER_FUNCTIONS = {"file_avail", "file_var", "file_mem"}
MIDI_INPUT = {"midirecv", "midirecv_buf"}
MIDI_OUTPUT = {"midisend", "midisend_buf"}
MIDI_FUNCTIONS = MIDI_INPUT | MIDI_OUTPUT
SYSEX_FUNCTIONS = {"midirecv_buf", "midisend_buf"}
SECTION = re.compile(r"(?m)^[ \t]*(@[^ \t\r\n]+)[^\r\n]*")
UNSUPPORTED = re.compile(
    r"(?:gmem|_global|reg[0-9]+|file_.*|gfx_.*|midi(?:send|recv|syx).*|ext_midi_bus|midi_bus|"
    r"pdc_.*|slider_(?:automate|change|show)|slider_next_chg|freembuf|"
    r"printf|fopen|time_precise|time)", re.IGNORECASE
)


def parse(source, resolve_import, *, library=False):
    text = source.decode("utf-8-sig").replace("\r\n", "\n").replace("\r", "\n")
    if "\0" in text:
        raise ValueError("JSFX source contains a NUL byte")
    pins = {"in_pin": [], "out_pin": []}
    sliders = {}
    sections = set()
    lines = text.splitlines(keepends=True)
    for index, raw_line in enumerate(lines):
        line_number = index + 1
        line = raw_line.strip(" \t\r\n")
        if line.startswith("@"):
            section = line.split()[0]
            if section not in {"@init", "@slider", "@block", "@sample", "@serialize"}:
                raise ValueError(f"line {line_number}: {section} is outside the portable DSP profile")
            if section in sections:
                raise ValueError(f"line {line_number}: duplicate {section}")
            sections.add(section)
        if sections:
            continue
        key, _, value = line.partition(":")
        if key in pins:
            pins[key].append(value.strip())
        if re.match(r"import(?:[ \t]|$)", line):
            name = line[len("import"):].strip()
            lines[index] = f"import {resolve_import(name, line_number)}\n"
            continue
        if (re.match(r"filename\s*:", line) or key == "options" and re.search(r"\bgmem\b", value)):
            raise ValueError(f"line {line_number}: external files and REAPER shared memory are unsupported")
        if library and (key in pins or re.match(r"slider\d", line)):
            raise ValueError(f"line {line_number}: declare host-facing pins and sliders in the main script")
        if not re.match(r"slider\d", line):
            continue
        match = SLIDER.fullmatch(line)
        if not match:
            raise ValueError(f"line {line_number}: expected a numeric slider with a default, bounds, and step")
        index, default, minimum, maximum, step, labels, name = match.groups()
        index = int(index)
        default, minimum, maximum, step = map(float, (default, minimum, maximum, step))
        if (index in sliders or not 1 <= index <= 64
                or not all(map(math.isfinite, (default, minimum, maximum, step, maximum - minimum)))
                or not minimum < maximum or not minimum <= default <= maximum or step < 0
                or step > 0 and not math.isfinite((maximum - minimum) / step)
                or name.startswith("-")):
            raise ValueError(f"line {line_number}: invalid, hidden, or duplicate slider")
        choices = tuple(label.strip() for label in labels.split(",")) if labels is not None else ()
        if choices and (step != 1 or not minimum.is_integer()
                        or maximum - minimum + 1 != len(choices)
                        or not default.is_integer()
                        or any(not label or len(label.encode()) > 4096 for label in choices)):
            raise ValueError(f"line {line_number}: choices require one label per integer slider value")
        sliders[index] = (name, default, minimum, maximum, step, choices)

    if not library and "@sample" not in sections:
        raise ValueError("a portable audio effect requires @sample")
    inputs, outputs = pins.values()
    if inputs or outputs:
        if (len(inputs) != len(outputs) or len(inputs) not in (1, 2)
                or any(pin.lower() in ("", "none") for pin in inputs + outputs)):
            raise ValueError("explicit pins must describe a matching mono or stereo input and output")
    midi = set()
    boundaries = list(SECTION.finditer(text))
    for i, section in enumerate(boundaries):
        end = boundaries[i + 1].start() if i + 1 < len(boundaries) else len(text)
        body = text[section.end():end]
        for token in TOKENS.finditer(body):
            if not UNSUPPORTED.fullmatch(token[0]):
                continue
            name = token[0].lower()
            if section[1] != "@serialize" and name in MIDI_FUNCTIONS and re.match(r"\s*\(", body[token.end():]):
                midi.add(name)
                continue
            if (section[1] == "@serialize" and name in SERIALIZER_FUNCTIONS
                    and re.match(r"\s*\(\s*0\s*[,)]", body[token.end():])):
                continue
            raise ValueError(f"{token[0]} is outside the portable DSP profile")
    return ("".join(lines).encode("utf-8"), inputs or ["Left input", "Right input"],
            outputs or ["Left output", "Right output"], sorted(sliders.items()), "@serialize" in sections, midi)


def cpp(text):
    return '"' + "".join(f"\\x{byte:02x}" for byte in text.encode("utf-8")) + '"'


def header(sources, channels, sliders, has_serialize, midi, options):
    result = ["// Generated by embed_jsfx.py", "#pragma once", "namespace cell::jsfx::embedded {",
              "struct SourceFile { const char* name; std::span<const unsigned char> bytes; };",
              f"inline constexpr bool hasSerialize = {str(has_serialize).lower()};",
              f"inline constexpr bool acceptsMidi = {str(bool(MIDI_INPUT & midi)).lower()};",
              f"inline constexpr bool producesMidi = {str(bool(MIDI_OUTPUT & midi)).lower()};",
              f"inline constexpr bool acceptsSysEx = {str('midirecv_buf' in midi).lower()};",
              f"inline constexpr bool supportsSysEx = {str(bool(SYSEX_FUNCTIONS & midi)).lower()};"]
    for index, source in enumerate(sources.values()):
        result.append(f"inline constexpr unsigned char source_{index}[] = {{")
        # Keep a valid C++ array for a library with empty source.
        data = source or b"\0"
        result.extend("    " + ", ".join(f"0x{byte:02x}" for byte in data[i:i + 20]) + ","
                      for i in range(0, len(data), 20))
        result.append("};")
    result.append(f"inline constexpr std::array<SourceFile, {len(sources)}> sources{{{{")
    for index, (name, source) in enumerate(sources.items()):
        result.append(f'    {{"{name}", std::span(source_{index}).first({len(source)})}},')
    result.extend(["}};", f"inline const std::array<Parameter, {len(sliders)}> parameters{{{{"])
    for index, (name, default, minimum, maximum, step, choices) in sliders:
        names = ", ".join(map(cpp, choices))
        result.append(f'    {{{index}, "slider{index}", {cpp(name)}, "", '
                      f"{minimum!r}, {maximum!r}, {default!r}, {step!r}, 1, true, false, {{{names}}}}},")
    result.extend(["}};", "inline const PluginDescriptor descriptor{",
                   f"    {cpp(options.id)}, {cpp(options.name)}, {cpp(options.vendor)}, {cpp(options.version)},",
                   f"    {channels}, parameters, {'true' if channels == 1 else 'false'},",
                   "    1000, 620, false, acceptsMidi, {}, producesMidi, supportsSysEx",
                   "};", "}"])
    return "\n".join(result) + "\n"


def turtle(inputs, outputs, sliders, options):
    ports = []
    for direction, pins in (("Input", inputs), ("Output", outputs)):
        for channel, name in enumerate(pins, 1):
            ports.append(f'    [ a lv2:{direction}Port, lv2:AudioPort ; lv2:index {len(ports)} ; '
                         f'lv2:symbol "{direction.lower()}_{channel}" ; lv2:name {json.dumps(name, ensure_ascii=False)} ]')
    for index, (name, default, minimum, maximum, step, choices) in sliders:
        fields = []
        if step == 1 and minimum.is_integer() and maximum.is_integer():
            fields.append("lv2:portProperty lv2:integer")
        if choices:
            fields.append("lv2:portProperty lv2:enumeration")
            fields.extend(f"lv2:scalePoint [ rdfs:label {json.dumps(label, ensure_ascii=False)} ; rdf:value {int(minimum) + offset} ]"
                          for offset, label in enumerate(choices))
        metadata = "".join(f" ;\n      {field}" for field in fields)
        ports.append(f"    [ a lv2:InputPort, lv2:ControlPort ; lv2:index {len(ports)} ; "
                     f'lv2:symbol "slider{index}" ; lv2:name {json.dumps(name, ensure_ascii=False)} ;\n'
                     f"      lv2:minimum {minimum!r} ; lv2:maximum {maximum!r} ; lv2:default {default!r}{metadata} ]")
    return ("@prefix lv2: <http://lv2plug.in/ns/lv2core#> .\n"
            "@prefix doap: <http://usefulinc.com/ns/doap#> .\n"
            "@prefix rdf: <http://www.w3.org/1999/02/22-rdf-syntax-ns#> .\n"
            "@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n\n"
            f"<{options.lv2_uri}> a lv2:Plugin ;\n"
            f"    doap:name {json.dumps(options.name, ensure_ascii=False)} ;\n"
            "    lv2:port\n" + ",\n".join(ports) + " .\n")


def collect_sources(script, root):
    """Resolve imports at configure time and give each source a stable staging name."""
    names = {}
    sources = {}
    active = set()
    total = 0
    entry_metadata = None
    has_serialize = False
    midi = set()

    def visit(path, depth):
        nonlocal total, entry_metadata, has_serialize
        if path in active:
            raise ValueError(f"cyclic import of {path.relative_to(root)}")
        if depth > 32:
            raise ValueError("JSFX import nesting exceeds 32 levels")
        if path in names:
            return names[path]
        if len(names) == 64:
            raise ValueError("JSFX source bundle exceeds 64 files")
        name = f"import-{len(names)}.jsfx-inc" if depth else "processor.jsfx"
        names[path] = name
        sources[name] = b""
        active.add(path)

        def resolve_import(import_name, line):
            if (not import_name or import_name.startswith("/") or
                    any(c in import_name for c in '\\:*?"<>|\0') or
                    any(ord(c) < 32 for c in import_name)):
                raise ValueError(f"line {line}: import must use a local relative path")
            # The requesting file's directory has priority over the specified root.
            for directory in (path.parent, root):
                candidate = directory
                for part in Path(import_name).parts:
                    if part == "..":
                        if candidate == root:
                            raise ValueError(f"line {line}: import leaves the source root: {import_name}")
                        candidate = candidate.parent
                    else:
                        candidate = candidate / part
                        if candidate.is_symlink():
                            raise ValueError(f"line {line}: symbolic link in import: {import_name}")
                if candidate.is_file():
                    return visit(candidate, depth + 1)
            raise ValueError(f"line {line}: missing import: {import_name}")

        try:
            with path.open("rb") as file:
                raw = file.read(1024 * 1024 + 1)
            total += len(raw)
            if total > 1024 * 1024:
                raise ValueError("JSFX source bundle exceeds 1 MiB")
            source, inputs, outputs, sliders, serializes, calls = parse(raw, resolve_import, library=depth > 0)
        except (OSError, ValueError) as error:
            raise ValueError(f"{path.relative_to(root)}: {error}") from error
        sources[name] = source
        has_serialize |= serializes
        midi.update(calls)
        active.remove(path)
        if not depth:
            entry_metadata = inputs, outputs, sliders
        return name

    visit(script, 0)
    return sources, names, (*entry_metadata, has_serialize, midi)


def validate_sources(sources, names, validator):
    with tempfile.TemporaryDirectory(prefix="cell-jsfx-validate-") as directory:
        root = Path(directory)
        for name, source in sources.items():
            (root / name).write_bytes(source)
        result = subprocess.run([validator, "--no-gfx", str(root / "processor.jsfx")],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if result.returncode:
            diagnostics = result.stdout
            for path, name in names.items():
                diagnostics = diagnostics.replace(str(root / name), str(path))
                diagnostics = diagnostics.replace(f"{name}:", f"{path}:")
            raise ValueError(f"JSFX validation failed ({result.returncode}):\n{diagnostics}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("script", type=Path)
    parser.add_argument("output", type=Path)
    for field in ("id", "name", "vendor", "version"):
        parser.add_argument(f"--{field}", required=True)
    parser.add_argument("--lv2-uri")
    parser.add_argument("--import-root", type=Path)
    parser.add_argument("--validator")
    options = parser.parse_args()
    try:
        script = options.script.resolve(strict=True)
        root = options.import_root.resolve(strict=True) if options.import_root else script.parent
        if not root.is_dir() or not script.is_file():
            raise ValueError("a JSFX file and an import root directory are required")
        script.relative_to(root)
        sources, names, (inputs, outputs, sliders, has_serialize, midi) = collect_sources(script, root)
        if options.validator:
            validate_sources(sources, names, options.validator)
        options.output.mkdir(parents=True, exist_ok=True)
        files = {"cell_jsfx_source.hpp": header(sources, len(inputs), sliders, has_serialize, midi, options),
                 "dependencies.txt": "".join(f"{path.as_posix()}\n" for path in names),
                 "midi.txt": "".join(f"{name}\n" for name in sorted(midi))}
        if options.lv2_uri:
            if midi:
                raise ValueError("The CELL LV2 adapter currently exposes audio and control ports")
            files["plugin.ttl"] = turtle(inputs, outputs, sliders, options)
        for name, content in files.items():
            path = options.output / name
            data = content.encode("utf-8")
            if not path.exists() or path.read_bytes() != data:
                path.write_bytes(data)
    except (OSError, ValueError) as error:
        print(f"{options.script}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
