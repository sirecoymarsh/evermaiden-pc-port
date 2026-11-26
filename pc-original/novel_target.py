"""Identify original and previously extended PC installs and merge only the supplied scenes."""
import json
from pathlib import Path

from pc_format import HERE, PC_EXE_HASH, PC_SCR_HASH, archive_items, xfl_image
from owned_inputs import file_sha
from native_display import MIXED_EXE
from native_text import encode_native

EDITIONS = {
    "기존 PC 한글판": (PC_EXE_HASH, PC_SCR_HASH),
    "네이티브 한글 적용판": (
        "5298f6b0f1fb2c01ad1fc16e1cf9ce39fadbfa7e6444c11facf1101c05d76700",
        "951a4cf04bedb813c14b91b96f4e6c0913df991e6a6d8437a08da58641c9a2d8"),
}
MENU = "0501.gsc"
NOVEL = "7500.gsc"
NIGHTMARE = "5010.gsc"
KNOWLEDGE = "7501.gsc"
WITH_NOVEL = {
    "기존 PC 한글판": "기존 PC 한글판 (추가 노벨 적용)",
    "네이티브 한글 적용판": "네이티브 한글 적용판 (추가 노벨 적용)",
}
EDITIONS[WITH_NOVEL["기존 PC 한글판"]] = (
    PC_EXE_HASH, "32afeffd9dbd689d37b71717b3090b20e104a006570d3fb1d1e160d84c8feeb9")
EDITIONS[WITH_NOVEL["네이티브 한글 적용판"]] = (
    EDITIONS["네이티브 한글 적용판"][0], "5457f81af2731d397286cbe44cdd22ebc5860114d97be0c2fab9f4027087109b")
WITH_VOICES = {base:base+" (추가 노벨·악몽 음성 적용)" for base in WITH_NOVEL}
for base, archive_hash in {
        "기존 PC 한글판":"3299b81d1702bfa7c4ffb117c8b8670726bcd39024f48753c15858cc7872f578",
        "네이티브 한글 적용판":"0b84ab2e93aabe73a73ce19affd1829d91fa6199068a8848f49a80583fbb4ba3"}.items():
    EDITIONS[WITH_VOICES[base]] = EDITIONS[base][0], archive_hash

LEGACY = "기존 PC 한글판"
KOREAN = "네이티브 한글 적용판"
MIXED = "한·일 네이티브 적용판"
WITH_NOVEL[MIXED] = MIXED + " (추가 노벨 적용)"
WITH_VOICES[MIXED] = MIXED + " (추가 노벨·악몽 음성 적용)"
for name, source in ((MIXED, KOREAN), (WITH_NOVEL[MIXED], WITH_NOVEL[KOREAN]),
                     (WITH_VOICES[MIXED], WITH_VOICES[KOREAN])):
    EDITIONS[name] = (MIXED_EXE, EDITIONS[source][1])
COMPLETE = {base: base + " (추가 시나리오 3종 적용)" for base in (LEGACY, KOREAN, MIXED)}
for base, digest in ((LEGACY, "e7aa4ee96a2edcfa511a3d89c5ddc83a43543e04ecd74947e9139dfe8aaebc22"),
                     (KOREAN, "86c04ba15d018cdc3e7b03783df279d07e7dfa656d51895ed17edb45aa6ef7b7"),
                     (MIXED, "86c04ba15d018cdc3e7b03783df279d07e7dfa656d51895ed17edb45aa6ef7b7")):
    EDITIONS[COMPLETE[base]] = EDITIONS[base][0], digest


def edition_at(base, stage):
    return (base, WITH_NOVEL[base], WITH_VOICES[base], COMPLETE[base])[stage]


def edition_stage(edition):
    if edition in COMPLETE.values():
        return 3
    if edition in WITH_VOICES.values():
        return 2
    return 1 if edition in WITH_NOVEL.values() else 0


def target_edition(pc):
    pair = (file_sha(pc / "Ever Maiden.exe"), file_sha(pc / "scr.xfl"))
    edition = next((name for name, hashes in EDITIONS.items() if hashes == pair), None)
    if edition is None:
        raise ValueError("지원하는 원작 PC 한글판 또는 네이티브 한글 적용판의 실행 파일·대본 조합이 아닙니다.")
    if any((pc / "scr" / name).exists() for name in (MENU, NOVEL, NIGHTMARE, KNOWLEDGE)):
        raise ValueError("같은 번호의 별도 PC 대본이 있습니다. 기존 수정본과 충돌합니다.")
    return edition


def encoder(pc, edition):
    if EDITIONS[edition][0] == MIXED_EXE:
        return encode_native
    if EDITIONS[edition][0] != PC_EXE_HASH:
        return lambda text: text.encode("cp949")
    table = json.loads((HERE / "novel-font-map.json").read_bytes())
    if file_sha(pc / "font/GyeonggiTSE.otf") != table["font_sha256"]:
        raise ValueError("이 PC 한글판이 사용하는 전용 글꼴을 확인하세요.")
    mapping = {int(key, 16): int(value, 16) for key, value in table["unicode_to_cp932"].items()}
    return lambda text: text.translate(mapping).encode("cp932")


def replace_scenes(items, changes):
    items = list(items)
    names = [name.rstrip(b"\0").decode("ascii") for name,_ in items]
    new = {NOVEL, KNOWLEDGE}
    if not changes or changes.keys() - {MENU, NIGHTMARE} - new or (MENU in changes) != bool(new & changes.keys()):
        raise ValueError("추가 시나리오에 필요한 대본 구성이 다릅니다.")
    for name, data in changes.items():
        if name in new:
            if name in names:
                raise ValueError("추가 노벨의 대본 번호가 이미 사용 중입니다.")
            items.append((name.encode("ascii").ljust(32,b"\0"), data))
        else:
            if names.count(name) != 1:
                raise ValueError(f"원작 대본 목록에서 {name}을 확인할 수 없습니다.")
            index = names.index(name)
            items[index] = (items[index][0], data)
    return items


def merged_archive(original, menu=None, novel=None, nightmare=None, knowledge=None):
    entries = ((MENU,menu),(NOVEL,novel),(NIGHTMARE,nightmare),(KNOWLEDGE,knowledge))
    changes = {name:data for name,data in entries if data is not None}
    return xfl_image(replace_scenes(archive_items(original), changes))
