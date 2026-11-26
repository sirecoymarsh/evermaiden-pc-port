"""Build the Windows port from the player's Japanese v0 NSP, archive or ExeFS/RomFS.

Run with Python 3.11+. The check command only needs the standard library.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from rom_input import open_game

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent
BASES = {'main': '0x7000000000', 'subsdk0': '0x7001000000', 'sdk': '0x7002000000'}


def locate_game(path):
    path = path.expanduser().resolve()
    for folder in (path, path / 'extracted'):
        if (folder / 'exefs').is_dir() and (folder / 'romfs').is_dir():
            return folder
    raise ValueError(f'exefs 및 romfs가 함께 있는 추출 폴더를 지정하세요. 입력 경로: {path}')


def digest_file(path, copy_to=None):
    with path.open('rb') as src:
        if copy_to is None:
            return hashlib.file_digest(src, 'sha256').digest()
        digest = hashlib.sha256()
        with copy_to.open('xb') as target:
            while chunk := src.read(1024 * 1024):
                digest.update(chunk)
                target.write(chunk)
        return digest.digest()


def verify_exefs(exefs, manifest, dest=None):
    if dest:
        (dest / 'exefs').mkdir(parents=True)
    for name, expected in manifest['exefs'].items():
        path = exefs / name
        if not path.is_file():
            raise ValueError(f'ExeFS에 {name} 파일이 없습니다.')
        copied = dest / 'exefs' / name if dest else None
        if digest_file(path, copied).hex() != expected:
            raise ValueError(f'exefs/{name} 파일이 에버메이든 일본판 v0와 일치하지 않습니다.')


def verify_game(game, manifest, dest=None):
    """Only copy game files that the v0 inventory identifies; stage stays private until all hashes match."""
    verify_exefs(game / 'exefs', manifest, dest)
    count = 0
    for group, expected in manifest['romfs'].items():
        folder = game / 'romfs' / group
        if not folder.is_dir():
            raise ValueError(f'romfs/{group} 폴더가 없습니다.')
        with os.scandir(folder) as entries:
            files = sorted(entries, key=lambda e: e.name)
        layout = hashlib.sha256()
        for entry in files:
            if not entry.is_file(follow_symlinks=False):
                raise ValueError(f'romfs/{group} 안의 파일 구성이 v0와 다릅니다.')
            size = entry.stat().st_size
            layout.update(entry.name.encode('utf-8') + b'\0' + size.to_bytes(8, 'little'))
        if len(files) != expected['files'] or layout.hexdigest() != expected['layout_sha256']:
            raise ValueError(f'romfs/{group}의 파일 이름·크기 또는 개수가 v0와 다릅니다. '
                             f'발견 {len(files)}개, 원본 {expected["files"]}개.')
        target_dir = dest / 'romfs' / group if dest else None
        if target_dir:
            target_dir.mkdir(parents=True)
        content = hashlib.sha256()
        for entry in files:
            copy_to = target_dir / entry.name if target_dir else None
            content.update(digest_file(Path(entry.path), copy_to))
        if content.hexdigest() != expected['content_sha256']:
            raise ValueError(f'romfs/{group}의 파일 내용이 v0 원본과 다릅니다.')
        count += len(files)
    return count


def build_tools(configured, deps_arg):
    if os.name != 'nt':
        raise ValueError('PC 실행 파일 빌드에는 64비트 Windows가 필요합니다.')
    hints = [Path(configured)] if configured else []
    if not hints:
        if os.environ.get('EVERMAIDEN_TOOLCHAIN'):
            hints.append(Path(os.environ['EVERMAIDEN_TOOLCHAIN']))
        else:
            hints.extend([PROJECT / 'toolchain' / 'bin', Path('P:/AI/toolchains/winlibs/mingw64/bin')])
            clang = shutil.which('clang.exe')
            if clang:
                hints.append(Path(clang).parent)
    tools = next((p.resolve() for p in hints if all((p / n).is_file()
                  for n in ('clang.exe', 'clang++.exe', 'ld.lld.exe', 'windres.exe', 'libwinpthread-1.dll', 'libstdc++-6.dll',
                            'libgcc_s_seh-1.dll'))), None)
    if tools is None:
        raise ValueError('WinLibs MinGW-w64 x86_64 GCC/LLVM의 bin 폴더를 --toolchain으로 지정하세요.')
    python = [sys.executable, '-E', '-s', '-B', '-X', 'utf8']
    result = subprocess.run([*python, '-c', 'import capstone, lz4.block, unicorn; from PIL import Image'], capture_output=True)
    if result.returncode:
        raise ValueError('이 Python 환경에 capstone, lz4, unicorn, Pillow가 필요합니다. 사용법.md에서 확인하세요.')
    for path in ('build.py', 'gen/gen.py', 'runtime/hle/hle_symbols.txt', 'runtime/platform/windows.manifest',
                 'third_party/imgui/imgui.cpp', 'third_party/smaa/SMAA.hlsl', 'LICENSE-LASRecomp'):
        if not (PROJECT / path).is_file():
            raise ValueError(f'포팅 소스 또는 빌드 재료가 없습니다: {path}')
    deps = Path(deps_arg or os.environ.get('EVERMAIDEN_DEPS') or PROJECT / 'deps').expanduser().resolve()
    for entry in ('include/SDL3/SDL.h', 'include/vulkan/vulkan.h', 'include/vk_mem_alloc.h',
                  'include/shaderc/shaderc.h', 'include/libavcodec/avcodec.h', 'include/libavformat/avformat.h',
                  'include/libavutil/channel_layout.h', 'include/libavutil/imgutils.h', 'include/libavutil/time.h',
                  'include/libswresample/swresample.h', 'include/libswscale/swscale.h',
                  'lib/SDL3.lib', 'lib/libshaderc_shared.a', 'lib/libvulkan-1.a', 'bin/SDL3.dll',
                  'bin/shaderc_shared.dll', 'bin/avcodec-61.dll', 'bin/avformat-61.dll', 'bin/avutil-59.dll',
                  'bin/swresample-5.dll', 'bin/swscale-8.dll'):
        if not (deps / entry).is_file():
            raise ValueError(f'의존팩에서 {entry} 파일을 찾지 못했습니다. --deps 경로를 확인하세요: {deps}')
    for name in ('avformat','avcodec','avutil','swscale','swresample'):
        variants = (f'lib{name}.dll.a', f'lib{name}.a', f'{name}.lib')
        if not any((deps / 'lib' / candidate).is_file() for candidate in variants):
            raise ValueError(f'의존팩의 lib에서 {name} 링크 라이브러리를 찾을 수 없습니다: {deps}')
    return tools, python, deps


def verify_korean_ui(folder, original_romfs, package=None, *, header=None):
    approved = json.loads((HERE / 'approved-ui-pc.json').read_text(encoding='utf-8'))
    if digest_file(header or PROJECT / 'runtime' / 'evermaiden_ui_strings.h').hex() != approved['header_sha256']:
        raise ValueError('UI 런타임 헤더가 승인된 46개 표시 문구 버전과 다릅니다.')
    destination = package / 'korean' / 'romfs' if package else None
    if folder is None:
        from ui_delta import apply_delta
        count = apply_delta(original_romfs, destination, manifest_path=HERE/'approved-ui-pc.json')
    else:
        count = verify_local_ui(folder, original_romfs, destination, approved)
    if package:
        shutil.copyfile(HERE / 'LICENSE-NotoSansCJK.txt', package / 'korean' / 'LICENSE-NotoSansCJK.txt')
        (package / 'evermaiden-pc.ini').write_text('korean_patch=1\n', encoding='ascii')
    return count


def verify_local_ui(folder, original_romfs, destination, approved):
    folder = folder.expanduser().resolve()
    if (folder / 'romfs').is_dir():
        folder = folder / 'romfs'
    needs_delta = set()
    for row in approved['files']:
        rel = Path(row['file'])
        if rel.is_absolute() or '..' in rel.parts or rel.drive:
            raise ValueError('UI 승인 목록에 잘못된 상대 경로가 있습니다.')
        if digest_file(original_romfs / rel).hex() != row['source_sha256']:
            raise ValueError(f'UI 원본 해시가 다릅니다: {rel}')
        local = folder / rel
        if row.get('patch_format') in ('vcdiff','bundled-mp4'):
            local_sha = digest_file(local).hex() if local.is_file() else None
            if local_sha != row['patched_sha256']:
                if local_sha is not None and local_sha != row.get('previous_patched_sha256'):
                    raise ValueError(f'한국어 자료가 승인본과 다릅니다: {rel}')
                needs_delta.add(row['file'])
                continue
        if not local.is_file():
            raise ValueError(f'승인된 한국어 UI 파일이 없습니다: {rel}')
        output = destination / rel if destination else None
        if output:
            output.parent.mkdir(parents=True, exist_ok=True)
        if digest_file(local, output).hex() != row['patched_sha256']:
            raise ValueError(f'한국어 UI 결과 해시가 다릅니다: {rel}')
    if needs_delta:
        from ui_delta import apply_delta
        if apply_delta(original_romfs, destination, selected_files=needs_delta,
                       manifest_path=HERE/'approved-ui-pc.json') != len(needs_delta):
            raise ValueError('최신 화면·영상 자료가 모두 복원되지 않았습니다.')
    return len(approved['files'])


def script_pack(kind):
    project_folder = 'scenario-ko' if kind == 'story' else 'map-ko'
    required = (f'{kind}_delta.py', f'approved-{kind}-v1.json', f'korean-{kind}-v1.kpatch')
    for folder in (HERE / kind, PROJECT / project_folder):
        if all((folder / name).is_file() for name in required):
            return folder
    raise ValueError(f'한국어 {kind} v1의 승인 목록·차분·복원기가 같은 폴더에 필요합니다.')


def script_pack_hashes(kind):
    folder = script_pack(kind)
    return {f'approved_{kind}_manifest_sha256': folder / f'approved-{kind}-v1.json',
            f'korean_{kind}_delta_sha256': folder / f'korean-{kind}-v1.kpatch'}


def restore_script_pack(kind, original, target=None):
    path = script_pack(kind) / f'{kind}_delta.py'
    spec = importlib.util.spec_from_file_location(f'evermaiden_{kind}_delta', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.apply_delta(original, target)


def apply_story(game, package=None, *, fonts=False):
    target = package / 'korean' / 'romfs' if package else None
    if fonts:
        from ui_delta import apply_delta
        apply_delta(game, target, fonts_only=True, manifest_path=HERE/'approved-ui-pc.json')
        if package:
            shutil.copyfile(HERE / 'LICENSE-NotoSansCJK.txt', package / 'korean' / 'LICENSE-NotoSansCJK.txt')
            (package / 'evermaiden-pc.ini').write_text('korean_patch=1\n', encoding='ascii')
    return restore_script_pack('story', game, target), restore_script_pack('map', game, target)


def installed_languages(ui_files, story_files, map_files):
    return f'이 설치에 적용된 한국어 UI {ui_files}개 · 시나리오 {story_files}개 · 지도·알림 {map_files}개'


def replace_text(path, value, encoding='utf8'):
    with tempfile.NamedTemporaryFile('w', dir=path.parent, encoding=encoding, delete=False) as stream:
        temp = Path(stream.name)
        stream.write(value)
    try:
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def update_installed_maps(original, target, receipt, hashes):
    # This published v0 supplement revision only changes the native ruby notation in one script.
    old_manifest = 'a89a530fd5e1c5f358def2e114adb5f161483ccb521e22af58aff059833e5ad0'
    old_patch = 'ca90a8c5040f7cdbce968e5f1ca00ac7c01b24b1b18ce14e54ca728e4b6d3d06'
    new_manifest = '157de717af7319d8ee18abe8d4ffe5ec76a6fa5e6da6bd3e8ef926e5f439e25a'
    if (receipt.get('approved_map_manifest_sha256') != old_manifest
            or receipt.get('korean_map_delta_sha256') != old_patch
            or hashes['approved_map_manifest_sha256'] != new_manifest):
        return restore_script_pack('map', original, target)
    name = 'Script/scr0535.binu8'
    source = '7d0c5675dad46f11dfd0c09e3abd5ded5bd3671a60acbbd32c4fa3d8c7b8f08b'
    previous = '18de0992cb9b7129e1787e81718dbf290aa1af56d65faa32f8d6db243b0444e5'
    current = '1717ee0f5f43b98c7411b9f2bc9c3d4b89bce94e015c178b54030b456e6fa05c'
    dest = target / name
    if not dest.is_file() or digest_file(dest).hex() != previous:
        return restore_script_pack('map', original, target)
    if digest_file(original / name).hex() != source or not dest.resolve().is_relative_to(target.resolve()):
        raise ValueError('루비 수정 대상의 원본 또는 설치 경로가 다릅니다.')
    with tempfile.TemporaryDirectory(prefix='.map-update-', dir=target.parent) as scratch:
        work = Path(scratch)
        count = restore_script_pack('map', original, work / 'data')
        revision = work / 'data' / name
        if digest_file(revision).hex() != current:
            raise ValueError('루비 수정본의 승인 해시가 다릅니다.')
        manifest = json.loads((script_pack('map') / 'approved-map-v1.json').read_bytes())
        for row in manifest['files']:
            rel = row['file']
            existing = target / rel
            if rel != name and (not existing.is_file() or not existing.resolve().is_relative_to(target.resolve())
                                or digest_file(existing).hex() != row['patched_sha256']):
                raise ValueError(f'기존 개인 설치의 지도 파일이 이전 승인본과 다릅니다. {rel}')
        displaced = work / 'previous-file'
        if os.name == 'nt':
            import ctypes
            from ctypes import wintypes
            replace = ctypes.WinDLL('kernel32', use_last_error=True).ReplaceFileW
            replace.argtypes = [wintypes.LPCWSTR] * 3 + [wintypes.DWORD, wintypes.LPVOID, wintypes.LPVOID]
            replace.restype = wintypes.BOOL
            if not replace(str(dest), str(revision), str(displaced), 0, None, None):
                raise ctypes.WinError(ctypes.get_last_error())
        else:
            os.link(dest, displaced)
            if digest_file(displaced).hex() != previous:
                raise ValueError('적용 중 기존 지도 파일이 변경됐습니다.')
            os.replace(revision, dest)
        if digest_file(displaced).hex() not in (previous, current):
            # Preserve an unknown file if another writer replaced it between validation and publication.
            if digest_file(dest).hex() == current:
                os.replace(displaced, dest)
            else:
                import uuid
                displaced.rename(dest.with_name(f'{dest.name}.{uuid.uuid4().hex}.saved'))
            raise ValueError('동시에 수정된 지도 파일을 보존했습니다. 설치 내용을 확인하세요.')
    return count


def add_maps(installation, manifest):
    installation = installation.expanduser().resolve(strict=True)
    receipt_path = installation / '포팅정보.json'
    receipt = json.loads(receipt_path.read_text(encoding='utf8'))
    if (receipt.get('title_id') != manifest['title_id'] or receipt.get('version') != manifest['version']
            or receipt.get('approved_korean_story_files') != 183
            or receipt.get('exe_sha256') != digest_file(installation / 'evermaiden.exe').hex()):
        raise ValueError('한국어 시나리오 183개가 들어 있는 이전 일본판 v0 개인 설치 폴더를 지정하세요.')
    original = locate_game(installation / 'extracted')
    verify_exefs(original / 'exefs', manifest)
    target = installation / 'korean' / 'romfs'
    if not (target / 'Script').is_dir() or not (target / 'Script').resolve().is_relative_to(installation):
        raise ValueError('개인 설치 안에 한국어 Script 폴더가 있어야 합니다.')
    if (target / 'Script').resolve().is_relative_to(original):
        raise ValueError('지도 차분은 원본 Script 폴더에 설치할 수 없습니다.')
    paths = script_pack_hashes('map')
    hashes = {key:digest_file(path).hex() for key,path in paths.items()}
    count = update_installed_maps(original / 'romfs', target, receipt, hashes)
    if count != 19 or any(digest_file(paths[k]).hex() != v for k,v in hashes.items()):
        raise ValueError('지도·알림 19개를 복원하는 동안 지도 팩이 변경됐습니다.')
    receipt.update(approved_korean_map_files=count, **hashes)
    guide_path = installation / '먼저 읽어주세요.txt'
    guide = (guide_path.read_text(encoding='utf-8-sig') if guide_path.is_file()
             else (HERE / '먼저 읽어주세요.txt').read_text(encoding='utf8'))
    old = '한국어 시나리오를 적용하면 대사와 선택지가 한국어로 표시됩니다.'
    new = '한국어 시나리오를 적용하면 대사와 선택지, 야간 대사, 지도명, 타이틀·시스템 알림이 한국어로 표시됩니다.'
    lines = [new if line == old else line for line in guide.splitlines()
             if not line.startswith('이 설치에 적용된 한국어 UI ')]
    guide = '\n'.join(lines).rstrip() + '\n\n' + installed_languages(
        receipt['approved_korean_ui_files'], receipt['approved_korean_story_files'], count) + '\n'
    if not guide_path.is_file() or guide_path.read_text(encoding='utf-8-sig') != guide:
        replace_text(guide_path, guide, 'utf-8-sig')
    replace_text(receipt_path, json.dumps(receipt, indent=2, ensure_ascii=False)+'\n')
    print(f'개인 설치에 한국어 지도·알림 {count}개를 적용했습니다. {installation}')


def checked_destination(game, out):
    out = out.expanduser().resolve()
    if game == out or game in out.parents or out in game.parents:
        raise ValueError('추출 원본과 설치 폴더는 서로 겹칠 수 없습니다.')
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        raise ValueError(f'설치 폴더가 비어 있지 않습니다: {out}')
    return out


def publish(package, out):
    was_empty = out.is_dir()
    if was_empty:
        out.rmdir()  # Only succeeds while empty. Windows rename also refuses to replace an existing directory.
    try:
        package.rename(out)
    except OSError:
        if was_empty and not out.exists():
            out.mkdir()
        raise


def export_ui(game, out, manifest, story=False):
    out = checked_destination(game, out)
    verify_exefs(game / 'exefs', manifest)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.evermaiden-ui-', dir=out.parent) as scratch:
        stage = Path(scratch).resolve()
        if stage.parent != out.parent:
            raise RuntimeError('임시 폴더 경계가 잘못되었습니다.')
        count = verify_korean_ui(None, game / 'romfs', stage)
        story_count, map_count = apply_story(game / 'romfs', stage) if story else (0, 0)
        publish(stage / 'korean', out)
    print(f'한국어 UI {count}개, 시나리오 {story_count}개, 지도·알림 {map_count}개를 복원했습니다. {out}')


def snapshot_native(dest):
    from make_source_kit import native_sources
    hashes = {}
    for path in sorted(native_sources()):
        name = path.relative_to(PROJECT)
        target = dest / name
        target.parent.mkdir(parents=True, exist_ok=True)
        hashes[name.as_posix()] = digest_file(path,target).hex()
        shutil.copystat(path,target)
    if ({p.relative_to(PROJECT).as_posix() for p in native_sources()} != set(hashes) or
            any(digest_file(PROJECT/name).hex() != value for name,value in hashes.items())):
        raise ValueError('포팅 소스가 준비 도중 변경됐습니다. 변경 저장을 마친 뒤 다시 실행하세요.')
    identity = hashlib.sha256(json.dumps(hashes,sort_keys=True,separators=(',',':')).encode('utf8')).hexdigest()
    return identity


def build_game(game, out, jobs, toolchain, manifest, korean_root, deps_arg, use_delta=False, *,
               reference_data=False, movable=False, verified=None, input_receipt=None, story=False, object_cache=None):
    out = checked_destination(game, out)
    tools, python, deps = build_tools(toolchain, deps_arg)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.evermaiden-', dir=out.parent) as scratch:
        work = Path(scratch).resolve()
        if work.parent != out.parent:
            raise RuntimeError('임시 폴더가 설치 대상의 상위 폴더에 속하지 않습니다.')
        compiler_root = work / 'compiler'
        native_identity = snapshot_native(compiler_root)
        package = work / 'package'
        (package / 'hd' / 'romfs').mkdir(parents=True)
        tmp = work / 'tmp'
        tmp.mkdir()
        env = dict(os.environ, TEMP=str(tmp), TMP=str(tmp), EVERMAIDEN_TOOLCHAIN=str(tools), EVERMAIDEN_DEPS=str(deps),
                   EVERMAIDEN_BUILD_OUT=str(package), EVERMAIDEN_BUILD_GEN=str(work / 'generated'),
                   EVERMAIDEN_BUILD_OBJ=str(work / 'obj'), PYTHONDONTWRITEBYTECODE='1')
        env['PATH'] = str(tools) + os.pathsep + env.get('PATH', '')
        print('원본을 검증하여 설치 사본을 준비합니다.', flush=True)
        staged = package / 'extracted'
        if reference_data:
            import _winapi
            if movable:
                raise ValueError('공간 절약 설치에는 계속 보관할 --cache 또는 추출 폴더가 필요합니다.')
            files = verified if verified is not None else verify_game(game, manifest)
            _winapi.CreateJunction(str(game), str(staged))
        elif movable:
            files = verified
            game.rename(staged)
        else:
            files = verify_game(game, manifest, staged)
        language_inputs = {}
        if korean_root or use_delta or story:
            language_inputs['approved_ui_manifest_sha256'] = HERE / 'approved-ui-pc.json'
        if use_delta or korean_root or story:
            language_inputs['korean_ui_delta_sha256'] = HERE / 'korean-ui-pc.kpatch'
        if story:
            language_inputs.update(script_pack_hashes('story'))
            language_inputs.update(script_pack_hashes('map'))
        language_hashes = {label:digest_file(path).hex() for label,path in language_inputs.items()}
        ui_files = (verify_korean_ui(korean_root, staged / 'romfs', package, header=compiler_root/'runtime/evermaiden_ui_strings.h')
                    if korean_root or use_delta else 0)
        story_files, map_files = apply_story(staged / 'romfs', package, fonts=not ui_files) if story else (0, 0)
        if any(digest_file(path).hex()!=language_hashes[label] for label,path in language_inputs.items()):
            raise ValueError('복원하는 동안 한국어 팩이 변경됐습니다. 현재 승인본으로 다시 실행하세요.')
        for name, base in BASES.items():
            generated = work / 'generated' / name
            generated.mkdir(parents=True)
            command = [*python, str(compiler_root / 'gen' / 'gen.py'), name,
                       str(package / 'extracted' / 'exefs' / name), base, str(generated), '--simd', 'c']
            if name == 'sdk':
                command += ['--hle', str(compiler_root / 'runtime' / 'hle' / 'hle_symbols.txt')]
            print(f'{name} 코드를 생성합니다.', flush=True)
            with (work / (name + '.log')).open('wb') as log:
                status = subprocess.run(command, cwd=compiler_root / 'gen', env=env, stdout=log,
                                        stderr=subprocess.STDOUT, creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS)
            if status.returncode:
                logtail = (work / (name + '.log')).read_text(encoding='utf-8', errors='replace').splitlines()[-12:]
                raise RuntimeError(f'{name} 코드 생성 실패 ({status.returncode})\n' + '\n'.join(logtail))
        reused = 0
        if object_cache:
            from build_cache import reuse
            reused = reuse(Path(object_cache), work/'generated', work/'obj', tools, compiler_root)
            print(f'현재 생성 코드·컴파일러와 일치한 로컬 오브젝트 {reused}개를 재사용합니다.', flush=True)
        command = [*python, str(compiler_root / 'build.py'), '--jobs', str(jobs)]
        subprocess.run(command, cwd=compiler_root, env=env, creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS, check=True)
        exe = package / 'evermaiden.exe'
        receipt = {'title_id': manifest['title_id'], 'version': manifest['version'], 'romfs_files': files,
                   'input': input_receipt or {'container': 'extracted'},
                   'native_sources_sha256': native_identity, 'reused_generated_objects': reused, 'references_existing_data': reference_data, 'approved_korean_ui_files': ui_files,
                   'approved_korean_story_files': story_files, 'approved_korean_map_files': map_files, 'story_fonts_only': bool(story and not ui_files),
                   'exe_sha256': digest_file(exe).hex(), 'supported_manifest_sha256': digest_file(HERE/'supported-v0.json').hex()}
        receipt.update(language_hashes)
        for name in ('SDL3.dll','avcodec-61.dll','avformat-61.dll','avutil-59.dll','swscale-8.dll',
                     'swresample-5.dll','shaderc_shared.dll','libwinpthread-1.dll','libgcc_s_seh-1.dll','libstdc++-6.dll'):
            if not (package / name).is_file():
                raise RuntimeError(f'설치에 필요한 라이브러리를 찾지 못했습니다: {name}')
        shutil.copyfile(compiler_root / 'LICENSE-LASRecomp', package / 'LICENSE-LASRecomp')
        guide = (HERE / '먼저 읽어주세요.txt').read_text(encoding='utf-8').rstrip()
        contents = installed_languages(ui_files, story_files, map_files)
        (package / '먼저 읽어주세요.txt').write_text(guide + '\n\n' + contents + '\n', encoding='utf-8-sig')
        (package / '포팅정보.json').write_text(json.dumps(receipt, indent=2, ensure_ascii=False)+'\n', encoding='utf-8')
        publish(package, out)
    print(f'완료. 게임 실행 파일은 {out / "evermaiden.exe"}입니다.', flush=True)


def interactive(source=None):
    if not source:
        typed = input('NSP·압축 파일 또는 추출 폴더 경로 (Enter: 파일 선택, D: 폴더 선택) ').strip().strip('"')
        if typed.casefold() in ('', 'd'):
            from tkinter import Tk, filedialog
            root = Tk()
            root.withdraw()
            try:
                source = (filedialog.askdirectory(parent=root, title='에버메이든 추출 폴더') if typed else
                          filedialog.askopenfilename(parent=root, title='에버메이든 일본판 v0 원본',
                          filetypes=[('NSP · 압축 파일', '*.nsp *.rar *.7z *.zip'), ('모든 파일', '*.*')]))
            finally:
                root.destroy()
        else:
            source = typed
    if not source:
        raise ValueError('선택한 원본이 없습니다.')
    output = input('새 설치 폴더 (Enter: 원본 검사) ').strip().strip('"')
    argv = ['build', source, output] if output else ['check', source]
    can_reference = Path(source).is_dir()
    if Path(source).is_file():
        cache = input('기존 ExeFS·RomFS 폴더 또는 새 추출 캐시 경로 (Enter: 환경 설정 사용) ').strip().strip('"')
        if cache:
            argv += ['--cache', cache]
        cache_hint = cache or os.environ.get('EVERMAIDEN_DUMP_CACHE')
        can_reference = bool(cache_hint)
        if not cache_hint or not any((Path(cache_hint)/d/'exefs').is_dir() for d in ('', 'extracted')):
            for option, env, label in (('--keys','EVERMAIDEN_KEYS','본인의 로컬 키 파일'),
                                       ('--hactool','EVERMAIDEN_HACTOOL','hactool.exe')):
                if not os.getenv(env):
                    value = input(label+' 경로 ').strip().strip('"')
                    if value:
                        argv += [option, value]
    yes = ('y','yes','네','예')
    if output and can_reference and input('원본 폴더를 연결해 약 3.5GB를 절약할까요? [y/N] ').strip().casefold() in yes:
        argv.append('--reference-data')
    if input('한국어 UI와 영상을 적용할까요? [Y/n] ').strip().casefold() in ('', *yes):
        argv.append('--korean')
    if input('한국어 시나리오를 적용할까요? [Y/n] ').strip().casefold() in ('', *yes):
        argv.append('--korean-story')
    return argv


def main(argv=None):
    p = argparse.ArgumentParser(description='에버메이든 스위치 일본판 v0 Windows 포팅 도구')
    sub = p.add_subparsers(dest='mode', required=True)
    addition = sub.add_parser('add-maps', help='이전 한국어 개인 설치에 지도·알림 19개 추가')
    addition.add_argument('installation', type=Path, help='이 도구로 만든 기존 개인 설치 폴더')
    for mode, help_text in [('check', '원본 검사'), ('build', '검증 후 Windows판 빌드'), ('ui', '한국어 파일 복원')]:
        action = sub.add_parser(mode, help=help_text)
        action.add_argument('dump', type=Path, help='원본 NSP, NSP를 담은 RAR·ZIP·7z 또는 ExeFS·RomFS 폴더')
        action.add_argument('--cache', type=Path, default=os.getenv('EVERMAIDEN_DUMP_CACHE'),
                            help='같은 원본의 추출 폴더 또는 추출해 보관할 새 캐시')
        action.add_argument('--keys', type=Path, default=os.getenv('EVERMAIDEN_KEYS'), help='최초 추출용 로컬 키 파일')
        action.add_argument('--hactool', type=Path, default=os.getenv('EVERMAIDEN_HACTOOL') or shutil.which('hactool.exe'),
                            help='최초 추출용 hactool 1.4.0 실행 파일')
        action.add_argument('--nca-cache', type=Path, help='이미 추출한 동일 프로그램 NCA를 재사용')
        action.add_argument('--archiver', type=Path, help='RAR/7z 스트리밍용 7z.exe 또는 tar.exe')
        action.add_argument('--work-dir', type=Path, help='최초 검사 중 작업 폴더 (기본값: port-kit 디렉터리)')
        action.add_argument('--korean-story', action='store_true', help='한국어 시나리오, 야간 대사·지도·알림과 한글 글꼴 적용')
        if mode == 'ui':
            action.add_argument('output', type=Path, help='복원한 한국어 romfs를 담을 새 폴더')
            continue
        languages = action.add_mutually_exclusive_group()
        languages.add_argument('--korean', action='store_true', help='한국어 UI를 복원하고 동봉된 한국어 영상 4편을 설치')
        languages.add_argument('--korean-root', type=Path, help='별도로 준비한 승인 한국어 UI 파일을 사용')
        if mode == 'build':
            action.add_argument('output', type=Path, help='새 설치 폴더 또는 빈 폴더')
            action.add_argument('--object-cache', type=Path, help='이전에 정상 빌드한 생성 C 오브젝트의 로컬 해시 목록')
            action.add_argument('--reference-data', action='store_true', help='재복사 없이 검증한 추출 폴더를 설치에 연결')
            action.add_argument('--deps', type=Path, help='include, lib, bin이 있는 x64 빌드 의존팩 폴더')
            action.add_argument('--toolchain', metavar='BIN', help='WinLibs MinGW-w64 GCC/LLVM x64 bin 폴더')
            action.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2)//2))
    if argv is None:
        argv = sys.argv[1:]
        if not argv or (len(argv) == 1 and Path(argv[0]).exists()):
            argv = interactive(argv[0] if argv else None)
    args = p.parse_args(argv)
    if args.mode == 'build':
        if args.jobs <= 0:
            raise ValueError('--jobs 값은 1 이상이어야 합니다.')
        if args.reference_data and args.dump.is_file() and not args.cache:
            raise ValueError('--reference-data에는 계속 보관할 --cache 경로가 필요합니다.')
    manifest = json.loads((HERE / 'supported-v0.json').read_text(encoding='utf-8'))
    if args.mode == 'add-maps':
        add_maps(args.installation, manifest)
        return
    with open_game(args, locate_game, verify_game, manifest, publish) as (game, movable, verified, receipt):
        if args.mode == 'ui':
            if args.dump.is_file() and verified is None:
                verify_game(game, manifest)
            export_ui(game, args.output, manifest, args.korean_story)
        elif args.mode == 'check':
            count = verified if verified is not None else verify_game(game, manifest)
            if args.korean_root or args.korean:
                ui_count = verify_korean_ui(args.korean_root, game / 'romfs')
                print(f'선택한 한국어 UI {ui_count}개 해시가 일치합니다.')
            if args.korean_story:
                story_count, map_count = apply_story(game / 'romfs', fonts=not(args.korean_root or args.korean))
                print(f'선택한 한국어 시나리오 {story_count}개, 지도·알림 {map_count}개 해시가 일치합니다.')
            print(f'원본 일치. 일본판 {manifest["version"]}, 타이틀 {manifest["title_id"]}, '
                  f'ExeFS {len(manifest["exefs"])}개, RomFS {count:,}개.')
        else:
            build_game(game, args.output, args.jobs, args.toolchain, manifest, args.korean_root, args.deps, args.korean,
                       reference_data=args.reference_data, movable=movable, verified=verified, input_receipt=receipt,
                       story=args.korean_story, object_cache=args.object_cache)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError, EOFError) as error:
        print(f'포팅 도구: {error}', file=sys.stderr)
        sys.exit(1)

