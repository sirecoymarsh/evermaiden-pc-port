"""Read the fixed NeXAS resources used by the original-PC extra scene converter."""
from __future__ import annotations

import re
import struct
from dataclasses import dataclass

VOICE = re.compile(r"^@v([0-9A-Za-z_]+)")
RUBY = re.compile(r"@r([^@]*)@([^@]*)@")


def dat_rows(data):
    count, = struct.unpack_from("<I", data)
    if not 0 < count <= 240:
        raise ValueError("Invalid DATU8 field count.")
    fields = struct.unpack_from("<" + "I" * count, data, 4)
    pos = (count + 1) * 4
    rows = []
    while pos < len(data):
        row = []
        for typ in fields:
            if typ in (1, 6):
                length, = struct.unpack_from("<I", data, pos)
                pos += 4
                raw = data[pos:pos + length]
                if len(raw) != length or not raw.endswith(b"\0") or b"\0" in raw[:-1]:
                    raise ValueError("Invalid DATU8 string.")
                value = raw[:-1].decode("utf-8")
                pos += length
            else:
                fmt = {2: "<i", 3: "B", 5: "<h"}[typ]
                value, = struct.unpack_from(fmt, data, pos)
                pos += struct.calcsize(fmt)
            row.append(value)
        rows.append(row)
    return rows


@dataclass(frozen=True)
class Script:
    code: list
    strings: list

    @classmethod
    def from_bytes(cls, data):
        if data[:9] != b"VER-1.00\0" or struct.unpack_from("<III", data, 9) != (1,0,0):
            raise ValueError("Unsupported Switch scenario layout.")
        count, = struct.unpack_from("<I", data, 21)
        at = 25 + count*8
        code = list(struct.iter_unpack("<Ii", data[25:at]))
        nstrings, = struct.unpack_from("<I", data, at)
        at += 4
        strings = []
        for _ in range(nstrings):
            size, = struct.unpack_from("<I", data, at)
            at += 4
            raw = data[at:at+size]
            if len(raw) != size or not raw.endswith(b"\0") or b"\0" in raw[:-1]:
                raise ValueError("Invalid Switch scenario string.")
            strings.append(raw[:-1].decode("utf-8"))
            at += size
        return cls(code, strings)

    def calls(self):
        args, value = [], None
        stack = []
        left = None
        for at, (kind, operand) in enumerate(self.code):
            if kind == 0:
                value = operand
            elif kind == 4 and operand == 0:
                stack.append(value)
            elif kind == 6 and operand == 1:
                left = stack.pop()
            elif kind == 11:
                value = left * value
            elif kind == 12:
                value = int(left / value)
            elif kind == 17:
                value = left | value
            elif kind == 5:
                if operand == 1:
                    args.append(self.strings[value] if 0 <= value < len(self.strings) else None)
                else:
                    args.append(value)
            elif kind == 7:
                argc = operand >> 16
                if len(args) != argc or stack:
                    raise ValueError(f"Incomplete arguments for call {operand & 65535} at {at}.")
                yield at, operand & 65535, args[-argc:] if argc else []
                args = []


def native_line(source):
    match = VOICE.match(source)
    voice = match.group(1).lower() if match else None
    text = source[match.end():] if match else source
    text = RUBY.sub(lambda m: "|" + m.group(1) + "[" + m.group(2) + "]", text)
    text = text.replace("@n", "^n").replace("・", "·")
    return voice, text
