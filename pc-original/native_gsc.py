"""Small assembler for the documented codeX RScript operations needed by added PC scenes."""
from __future__ import annotations

import struct

from pc_format import parse_gsc, rebuild_gsc


class Scene:
    def __init__(self, encode=None):
        self.code = bytearray()
        self.strings = [b""]
        self.indices = {b"": 0}
        self.encode = encode or (lambda text: text.encode("cp949"))

    def string(self, value):
        raw = self.encode(value) if isinstance(value, str) else value
        if b"\0" in raw:
            raise ValueError("NUL in GSC string.")
        if raw not in self.indices:
            self.indices[raw] = len(self.strings)
            self.strings.append(raw)
        return self.indices[raw]

    @classmethod
    def with_pc_layout(cls, hub, encode=None):
        scene = cls(encode)
        if struct.unpack_from("<Hh", hub.command, 2298) not in ((0x0E, 2), (0x0E, 3)):
            raise ValueError("Unknown original PC append layout.")
        # The PC game uses this setup for ordinary dialogue and the append mode.
        # Existing string indices in the setup refer to its bank directory names.
        scene.code.extend(hub.command[:2256])
        scene.strings = list(hub.strings[:51])
        scene.indices = {raw: i for i, raw in enumerate(scene.strings)}
        scene.indices[b""] = 0
        return scene

    def op(self, opcode, *values):
        self.code.extend(struct.pack("<H" + "i" * len(values), opcode, *values))

    def message(self, who, text, voice=0):
        self.op(0x51, 0, voice, 0, 0, self.string(who), self.string(text), 1)

    def append(self, text):
        self.op(0x52, 0, 0, 0, 0, self.string(text), 1)

    def textbox(self, visible):
        self.op(0x1A)
        self.op(0x2A, 0, int(visible))
        self.op(0x1C, 1, 4, 4)

    def image(self, number, frames=8):
        self.op(0x1A)
        self.op(0x14, number, 0)
        self.op(0x1C, 1, frames, frames)

    def finish(self):
        code = bytearray(self.code)
        definition = bytearray()
        offsets = []
        for raw in self.strings:
            offsets.append(len(definition))
            definition.extend(raw + b"\0")
        directory = struct.pack("<" + "I"*len(offsets), *offsets)
        # The source game's simple callable GSCs have one empty entry in each
        # of the two symbol tables. Alignment is included in the trailing 15 bytes.
        tail = bytes(15)
        size = 36 + len(code) + len(directory) + len(definition) + len(tail)
        raw = (struct.pack("<9I", size, 36, len(code), len(directory), len(definition), 4, 1, 4, 1)
               + code + directory + definition + tail)
        check = parse_gsc(raw)
        if check.command != bytes(code) or check.strings != tuple(self.strings):
            raise ValueError("Generated GSC did not round trip.")
        return raw


def add_to_existing_append_menu(payload, menu_script, encode=None):
    parsed = parse_gsc(payload)
    code = bytearray(parsed.command)
    choice = 2298
    source_branch = 2382
    count, title = {7500:(2, "조각을 이어 붙인 꿈"), 7501:(3, "무지의 지")}[menu_script]
    branches = (2364, 2376, 2514 if count == 3 else 0, 0, 0)
    expected = struct.pack("<Hh14i", 14, count, 51, *branches, 52, 53, 54, 55, 56, 0, 0, 0)
    if (len(code) != 2514 + (count-2)*66 or code[choice:choice+60] != expected
            or code[source_branch:source_branch+8] != struct.pack("<Hhhh", 0x1800, 1, 2, 4400)
            or parsed.strings[52+count] != b""):
        raise ValueError("Unexpected PC append menu or occupied spare option.")
    struct.pack_into("<h", code, choice + 2, count+1)
    struct.pack_into("<i", code, choice + 8 + count*4, len(code))
    added = bytearray(code[source_branch:2448])
    struct.pack_into("<h", added, 6, menu_script)
    code.extend(added)
    slots = list(parsed.strings)
    slots[52+count] = encode(title) if encode else title.encode("cp949")
    unchanged_commands = rebuild_gsc(parsed, tuple(slots))
    header = list(struct.unpack_from("<9I", unchanged_commands))
    header[0] += len(added)
    header[2] = len(code)
    out = struct.pack("<9I", *header) + code + unchanged_commands[36 + len(parsed.command):]
    test = parse_gsc(out)
    if test.strings != tuple(slots) or test.command != code or test.trailing != parsed.trailing:
        raise ValueError("Append menu reconstruction failed.")
    return bytes(out)
