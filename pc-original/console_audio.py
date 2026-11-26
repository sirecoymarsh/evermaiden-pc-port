"""Reuse the original PC sound banks and reserve free IDs for the extra performances."""
from concurrent.futures import ThreadPoolExecutor
import re
from pathlib import Path
import shutil
import struct
import subprocess

from pc_format import parse_archive


def pc_voices(pc):
    archive = pc / "voice.xfl"
    result = set()
    with archive.open("rb") as fp:
        for entry in parse_archive(archive).entries:
            if re.fullmatch(r"[0-9]{4}\.wav", entry.name,re.I):
                result.add(int(entry.name[:4]))
            elif re.fullmatch(r"[1-9]\.xfl",entry.name,re.I):
                fp.seek(entry.absolute_offset)
                header = fp.read(12)
                size,count = struct.unpack_from("<II",header,4)
                if header[:4]!=b"LB\x01\0" or size!=count*40 or size+12>entry.size:
                    raise ValueError("Invalid native PC voice bank.")
                directory = fp.read(size)
                for n in range(count):
                    name = directory[n*40:n*40+32].split(b"\0",1)[0]
                    if re.fullmatch(rb"[0-9]{4}\.wav",name,re.I):
                        result.add(int(entry.name[0])*10000+int(name[:4]))
    for file in (pc/"voice").rglob("*.wav"):
        parts = file.relative_to(pc/"voice").parts
        if len(parts) in (1,2) and all(p.isdecimal() for p in (*parts[:-1],file.stem)):
            result.add(int("".join((*parts[:-1],file.stem))))
    return result


class Sounds:
    def __init__(self, pc, assets, out, ffmpeg, inventory=False, *, voice_range=range(7000,9900)):
        self.pc_voice = pc_voices(pc)
        self.pc_se = {int(e.name[:4]) for e in parse_archive(pc/"wav.xfl").entries
                      if re.fullmatch(r"[0-9]{4}\.wav",e.name,re.I)}
        self.pc_se.update(int(p.stem) for p in (pc/"wav").glob("*.wav") if p.stem.isdecimal())
        self.tracks = {e.name.lower() for e in parse_archive(pc/"bgm.xfl").entries}
        self.free = {i:iter(voice_range) for i in range(10)}
        self.voice_map = {}
        self.pc_used = set()
        self.se_used = set()
        self.jobs = {}
        self.out, self.assets = out, assets
        self.ffmpeg = ffmpeg
        self.inventory = inventory

    def voice(self, name):
        if not name:
            return 0
        if re.fullmatch(r"v[0-9]{5}",name) and int(name[1:]) in self.pc_voice:
            self.pc_used.add(int(name[1:]))
            return int(name[1:])
        if name in self.voice_map:
            return self.voice_map[name]
        match = re.fullmatch(r"vv?([0-9a-z])[0-9]{4}",name)
        if not match:
            raise ValueError(f"Unknown original voice key {name}.")
        bank = int(match[1]) if match[1].isdigit() else 0
        local = next((v for v in self.free[bank] if 10000*bank+v not in self.pc_voice), None)
        if local is None:
            raise ValueError(f"PC 음성 뱅크 {bank}에서 사용할 번호가 부족합니다.")
        number = 10000*bank+local
        self.voice_map[name] = number
        folder = f"voice/{bank}" if bank else "voice"
        self.jobs["Voice/"+name+".opus"] = (f"{folder}/{local:04d}.wav",1)
        return number

    def se(self, name):
        if not re.fullmatch(r"se[0-9]{4}",name):
            raise ValueError(f"Unexpected sound identifier {name}")
        num = int(name[2:])
        self.se_used.add(num)
        if num not in self.pc_se:
            self.jobs[f"Se/{name}.opus"] = (f"wav/{num:04d}.wav",2)
        return num

    def export(self):
        if not self.inventory:
            for folder in sorted({(self.out/rel).parent for rel,_ in self.jobs.values()}):
                folder.mkdir(parents=True,exist_ok=True)
        def convert(item):
            source,(rel,channels) = item
            raw = self.assets.read(source)
            if self.inventory:
                return
            if not raw.startswith(b"OggS"):
                raise ValueError(f"Invalid sound stream {source}.")
            dest = self.out/rel
            if callable(self.ffmpeg):
                self.ffmpeg(raw, channels, dest)
                return
            completed = subprocess.run([str(self.ffmpeg),"-v","error","-nostdin","-i","pipe:0",
                "-map","0:a:0","-ar","44100","-ac",str(channels),"-c:a","pcm_s16le",str(dest)],
                input=raw,stderr=subprocess.PIPE,stdout=subprocess.DEVNULL,
                creationflags=subprocess.CREATE_NO_WINDOW)
            if completed.returncode:
                raise ValueError(f"음성 변환 실패 {source}")
        with ThreadPoolExecutor(4) as pool:
            for _ in pool.map(convert,self.jobs.items()):
                pass


def find_ffmpeg(configured):
    value = configured or shutil.which("ffmpeg")
    if value is None or not Path(value).is_file():
        raise ValueError("추가 음성 변환에 사용할 ffmpeg.exe를 --ffmpeg로 지정하세요.")
    return Path(value).resolve()
