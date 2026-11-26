"""Make the offline player kit from the source release and the verified common Windows build tools."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
from zipfile import ZipFile, ZIP_DEFLATED, ZIP_STORED

from make_source_kit import HERE, PROJECT, source_entries


def files_in(folder):
    if not folder.is_dir():
        raise ValueError(f'빌드 도구 폴더를 찾을 수 없습니다: {folder}')
    for file in sorted(folder.rglob('*')):
        rel = file.relative_to(folder)
        if file.is_file() and '__pycache__' not in rel.parts and file.suffix not in {'.pyc', '.pyo'}:
            yield rel, file


def kit_files(shared, winlibs, deps):
    entries = {}

    def add(name, path):
        name = Path(name).as_posix()
        if name in entries or not path.is_file():
            raise ValueError(f'중복 또는 누락된 파일: {name}')
        entries[name] = path

    def add_tree(name, folder):
        for rel, path in files_in(folder):
            add(Path(name) / rel, path)

    for name, path in source_entries().items():
        add(name, path)
    add('사용법.md', HERE / '사용법.md')
    for name in ('python', 'toolchain', 'hactool'):
        add_tree(name, shared / name)
    for name in ('windres.exe', 'libintl-8.dll'):
        if f'toolchain/bin/{name}' not in entries:
            add('toolchain/bin/' + name, winlibs / name)
    add_tree('deps', deps)
    for rel, path in files_in(shared / 'vcrt'):
        if 'deps/bin/' + rel.as_posix() not in entries:
            add(Path('deps/bin') / rel, path)

    import PIL
    from importlib.metadata import distribution, version
    if sys.version_info[:3] != (3, 11, 9) or version('Pillow') != '12.3.0':
        raise ValueError('제작에는 Windows CPython 3.11.9와 Pillow 12.3.0이 필요합니다.')
    pillow = Path(PIL.__file__).resolve().parent
    if 'python/Lib/site-packages/PIL/__init__.py' not in entries:
        add_tree('python/Lib/site-packages/PIL', pillow)
        meta = next(Path(distribution('Pillow').locate_file('')).glob('pillow-12.3.0.dist-info'))
        add_tree('python/Lib/site-packages/' + meta.name, meta)
    base = Path(sys.base_prefix)
    for name in ('Lib/tkinter', 'tcl'):
        if not any(k.startswith('python/' + name + '/') for k in entries):
            add_tree('python/' + name, base / name)
    for name in ('_tkinter.pyd', 'tcl86t.dll', 'tk86t.dll'):
        if 'python/DLLs/' + name not in entries:
            add('python/DLLs/' + name, base / 'DLLs' / name)
    return entries


def main():
    p = argparse.ArgumentParser(description='에버메이든 Windows x64 오프라인 포팅 도구 묶음 제작')
    p.add_argument('output', type=Path)
    p.add_argument('--shared-tools', type=Path, required=True, help='검증된 ISLAND 포팅 도구의 공통 Windows 배포 폴더')
    p.add_argument('--winlibs-bin', type=Path, required=True, help='같은 WinLibs 버전의 bin 폴더')
    p.add_argument('--deps', type=Path, default=PROJECT/'deps')
    a = p.parse_args()
    out = a.output.resolve()
    if out.exists():
        p.error(f'새 ZIP 경로를 지정하세요: {out}')
    files = kit_files(a.shared_tools.resolve(), a.winlibs_bin.resolve(), a.deps.resolve())
    out.parent.mkdir(parents=True, exist_ok=True)
    fd, name = tempfile.mkstemp(prefix='.maker-', suffix='.zip', dir=out.parent)
    os.close(fd)
    temp = Path(name)
    try:
        with ZipFile(temp, 'w', ZIP_DEFLATED, compresslevel=5) as bundle:
            for name, path in sorted(files.items()):
                bundle.write(path, name, compress_type=ZIP_STORED if path.suffix == '.kpatch' else ZIP_DEFLATED)
            ui = json.loads((HERE/'approved-ui-pc.json').read_bytes())
            info = dict(game='에버메이든', title_id=ui['title_id'], platform='Windows x64',
                        entry='에버메이든 PC 포팅 만들기.cmd', original_pc_entry='원작 PC판 추가 노벨 이식.cmd',
                        original_pc_package_sha256=json.loads((HERE/'original-pc-files.json').read_bytes())['archive_sha256'],
                        ui_and_movie_assets=len(ui['files']),
                        included_movies=[row['file'] for row in ui['files'] if row.get('patch_format') == 'bundled-mp4'],
                        ui_patch_sha256=ui['delta']['sha256'], bundled_python='3.11.9', pillow='12.3.0',
                        compiler='WinLibs Clang 23 / GCC 16.2.0', hactool='1.4.0')
            bundle.writestr('도구정보.json', json.dumps(info, ensure_ascii=False, indent=2) + '\n')
        with ZipFile(temp) as bundle:
            if bundle.testzip() is not None or len(bundle.namelist()) != len(files) + 1:
                raise ValueError('휴대용 포팅 도구 ZIP 검증 실패')
        temp.rename(out)
    finally:
        temp.unlink(missing_ok=True)
    with out.open('rb') as stream:
        print(f'{out} ({len(files)+1:,}개 파일, {out.stat().st_size:,}바이트, '
              f'SHA-256 {hashlib.file_digest(stream,"sha256").hexdigest()})', flush=True)


if __name__ == '__main__':
    main()
