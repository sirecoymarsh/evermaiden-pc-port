"""Build the three bonus additions required by the selected original-PC installation."""
import hashlib
import json
import os
from pathlib import Path
import tempfile

from pc_format import HERE, archive_items, xfl_image
from owned_inputs import file_sha
from novel_source import has_port_audio, port_decoder, scene_source
from nightmare_voice import add_nightmare_voices
from knowledge_scene import add_knowledge
from novel_target import EDITIONS, MENU, NIGHTMARE, NOVEL, KNOWLEDGE, edition_stage, encoder, replace_scenes, target_edition

RECEIPT = "추가노벨-이식정보.json"


def build(args):
    from console_extras import add_extras
    pc = args.pc.resolve(strict=True)
    edition = target_edition(pc)
    previous_stage = edition_stage(edition)
    if previous_stage == 3:
        raise ValueError("추가 시나리오 3종이 모두 있습니다. ‘한·일 네이티브 출력 적용’에서 PC 폴더를 선택하세요.")
    out = args.out.resolve()
    if out.exists():
        raise ValueError("생성 결과를 보관할 새 폴더를 지정하세요.")
    for source in (pc, args.port, args.rom, args.romfs):
        if source and (out.is_relative_to(source.resolve()) or source.resolve().is_relative_to(out)):
            raise ValueError("입력 폴더와 분리된 새 출력 폴더를 선택하세요.")
    if args.port and any((args.keys,args.hactool,args.romfs,args.archiver)):
        raise ValueError("키·hactool·추출 캐시·압축 도구 옵션은 ROM 입력에 사용합니다.")
    manifest = json.loads((HERE / "console-manifest.json").read_bytes())
    nightmare = json.loads((HERE / "nightmare-voices.json").read_bytes())
    knowledge = json.loads((HERE / "knowledge-manifest.json").read_bytes())
    expected_inputs = dict(knowledge["inputs"])
    if previous_stage < 2:
        expected_inputs.update(nightmare["inputs"])
    if previous_stage == 0:
        expected_inputs.update(manifest["inputs"])
    if previous_stage == 0 and file_sha(HERE / "extra-text.bin") != manifest["text_recipe_sha256"]:
        raise ValueError("한국어 번역 차분의 해시가 일치하지 않습니다.")
    for name, expected in manifest["pc_banks"].items():
        if file_sha(pc / name) != expected:
            raise ValueError(f"원작 PC판 자료가 지원하는 버전과 다릅니다. {name}")
    items = archive_items(pc / "scr.xfl")
    encode = encoder(pc,edition)
    out.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".ever-novel-",dir=out.parent) as temp:
        stage = Path(temp) / "payload"
        stage.mkdir()
        with scene_source(args, temp, expected_inputs) as (assets, proof, port):
            audio = args.ffmpeg or (port_decoder(port) if has_port_audio(port) else None)
            result, stats, voice_files = items, {}, []
            if previous_stage == 0:
                result, stats = add_extras(items,pc,assets,stage,manifest,audio,encode=encode)
            if previous_stage < 2:
                original_scene = next(data for name,data in items if name.rstrip(bytes(1)) == NIGHTMARE.encode("ascii"))
                voiced, voice_files = add_nightmare_voices(original_scene,pc,assets,stage,nightmare,audio)
                result = replace_scenes(result, {NIGHTMARE:voiced})
            result, knowledge_files, knowledge_stats = add_knowledge(result,pc,assets,stage,knowledge,audio,encode)
            if assets.verified != expected_inputs:
                raise ValueError("추가 노벨에 필요한 입력 파일을 모두 확인하지 못했습니다.")
        changed = {n.rstrip(b"\0").decode("ascii") for (n,old),(new_name,new) in zip(items,result)
                   if n!=new_name or old!=new}
        expected_changes = {MENU, NIGHTMARE} if previous_stage < 2 else {MENU}
        added = [n.rstrip(bytes(1)).decode("ascii") for n,_ in result[len(items):]]
        if changed != expected_changes or added != ([NOVEL,KNOWLEDGE] if previous_stage == 0 else [KNOWLEDGE]):
            raise ValueError("추가 시나리오의 범위 밖에서 PC 대본이 변경됐습니다.")
        scene_dir = stage / "scenario"
        scene_dir.mkdir()
        for name, data in result:
            text = name.rstrip(b"\0").decode("ascii")
            if text in changed or text in added:
                (scene_dir / text).write_bytes(data)
        outputs = {p.relative_to(stage).as_posix(): file_sha(p) for p in sorted(stage.rglob("*")) if p.is_file()}
        receipt = {"format":"evermaiden-extra-novel-v3","edition":edition,
                   "pc_exe_sha256":EDITIONS[edition][0],"original_scr_sha256":EDITIONS[edition][1],
                   "installed_scr_sha256":hashlib.sha256(xfl_image(result)).hexdigest(),
                   "source":proof,"source_files":len(assets.verified),"story":stats,
                   "nightmare_voice_files":voice_files,"knowledge_media_files":knowledge_files,
                   "knowledge_scene":knowledge_stats,"files":outputs}
        (stage / RECEIPT).write_text(json.dumps(receipt,ensure_ascii=False,indent=2),encoding="utf-8")
        os.rename(stage,out)
    return out
