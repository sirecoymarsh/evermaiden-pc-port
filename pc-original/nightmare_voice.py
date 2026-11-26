"""Copy the Switch mini-scenario's voice cues into the matching PC message operands."""
import hashlib
import struct

from console_audio import Sounds, find_ffmpeg
from pc_format import parse_gsc
from switch_data import Script, native_line


def add_nightmare_voices(data, pc, assets, out, manifest, ffmpeg, *, inventory=False):
    scene = parse_gsc(data)
    if hashlib.sha256(scene.command).hexdigest() != manifest["pc_command_sha256"]:
        raise ValueError("《악몽과 구제》 PC 대본의 명령이 지원하는 판본과 다릅니다.")
    source = Script.from_bytes(assets.read("Script/scr5010.binu8"))
    lines = [args for _, command, args in source.calls() if command == 123]
    offsets = manifest["message_offsets"]
    if len(lines) != 109 or len(lines) != len(offsets):
        raise ValueError("《악몽과 구제》의 원본 문장 수가 다릅니다.")

    decoder = ffmpeg if inventory or callable(ffmpeg) else find_ffmpeg(ffmpeg)
    # This bank range is independent of the earlier novel's assigned voice IDs.
    sounds = Sounds(pc, assets, out, decoder, inventory, voice_range=range(9300, 9400))
    result = bytearray(data)
    for args, offset in zip(lines, offsets):
        opcode, _, old_voice, _, _, speaker, _, _ = struct.unpack_from("<H7i", scene.command, offset)
        voice, _ = native_line(args[-1])
        if opcode != 0x51 or old_voice or bool(scene.strings[speaker]) != bool(args[-2]) or bool(voice) != bool(args[-2]):
            raise ValueError("《악몽과 구제》의 PC 대사와 스위치 음성 행이 맞지 않습니다.")
        if voice:
            number = sounds.voice(voice)
            struct.pack_into("<i", result, scene.header_length + offset + 6, number)

    files = sorted(name for name, _ in sounds.jobs.values())
    if len(files) != 31 or set(sounds.jobs) != set(manifest["inputs"]) - {"Script/scr5010.binu8"}:
        raise ValueError("《악몽과 구제》 원본 음성 31개를 모두 연결하지 못했습니다.")
    if not inventory and any((out / name).exists() for name in files):
        raise ValueError("두 추가 시나리오의 음성 번호가 겹칩니다.")
    sounds.export()
    return bytes(result), files
