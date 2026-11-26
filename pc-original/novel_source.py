"""Select the owner's encrypted Switch media or a previously built PC port."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import wave

from pc_format import HERE
from owned_inputs import Assets, file_sha, owner_media

TITLE_ID = "01008DC019F7A000"
LIBRARIES = ("avformat-61.dll", "avcodec-61.dll", "avutil-59.dll", "swresample-5.dll")


def cache_romfs(path):
    if path:
        path = Path(path)
        for folder in (path, path / "romfs", path / "extracted/romfs"):
            if (folder / "Script/scr5501.binu8").is_file():
                return folder
        raise ValueError("선택한 캐시에 이 게임의 원본 RomFS가 없습니다.")
    return None


@contextmanager
def scene_source(args, work, expected):
    if args.port:
        port = args.port.resolve(strict=True)
        receipt = json.loads((port / "포팅정보.json").read_bytes())
        if receipt.get("title_id") != TITLE_ID or receipt.get("version") != "v0":
            raise ValueError("에버메이든 일본판 v0에서 만든 PC 포팅 폴더를 선택하세요.")
        if file_sha(port / "evermaiden.exe") != receipt.get("exe_sha256"):
            raise ValueError("포팅 실행 파일이 이 설치의 포팅정보.json과 일치하지 않습니다.")
        romfs = port / "extracted/romfs"
        if not (romfs / "Script/scr5501.binu8").is_file():
            raise ValueError("포팅판의 extracted/romfs를 읽을 수 없습니다. 연결 설치라면 원본 캐시 위치를 확인하세요.")
        yield Assets(romfs,expected), {"kind":"ported-pc","title_id":TITLE_ID,
                                       "port_exe_sha256":receipt["exe_sha256"]}, port
    else:
        with owner_media(args.rom, work, expected, cache=cache_romfs(args.romfs),
                         keys=args.keys, hactool=args.hactool, archiver=args.archiver) as (assets, proof):
            yield assets, {"kind":"switch-rom", **proof}, None


def has_port_audio(port):
    return port and (HERE / "voice_decode.exe").is_file() and all((port / name).is_file() for name in LIBRARIES)


def port_decoder(port):
    # A private process loads the same four FFmpeg DLLs as the user's port.
    env = dict(os.environ, PATH=str(port) + os.pathsep + os.environ.get("PATH",""))
    def decode(data,channels,dest):
        result = subprocess.run([str(HERE / "voice_decode.exe"),str(channels)],input=data,
                                cwd=port,env=env,capture_output=True,creationflags=subprocess.CREATE_NO_WINDOW)
        if result.returncode or not result.stdout or len(result.stdout) % (2 * channels):
            raise ValueError(f"포팅판의 라이브러리로 음성을 변환하지 못했습니다. {dest.name}")
        with wave.open(str(dest), "wb") as stream:
            stream.setparams((channels,2,44100,0,"NONE","not compressed"))
            stream.writeframes(result.stdout)
    return decode
