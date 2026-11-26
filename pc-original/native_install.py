"""Install native Korean/Japanese output and owner-built bonus scenes in one reversible step."""
import hashlib
import json
import os
import shutil
import tempfile
from functools import lru_cache
from pathlib import Path

from native_display import MIXED_EXE, display_executable
from novel_build import RECEIPT
from novel_install import (BACKUP, KNOWLEDGE_BACKUP, MEDIA, SCRIPTS, VOICE_BACKUP,
                           V1, V2, V3, checked, read_manifest, restore_files)
from novel_target import (EDITIONS, LEGACY, MIXED, MENU, NOVEL, NIGHTMARE, KNOWLEDGE,
                          edition_at, edition_stage, replace_scenes, target_edition)
from owned_inputs import file_sha
from patch_files import game_lock, replace
from pc_format import HERE, PC_EXE_HASH, archive_items, parse_gsc, rebuild_gsc, xfl_image
from pc_native import convert_text

CORE = ("Ever Maiden.exe", "scr.xfl")
DLL = "EverMaidenText.dll"
LICENSE = "EverMaidenText-OFL.txt"
BACKUP_DIR = "EverMaiden-NativeText-Backup"
VERSIONS = (V1, V2, V3)
MEDIA_NAMES_SHA = (
    "309665247979c4a3388fdb27b268923221f9df5a71ee3bda520174cc470da988",
    "b8423ab1cfea2902447e7487e13fc27e8fcf713f6e9a39da4070ea128d55e547",
    "7315656548b8926bee42a7832e3945a98e17b5a527d6069d9a59265b3a52ce7f",
)


def safe(root, name):
    path = root / name
    if path.resolve() != path or not path.is_relative_to(root):
        raise ValueError(f"연결된 게임 파일 또는 외부 경로입니다. {name}")
    return path


@lru_cache(maxsize=1)
def legacy_font_map():
    original = json.loads((HERE / "font-map.json").read_bytes())["codepoints"]
    bonus = json.loads((HERE / "novel-font-map.json").read_bytes())["unicode_to_cp932"]
    return ({int(k, 16): chr(int(v, 16)) for k, v in original.items()} |
            {int(v, 16): chr(int(k, 16)) for k, v in bonus.items()})


def native_scene(name, data):
    scene = parse_gsc(data)
    table = legacy_font_map()
    if name in (NOVEL, KNOWLEDGE):
        # These two scripts also use ordinary kana for bank/character names.
        strings = tuple(raw.decode("cp932").translate(table).replace("・", "·").encode("cp949")
                        for raw in scene.strings)
    else:
        strings = tuple(convert_text(raw, (name, i), table)[0] for i, raw in enumerate(scene.strings))
    return rebuild_gsc(scene, strings)


def payload_parts(payload, current):
    state = read_manifest(json.loads(safe(payload, RECEIPT).read_bytes()))
    edition = state["edition"]
    start = edition_stage(edition)
    end = VERSIONS.index(state["format"]) + 1
    old_encoding = state["pc_exe_sha256"] == PC_EXE_HASH
    expected = EDITIONS[edition_at(LEGACY if old_encoding else MIXED, end)][1]
    if state["installed_scr_sha256"] != expected or current < start:
        raise ValueError("선택한 개인 패치와 대상 PC판의 설치 단계가 맞지 않습니다.")
    files = state["files"]
    second = set(state.get("nightmare_voice_files", ()))
    third = set(state.get("knowledge_media_files", ()))
    media_sets = (files.keys() - SCRIPTS - second - third, second, third)
    needed = {}
    for stage, names in enumerate(media_sets, 1):
        if start < stage <= end:
            digest = hashlib.sha256("\n".join(sorted(names)).encode("ascii")).hexdigest()
            if digest != MEDIA_NAMES_SHA[stage - 1]:
                raise ValueError("개인 패치의 시나리오별 그림·음성 목록이 다릅니다.")
        elif names:
            raise ValueError("개인 패치에 이전 단계 또는 다른 장면의 파일이 들어 있습니다.")
        if stage > current:
            needed.update({name: (checked(payload, name), files[name]) for name in names})

    scripts = set()
    if current < 1 <= end:
        scripts.update((MENU, NOVEL))
    if current < 2 <= end:
        scripts.add(NIGHTMARE)
    if current < 3 <= end:
        scripts.update((MENU, KNOWLEDGE))
    changes = {}
    for name in (MENU, NOVEL, NIGHTMARE, KNOWLEDGE):
        if name in scripts:
            key = "scenario/" + name
            data = checked(payload, key).read_bytes()
            if hashlib.sha256(data).hexdigest() != files[key]:
                raise ValueError(f"개인 패치 대본의 해시가 다릅니다. {name}")
            changes[name] = native_scene(name, data) if old_encoding else data
    present = set().union(*media_sets[:min(current, end)])
    return max(current, end), changes, needed, {name: files[name] for name in present}


def assets():
    src = HERE / "native-render"
    meta = json.loads((src / "renderer.json").read_bytes())
    result = {DLL: (src / DLL, meta["renderer_sha256"]), LICENSE: (src / "OFL.txt", meta["ofl_sha256"])}
    for name, (path, expected) in result.items():
        if file_sha(path) != expected:
            raise ValueError(f"배포본의 출력 모듈 또는 글꼴 라이선스를 확인하세요. {name}")
    return result


def active_layers(pc):
    root = safe(pc, BACKUP_DIR)
    if not root.exists():
        return []
    allowed = {f"stage-{i}" for i in range(4)}
    if not root.is_dir() or any(p.name not in allowed or not p.is_dir() or p.resolve() != p
                                for p in root.iterdir()):
        raise ValueError("네이티브 출력 백업 폴더에 다른 파일이 있습니다.")
    return sorted(root.iterdir(), reverse=True)


def read_layer(pc, layer):
    safe(pc, layer.relative_to(pc))
    names = {p.name for p in layer.iterdir()}
    if names - {"committed"} != {*CORE, "state.json"}:
        raise ValueError("네이티브 출력 복원 기록이 불완전합니다.")
    state = json.loads(safe(layer, "state.json").read_bytes())
    before, after = state["before"], state["after"]
    if (state.get("format") != 1 or before not in EDITIONS or after not in EDITIONS or
            EDITIONS[after][0] != MIXED_EXE or layer.name != f"stage-{edition_stage(after)}" or
            edition_stage(before) > edition_stage(after)):
        raise ValueError("복원 기록의 판본 또는 단계가 다릅니다.")
    for name, expected in zip(CORE, EDITIONS[before]):
        if file_sha(safe(layer, name)) != expected:
            raise ValueError(f"원래 파일의 백업 해시가 다릅니다. {name}")
    for name, digest in state["added"].items():
        if (name not in (DLL, LICENSE) and not MEDIA.fullmatch(name)) or (
                len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest)):
            raise ValueError("복원 기록에 예상 밖의 파일이 있습니다.")
    return state


def undo_layer(pc, layer):
    state = read_layer(pc, layer)
    before, after = EDITIONS[state["before"]], EDITIONS[state["after"]]
    for i, name in enumerate(CORE):
        dest = safe(pc, name)
        if dest.exists() and file_sha(dest) not in (before[i], after[i]):
            raise ValueError(f"설치 이후 게임 파일이 변경되었습니다. {name}")
    paths = {name: safe(pc, name) for name in state["added"]}
    for name, path in paths.items():
        if path.exists() and file_sha(path) != state["added"][name]:
            raise ValueError(f"설치 이후 추가 파일이 변경되었습니다. {name}")
    for name, digest in zip(CORE, before):
        dest = safe(pc, name)
        if not dest.exists() or file_sha(dest) != digest:
            replace(layer / name, dest, digest)
    for path in paths.values():
        path.unlink(missing_ok=True)
    allowed_dirs = {p for path in paths.values() for p in path.parents if p != pc and p.is_relative_to(pc)}
    for name in state["created_dirs"]:
        dest = safe(pc, name)
        if dest in allowed_dirs and dest.is_dir() and not any(dest.iterdir()):
            dest.rmdir()
    # Retire the journal atomically. An interruption during cleanup leaves the game restored.
    with tempfile.TemporaryDirectory(prefix=".ever-text-restored-", dir=pc) as directory:
        layer.rename(Path(directory) / "restored")
    if not any(layer.parent.iterdir()):
        layer.parent.rmdir()


def restore(pc):
    pc = Path(pc).resolve(strict=True)
    with game_lock(pc):
        layers = active_layers(pc)
        if layers:
            undo_layer(pc, layers[0])
        else:
            previous = next((n for n in (KNOWLEDGE_BACKUP, VOICE_BACKUP) if (pc / n).exists()), BACKUP)
            restore_files(pc, previous)


def install(pc, payload=None):
    pc = Path(pc).resolve(strict=True)
    if payload is not None:
        payload = Path(payload).resolve(strict=True)
        if pc.is_relative_to(payload) or payload.is_relative_to(pc):
            raise ValueError("개인 패치와 게임 폴더를 분리하세요.")
    with game_lock(pc):
        layers = active_layers(pc)
        if layers and not (layers[0] / "committed").exists():
            undo_layer(pc, layers[0])
            layers = active_layers(pc)
        for name in CORE:
            safe(pc, name)
        before = target_edition(pc)
        current = edition_stage(before)
        last = read_layer(pc, layers[0]) if layers else None
        if last and last["after"] != before:
            raise ValueError("게임의 판본이 마지막 설치 기록과 다릅니다.")
        stage, changes, additions = current, {}, {}
        repairs = {}
        if payload is not None:
            stage, changes, additions, existing = payload_parts(payload, current)
            for name, digest in existing.items():
                path = checked(pc, name)
                recorded = last["added"].get(name) if last else None
                if not path.exists():
                    if recorded and recorded != digest:
                        raise ValueError(f"이전 설치에서 사용한 개인 패치로 누락된 파일을 복원하세요. {name}")
                    repairs[name] = checked(payload, name), digest
                elif recorded and file_sha(path) != recorded:
                    raise ValueError(f"설치 후 미디어가 변경됐습니다. {name}")
        additions.update(assets())
        pending = {}
        new_dirs = set()
        for name, (source, digest) in additions.items():
            dest = safe(pc, name)
            if dest.exists():
                if file_sha(dest) == digest:
                    continue
                raise ValueError(f"다른 파일이 같은 위치에 있습니다. {name}")
            if not source.is_file():
                raise ValueError(f"설치에 필요한 파일이 없습니다. {name}")
            pending[name] = source, digest
            for parent in dest.parents:
                if parent == pc or parent.exists():
                    break
                new_dirs.add(parent.relative_to(pc))
        after = edition_at(MIXED, stage)
        # These files belong to a previous layer. Repair them without claiming ownership
        # in the next layer, so rolling back the new scenes preserves the earlier ones.
        for name, (source, digest) in repairs.items():
            replace(source, safe(pc, name), digest)
        if before == after:
            for name, (source, digest) in pending.items():
                replace(source, safe(pc, name), digest)
            if repairs or pending:
                return "기존 설치에 누락된 출력 모듈 또는 개인 패치 파일을 복구했습니다."
            return "한·일 네이티브 출력이 이미 적용되어 있습니다."

        layer = safe(pc, Path(BACKUP_DIR) / f"stage-{stage}")
        if layer.exists():
            raise ValueError("이 단계에 기존 복원 기록이 있습니다.")
        with tempfile.TemporaryDirectory(prefix=".ever-native-text-", dir=pc) as directory:
            work = Path(directory)
            old = EDITIONS[before]
            new = EDITIONS[after]
            if old[0] != new[0]:
                (work / CORE[0]).write_bytes(display_executable(pc / CORE[0]))
            if old[1] != new[1]:
                items = archive_items(pc / CORE[1])
                if old[0] == PC_EXE_HASH:
                    items = [(raw, native_scene(raw.rstrip(b"\0").decode("ascii"), data)) for raw, data in items]
                if changes:
                    items = replace_scenes(items, changes)
                (work / CORE[1]).write_bytes(xfl_image(items))
            saved = work / "original"
            saved.mkdir()
            for i, name in enumerate(CORE):
                if new[i] != old[i] and file_sha(work / name) != new[i]:
                    raise ValueError(f"원작 PC판에 결합한 결과가 검증된 해시와 다릅니다. {name}")
                shutil.copyfile(pc / name, saved / name)
                if file_sha(saved / name) != old[i]:
                    raise ValueError(f"백업 도중 원작 게임 파일이 변경됐습니다. {name}")
            record = {"format": 1, "before": before, "after": after,
                      "added": {k: v[1] for k, v in pending.items()},
                      "created_dirs": [p.as_posix() for p in sorted(new_dirs, key=lambda p: (-len(p.parts), str(p)))]}
            (saved / "state.json").write_text(json.dumps(record, ensure_ascii=False, indent=2), encoding="utf-8")
            layer.parent.mkdir(exist_ok=True)
            saved.rename(layer)
            try:
                for name, (path, digest) in pending.items():
                    replace(path, safe(pc, name), digest)
                # Publish the local renderer and owned media before switching the running image.
                for name in reversed(CORE):
                    if (work / name).exists():
                        os.replace(work / name, safe(pc, name))
                (layer / "committed").touch(exist_ok=False)
            except BaseException:
                undo_layer(pc, layer)
                raise
        return "한·일 네이티브 출력과 선택한 추가 시나리오를 적용했습니다." if changes else "한·일 네이티브 출력을 적용했습니다."
