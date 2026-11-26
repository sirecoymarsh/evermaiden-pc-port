"""Reconstruct approved Korean UI assets from a verified player's RomFS and the bundled delta."""
import base64
import hashlib
import io
import json
import os
import subprocess
from pathlib import Path
import struct
import zlib
from zipfile import BadZipFile, ZipFile

HERE = Path(__file__).resolve().parent
FONT_MEMBER = 'ofl/EvermaidenUI-CJK-Regular.ttf'


def sha(blob):
    return hashlib.sha256(blob).hexdigest()


def vcdiff(source, payload, *, encode=False):
    # The original leaf names are ASCII; the process working directory may be Unicode.
    exe = HERE / 'xdelta3' / 'xdelta3.exe'
    args = ['-e', '-S', 'none', '-A'] if encode else ['-d']
    env = {k: v for k, v in os.environ.items() if k.upper() != 'XDELTA'}
    result = subprocess.run([str(exe), *args, '-c', '-s', source.name],
                            cwd=source.parent, input=payload, capture_output=True, env=env)
    if result.returncode:
        raise ValueError(f'{source.name} 차분 처리 실패 ({result.returncode}): '
                         + result.stderr.decode('utf-8', 'replace')[-400:])
    return result.stdout


def chunks(raw):
    if raw[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('지원하는 PNG 서명이 아닙니다.')
    at = 8
    result = []
    while at < len(raw):
        size, = struct.unpack_from('>I', raw, at)
        end = at + size + 12
        if end > len(raw):
            raise ValueError('PNG 청크 길이가 잘못되었습니다.')
        result.append((raw[at+4:at+8], raw[at:end]))
        at = end
    return result


def xor_bytes(first, second):
    if len(first) != len(second):
        raise ValueError('XOR 입력 길이가 다릅니다.')
    return (int.from_bytes(first, 'little') ^ int.from_bytes(second, 'little')).to_bytes(len(first), 'little')


def pixel_base(image, normalize):
    if normalize:
        if image.mode != 'RGBA':
            raise ValueError('투명색 정리는 RGBA 원본에만 적용됩니다.')
        image = image.copy()
        mask = image.getchannel('A').point([255] + [0] * 255)
        image.paste((0, 0, 0, 0), mask=mask)
    return image.tobytes()


def edit_spans(original, patch, use_xor):
    out = bytearray()
    src_pos = patch_pos = 0
    while patch_pos < len(patch):
        offset, remove, size = struct.unpack_from('<III', patch, patch_pos)
        patch_pos += 12
        if offset < src_pos or offset + remove > len(original) or patch_pos + size > len(patch):
            raise ValueError('차분 구간이 원본 범위를 벗어납니다.')
        replacement = patch[patch_pos:patch_pos+size]
        if use_xor:
            replacement = xor_bytes(original[offset:offset+remove], replacement)
        out.extend(original[src_pos:offset])
        out.extend(replacement)
        src_pos = offset + remove
        patch_pos += size
    out.extend(original[src_pos:])
    return bytes(out)


def restore_png(original, recipe, patch):
    try:
        from PIL import Image
    except ImportError as err:
        raise ValueError('한국어 UI PNG 복원에는 Windows용 Pillow 12.3.0이 필요합니다.') from err
    with Image.open(io.BytesIO(original)) as image:
        if image.mode not in ('RGB', 'RGBA'):
            raise ValueError(f'지원하지 않는 PNG 모드: {image.mode}')
        pixels = edit_spans(pixel_base(image, recipe['zero_hidden_rgb']), patch, True)
        restored = Image.frombytes(image.mode, image.size, pixels)
    encoded = io.BytesIO()
    restored.save(encoded, format='PNG', compress_level=recipe['level'])
    compressed = b''.join(chunk[8:-4] for kind,chunk in chunks(encoded.getvalue()) if kind==b'IDAT')
    source_chunks = chunks(original)
    offset = 0
    result = bytearray(original[:8])
    for part in recipe['chunks']:
        if part >= 0:
            kind, full = source_chunks[part]
            if kind==b'IDAT':
                raise ValueError('차분이 원본의 압축 화상을 직접 복사하려 합니다.')
            result.extend(full)
        else:
            size = -part - 1
            piece = compressed[offset:offset+size]
            if len(piece)!=size:
                raise ValueError('PNG 압축 결과 길이가 다릅니다. Windows용 Pillow 12.3.0 (zlib-ng 2.3.3)을 확인하세요.')
            result.extend(struct.pack('>I',size) + b'IDAT' + piece + struct.pack('>I',zlib.crc32(b'IDAT'+piece)))
            offset += size
    if offset != len(compressed):
        raise ValueError('PNG 인코더 결과가 승인된 청크 분할과 다릅니다. Windows용 Pillow 12.3.0 (zlib-ng 2.3.3)을 확인하세요.')
    return bytes(result)


def sfnt_tables(font, offset):
    count, = struct.unpack_from('>H',font,offset+4)
    directory = font[offset+12:offset+12+count*16]
    return {tag.decode('ascii'):(start,size) for tag,_,start,size in struct.iter_unpack('>4sIII',directory)}


def restore_font(font, recipe):
    if sha(font) != recipe['static_sha256']:
        raise ValueError('OFL 한국어 글꼴 입력의 해시가 다릅니다.')
    tables = sfnt_tables(font, 0)
    output = bytearray()
    for piece in recipe['layout']:
        if isinstance(piece, str):
            output.extend(base64.b64decode(piece,validate=True))
        else:
            tag, fixes = piece
            start, size = tables[tag]
            data = bytearray(font[start:start+size])
            for pos,delta in fixes:
                data[pos] ^= delta
            output.extend(data)
    return bytes(output)


def apply_delta(original_romfs, target_romfs=None, patch_path=None, *, fonts_only=False, selected_files=None, manifest_path=None):
    approved = json.loads((manifest_path or HERE/'approved-ui-v1.json').read_text(encoding='utf-8'))
    patch_path = Path(patch_path) if patch_path else HERE/approved['delta']['file']
    count = 0
    ready_font = None
    try:
        with patch_path.open('rb') as stream:
            if hashlib.file_digest(stream, 'sha256').hexdigest() != approved['delta']['sha256']:
                raise ValueError('한국어 UI 차분 패키지 SHA-256이 다릅니다.')
            stream.seek(0)
            with ZipFile(stream) as archive:
                recipes = json.loads(archive.read('recipe.json'))
                expected_ids = [row['file'] for row in approved['files']]
                if recipes['title_id'] != approved['title_id'] or list(recipes['files']) != expected_ids:
                    raise ValueError('차분의 타이틀 또는 승인 목록이 다릅니다.')
                for idx,row in enumerate(approved['files']):
                    name = row['file']
                    rel = Path(name)
                    if rel.is_absolute() or rel.drive or '..' in rel.parts:
                        raise ValueError('승인 목록의 상대 경로가 잘못되었습니다.')
                    recipe = recipes['files'][name]
                    kind = recipe['type']
                    if (fonts_only and kind != 'font') or (selected_files is not None and name not in selected_files):
                        continue
                    baseline = (original_romfs/rel).read_bytes()
                    if sha(baseline) != row['source_sha256']:
                        raise ValueError(f'UI 원본 해시가 다릅니다: {name}')
                    if kind == 'font':
                        if baseline[:4] != b'ttcf' or struct.unpack_from('>I',baseline,8)[0] != recipes['font']['faces']:
                            raise ValueError(f'원본 글꼴 면 구성이 다릅니다: {name}')
                        if ready_font is None:
                            ready_font = restore_font(archive.read(FONT_MEMBER),recipes['font'])
                        output = ready_font
                    elif kind == 'movie':
                        if row.get('patch_format') != 'bundled-mp4' or rel.parent != Path('Movie') or rel.suffix != '.mp4':
                            raise ValueError(f'승인 목록에 없는 영상입니다. {name}')
                        output = archive.read(name)
                    else:
                        changes = archive.read(f'changes/{idx:03}.bin')
                        if kind == 'vcdiff':
                            output = vcdiff(original_romfs/rel, changes)
                        elif kind == 'png':
                            output = restore_png(baseline,recipe,changes)
                        elif kind in ('table','geometry'):
                            output = edit_spans(baseline,changes,kind=='geometry')
                        else:
                            raise ValueError(f'알 수 없는 차분 종류: {kind}')
                    if sha(output) != row['patched_sha256']:
                        raise ValueError(f'한국어 UI 결과 해시가 다릅니다: {name}')
                    count += 1
                    if target_romfs is not None:
                        dest = target_romfs/rel
                        dest.parent.mkdir(parents=True,exist_ok=True)
                        with dest.open('xb') as sink:
                            sink.write(output)
    except (BadZipFile, KeyError, struct.error, IndexError) as err:
        raise ValueError('한국어 UI 차분 패키지 구조가 잘못되었습니다.') from err
    return count

