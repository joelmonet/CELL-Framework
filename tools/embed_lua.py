#!/usr/bin/env python3
"""Lower CELL's numeric Lua plug-in profile to the existing JSFX processor."""

import argparse
from pathlib import Path
import re

IDENTIFIER = r"[A-Za-z_][A-Za-z_0-9]*"
NUMBER = r"(?:0[xX][0-9A-Fa-f]+|(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)"
TOKEN = re.compile(rf"--[^\n]*|{IDENTIFIER}|{NUMBER}|==|~=|[<>]=|\S")
DIRECTIVE = re.compile(r"^\s*--\s*@(slider|state|memory)\s+(.+?)\s*$")
RESERVED = set("and break do else elseif end false for function goto if in local nil not or repeat return then true until while".split())
HOOKS = {"init": "@init", "process_block": "@block", "process_sample": "@sample"}
BINARY = {
    "or": (1, "||"), "and": (2, "&&"),
    "==": (3, "=="), "~=": (3, "!="), "<": (3, "<"), ">": (3, ">"),
    "<=": (3, "<="), ">=": (3, ">="), "&": (4, "&"),
    "+": (5, "+"), "-": (5, "-"), "*": (6, "*"), "/": (6, "/"),
}
MATH = {"math.floor": ("floor", 1), "math.ceil": ("ceil", 1), "math.abs": ("abs", 1),
        "math.min": ("min", 2), "math.max": ("max", 2)}
MIDI_BUFFER = 1024


def private(name):
    # EEL2 folds identifier case. The spelling encoded here preserves Lua names.
    return "lua_" + name.encode("ascii").hex()


class Compiler:
    def __init__(self, source):
        self.tokens = [(m.group(), lineno) for lineno, line in enumerate(source.splitlines(), 1)
                       for m in TOKEN.finditer(line) if not m.group().startswith("--")]
        self.tokens.append(("<end>", source.count("\n") + 1))
        self.position = 0
        self.memory = {}
        self.sliders = []
        self.state = []
        self.next_address = MIDI_BUFFER
        self.uses_buffer = False
        for lineno, line in enumerate(source.splitlines(), 1):
            directive = DIRECTIVE.fullmatch(line)
            if not directive:
                continue
            kind, value = directive.groups()
            if kind == "slider":
                self.sliders.append("slider" + value)
                continue
            parts = value.split()
            if kind == "state" and len(parts) == 1 and self.identifier(parts[0]):
                field = parts[0]
                if field not in self.state and field not in self.memory and not re.fullmatch(r"slider\d+", field):
                    self.state.append(field)
                    continue
            if kind == "memory" and len(parts) == 2 and self.identifier(parts[0]) and re.fullmatch(r"[1-9][0-9]{0,3}", parts[1]):
                field, size = parts[0], int(parts[1])
                if field not in self.state and field not in self.memory and not re.fullmatch(r"slider\d+", field) and self.next_address + size <= 4096:
                    self.memory[field] = (self.next_address, size)
                    self.next_address += size
                    continue
            raise ValueError(f"line {lineno}: invalid or duplicate @{kind} declaration")

    @staticmethod
    def identifier(name):
        return len(name) <= 45 and re.fullmatch(IDENTIFIER, name) and name not in RESERVED

    def peek(self):
        return self.tokens[self.position][0]

    def fail(self, message):
        token, line = self.tokens[self.position]
        raise ValueError(f"line {line}: {message} near {token!r}")

    def take(self, token=None):
        value = self.peek()
        if value == "<end>" or token is not None and token != value:
            self.fail(f"expected {token or 'a token'}")
        self.position += 1
        return value

    def name(self):
        if not self.identifier(self.peek()):
            self.fail("expected a variable or function name")
        name = self.take()
        if self.peek() == ".":
            self.take()
            if not self.identifier(self.peek()):
                self.fail("expected a host field name")
            name += "." + self.take()
        return name

    def address(self, name, write=False):
        if name in self.memory or name == "midi.buffer":
            if name == "midi.buffer":
                self.uses_buffer = True
                base, length = "lua_midi_buffer", MIDI_BUFFER
            else:
                base, (_, length) = private(name), self.memory[name]
            self.take("[")
            index = self.expression()
            self.take("]")
            if re.fullmatch(r"\d+", index):
                if int(index) >= length:
                    self.fail(f"{name} index exceeds its declared length")
            else:
                index = f"max(0, min({length - 1}, floor({index})))"
            return f"{base}[{index}]"
        if name in {"audio.left", "audio.right", "midi.offset", "sample_rate", "block_frames"}:
            if write and name in {"sample_rate", "block_frames"}:
                self.fail("host timing values are read-only")
            return {"audio.left": "spl0", "audio.right": "spl1", "midi.offset": "lua_midi_offset",
                    "sample_rate": "srate", "block_frames": "samplesblock"}[name]
        if re.fullmatch(r"slider\d+", name):
            if write:
                self.fail("plug-in sliders are read-only")
            if not any(slider.startswith(name + ":") for slider in self.sliders):
                self.fail("slider has no declaration")
            return name
        if "." in name:
            self.fail(f"unknown host field {name}")
        return private(name)

    def expression(self, condition=False):
        text, is_condition = self.binary()
        if is_condition != condition:
            self.fail("expected a comparison" if condition else "expected a numeric expression")
        return text

    def binary(self, precedence=1):
        left, logical = self.atom()
        while self.peek() in BINARY and BINARY[self.peek()][0] >= precedence:
            op = self.take()
            level, native = BINARY[op]
            right, right_logical = self.binary(level + 1)
            joins_conditions = op in {"and", "or"}
            if logical != joins_conditions or right_logical != joins_conditions:
                self.fail("operator has incompatible operands")
            left, logical = f"({left} {native} {right})", level <= 3
        return left, logical

    def atom(self):
        token = self.peek()
        if token in {"-", "not"}:
            self.take()
            text, logical = self.atom()
            if logical != (token == "not"):
                self.fail("unary operator has an incompatible operand")
            return (f"(!{text})" if logical else f"(-{text})"), logical
        if token == "(":
            self.take()
            value = self.binary()
            self.take(")")
            return value
        if re.fullmatch(NUMBER, token):
            self.take()
            return (str(int(token, 16)) if token.lower().startswith("0x") else token), False
        name = self.name()
        if name == "midi.receive_buffer":
            self.take("(")
            self.take(")")
            self.uses_buffer = True
            return f"midirecv_buf(lua_midi_offset, lua_midi_buffer, {MIDI_BUFFER})", False
        if name in MATH:
            native, arity = MATH[name]
            self.take("(")
            arguments = [self.expression()]
            if arity == 2:
                self.take(",")
                arguments.append(self.expression())
            self.take(")")
            return f"{native}({', '.join(arguments)})", False
        return self.address(name), False

    def statements(self, depth=0):
        if depth > 32:
            self.fail("control flow exceeds 32 nested blocks")
        result = []
        while self.peek() not in {"else", "end"}:
            if self.peek() in {"if", "while"}:
                kind = self.take()
                condition = self.expression(condition=True)
                self.take("then" if kind == "if" else "do")
                body = self.statements(depth + 1)
                if kind == "while":
                    text = f"while ({condition}) (\n{body}\n)"
                else:
                    text = f"{condition} ? (\n{body}\n)"
                    if self.peek() == "else":
                        self.take()
                        text += f" : (\n{self.statements(depth + 1)}\n)"
                self.take("end")
                result.append(text)
            else:
                name = self.name()
                if name == "midi.send_buffer":
                    self.take("(")
                    length = self.expression()
                    self.take(")")
                    self.uses_buffer = True
                    result.append(f"lua_midi_length = {length};\n"
                                  f"lua_midi_length > 0 && lua_midi_length <= {MIDI_BUFFER} ? "
                                  "midisend_buf(lua_midi_offset, lua_midi_buffer, lua_midi_length)")
                else:
                    destination = self.address(name, write=True)
                    self.take("=")
                    result.append(f"{destination} = {self.expression()}")
            if self.peek() == ";":
                self.take()
        return "\n".join("  " + line + ";" for line in result) or "  0;"

    def compile(self):
        hooks = {}
        while self.peek() != "<end>":
            self.take("function")
            name = self.name()
            if name not in HOOKS or name in hooks:
                self.fail(f"unsupported or duplicate hook {name}")
            self.take("(")
            self.take(")")
            hooks[name] = self.statements()
            self.take("end")
        if "process_sample" not in hooks:
            self.fail("a plug-in needs function process_sample()")

        init = []
        if self.uses_buffer:
            init.extend(("lua_midi_buffer = 0;", f"lua_midi_buffer[{MIDI_BUFFER - 1}] = 0;"))
        init.extend(f"{private(name)} = {offset};" for name, (offset, _) in self.memory.items())
        if self.memory:
            last = private(next(reversed(self.memory)))
            index = next(reversed(self.memory.values()))[1] - 1
            init.append(f"{last}[{index}] = {last}[{index}];")
        init.append(hooks.pop("init", ""))
        output = ["// Generated by embed_lua.py", "desc: CELL Lua effect", *self.sliders, "@init", *init]
        for name, hook in hooks.items():
            output.extend((HOOKS[name], hook))
        if self.state or self.memory:
            output.append("@serialize")
            output.extend(f"file_var(0, {private(name)});" for name in self.state)
            output.extend(f"file_mem(0, {private(name)}, {length});" for name, (_, length) in self.memory.items())
        return "\n".join(output) + "\n"


def compile_lua(source):
    try:
        return Compiler(source).compile()
    except RecursionError as error:
        raise ValueError("expression nesting exceeds the Lua plug-in profile") from error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        raw = args.source.read_bytes()
        if len(raw) > 65536 or b"\0" in raw:
            raise ValueError("expected up to 64 KiB of Lua source without NULs")
        translated = compile_lua(raw.decode("utf-8-sig"))
        if not args.output.exists() or args.output.read_text(encoding="utf-8") != translated:
            args.output.write_text(translated, encoding="utf-8")
    except (ValueError, OSError) as error:
        parser.exit(1, f"{args.source}: {error}\n")


if __name__ == "__main__":
    main()
