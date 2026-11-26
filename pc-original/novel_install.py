"""Install or roll back exactly the additions missing from the player's bonus menu."""
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

from novel_build import RECEIPT
from novel_target import EDITIONS, MENU, NIGHTMARE, NOVEL, KNOWLEDGE, WITH_NOVEL, edition_stage, merged_archive, target_edition
from pc_format import HERE
from owned_inputs import file_sha
from patch_files import game_lock, replace

BACKUP = "EverMaiden-ExtraNovel-Backup"
VOICE_BACKUP = "EverMaiden-NightmareVoice-Backup"
KNOWLEDGE_BACKUP = "EverMaiden-Knowledge-Backup"
ORIGINAL_SCRIPTS = {"scenario/"+MENU, "scenario/"+NOVEL}
VOICE_SCRIPT = "scenario/"+NIGHTMARE
KNOWLEDGE_SCRIPTS = {"scenario/"+MENU, "scenario/"+KNOWLEDGE}
SCRIPTS = ORIGINAL_SCRIPTS | KNOWLEDGE_SCRIPTS | {VOICE_SCRIPT}
V1, V2, V3 = (f"evermaiden-extra-novel-v{n}" for n in (1,2,3))
MEDIA = re.compile(r"(?:grpe/\d{4}\.bmp|voice/(?:[1-9]/)?\d{4}\.wav|wav/\d{4}\.wav)\Z",re.ASCII)


def checked(root,name):
    if name not in SCRIPTS and not MEDIA.fullmatch(name):
        raise ValueError(f"추가 노벨 대상에 없는 파일입니다. {name}")
    path = root / name
    if path.resolve() != path:
        raise ValueError(f"연결된 대상 경로를 사용할 수 없습니다. {name}")
    return path


def read_manifest(data):
    edition = data.get("edition")
    version = data.get("format")
    if (version not in (V1,V2,V3) or edition not in EDITIONS or
        (data.get("pc_exe_sha256"),data.get("original_scr_sha256"))!=EDITIONS[edition]):
        raise ValueError("이 원작 PC판용 추가 노벨 패치 기록이 아닙니다.")
    files = data["files"]
    stage = edition_stage(edition)
    if stage >= 3 or (version == V1 and stage != 0) or (version == V2 and stage > 1):
        raise ValueError("이 개인 패치의 대상 판본 기록이 올바르지 않습니다.")
    scripts = set(ORIGINAL_SCRIPTS) if stage == 0 else set()
    required = set()
    if version in (V2,V3) and stage < 2:
        scripts.add(VOICE_SCRIPT)
        clips = data.get("nightmare_voice_files", [])
        if (len(clips)!=31 or len(set(clips))!=31 or not set(clips)<=files.keys() or
                any(not re.fullmatch(r"voice/[18]/93[0-9]{2}\.wav",clip) for clip in clips)):
            raise ValueError("《악몽과 구제》 음성 파일 목록이 올바르지 않습니다.")
        required.update(clips)
    if version == V3:
        scripts.update(KNOWLEDGE_SCRIPTS)
        expected = json.loads((HERE/"knowledge-manifest.json").read_bytes())["media"]
        if data.get("knowledge_media_files") != expected or not set(expected) <= files.keys():
            raise ValueError("《무지의 지》 그림·음성 파일 목록이 올바르지 않습니다.")
        required.update(expected)
    if stage and files.keys() != scripts | required:
        raise ValueError("기존 이식판용 업데이트에 다른 파일이 있습니다.")
    if files.keys() & SCRIPTS != scripts or not re.fullmatch("[a-f0-9]{64}",data["installed_scr_sha256"]):
        raise ValueError("추가 노벨의 메뉴 또는 대본 정보가 잘못됐습니다.")
    for name,digest in files.items():
        if (name not in SCRIPTS and not MEDIA.fullmatch(name)) or not re.fullmatch("[a-f0-9]{64}",digest):
            raise ValueError("추가 노벨의 파일 목록이 잘못됐습니다.")
    return data


def backup_for(state):
    if edition_stage(state["edition"]) == 0:
        return BACKUP
    return KNOWLEDGE_BACKUP if state["format"] == V3 else VOICE_BACKUP


def read_backup(pc, backup_name=BACKUP):
    backup = pc / backup_name
    if backup.resolve()!=backup or not (backup/"state.json").is_file():
        raise ValueError("이 설치에 추가 노벨 복원 기록이 없습니다.")
    if {p.name for p in backup.iterdir()}!={"scr.xfl","state.json"}:
        raise ValueError("백업 폴더에 다른 파일이 있습니다.")
    state = read_manifest(json.loads((backup/"state.json").read_bytes()))
    if backup_name != backup_for(state):
        raise ValueError("이 복원 기록의 패치 종류가 다릅니다.")
    if file_sha(backup/"scr.xfl")!=state["original_scr_sha256"]:
        raise ValueError("백업한 PC 대본의 해시가 다릅니다.")
    return state


def restore_files(pc, backup_name=BACKUP):
    backup = pc / backup_name
    state = read_backup(pc, backup_name)
    archive = pc / "scr.xfl"
    if archive.resolve()!=archive or (archive.exists() and file_sha(archive) not in
            {state["original_scr_sha256"],state["installed_scr_sha256"]}):
        raise ValueError("설치 후 원작 대본이 변경됐습니다.")
    media = {name:checked(pc,name) for name in state["files"] if name not in SCRIPTS}
    for name,path in media.items():
        if path.exists() and file_sha(path)!=state["files"][name]:
            raise ValueError(f"설치 뒤 변경된 파일이 있습니다. {name}")
    if not archive.exists() or file_sha(archive)!=state["original_scr_sha256"]:
        replace(backup/"scr.xfl",archive)
    for path in media.values():
        path.unlink(missing_ok=True)
    allowed_dirs = {p.parent for p in media.values()} | {pc/"voice"}
    for name in state.get("created_dirs",[]):
        path = pc/name
        if path in allowed_dirs and path.resolve()==path and path.is_dir() and not any(path.iterdir()):
            path.rmdir()
    retired = Path(tempfile.mkdtemp(prefix=".ever-novel-restored-",dir=pc))
    os.rename(backup,retired/"backup")
    for name in ("state.json","scr.xfl"):
        (retired/"backup"/name).unlink()
    (retired/"backup").rmdir()
    retired.rmdir()


def restore(pc):
    pc = Path(pc).resolve(strict=True)
    with game_lock(pc):
        layer = next((name for name in (KNOWLEDGE_BACKUP,VOICE_BACKUP) if (pc/name).exists()),BACKUP)
        restore_files(pc,layer)


def adapt_v3(pc, state):
    # The same final scripts also work over v1/v2. Keep only media the prior layer did not own.
    if (pc/KNOWLEDGE_BACKUP).exists():
        target = read_backup(pc,KNOWLEDGE_BACKUP)["edition"]
    else:
        pair = state["pc_exe_sha256"], file_sha(pc/"scr.xfl")
        target = next((name for name,known in EDITIONS.items() if known == pair),state["edition"])
    stage = edition_stage(target)
    if target == state["edition"] or stage <= edition_stage(state["edition"]):
        return state
    keep = KNOWLEDGE_SCRIPTS | set(state["knowledge_media_files"])
    clips = state["nightmare_voice_files"] if stage == 1 else []
    if stage == 1:
        keep.update([VOICE_SCRIPT,*clips])
    return read_manifest(dict(state,edition=target,original_scr_sha256=EDITIONS[target][1],
                              nightmare_voice_files=clips, files={k:state["files"][k] for k in keep}))


def install(pc, payload):
    pc, payload = Path(pc).resolve(strict=True), Path(payload).resolve(strict=True)
    if pc.is_relative_to(payload) or payload.is_relative_to(pc):
        raise ValueError("개인 패치와 원작 PC 설치 폴더를 분리하세요.")
    with game_lock(pc):
        state = read_manifest(json.loads((payload/RECEIPT).read_bytes()))
        archive = pc/"scr.xfl"
        if archive.resolve()!=archive or file_sha(pc/"Ever Maiden.exe")!=state["pc_exe_sha256"]:
            raise ValueError("대상 게임의 버전이 생성할 때와 다릅니다.")
        # A complete v2 payload can also be applied directly over a supported v1 install.
        existing = WITH_NOVEL.get(state["edition"])
        if state["format"] == V3:
            state = adapt_v3(pc,state)
        elif existing and state["format"]==V2 and (
                (pc/VOICE_BACKUP).exists() or (archive.is_file() and file_sha(archive)==EDITIONS[existing][1])):
            keep = [VOICE_SCRIPT, *state["nightmare_voice_files"]]
            state = read_manifest(dict(state, edition=existing, original_scr_sha256=EDITIONS[existing][1],
                                       files={name:state["files"][name] for name in keep}))
        backup_name = backup_for(state)
        backup = pc/backup_name
        previous = read_backup(pc, backup_name) if backup.exists() else None
        if previous:
            if previous["files"]!=state["files"] or previous["installed_scr_sha256"]!=state["installed_scr_sha256"]:
                raise ValueError("다른 추가 노벨 패치가 적용되어 있습니다. 먼저 복원하세요.")
            if archive.exists() and file_sha(archive) not in {state["installed_scr_sha256"],state["original_scr_sha256"]}:
                raise ValueError("추가 노벨 설치 뒤 PC 대본이 변경됐습니다.")
        elif target_edition(pc)!=state["edition"]:
            raise ValueError("설치할 PC판과 생성할 때 선택한 PC판이 다릅니다.")
        pending = []
        new_dirs = set()
        for name,digest in state["files"].items():
            if file_sha(checked(payload,name))!=digest:
                raise ValueError(f"개인 패치 파일 해시가 다릅니다. {name}")
            if name in SCRIPTS:
                continue
            dest = checked(pc,name)
            if dest.exists():
                if previous and file_sha(dest)==digest:
                    continue
                raise ValueError(f"기존 파일과 겹칩니다. {name}")
            for folder in dest.parents:
                if folder==pc or folder.exists():
                    break
                new_dirs.add(folder.relative_to(pc))
            pending.append(name)
        with tempfile.TemporaryDirectory(prefix=".ever-novel-install-",dir=pc) as scratch:
            work = Path(scratch)
            source = backup/"scr.xfl" if previous else archive
            new_archive = work/"updated.xfl"
            scripts = {name:(payload/name).read_bytes() for name in SCRIPTS if name in state["files"]}
            new_archive.write_bytes(merged_archive(source, scripts.get("scenario/"+MENU),
                                                    scripts.get("scenario/"+NOVEL), scripts.get(VOICE_SCRIPT),
                                                    scripts.get("scenario/"+KNOWLEDGE)))
            if file_sha(new_archive)!=state["installed_scr_sha256"]:
                raise ValueError("원작 대본에 추가 노벨을 결합한 결과의 해시가 다릅니다.")
            if previous is None:
                saved = work/"backup"
                saved.mkdir()
                shutil.copyfile(archive,saved/"scr.xfl")
                if file_sha(saved/"scr.xfl")!=state["original_scr_sha256"]:
                    raise ValueError("복사 중 원작 대본이 변경됐습니다.")
                state["created_dirs"] = [p.as_posix() for p in sorted(new_dirs,key=lambda p:(-len(p.parts),str(p)))]
                (saved/"state.json").write_text(json.dumps(state,ensure_ascii=False,indent=2),encoding="utf-8")
                os.rename(saved,backup)
            try:
                for name in pending:
                    replace(checked(payload,name),checked(pc,name))
                if not archive.exists() or file_sha(archive)!=state["installed_scr_sha256"]:
                    os.replace(new_archive,archive)
            except BaseException:
                restore_files(pc, backup_name)
                raise
