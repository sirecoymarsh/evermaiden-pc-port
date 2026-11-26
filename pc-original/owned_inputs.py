"""Read Nintendo media only after validating the user's complete local cartridge dump package."""
from __future__ import annotations

from contextlib import contextmanager
import hashlib
from pathlib import Path
import tempfile

from pc_format import PC_EXE_HASH, PC_SCR_HASH
from rom_input import input_rom, extract_nca, NSP_BYTES, NSP_SHA, PROGRAM_SHA


def file_sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check_pc(game):
    game = Path(game).resolve(strict=True)
    if (file_sha(game / "Ever Maiden.exe") != PC_EXE_HASH
            or file_sha(game / "scr.xfl") != PC_SCR_HASH):
        raise ValueError("이 패치가 지원하는 원작 PC 한글판과 다른 입력입니다.")
    return game


class Assets:
    def __init__(self, root, expected):
        self.root = root.resolve(strict=True)
        self.expected = expected
        self.verified = {}

    def read(self, rel):
        if rel not in self.expected or ".." in Path(rel).parts or Path(rel).is_absolute():
            raise ValueError(f"추가 콘텐츠 목록에 없는 입력 경로입니다: {rel}")
        path = (self.root / rel).resolve(strict=True)
        if not path.is_relative_to(self.root):
            raise ValueError("추출 폴더 바깥의 파일을 참조합니다.")
        raw = path.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        if sha != self.expected[rel]:
            raise ValueError(f"지원하는 원본과 다른 게임 파일입니다: {rel}")
        self.verified[rel] = sha
        return raw


@contextmanager
def owner_media(rom, work, expected, *, cache=None, keys=None, hactool=None, archiver=None):
    rom = Path(rom).resolve(strict=True)
    if not rom.is_file():
        raise ValueError("소유한 일본판 v0 NSP 또는 NSP가 든 압축 파일을 지정하세요.")
    if cache is None and (keys is None or hactool is None):
        raise ValueError("최초 추출에는 본인의 키 파일과 로컬 hactool 경로가 필요합니다.")
    work = Path(work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="owner-rom-", dir=work) as scratch:
        tmp = Path(scratch)
        if cache is None:
            program = tmp / "program.nca"
            with program.open("xb") as out:
                whole, size, rights, ticket = input_rom(rom, archiver, out)
        else:
            whole, size, rights, ticket = input_rom(rom, archiver)
        if (whole, size) != (NSP_SHA, NSP_BYTES):
            raise ValueError("지원하는 일본판 v0 원본 ROM의 전체 해시와 일치하지 않습니다.")
        if cache is None:
            extracted = tmp / "extracted"
            extract_nca(program, rights, ticket, keys, hactool, extracted)
            root = extracted / "romfs"
        else:
            root = Path(cache)
        del rights, ticket
        assets = Assets(root, expected)
        yield assets, {"title_id": "01008DC019F7A000", "nsp_sha256": whole,
                       "program_nca_sha256": PROGRAM_SHA, "nsp_bytes": size}
