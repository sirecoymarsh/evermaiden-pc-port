"""Install the Korean map, night-dialogue and system-message supplement for the verified Switch v0."""
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import struct
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
TITLE = "01008DC019F7A000"
FILE = re.compile(r"Script/(?:scr05(?:1[1-5]|2[1-4]|3[1-5]|4[1-3])|title|system)\.binu8\Z")
def sha(data):
    return hashlib.sha256(data).hexdigest()

def unpack_script(data):
    if data[:9] != b"VER-1.00\0" or len(data) < 25:
        raise ValueError("지원하지 않는 지도 대본입니다.")
    count, = struct.unpack_from("<I", data, 17)
    at = 21 + count * 8
    main, = struct.unpack_from("<I", data, at)
    at += 4 + main * 8
    size, = struct.unpack_from("<I", data, at)
    at += 4
    prefix = data[:at]
    strings = []
    for _ in range(size):
        length, = struct.unpack_from("<I", data, at)
        at += 4
        if length < 1 or at + length > len(data) or data[at+length-1] != 0:
            raise ValueError("원본 문자열 표를 읽을 수 없습니다.")
        strings.append(data[at:at+length-1].decode("utf-8"))
        at += length
    return prefix, strings, data[at:]

def pack_script(prefix, strings, tail):
    parts = [prefix]
    for text in strings:
        field = text.encode("utf-8") + b"\0"
        parts.extend([struct.pack("<I",len(field)),field])
    parts.append(tail)
    return b"".join(parts)

def publish(outputs, target):
    # Use the story installer's collision checks, atomic renames and rollback in both layouts.
    main = next((f for f in (HERE.parent/"story"/"story_delta.py", HERE.parent/"scenario-ko"/"story_delta.py") if f.is_file()),None)
    if main is None:
        raise ValueError("지도 보충팩과 함께 제공된 시나리오 설치기가 필요합니다.")
    spec=importlib.util.spec_from_file_location("evermaiden_map_story_installer", main)
    module=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module._publish(outputs, target)

def apply_delta(original_romfs, target_romfs=None):
    manifest = json.loads((HERE/"approved-map-v1.json").read_bytes())
    if manifest["schema"] != 1 or manifest["title_id"] != TITLE:
        raise ValueError("지원하지 않는 지도 보충팩입니다.")
    rows=manifest["files"]
    sources=Path(original_romfs).resolve()
    archive=HERE/"korean-map-v1.kpatch"
    if sha(archive.read_bytes()) != manifest["delta"]["sha256"]:
        raise ValueError("지도 보충팩 SHA-256이 다릅니다.")
    with ZipFile(archive) as bundle:
        if bundle.namelist() != ["fields.json"]:
            raise ValueError("지도 보충팩 파일 구성이 다릅니다.")
        changes=json.loads(bundle.read("fields.json"))
    names=[r["file"] for r in rows]
    if len(set(names)) != 19 or len(names) != 19 or sorted(changes) != sorted(names):
        raise ValueError("지도 보충팩의 원본 목록이 다릅니다.")
    output={}
    for row in rows:
        name=row["file"]
        if not FILE.fullmatch(name):
            raise ValueError("지원하지 않는 지도 대본 경로입니다.")
        data=(sources/name).read_bytes()
        if sha(data) != row["source_sha256"]:
            raise ValueError(f"지도 원본 SHA-256이 다릅니다. {name}")
        prefix, strings, tail=unpack_script(data)
        for index, replacement in changes[name]:
            strings[index]=replacement
        result=pack_script(prefix,strings,tail)
        if sha(result) != row["patched_sha256"] or len(result) != row["size"]:
            raise ValueError(f"지도 복원 결과 SHA-256이 다릅니다. {name}")
        output[name]=result
    if target_romfs is not None:
        target=Path(target_romfs).resolve()
        if target==sources or target.is_relative_to(sources):
            raise ValueError("원본과 분리된 출력 폴더가 필요합니다.")
        publish(output,target)
    return len(output)
