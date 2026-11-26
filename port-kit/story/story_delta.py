"""Restore selected Korean story resources from the player's hash-matched original."""
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import tempfile
from zipfile import BadZipFile, ZipFile


HERE = Path(__file__).resolve().parent
TITLE = '01008DC019F7A000'
HEADER = b'EMST\x01'
SPAN = struct.Struct('<III')
SCRIPT_PATH = re.compile(r'Script/(?:scr[0-9]{4}|eventmode|replaymode)\.binu8\Z')


def sha(data):
    return hashlib.sha256(data).hexdigest()


def xor_source(data, source, at):
    if not data:
        return b''
    if not source:
        raise ValueError('빈 원본 리소스입니다.')
    size = len(source)
    return bytes(value ^ source[(at+i) % size] for i,value in enumerate(data))


def restore(original, recipe):
    if not recipe.startswith(HEADER):
        raise ValueError('시나리오 차분 버전이 다릅니다.')
    cursor = len(HEADER)
    previous = 0
    result = bytearray()
    while cursor < len(recipe):
        if cursor + SPAN.size > len(recipe):
            raise ValueError('시나리오 차분 머리가 잘렸습니다.')
        at, remove, add = SPAN.unpack_from(recipe, cursor)
        cursor += SPAN.size
        if at < previous or at + remove > len(original) or cursor + add > len(recipe):
            raise ValueError('시나리오 차분의 원본 또는 대체 구간이 잘못되었습니다.')
        result.extend(original[previous:at])
        result.extend(xor_source(recipe[cursor:cursor+add], original, at))
        previous = at + remove
        cursor += add
    result.extend(original[previous:])
    return bytes(result)


def _read_outputs(original_romfs, patch_path, manifest_path):
    manifest = json.loads(Path(manifest_path).read_text(encoding='utf-8'))
    if manifest.get('schema') != 1 or manifest.get('title_id') != TITLE:
        raise ValueError('지원하지 않는 시나리오 차분 목록입니다.')
    if patch_path is None:
        package = manifest['delta']['file']
        if Path(package).name != package:
            raise ValueError('잘못된 시나리오 차분 파일 이름입니다.')
        patch_path = Path(manifest_path).parent/package
    rows = manifest['files']
    outputs = {}
    try:
        with Path(patch_path).open('rb') as fp:
            if hashlib.file_digest(fp,'sha256').hexdigest() != manifest['delta']['sha256']:
                raise ValueError('시나리오 차분 패키지 SHA-256이 다릅니다.')
            fp.seek(0)
            with ZipFile(fp) as archive:
                expected = [f'spans/{i:03d}.bin' for i in range(len(rows))]
                if archive.namelist() != expected:
                    raise ValueError('시나리오 차분 구성 파일이 목록과 다릅니다.')
                for name,row in zip(expected,rows):
                    rel = row['file']
                    if SCRIPT_PATH.fullmatch(rel) is None or rel in outputs:
                        raise ValueError('허용하지 않은 시나리오 대상입니다.')
                    source = (Path(original_romfs)/rel).read_bytes()
                    if sha(source) != row['source_sha256']:
                        raise ValueError(f'시나리오 원본 SHA-256이 다릅니다. {rel}')
                    patched = restore(source,archive.read(name))
                    if len(patched) != row['size'] or sha(patched) != row['patched_sha256']:
                        raise ValueError(f'시나리오 복원 결과 SHA-256이 다릅니다. {rel}')
                    outputs[rel] = patched
    except (BadZipFile,KeyError,struct.error) as error:
        raise ValueError('시나리오 차분의 구조가 잘못되었습니다.') from error
    return outputs


def _publish(outputs,root):
    root = Path(root).resolve()
    work = []
    for name,data in outputs.items():
        target = root/name
        if not target.resolve().is_relative_to(root):
            raise ValueError(f'대본 출력이 지정 폴더를 벗어납니다. {name}')
        if target.exists():
            if target.read_bytes() != data:
                raise ValueError(f'다른 내용의 기존 시나리오 파일이 있습니다. {name}')
        else:
            work.append((target,data))
    created = []
    try:
        for target,data in work:
            target.parent.mkdir(parents=True,exist_ok=True)
            with tempfile.NamedTemporaryFile(prefix='.story-',dir=target.parent,delete=False) as fp:
                temp = Path(fp.name)
                try:
                    fp.write(data)
                    fp.flush()
                except BaseException:
                    fp.close()
                    temp.unlink(missing_ok=True)
                    raise
            try:
                if os.name == 'nt':
                    os.rename(temp,target)
                else:
                    os.link(temp,target)
                created.append((target,sha(data)))
            except FileExistsError:
                if target.read_bytes() != data:
                    raise ValueError(f'다른 작업이 시나리오 파일을 만들었습니다. {target.name}')
            finally:
                temp.unlink(missing_ok=True)
    except BaseException:
        for target,expected in reversed(created):
            if target.is_file() and sha(target.read_bytes()) == expected:
                target.unlink()
        raise


def apply_delta(original_romfs,target_romfs=None,patch_path=None,*,manifest_path=None):
    """Verify all files. When supplied, install only the named resources under target_romfs."""
    outputs = _read_outputs(original_romfs,patch_path,manifest_path or HERE/'approved-story-v1.json')
    if target_romfs is not None:
        original_root = Path(original_romfs).resolve()
        target_root = Path(target_romfs).resolve()
        if target_root == original_root or target_root.is_relative_to(original_root):
            raise ValueError('원본 RomFS와 분리된 시나리오 출력 폴더가 필요합니다.')
        _publish(outputs,target_root)
    return len(outputs)
