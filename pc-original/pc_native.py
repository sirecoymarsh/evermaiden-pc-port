"""Build native CP949 GSC text and a process-local Korean Windows font configuration."""
from __future__ import annotations

import hashlib
import json
import struct
from collections import Counter
from pc_format import HERE, PC_EXE_HASH, PC_SCR_HASH, parse_archive, parse_gsc, rebuild_gsc, xfl_image

# Rows containing actual Japanese rather than outline-encoded Korean.
# The two engine annotations remain Japanese. The original "read all CG" control
# contains a Japanese character with no CP949 representation.
SYSTEM_KOREAN = {
    ("0201.gsc", 4): ("ＣＧを全て既読にしますか？", "모든 CG를 감상한 것으로 표시할까요?"),
    ("0201.gsc", 5): ("はい", "예"),
    ("0201.gsc", 6): ("いいえ", "아니요"),
    ("0301.gsc", 6): ("いいえ", "아니요"),
}
ENGINE_NOTES = {("1000.gsc", 1), ("1000.gsc", 182)}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def convert_text(raw, key, mapping):
    old = raw.decode("cp932")
    if key in SYSTEM_KOREAN:
        expected, converted = SYSTEM_KOREAN[key]
        if old != expected:
            raise ValueError(f"Unexpected system text at {key}")
    elif key in ENGINE_NOTES:
        converted = old
    else:
        converted = "".join(mapping[ord(ch)] if ord(ch) > 127 else ch for ch in old)
    # Japanese U+30FB is unavailable in CP949; the Korean middle dot is U+00B7.
    converted = converted.replace("・", "·")
    encoded = converted.encode("cp949")
    if encoded.decode("cp949") != converted:
        raise ValueError(f"Non-reversible native encoding at {key}")
    return encoded, converted


def native_scripts(path):
    source = path.read_bytes()
    if digest(source) != PC_SCR_HASH:
        raise ValueError("지원하는 PC 한글판 scr.xfl과 일치하지 않습니다.")
    archive = parse_archive(path)
    lut = json.loads((HERE / "font-map.json").read_bytes())["codepoints"]
    mapping = {int(key, 16): chr(int(value, 16)) for key, value in lut.items()}
    originals, converted = [], []
    counts = Counter()
    for entry in archive.entries:
        payload = source[entry.absolute_offset:entry.absolute_offset + entry.size]
        originals.append((entry.raw_name, payload))
        parsed = parse_gsc(payload)
        if rebuild_gsc(parsed, parsed.strings) != payload:
            raise ValueError(f"Unstable input GSC at {entry.name}")
        new = []
        for index, raw in enumerate(parsed.strings):
            encoded, text = convert_text(raw, (entry.name, index), mapping)
            new.append(encoded)
            counts["string_slots"] += 1
            if any("가" <= ch <= "힣" for ch in text):
                counts["hangul_slots"] += 1
                counts["hangul_syllables"] += sum("가" <= ch <= "힣" for ch in text)
        output = rebuild_gsc(parsed, tuple(new))
        check = parse_gsc(output)
        if (check.command != parsed.command or check.trailing != parsed.trailing
                or check.strings != tuple(new) or check.header[1:4] != parsed.header[1:4]
                or check.header[5:] != parsed.header[5:]):
            raise ValueError(f"Unexpected GSC change at {entry.name}")
        if payload != output:
            counts["converted_scripts"] += 1
        converted.append((entry.raw_name, output))
    if xfl_image(originals) != source:
        raise ValueError("Original archive round trip failed.")
    counts["scripts"] = len(converted)
    return converted, dict(counts)


def native_executable(path):
    data = path.read_bytes()
    if digest(data) != PC_EXE_HASH:
        raise ValueError("지원하는 원작 PC 한글 실행 파일과 일치하지 않습니다.")
    result = bytearray(data)
    changes = []

    def replace(offset, old, new, purpose):
        if len(old) != len(new) or data[offset:offset + len(old)] != old:
            raise ValueError(f"Unsupported PE layout at {offset:#x}: {purpose}")
        result[offset:offset + len(old)] = new
        changes.append((offset, len(new), purpose))

    for offset in (0xC7FF0, 0xE93C0):
        replace(offset, b"GyeonggiTSE".ljust(14, b"\0"), b"Malgun Gothic\0", "default Hangul family")
    replace(0xCC0D8, "ＭＳ 明朝".encode("cp932"), b"Batang".ljust(9, b"\0"), "secondary Hangul family")
    # These VAs are the charset argument of the title's actual CreateFontA
    # calls, including the three functions that cache the imported pointer.
    text_va_to_raw = 0x400C00
    for va in (0x40AA1E, 0x46056E, 0x4675A2, 0x4679DB, 0x46D738, 0x46D768,
               0x46DA28, 0x46DA58, 0x46DD67, 0x46E079, 0x46E2F3, 0x46E4EB, 0x46E51B):
        replace(va - text_va_to_raw, b"\x68\x80\0\0\0", b"\x68\x81\0\0\0", "GDI HANGUL_CHARSET")
    for va, field in ((0x45F78F, 0xCB), (0x4602B7, 0xD7)):
        replace(va - text_va_to_raw, bytes([0xC6, 0x45, field, 0x80]),
                bytes([0xC6, 0x45, field, 0x81]), "enumerate Korean font families")

    # A Windows 11 Fusion manifest sets GetACP / IsDBCSLeadByteEx(CP_ACP) to
    # Korean for this process. Preserve the original asInvoker privilege level.
    manifest = (
        '<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0" '
        'xmlns:t="urn:schemas-microsoft-com:asm.v3" '
        'xmlns:p="http://schemas.microsoft.com/SMI/2019/WindowsSettings">'
        '<t:trustInfo><t:security><t:requestedPrivileges>'
        '<t:requestedExecutionLevel level="asInvoker" uiAccess="false"/>'
        '</t:requestedPrivileges></t:security></t:trustInfo>'
        '<t:application><t:windowsSettings><p:activeCodePage>ko-KR</p:activeCodePage>'
        '</t:windowsSettings></t:application></assembly>').encode("ascii")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    rsrc = next(table + 40*i for i in range(struct.unpack_from("<H", data, pe + 6)[0])
                if data[table+40*i:table+40*i+8].rstrip(b"\0") == b".rsrc")
    virtual_size, rva, raw_size, start = struct.unpack_from("<IIII", data, rsrc + 8)
    needle = struct.pack("<II", 0x144018, 381)
    directory = data.index(needle, start, start + raw_size)
    manifest_start = start + 0x144018 - rva
    old = data[manifest_start:manifest_start + len(manifest)]
    if (not old.startswith(b"<?xml") or old[381:] != bytes(len(manifest) - 381)
            or manifest_start + 381 != start + virtual_size or manifest_start + len(manifest) > start + raw_size):
        raise ValueError("Unexpected manifest boundary.")
    replace(manifest_start, old, manifest, "ko-KR application manifest")
    replace(directory + 4, struct.pack("<I", 381), struct.pack("<I", len(manifest)), "manifest length")
    replace(rsrc + 8, struct.pack("<I", virtual_size),
            struct.pack("<I", virtual_size + len(manifest) - 381), "used resource bytes")
    return bytes(result), changes
