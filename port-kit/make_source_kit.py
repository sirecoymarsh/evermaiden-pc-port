"""Archive only the generator, Windows runtime sources, build recipe and kit metadata."""
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile
import argparse
import hashlib
import json
import os
import tempfile

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent


def native_sources():
    paths = [PROJECT / 'build.py', PROJECT / 'LICENSE-LASRecomp']
    paths += [PROJECT / 'gen' / n for n in ('analyze.py', 'gen.py', 'lifter.py', 'nso.py', 'simd_c.py')]
    rt = PROJECT / 'runtime'
    paths += [p for p in rt.rglob('*') if p.is_file() and p.suffix in {'.c','.cpp','.h','.hpp'}
              and '_la' not in p.relative_to(rt).parts]
    paths += [rt / 'hle' / 'hle_symbols.txt', rt / 'platform' / 'windows.manifest', rt / 'ui/fonts/evermaiden-menu-serif.ttf']
    imgui = PROJECT / 'third_party' / 'imgui'
    paths += [imgui / n for n in ('imconfig.h', 'imgui.h', 'imgui_internal.h', 'imstb_rectpack.h',
               'imstb_textedit.h','imstb_truetype.h','imgui.cpp','imgui_draw.cpp','imgui_tables.cpp',
               'imgui_widgets.cpp','backends/imgui_impl_vulkan.h','backends/imgui_impl_vulkan.cpp','LICENSE.txt')]
    smaa = PROJECT / 'third_party' / 'smaa'
    paths += [smaa / n for n in ('SMAA.hlsl','Textures/SearchTex.h','Textures/AreaTex.h','LICENSE.txt')]
    return paths


def source_files():
    paths = native_sources() + [HERE / name for name in (
        'make_pc_port.py', 'make_source_kit.py', 'make_portable_kit.py', 'rom_input.py', 'build_cache.py', '사용법.md', '먼저 읽어주세요.txt', '에버메이든 PC 포팅 만들기.cmd',
        'supported-v0.json', 'approved-ui-v1.json', 'LICENSE-NotoSansCJK.txt', 'ui_delta.py', 'make_ui_delta.py',
        'approved-ui-pc.json', 'korean-ui-pc.kpatch', 'original-pc-files.json', '원작 PC판 추가 노벨 이식.cmd')]
    paths += [HERE / 'xdelta3' / n for n in ('xdelta3.exe', 'VCRUNTIME140.dll', 'xdelta3-LICENSE.txt', 'xdelta3-NOTICE.txt')]
    story_dir = HERE / 'story' if (HERE / 'story' / 'story_delta.py').is_file() else PROJECT / 'scenario-ko'
    paths += [story_dir / n for n in ('story_delta.py', 'approved-story-v1.json', 'korean-story-v1.kpatch')]
    map_dir = HERE / 'map' if (HERE / 'map' / 'map_delta.py').is_file() else PROJECT / 'map-ko'
    paths += [map_dir / n for n in ('map_delta.py', 'approved-map-v1.json', 'korean-map-v1.kpatch')]
    return sorted(paths)


def source_entries():
    entries = {}
    for path in source_files():
        name = path.relative_to(PROJECT).as_posix()
        if path.parent == PROJECT / 'scenario-ko':
            name = 'port-kit/story/' + path.name
        elif path.parent == PROJECT / 'map-ko':
            name = 'port-kit/map/' + path.name
        entries[name] = path
    for name in ('에버메이든 PC 포팅 만들기.cmd', '원작 PC판 추가 노벨 이식.cmd'):
        entries[name] = HERE / name

    # Keep the original-PC tool runnable in place with its own Python, Tcl and DLLs.
    original = PROJECT / 'pc-original'
    if not original.is_dir():
        original = PROJECT / 'ui-ko/pc-original-native/배포/에버메이든 추가 노벨 이식'
    approved = json.loads((HERE / 'original-pc-files.json').read_bytes())['files']
    for name, expected in approved.items():
        path = (original / name).resolve()
        if not path.is_relative_to(original.resolve()) or not path.is_file():
            raise ValueError(f'원작 PC판 이식 도구의 파일을 확인하세요: {name}')
        with path.open('rb') as stream:
            if hashlib.file_digest(stream, 'sha256').hexdigest() != expected:
                raise ValueError(f'원작 PC판 이식 도구 파일이 승인본과 다릅니다: {name}')
        entries['pc-original/' + name] = path
    return entries


def main():
    p = argparse.ArgumentParser(description='에버메이든 Windows 포팅 소스 묶음 생성')
    p.add_argument('output', type=Path, help='새 ZIP 파일')
    out = p.parse_args().output.expanduser().resolve()
    if out.exists():
        p.error(f'출력 ZIP이 이미 있습니다: {out}')
    out.parent.mkdir(parents=True, exist_ok=True)
    files = source_entries()
    fd, name = tempfile.mkstemp(suffix='.zip', prefix='.evermaiden-', dir=out.parent)
    os.close(fd)
    temp = Path(name)
    try:
        with ZipFile(temp, 'w', ZIP_DEFLATED, compresslevel=6) as archive:
            for name, path in sorted(files.items()):
                archive.write(path, name)
        with ZipFile(temp) as archive:
            if len(archive.namelist()) != len(set(archive.namelist())) or archive.testzip() is not None:
                raise ValueError('ZIP 검증 실패')
        temp.rename(out)
    finally:
        temp.unlink(missing_ok=True)
    with out.open('rb') as stream:
        print(f'{out} ({len(files)}개 파일, SHA-256 {hashlib.file_digest(stream,"sha256").hexdigest()})')


if __name__ == '__main__':
    main()

