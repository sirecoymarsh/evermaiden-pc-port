"""Build additional, callable RScript episodes inside the original PC append menu."""
from __future__ import annotations

import base64
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import zlib

from console_audio import Sounds,find_ffmpeg
from console_graphics import PictureBank,Stage
from native_gsc import Scene,add_to_existing_append_menu
from pc_format import HERE,parse_archive,parse_gsc
from switch_data import Script,dat_rows,native_line

DRAW = {147,280,282,286,287,365,373,374,378,384,401,443,444,445}
ADMIN = {85,88,90,100,101,104,108,110,132,133,32769,312}


def mask_string(original, value):
    key = hashlib.shake_256(original.encode("utf-8")).digest(len(value))
    return bytes(a^b for a,b in zip(value,key))


def field(source, recipe):
    if recipe is None:
        return source
    return mask_string(source,base64.b64decode(recipe, validate=True)).decode("utf-8")


def pc_chars(value):
    return value.replace("・","·").replace("ー","―")


def display(scene, speaker, line, voice, append=False):
    chunks = re.split(r"@(?:p|k)",pc_chars(line))
    if "@" in "".join(chunks):
        raise ValueError("Unsupported Switch dialogue control.")
    if append:
        scene.append(chunks[0])
    else:
        scene.message(pc_chars(speaker),chunks[0],voice)
    for chunk in chunks[1:]:
        if chunk:
            scene.append(chunk)


def frames(value):
    # The PC's blend/pause arguments are in display ticks. Use the native
    # short transition convention for a Switch 50-unit transition.
    return max(1,round(value/5)) if value else 0


def compile_scene(g, script, recipe, graphics, sounds, tracks):
    state = Stage()
    last_picture = None
    bgm = None
    visible = False
    counts = Counter()
    def show_picture(duration=0):
        nonlocal last_picture
        number = state.picture(graphics)
        if number != last_picture:
            g.image(number,frames(duration))
            last_picture = number
    def window(on):
        nonlocal visible
        if visible != on:
            g.textbox(on)
            visible = on
    for at,f,a in script.calls():
        if f in (110,133):
            break
        if f in DRAW:
            state.apply(f,a)
        elif f == 508:
            bgm = int(re.fullmatch(r"Track(\d+)",tracks[a[0]][0],re.I)[1])
            if f"track{bgm:02d}.wav" not in sounds.tracks:
                raise ValueError(f"Missing native BGM {bgm}")
            g.op(0x3C,bgm,0,0)
        elif f == 510:
            bgm = None
            g.op(0x3D,1,a[0])
        elif f == 123:
            show_picture()
            window(True)
            old_voice,_ = native_line(a[-1])
            name_mask,text_mask = recipe[str(at)]
            speaker = field(a[-2],name_mask)
            translated = field(a[-1],text_mask)
            voice, line = native_line(translated)
            if voice != old_voice:
                raise ValueError("Switch voice tag mismatch.")
            display(g,speaker,line,sounds.voice(voice))
            counts["dialogue"]+=1
        elif f == 126:
            text = field(a[0],recipe[str(at)][1])
            display(g,"",native_line(text)[1],0,append=True)
            counts["appended_lines"]+=1
        elif f == 128:
            continue
        elif f in (174,214,169):
            show_picture(a[0])
        elif f == 5:
            show_picture()
            g.op(0x0D,frames(a[0]))
        elif f == 116:
            show_picture()
            window(True)
        elif f == 117:
            window(False)
        elif f == 522:
            g.op(0x3E,a[0],sounds.se(a[1]))
            g.op(0x3F,a[0],999 if a[5] else 1,0,0)
        elif f == 524:
            for channel in (range(3) if a[0]<0 else (a[0],)):
                g.op(0x40,channel,a[1])
        elif f == 234:
            # Paired calls between identical voices in original PC scene 3170.
            kind = {(45,4,30,15,1):(2,0),(30,32,40,30,1):(1,2)}[tuple(a)]
            show_picture()
            g.op(0x17,*kind,0,0)
            counts["screen_shakes"]+=1
        elif f == 298:
            # Only the indicated actor moves. The ordinary pose remains in the
            # PC picture bank, and the dialogue window keeps its coordinates.
            slot,duration,direction,amplitude,interval,_,_ = a
            if direction!=16 or slot not in state.stands:
                raise ValueError("Unknown novel stand-motion cue.")
            show_picture()
            pose=state.stands[slot]
            rest=pose[2]
            for displacement in (amplitude,-amplitude,amplitude//2,0):
                pose[2]=rest+displacement
                pic=state.picture(graphics,motion=bool(displacement))
                g.image(pic,0)
                g.op(0x0D,frames(min(interval,duration//4)))
            counts["stand_shakes"]+=1
        elif f not in ADMIN:
            raise ValueError(f"지원하지 않는 시나리오 명령 {f} (위치 {at})")
    window(False)
    g.op(0x3D,1,100)
    for ch in range(3):
        g.op(0x40,ch,1)
    return dict(counts)


def add_extras(items,pc,assets,out,manifest,ffmpeg,*,inventory=False,encode=None):
    tools = None if inventory else ffmpeg if callable(ffmpeg) else find_ffmpeg(ffmpeg)
    source = {name.split(b"\0",1)[0].decode("ascii"):b for name,b in items}
    taken = {int(e.name[:4]) for e in parse_archive(pc/"grpe.xfl").entries if e.name[:4].isdigit()}
    taken.update(int(x.stem) for x in (pc/"grpe").glob("*") if x.stem.isdecimal())
    graphics = PictureBank(assets,manifest["aliases"],taken,out,inventory=inventory)
    sounds = Sounds(pc,assets,out,tools,inventory)
    tracks = dat_rows(assets.read("Config/bgm.datu8"))
    stats = {}
    recipes = json.loads(zlib.decompress((HERE/"extra-text.bin").read_bytes()))
    hub = parse_gsc(source["0501.gsc"])
    novel = Scene.with_pc_layout(hub,encode)
    for number in range(5501,5510):
        script = Script.from_bytes(assets.read(f"Script/scr{number}.binu8"))
        stat = compile_scene(novel,script,recipes[str(number)],graphics,sounds,tracks)
        if stat["dialogue"] != manifest["dialogue"][str(number)]:
            raise ValueError(f"추가 노벨의 대사 수가 다릅니다. {number}")
        stats[str(number)] = stat
    novel.op(0x10,0)
    if "7500.gsc" in source or (pc/"scr/7500.gsc").exists():
        raise ValueError("추가 노벨 번호가 PC 대본과 겹칩니다.")
    patched = [(name,add_to_existing_append_menu(data,7500,encode) if name.rstrip(bytes(1))==b"0501.gsc" else data)
               for name,data in items]
    patched.append((b"7500.gsc".ljust(32,bytes(1)),novel.finish()))
    sounds.export()
    return patched,{"story":"조각을 이어 붙인 꿈","parts":stats,
        "native_art_reused":len(graphics.native),"composed_pictures":len(graphics.numbers),
        "native_voices_reused":len(sounds.pc_used),"imported_voices":len(sounds.voice_map),
        "sound_effects_used":len(sounds.se_used)}
