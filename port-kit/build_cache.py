"""Reuse local generated-C objects only when the new source, compiler and header inputs match."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def compiler_identity(toolchain, project=PROJECT):
    script = project / 'build.py'
    spec = importlib.util.spec_from_file_location('evermaiden_build_recipe', script)
    recipe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(recipe)
    clang = toolchain / 'clang.exe'
    # Preprocessing the same headers captures effective CRT, intrinsics, target and predefined macros.
    probe = subprocess.run([str(clang), *recipe.GENFLAGS, '-E', '-P', '-dD', '-x', 'c', '-'],
                           input=b'#include "cpu.h"\n#include "simd.h"\n', capture_output=True, check=True)
    return {'build_py': sha(script), 'compiler': sha(clang), 'headers': hashlib.sha256(probe.stdout).hexdigest(),
            'flags': [flag for flag in recipe.GENFLAGS if not flag.startswith('-I')]}


def seal(build, path, toolchain):
    build = build.resolve()
    manifest = {'format': 1, 'identity': compiler_identity(toolchain), 'root': str(build), 'files': {}}
    headers = max((PROJECT/'runtime'/n).stat().st_mtime_ns for n in ('cpu.h','simd.h','simd_fp.h'))
    for module in ('main','subsdk0','sdk'):
        for src in sorted((build/'generated'/module).glob('*.c')):
            obj = build/'obj/gen'/module/(src.stem+'.o')
            if not obj.is_file():
                continue
            before = obj.stat()
            source_stat = src.stat()
            if before.st_mtime_ns < max(headers, source_stat.st_mtime_ns):
                continue
            source_hash, object_hash = sha(src), sha(obj)
            if (obj.stat().st_mtime_ns, src.stat().st_mtime_ns) != (before.st_mtime_ns,source_stat.st_mtime_ns):
                continue
            manifest['files'][module+'/'+src.name] = [source_hash,object_hash]
    if not manifest['files']:
        raise ValueError('아직 유효한 생성 C 오브젝트가 없습니다.')
    path.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.NamedTemporaryFile('w',encoding='utf8',dir=path.parent,delete=False) as stream:
        temp=Path(stream.name)
        json.dump(manifest,stream,separators=(',',':'))
    try:
        os.replace(temp,path)
    finally:
        temp.unlink(missing_ok=True)
    return len(manifest['files'])


def reuse(path, generated, objects, toolchain, project=PROJECT):
    manifest = json.loads(path.read_text(encoding='utf8'))
    if manifest.get('format')!=1 or manifest.get('identity')!=compiler_identity(toolchain,project):
        return 0
    root = Path(manifest['root'])/'obj/gen'
    count=0
    for module in ('main','subsdk0','sdk'):
        for new in (generated/module).glob('*.c'):
            expected=manifest['files'].get(module+'/'+new.name)
            if not expected or sha(new)!=expected[0]:
                continue
            obj=root/module/(new.stem+'.o')
            if not obj.is_file() or sha(obj)!=expected[1]:
                continue
            destination=objects/'gen'/module/obj.name
            destination.parent.mkdir(parents=True,exist_ok=True)
            shutil.copyfile(obj,destination)
            if sha(destination)!=expected[1]:
                destination.unlink()
                continue
            count+=1
    return count


if __name__=='__main__':
    p=argparse.ArgumentParser(description='이미 정상 빌드된 로컬 오브젝트를 해시로 등록')
    p.add_argument('build',type=Path)
    p.add_argument('manifest',type=Path)
    p.add_argument('--toolchain',type=Path,required=True)
    a=p.parse_args()
    print(f'로컬 생성 오브젝트 {seal(a.build,a.manifest,a.toolchain)}개 기록')
