"""Input gate for the Japanese v0 release. The installed hactool handles NCA extraction."""
import contextlib
import ctypes
from ctypes import wintypes
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import uuid
from zipfile import BadZipFile, ZipFile

TITLE_ID = '01008dc019f7a000'
PROGRAM_SHA = 'c42b8f9c3264aac430621b504d509262843d10f46e09553e8b26531f536638de'
PROGRAM = PROGRAM_SHA[:32] + '.nca'
PROGRAM_BYTES = 3_502_129_152
NSP_BYTES = 3_502_469_968
NSP_SHA = 'de815862eb168dcdc34f17b7f8219f7d73293f70b4bebcb7db8c45e52d853d68'
RAR_BYTES = 3_511_401_261
RAR_SHA = 'ac32f71f2d6f022b7cddbdab764ba7b2534e847720c3e6737b34dd148f0d6541'
FORMATS = {'.nsp', '.rar', '.7z', '.zip'}
BLOCK = 4 << 20


def digest_path(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read_exact(stream, size):
    result = bytearray()
    while len(result) < size:
        chunk = stream.read(size - len(result))
        if not chunk:
            raise ValueError('NSP 데이터가 예상한 크기보다 짧습니다.')
        result.extend(chunk)
    return bytes(result)


def pfs_members(stream):
    header = read_exact(stream, 16)
    magic, count, name_bytes, _ = struct.unpack('<4sIII', header)
    if magic != b'PFS0' or not 0 < count <= 512 or not 0 < name_bytes <= 512 * 1024:
        raise ValueError('PFS0 NSP 머리 정보가 올바르지 않습니다.')
    table, names = read_exact(stream, count * 24), read_exact(stream, name_bytes)
    members = {}
    for offset, size, name_at, _ in struct.iter_unpack('<QQII', table):
        end = names.find(b'\0', name_at)
        if end <= name_at:
            raise ValueError('NSP 항목 이름 범위가 잘못되었습니다.')
        name = names[name_at:end].lower()
        if re.fullmatch(rb'[a-z0-9_. -]{1,160}', name) is None or name in members:
            raise ValueError('NSP에 중복되거나 지원하지 않는 항목 이름이 있습니다.')
        members[name] = (offset, size)
    if members.get(PROGRAM.encode(), (None, None))[1] != PROGRAM_BYTES:
        raise ValueError('지원하는 에버메이든 일본판 v0 프로그램이 NSP에 없습니다.')
    tickets = [name for name in members if re.fullmatch((TITLE_ID + '[0-9a-f]{16}' + r'\.tik').encode(), name)]
    if len(tickets) != 1 or not 0x2B0 <= members[tickets[0]][1] <= 0x4000:
        raise ValueError('일본판 v0 프로그램에 맞는 티켓을 확인할 수 없습니다.')
    last = 0
    for offset, size in sorted(members.values()):
        if offset < last or offset + size > 8 << 30:
            raise ValueError('NSP 항목 범위가 겹치거나 지원 범위를 넘습니다.')
        last = offset + size
    return header + table + names, members, tickets[0]


def read_nsp(stream, nca_out=None):
    header, members, ticket_name = pfs_members(stream)
    whole = hashlib.sha256(header)
    program_digest = hashlib.sha256()
    position = 0
    ticket = bytearray()
    for label, (at, size) in sorted(members.items(), key=lambda row: row[1]):
        while position < at:
            chunk = read_exact(stream, min(at - position, BLOCK))
            position += len(chunk)
            whole.update(chunk)
        left = size
        while left:
            chunk = read_exact(stream, min(left, BLOCK))
            whole.update(chunk)
            if label == PROGRAM.encode():
                program_digest.update(chunk)
                if nca_out is not None:
                    nca_out.write(chunk)
            elif label == ticket_name:
                ticket.extend(chunk)
            left -= len(chunk)
            position += len(chunk)
    trailer = 0
    while chunk := stream.read(BLOCK):
        trailer += len(chunk)
        if trailer > 16 << 20:
            raise ValueError('NSP 뒤에 다른 파일이 이어졌습니다. NSP 하나만 선택하세요.')
        whole.update(chunk)
    if program_digest.hexdigest() != PROGRAM_SHA:
        raise ValueError('NSP 프로그램 NCA의 SHA-256이 일본판 v0와 다릅니다.')
    rights = bytes.fromhex(ticket_name[:-4].decode())
    if ticket[0x2a0:0x2b0] != rights or len(ticket[0x180:0x190]) != 16:
        raise ValueError('선택한 티켓이 일본판 v0 원본 프로그램과 일치하지 않습니다.')
    return whole.hexdigest(), len(header) + position + trailer, rights, bytes(ticket[0x180:0x190])


def selected_archive_tool(configured):
    if configured:
        path = Path(configured).resolve()
    else:
        candidate = shutil.which('7z.exe') or shutil.which('tar.exe')
        if not candidate:
            raise ValueError('RAR/7z를 읽을 7-Zip 7z.exe 또는 Windows tar.exe가 필요합니다.')
        path = Path(candidate)
    if not path.is_file():
        raise ValueError('압축 해제 도구의 실행 경로를 확인하세요.')
    if path.name.lower() not in {'tar.exe', 'bsdtar.exe', '7z.exe', '7zz.exe'}:
        raise ValueError('--archiver에는 tar.exe 또는 정식 7-Zip의 7z.exe를 지정하세요.')
    return path


def input_rom(source, archiver=None, nca_out=None):
    ext = source.suffix.lower()
    if ext == '.nsp':
        with source.open('rb') as stream:
            return read_nsp(stream, nca_out)
    if ext == '.zip':
        try:
            with ZipFile(source) as archive:
                rows = [r for r in archive.infolist() if not r.is_dir() and r.filename.lower().endswith('.nsp')]
                if len(rows) != 1:
                    raise ValueError('ZIP 안에는 에버메이든 원본 NSP가 하나 있어야 합니다.')
                with archive.open(rows[0]) as stream:
                    return read_nsp(stream, nca_out)
        except BadZipFile as err:
            raise ValueError('ZIP 무결성 검사에 실패했습니다.') from err
    if ext not in {'.rar', '.7z'}:
        raise ValueError('일본판 v0 NSP 또는 NSP 하나가 담긴 RAR·7z·ZIP을 선택하세요.')
    tool = selected_archive_tool(archiver)
    bsdtar = tool.name.lower() in {'tar.exe', 'bsdtar.exe'}
    # (fix4 H-21 ②) bsdtar matches --include case-sensitively: an archive's EVERMAIDEN.NSP was skipped (7-Zip ignores case)
    args = (['-xOf', str(source), '--include', '*.[Nn][Ss][Pp]'] if bsdtar else
            ['x', '-so', '-bd', '-y', '-r', '--', str(source), '*.nsp'])
    with subprocess.Popen([str(tool), *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE) as child:
        errors = bytearray()

        def collect():
            while msg := child.stderr.read(65536):
                if len(errors) < 4096:
                    errors.extend(msg[:4096 - len(errors)])

        thread = threading.Thread(target=collect, daemon=True)
        thread.start()
        try:
            result = read_nsp(child.stdout, nca_out)
        except BaseException:
            if child.poll() is None:
                child.kill()
            raise
        finally:
            child.stdout.close()
            status = child.wait()
            thread.join()
        if status and not (bsdtar and status == 1 and b'RAR solid archive support unavailable' in errors
                           and result[:2] == (NSP_SHA, NSP_BYTES)):
            raise ValueError(f'압축 도구 종료 코드 {status}. 완전한 NSP 또는 다른 압축 도구를 지정하세요.')
        return result


@contextlib.contextmanager
def secret_pipe(name, data):
    """A one-use local byte-stream pipe compatible with hactool's ordinary Windows FILE reads."""
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    k.CreateNamedPipeW.argtypes = [wintypes.LPCWSTR] + [wintypes.DWORD] * 6 + [ctypes.c_void_p]
    k.CreateNamedPipeW.restype = wintypes.HANDLE
    k.ConnectNamedPipe.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    k.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                            ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
    for api in ('FlushFileBuffers', 'DisconnectNamedPipe', 'CloseHandle'):
        getattr(k, api).argtypes = [wintypes.HANDLE]
    handle = k.CreateNamedPipeW(name, 2 | 0x80000, 8, 1, 65536, 65536, 200, None)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())

    def serve():
        try:
            if k.ConnectNamedPipe(handle, None) or ctypes.get_last_error() == 535:
                count = wintypes.DWORD()
                buf = ctypes.create_string_buffer(data)
                k.WriteFile(handle, buf, len(data), ctypes.byref(count), None)
                k.FlushFileBuffers(handle)
                k.DisconnectNamedPipe(handle)
        finally:
            k.CloseHandle(handle)

    worker = threading.Thread(target=serve, daemon=True)
    worker.start()
    try:
        yield name
    finally:
        worker.join(0.1)
        if worker.is_alive():
            # A tool that failed before opening its pipe must not strand a worker or handle.
            try:
                with open(name, 'rb', buffering=0) as discarded:
                    while discarded.read(65536):
                        pass
            except OSError:
                pass
            worker.join(1)


def extract_nca(program, rights, encrypted_ticket, keys, hactool, dest, *, exefs_only=False):
    if os.name != 'nt':
        raise ValueError('NCA 추출에는 Windows x64용 hactool 1.4.0이 필요합니다.')
    if not keys or not Path(keys).is_file() or not hactool or not Path(hactool).is_file():
        raise ValueError('최초 추출에는 본인 키 파일 --keys와 hactool.exe --hactool 경로가 필요합니다.')
    accept = re.compile(r'(header_key|titlekek_[0-9a-f]{2}|key_area_key_application_[0-9a-f]{2})')
    material = bytearray()
    for line in Path(keys).read_text(encoding='utf-8-sig').splitlines():
        key, sep, value = line.partition('=')
        key, value = key.strip(), value.strip()
        if sep and accept.fullmatch(key) and len(value) in (32, 64) and re.fullmatch('[0-9a-fA-F]+', value):
            material.extend(f'{key} = {value}\n'.encode('ascii'))
    dest.mkdir(parents=True)
    (dest / 'exefs').mkdir()
    options = ['--exefsdir=exefs']
    if not exefs_only:
        (dest / 'romfs').mkdir()
        options.append('--romfsdir=romfs')
    prefix = r'\\.\pipe\evermaiden-' + uuid.uuid4().hex
    # hactool 1.4 supports XDG_CONFIG_HOME/switch/title.keys. Neither pipe stores a disk file.
    env = dict(os.environ, XDG_CONFIG_HOME=prefix)
    title_line = rights.hex().encode('ascii') + b' = ' + encrypted_ticket.hex().encode('ascii') + b'\n'
    alias = dest / 'program.nca'
    if program == dest.parent / 'program.nca':
        path_arg = r'..\program.nca'
    else:
        # hactool 1.4 uses ANSI for the input NCA path. A local hard link lets it open an ASCII name.
        try:
            os.link(program, alias)
            path_arg = 'program.nca'
        except OSError:
            path_arg = str(program)
    try:
        with secret_pipe(prefix + '-prod', bytes(material)) as keypipe, \
             secret_pipe(prefix + r'\switch\title.keys', title_line):
            result = subprocess.run([str(Path(hactool).resolve()), '-k', keypipe, '--disablekeywarns',
                                     '-x', *options, path_arg], cwd=dest, env=env, stdin=subprocess.DEVNULL,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=1800)
    finally:
        alias.unlink(missing_ok=True)
    if result.returncode or not (dest / 'exefs' / 'main').is_file():
        # hactool diagnostics may contain key data. Only show fixed, non-secret error messages.
        detail = next((line.decode('ascii') for line in result.stderr.splitlines()
                       if re.fullmatch(rb'Failed to (?:read|write|allocate) [A-Za-z0-9 /-]{1,80}!|Invalid NCA header! Are keys correct\?', line)), '')
        free = shutil.disk_usage(dest).free / (1 << 30)
        raise ValueError(f'hactool 원본 추출 실패 (종료 코드 {result.returncode}, 남은 공간 {free:.2f} GiB). {detail}'.rstrip())


@contextlib.contextmanager
def open_game(args, locate_game, verify_game, manifest, publish):
    """Yield (game root, movable temporary extraction, already verified file count, input receipt)."""
    source = args.dump.expanduser().resolve()
    if source.is_dir():
        yield locate_game(source), False, None, {'container': 'extracted'}
        return
    if not source.is_file() or source.suffix.lower() not in FORMATS:
        raise ValueError('일본판 v0 NSP, NSP 압축 파일 또는 exefs·romfs 폴더를 선택하세요.')
    cache = Path(args.cache).expanduser().resolve() if args.cache else None
    ready = None
    if cache and cache.exists():
        if not cache.is_dir():
            raise ValueError('--cache는 ExeFS/RomFS를 담은 폴더여야 합니다.')
        if any(cache.iterdir()):
            ready = locate_game(cache)
    kind = source.suffix[1:].lower()
    receipt = {'container': kind, 'program_sha256': PROGRAM_SHA}
    if ready:
        # The shipped fingerprint is for an archive whose entire inner NSP was streamed and compared.
        if (kind == 'rar' and source.stat().st_size == RAR_BYTES and digest_path(source) == RAR_SHA):
            receipt['nsp_sha256'] = NSP_SHA
            receipt['archive_sha256'] = RAR_SHA
        else:
            receipt['nsp_sha256'] = input_rom(source, args.archiver)[0]
        print('원본 프로그램 확인. 지정한 추출 캐시의 게임 파일을 검증합니다.', flush=True)
        yield ready, False, None, receipt
        return
    if not args.keys or not Path(args.keys).is_file() or not args.hactool or not Path(args.hactool).is_file():
        raise ValueError('원본 ROM을 처음 풀려면 --keys와 --hactool을, 이미 검증할 추출본이 있으면 --cache를 지정하세요.')
    output = getattr(args, 'output', None)
    parent = cache.parent if cache else (output.expanduser().resolve().parent if output else
                                          (Path(args.work_dir).expanduser().resolve() if args.work_dir else Path(__file__).resolve().parent))
    parent.mkdir(parents=True, exist_ok=True)
    if (cache and (cache == source or cache in source.parents or
                   (output and (cache == output.expanduser().resolve() or cache in output.expanduser().resolve().parents or output.expanduser().resolve() in cache.parents)))):
        raise ValueError('ROM 파일, 새 캐시와 출력 폴더는 서로 겹칠 수 없습니다.')
    with tempfile.TemporaryDirectory(prefix='.evermaiden-rom-', dir=parent) as tmp:
        work = Path(tmp)
        program = Path(args.nca_cache).expanduser().resolve() if args.nca_cache else work / 'program.nca'
        if args.nca_cache:
            if not program.is_file() or program.stat().st_size != PROGRAM_BYTES or digest_path(program) != PROGRAM_SHA:
                raise ValueError('--nca-cache의 프로그램 NCA가 일본판 v0와 일치하지 않습니다.')
        required = PROGRAM_BYTES + (0 if args.nca_cache else PROGRAM_BYTES)
        if shutil.disk_usage(work).free < required:
            raise ValueError('최초 추출 공간이 부족합니다. --cache에 기존 추출본을 지정하거나 --nca-cache로 기존 프로그램 NCA를 재사용하세요.')
        output_stream = contextlib.nullcontext(None) if args.nca_cache else program.open('xb')
        with output_stream as sink:
            whole, _, rights, ticket = input_rom(source, args.archiver, sink)
        receipt['nsp_sha256'] = whole
        extracted = work / 'game'
        print('일본판 v0 프로그램 해시 확인. 로컬 hactool로 ExeFS·RomFS를 추출합니다.', flush=True)
        extract_nca(program, rights, ticket, args.keys, args.hactool, extracted)
        if not args.nca_cache:
            program.unlink()
        count = verify_game(extracted, manifest)
        if cache:
            publish(extracted, cache)
            yield cache, False, count, receipt
        else:
            yield extracted, True, count, receipt

