"""Build the Switch Rook extra as a fourth PC choice on either Korean encoding."""
import hashlib
import json
import zlib

from console_audio import Sounds, find_ffmpeg
from console_extras import compile_scene
from console_graphics import PictureBank
from native_gsc import Scene, add_to_existing_append_menu
from novel_target import KNOWLEDGE, MENU, replace_scenes
from pc_format import HERE, parse_archive, parse_gsc
from switch_data import Script, dat_rows


def add_knowledge(items, pc, assets, out, manifest, ffmpeg, encode, *, inventory=False):
    recipe = (HERE / "knowledge-text.bin").read_bytes()
    if hashlib.sha256(recipe).hexdigest() != manifest["text_recipe_sha256"]:
        raise ValueError("《무지의 지》의 한국어 번역 차분 해시가 다릅니다.")
    labels = json.loads(zlib.decompress(recipe))
    script = Script.from_bytes(assets.read("Script/scr4401.binu8"))
    source = next(data for name,data in items if name.rstrip(bytes(1)) == MENU.encode("ascii"))
    menu = add_to_existing_append_menu(source, 7501, encode)
    scene = Scene.with_pc_layout(parse_gsc(source), encode)
    taken = {int(e.name[:4]) for e in parse_archive(pc/"grpe.xfl").entries if e.name[:4].isdigit()}
    taken.update(int(p.stem) for p in (pc/"grpe").glob("*") if p.stem.isdecimal())
    graphics = PictureBank(assets,manifest["aliases"],taken,out,inventory=inventory,
                           still_range=range(9000,9200),motion_range=range(9200,9300))
    decoder = ffmpeg if inventory or callable(ffmpeg) else find_ffmpeg(ffmpeg)
    sounds = Sounds(pc,assets,out,decoder,inventory,voice_range=range(9400,9500))
    tracks = dat_rows(assets.read("Config/bgm.datu8"))
    counts = compile_scene(scene,script,labels,graphics,sounds,tracks)
    if counts["dialogue"] != 134 or counts["appended_lines"] != 1 or len(sounds.voice_map) != 51:
        raise ValueError("《무지의 지》 대사·이어 쓰기·음성 수가 다릅니다.")
    scene.op(0x10,0)
    media = sorted([f"grpe/{n:04d}.bmp" for n in graphics.numbers.values()] +
                   [name for name,channels in sounds.jobs.values()])
    if not inventory and media != manifest["media"]:
        raise ValueError("《무지의 지》의 그림 또는 음성 번호가 기존 PC 자료와 겹칩니다.")
    sounds.export()
    counts.update(pictures=len(graphics.numbers),native_pictures=sorted(graphics.native),
                  voices=len(sounds.voice_map),native_sound_effects=sorted(sounds.se_used))
    return replace_scenes(items,{MENU:menu, KNOWLEDGE:scene.finish()}), media, counts
