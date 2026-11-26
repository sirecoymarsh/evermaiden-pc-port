"""Create the Korean UI delta from the immutable Japanese and approved Korean assets."""
import argparse
import base64
import io
import json
import os
from pathlib import Path
import re
import struct
import tempfile
from zipfile import ZIP_DEFLATED, ZIP_LZMA, ZIP_STORED, ZipFile, ZipInfo

from PIL import Image
from ui_delta import FONT_MEMBER, chunks, edit_spans, pixel_base, restore_font, sfnt_tables, sha, vcdiff, xor_bytes

HERE = Path(__file__).resolve().parent


def record(out, offset, remove, data):
    out.extend(struct.pack('<III',offset,remove,len(data)))
    out.extend(data)


def xor_spans(diff, stride):
    result = bytearray()
    for line_start in range(0,len(diff),stride):
        row = diff[line_start:line_start+stride]
        clipped = row.strip(b'\0')
        if not clipped:
            continue
        start = len(row) - len(row.lstrip(b'\0'))
        prev = 0
        for zero in re.finditer(b'\0{16,}',clipped):
            if zero.start() != prev:
                part = clipped[prev:zero.start()]
                record(result,line_start+start+prev,len(part),part)
            prev = zero.end()
        if prev < len(clipped):
            part = clipped[prev:]
            record(result,line_start+start+prev,len(part),part)
    return bytes(result)


def png_recipe(source, target):
    with Image.open(io.BytesIO(source)) as old, Image.open(io.BytesIO(target)) as new:
        if (old.mode,old.size)!=(new.mode,new.size) or old.mode not in ('RGB','RGBA'):
            raise ValueError('승인된 RGB/RGBA PNG와 원본 형상이 다릅니다.')
        pixels = new.tobytes()
        diff = xor_bytes(pixel_base(old,False),pixels)
        normalize = False
        if old.mode=='RGBA':
            normalized = xor_bytes(pixel_base(old,True),pixels)
            if normalized.count(0)>diff.count(0):
                normalize, diff = True, normalized
        patch = xor_spans(diff, len(pixels)//old.height)
    before = chunks(source)
    plan = []
    level = None
    for kind,chunk in chunks(target):
        if kind==b'IDAT':
            size = len(chunk)-12
            plan.append(-size-1)
            if level is None and size>=2:
                level = {3:9, 2:6}[chunk[9]>>6]
        else:
            # Every approved ancillary byte is present in this same player's source.
            plan.append(before.index((kind,chunk)))
    return {'type':'png','zero_hidden_rgb':normalize,'level':level,'chunks':plan}, patch


def table_cells(data):
    count, = struct.unpack_from('<I',data)
    if not 0<count<=4096: raise ValueError('잘못된 datu8 열 수')
    types = struct.unpack_from(f'<{count}I',data,4)
    pos = 4+count*4
    while pos<len(data):
        for kind in types:
            start = pos
            if kind in (1,6):
                size, = struct.unpack_from('<I',data,pos)
                pos += 4+size
            else:
                pos += {2:4,3:1,5:2}[kind]
            if pos>len(data): raise ValueError('datu8 칸이 파일을 벗어납니다.')
            yield kind,start,data[start:pos]


def table_patch(source,target):
    patch = bytearray()
    for a,b in zip(table_cells(source),table_cells(target),strict=True):
        if a[0]!=b[0]: raise ValueError('표 형식 변경')
        if a[2]!=b[2]:
            if a[0] not in (1,6): raise ValueError('대상 텍스트 외 필드가 변경되었습니다.')
            record(patch,a[1],len(a[2]),b[2])
    if edit_spans(source,patch,False)!=target:
        raise ValueError('표의 비수정 부분이 다릅니다.')
    return bytes(patch)


def font_recipe(static, target):
    faces, = struct.unpack_from('>I',target,8)
    if target[:4]!=b'ttcf' or faces!=3: raise ValueError('원본의 세 면 TTC 계약이 다릅니다.')
    offsets = struct.unpack_from(f'>{faces}I',target,12)
    source_tables = sfnt_tables(static,0)
    extents = set()
    for offset in offsets:
        for tag,(start,n) in sfnt_tables(target,offset).items():
            extents.add((start,n,tag))
    cursor = literal_total = 0
    layout = []
    for start,n,tag in sorted(extents):
        if start<cursor: raise ValueError('예상하지 못한 글꼴 테이블 중첩')
        if start>cursor:
            layout.append(base64.b64encode(target[cursor:start]).decode('ascii'))
            literal_total += start-cursor
        off,source_size = source_tables[tag]
        if n!=source_size: raise ValueError(f'OFL 표 크기가 다릅니다: {tag}')
        changes = []
        if static[off:off+n]!=target[start:start+n]:
            if tag!='head': raise ValueError(f'OFL 글꼴 윤곽 정보가 다릅니다: {tag}')
            changes = [[i,a^b] for i,(a,b) in enumerate(zip(static[off:off+n],target[start:start+n])) if a!=b]
            if any(i not in (8,9,10,11) for i,_ in changes):
                raise ValueError('head 체크섬 이외의 변경')
        layout.append([tag,changes])
        cursor=start+n
    if cursor<len(target):
        layout.append(base64.b64encode(target[cursor:]).decode('ascii'))
        literal_total+=len(target)-cursor
    if literal_total>2048: raise ValueError('글꼴 차분 메타데이터에 예상보다 많은 값이 있습니다.')
    recipe={'static_sha256':sha(static),'faces':faces,'layout':layout,
            'base_font':'Noto Sans CJK KR Regular, renamed static instance, SIL OFL 1.1',
            'upstream':'https://github.com/notofonts/noto-cjk','source_vf_sha256':'7715af52f5fe77153ce5678546258993982d2da61abea8d25fb89eb5aaec5ca6'}
    if restore_font(static,recipe)!=target: raise ValueError('TTC 복원 검증 실패')
    return recipe


def put(archive,name,data,compression=ZIP_DEFLATED):
    entry=ZipInfo(name,(1980,1,1,0,0,0))
    entry.external_attr=0o100644<<16
    archive.writestr(entry,data,compress_type=compression,compresslevel=9)


def main():
    p=argparse.ArgumentParser(description='승인된 에버메이든 한국어 UI 차분 생성')
    p.add_argument('original_romfs',type=Path)
    p.add_argument('approved_romfs',type=Path)
    p.add_argument('ofl_static_ttf',type=Path)
    p.add_argument('output',type=Path)
    p.add_argument('--pc-movies', action='store_true', help='검수된 한국어 MP4 네 편을 Windows판 묶음에 그대로 넣기')
    a=p.parse_args()
    if a.output.exists(): p.error(f'출력 파일이 이미 있습니다: {a.output}')
    manifest = 'approved-ui-pc.json' if a.pc_movies else 'approved-ui-v1.json'
    approved=json.loads((HERE/manifest).read_text(encoding='utf-8'))
    recipes={'version':1,'title_id':approved['title_id'],'translator_model':approved['translator_model'],'files':{}}
    font=a.ofl_static_ttf.read_bytes()
    expected_ttc=None
    a.output.parent.mkdir(parents=True,exist_ok=True)
    fd,temp=tempfile.mkstemp(prefix='ui-delta-',dir=a.output.parent)
    os.close(fd)
    temp=Path(temp)
    try:
        with ZipFile(temp,'w') as archive:
            for idx,row in enumerate(approved['files']):
                name = row['file']
                source=(a.original_romfs/name).read_bytes()
                target=(a.approved_romfs/name).read_bytes()
                if (sha(source),sha(target))!=(row['source_sha256'],row['patched_sha256']):
                    raise ValueError(f'입력 해시가 승인 범위와 다릅니다: {name}')
                if row.get('patch_format') == 'bundled-mp4':
                    if not a.pc_movies or Path(name).parts[0] != 'Movie' or not name.endswith('.mp4'):
                        raise ValueError(f'PC판 승인 동영상 경로가 잘못되었습니다. {name}')
                    recipe,delta={'type':'movie'},None
                    put(archive,name,target,ZIP_STORED)
                elif row.get('patch_format') == 'vcdiff':
                    recipe = {'type': 'vcdiff'}
                    delta = vcdiff(a.original_romfs/name, target, encode=True)
                elif name.endswith('.png'):
                    recipe,delta=png_recipe(source,target)
                elif name.endswith('.ttc'):
                    recipe,delta={'type':'font'},None
                    if expected_ttc is None:
                        expected_ttc=sha(target)
                        recipes['font']=font_recipe(font,target)
                        put(archive,FONT_MEMBER,font,ZIP_LZMA)
                    elif sha(target)!=expected_ttc:
                        raise ValueError('승인 글꼴 세 개가 동일한 TTC 버전이 아닙니다.')
                elif name.endswith('.datu8'):
                    recipe,delta={'type':'table'},table_patch(source,target)
                elif name.endswith('.spm'):
                    recipe,delta={'type':'geometry'},xor_spans(xor_bytes(source,target),256)
                else: raise ValueError(f'알 수 없는 자원: {name}')
                if delta is not None:
                    put(archive,f'changes/{idx:03}.bin',delta,ZIP_STORED if recipe['type']=='vcdiff' else ZIP_DEFLATED)
                recipes['files'][name]=recipe
            put(archive,'recipe.json',json.dumps(recipes,ensure_ascii=False,separators=(',',':')).encode('utf-8'))
        temp.rename(a.output)
    finally:
        temp.unlink(missing_ok=True)
    print(f'{a.output}: {len(recipes["files"])}개, {a.output.stat().st_size:,} bytes, {sha(a.output.read_bytes())}')


if __name__=='__main__':main()

