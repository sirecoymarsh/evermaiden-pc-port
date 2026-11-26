"""Common codeX archive layout. The game supplies the executable, scripts and artwork."""
from pathlib import Path
import struct
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "lib"))
from gsc_codec import parse_gsc, rebuild_gsc
from xfl_tool import parse_archive

PC_EXE_HASH = "f3c616234b73f6c3e2db44ea95592a37ac90c1ed197b324523f526f902d558e2"
PC_SCR_HASH = "72c2a496b4ebc65895430199d0d4a7d6ce53cac06a29aea58b3206ca2774996b"


def archive_items(path):
    raw = path.read_bytes()
    return [(e.raw_name, raw[e.absolute_offset:e.absolute_offset + e.size])
            for e in parse_archive(path).entries]


def xfl_image(items):
    directory = bytearray()
    contents = bytearray()
    for raw_name, payload in items:
        if len(raw_name) != 32:
            raise ValueError("Invalid XFL name field.")
        directory.extend(raw_name + struct.pack("<II", len(contents), len(payload)))
        contents.extend(payload)
    return b"LB\x01\0" + struct.pack("<II", len(directory), len(items)) + directory + contents
