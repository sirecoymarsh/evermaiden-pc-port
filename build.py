"""Build the EVERMAIDEN recomp: runtime (runtime/) + generated game code (build/generated) -> evermaiden.exe.

usage: build.py [--only rt|gen] [--jobs N] [--no-link]
Compiles with the WinLibs clang (x86_64-w64-windows-gnu), only what changed, at below-normal priority.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.stdout.reconfigure(encoding='utf-8', errors='replace')
ROOT = Path(__file__).resolve().parent
RT = ROOT / 'runtime'
DEPS = Path(os.environ.get('EVERMAIDEN_DEPS', ROOT / 'deps'))
TP = ROOT / 'third_party'
OUT = Path(os.environ.get('EVERMAIDEN_BUILD_OUT', str(ROOT / 'build')))  # (another folder: tools/port/make_pc_port.py)
GEN = Path(os.environ.get('EVERMAIDEN_BUILD_GEN', OUT / 'generated'))
OBJ = Path(os.environ.get('EVERMAIDEN_BUILD_OBJ', OUT / 'obj'))
TOOL = Path(os.environ.get('EVERMAIDEN_TOOLCHAIN', 'P:/AI/toolchains/winlibs/mingw64/bin'))  # (a bundle: its own toolchain\bin)
CC, CXX, WINDRES = TOOL / 'clang.exe', TOOL / 'clang++.exe', TOOL / 'windres.exe'

OSFLAGS = ['-D_WIN32_WINNT=0x0A00', '-D_FILE_OFFSET_BITS=64', '-D_POSIX_THREAD_SAFE_FUNCTIONS', '-D_CRT_RAND_S', '-DWIN32_LEAN_AND_MEAN',
           '-DNOMINMAX']
INC = ['-I' + str(RT), '-I' + str(RT / 'nvn'), '-I' + str(DEPS / 'include'), '-I' + str(OBJ / 'inc'),
       '-I' + str(TP / 'smaa' / 'Textures'), '-I' + str(TP / 'imgui'), '-I' + str(TP / 'imgui' / 'backends')]
RTFLAGS = ['-O2', '-g', '-fno-strict-aliasing', '-Wall', '-Wno-unused-function', '-Wno-unused-variable',
           '-Wno-unused-but-set-variable'] + INC + OSFLAGS
CXXFLAGS = ['-O2', '-g', '-std=c++17'] + INC + OSFLAGS
GENFLAGS = ['-O1', '-fno-strict-aliasing', '-Wno-return-type', '-Wno-unused-label', '-fvisibility=hidden',
            '-I' + str(RT), '-D_FILE_OFFSET_BITS=64', '-march=x86-64-v3']
LIBS = ['-L' + str(DEPS / 'lib'), str(DEPS / 'lib' / 'SDL3.lib'), '-lavformat', '-lavcodec', '-lavutil', '-lswscale', '-lswresample',
        '-lvulkan-1', '-lshaderc_shared', '-lws2_32', '-lwinmm', '-lole32', '-lshell32', '-lcomdlg32', '-luuid',
        '-ldbghelp', '-lpsapi', '-lbcrypt', '-lpowrprof', '-lsetupapi']
RT_SKIP = {'_la'}
BELOW_NORMAL = 0x00004000


def runtime_sources():
    srcs = []
    for p in sorted(RT.rglob('*')):
        if p.suffix not in ('.c', '.cpp') or RT_SKIP & set(p.relative_to(RT).parts):
            continue
        if p.parent == RT / 'platform' and p.name != 'windows.c':
            continue
        srcs.append(p)
    return srcs


# Dear ImGui (third_party/imgui, LASRecomp's copy with its Vulkan backend change): the PC conveniences' screens
# (runtime/ui/evermaiden_ui.cpp) draw with it on the overlay pass
IMGUI = [TP / 'imgui' / n for n in ('imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp')] +         [TP / 'imgui' / 'backends' / 'imgui_impl_vulkan.cpp']


def gen_sources():
    return sorted(p for m in ('main', 'subsdk0', 'sdk') for p in (GEN / m).glob('*.c'))


def newest(paths):
    return max((p.stat().st_mtime for p in paths), default=0)


def generated_includes():
    inc = OBJ / 'inc'
    inc.mkdir(parents=True, exist_ok=True)
    smaa = inc / 'smaa_hlsl.inc'
    src = TP / 'smaa' / 'SMAA.hlsl'
    if not smaa.exists() or smaa.stat().st_mtime < src.stat().st_mtime:
        lines = src.read_bytes().replace(b'\r', b'').decode('latin-1').split('\n')
        out = []
        for l in lines:
            l = ''.join(ch if ord(ch) < 128 else '?' for ch in l)
            out.append('"' + l.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
        smaa.write_text('\n'.join(out) + '\n', encoding='ascii')
    # (EVERMAIDEN) the characters the PC conveniences' screens and notices use (runtime/ui/*.cpp, runtime/evermaiden_*.c), so
    # ImGui's font atlas holds just those: all 11,172 Hangul syllables at three sizes overflowed it (glyphs went missing)
    glyphs = inc / 'pc_glyphs.inc'
    srcs = list((RT / 'ui').glob('*.cpp')) + list(RT.glob('*.c'))
    if srcs and (not glyphs.exists() or glyphs.stat().st_mtime < max(q.stat().st_mtime for q in srcs)):
        chars = sorted({ch for q in srcs for ch in q.read_text(encoding='utf-8') if 127 < ord(ch) < 0x10000})
        content = '"' + ''.join('\\u%04x' % ord(c) for c in chars) + '"\n'
        if not glyphs.exists() or glyphs.read_text(encoding='ascii') != content:
            glyphs.write_text(content, encoding='ascii')
    menu_face = RT / 'ui/fonts/evermaiden-menu-serif.ttf'
    font_include = inc / 'evermaiden_menu_serif.inc'
    if not font_include.exists() or font_include.stat().st_mtime < menu_face.stat().st_mtime:
        data = menu_face.read_bytes()
        lines = [','.join(str(v) for v in data[i:i + 32]) + ',' for i in range(0, len(data), 32)]
        font_include.write_text('\n'.join(lines) + '\n', encoding='ascii')
    variants = inc / 'shader_variants.inc'
    if not variants.exists():
        variants.write_text('""\n', encoding='ascii')  # (no shipped shader variant list for EVERMAIDEN yet)


def portrait_icon(romfs):
    """Compose Alouette's open-mouth expression from the player's v0 artwork."""
    from io import BytesIO
    from PIL import Image

    sprites = romfs / 'Stand'
    with Image.open(sprites / 'st00101.png') as body, Image.open(sprites / 'st00103.png') as expression:
        # st00101.spm places these layers at (-571,-949) and (-79,-815).
        face = body.convert('RGBA')
        face.alpha_composite(expression.convert('RGBA'), (492, 134))
        face = face.crop((449, 51, 697, 299))
    canvas = Image.new('RGBA', face.size, (245, 237, 227, 255))
    canvas.alpha_composite(face)
    master = canvas.resize((256, 256), Image.Resampling.LANCZOS)
    sizes = [(n, n) for n in (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)]
    output = BytesIO()
    master.save(output, format='ICO', sizes=sizes)
    return output.getvalue()


def windows_manifest_object(romfs=None):
    """Embed the UTF-8 manifest and the taskbar icon for a Windows build."""
    source = RT / 'platform' / 'windows.manifest'
    folder = OBJ / 'platform'
    folder.mkdir(parents=True, exist_ok=True)
    data = source.read_bytes()
    if romfs is None:
        roots = [OUT / 'extracted/romfs']
        if os.environ.get('EVERMAIDEN_ICON_ROMFS'):
            roots.append(Path(os.environ['EVERMAIDEN_ICON_ROMFS']))
        if os.environ.get('LARECOMP_DATA_ROOT'):
            roots.append(Path(os.environ['LARECOMP_DATA_ROOT']) / 'extracted/romfs')
        roots.extend((ROOT / 'extracted/romfs', ROOT / 'build/testdata/extracted/romfs'))
        romfs = next((p for p in roots if all((p / 'Stand' / name).is_file()
                     for name in ('st00101.png', 'st00103.png'))), None)
    if romfs is None:
        raise ValueError("알루에트 아이콘에 쓸 원본을 찾을 수 없습니다. EVERMAIDEN_ICON_ROMFS에 원본 RomFS 폴더를 지정하세요.")
    icon = portrait_icon(romfs)
    obj = folder / ('manifest-' + hashlib.sha256(data + icon).hexdigest()[:24] + '.o')
    if obj.is_file():
        return obj
    # Use relative ASCII input names for GNU windres's preprocessor on Windows.
    env = dict(os.environ, PATH=str(TOOL) + os.pathsep + os.environ.get('PATH', ''))
    with tempfile.TemporaryDirectory(prefix='manifest-', dir=folder) as scratch:
        run = Path(scratch)
        (run / 'windows.manifest').write_bytes(data)
        (run / 'alouette.ico').write_bytes(icon)
        resource = '1 24 "windows.manifest"\n1 ICON "alouette.ico"\n'
        (run / 'app.rc').write_text(resource, encoding='ascii')
        subprocess.run([str(WINDRES), '--preprocessor', 'clang', '--preprocessor-arg=-E',
                        '--preprocessor-arg=-xc', '--preprocessor-arg=-DRC_INVOKED',
                        '-i', 'app.rc', '-O', 'coff', '-o', 'manifest.o'],
                       cwd=run, env=env, check=True)
        os.replace(run / 'manifest.o', obj)
    return obj


def compile_one(job):
    src, obj, cmd = job
    obj.parent.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, encoding='utf-8', errors='replace',
                           creationflags=BELOW_NORMAL, timeout=300)
    except subprocess.TimeoutExpired:
        # a giant function (one with an all-labels dispatch) can take clang -O1 an hour: build that file at -O0
        print(f'  slow: {src.name} at -O0', flush=True)
        cmd = ['-O0' if a == '-O1' else a for a in cmd]
        p = subprocess.run(cmd, capture_output=True, text=True, encoding='utf-8', errors='replace',
                           creationflags=BELOW_NORMAL)
    return src, obj, p.returncode, p.stdout + p.stderr, time.time() - t0


def build(jobs, only, link, out_name='evermaiden.exe'):
    generated_includes()
    work = []
    rt_hdr = newest(list(RT.rglob('*.h')) + list((DEPS / 'include').rglob('*.h')) + list((OBJ / 'inc').glob('*.inc')))
    if only in (None, 'rt'):
        for s in runtime_sources():
            o = OBJ / 'rt' / s.relative_to(RT).with_suffix('.o')
            if o.exists() and o.stat().st_mtime > max(s.stat().st_mtime, rt_hdr):
                continue
            flags = CXXFLAGS if s.suffix == '.cpp' else RTFLAGS
            work.append((s, o, [str(CXX if s.suffix == '.cpp' else CC)] + flags + ['-c', str(s), '-o', str(o)]))
        for s in IMGUI:
            o = OBJ / 'imgui' / (s.stem + '.o')
            if o.exists() and o.stat().st_mtime > s.stat().st_mtime:
                continue
            work.append((s, o, [str(CXX)] + CXXFLAGS + ['-c', str(s), '-o', str(o)]))
    gen_hdr = newest([RT / 'cpu.h', RT / 'simd.h', RT / 'simd_fp.h'])
    if only in (None, 'gen'):
        for s in gen_sources():
            o = OBJ / 'gen' / s.parent.name / (s.stem + '.o')
            if o.exists() and o.stat().st_mtime > max(s.stat().st_mtime, gen_hdr):
                continue
            work.append((s, o, [str(CC)] + GENFLAGS + ['-c', str(s), '-o', str(o)]))
    # big generated files first: they bound the wall time
    work.sort(key=lambda w: -w[0].stat().st_size)
    print(f'compiling {len(work)} files with {jobs} jobs', flush=True)
    failed = 0
    t0 = time.time()
    with ThreadPoolExecutor(jobs) as ex:
        for i, (src, obj, rc, log, dt) in enumerate(ex.map(compile_one, work), 1):
            if rc:
                failed += 1
                print(f'FAIL {src}\n{log[-6000:]}', flush=True)
            elif log.strip() and 'warning' in log and src.is_relative_to(RT):
                print(f'warn {src.relative_to(RT)}: {log.count("warning:")} warnings', flush=True)
            if i % 25 == 0 or i == len(work):
                print(f'  {i}/{len(work)} done, {time.time() - t0:.0f}s', flush=True)
    if failed:
        print(f'{failed} files failed', flush=True)
        return 1
    if not link:
        return 0
    objs = sorted((OBJ / 'rt').rglob('*.o')) + sorted((OBJ / 'gen').rglob('*.o')) + sorted((OBJ / 'imgui').rglob('*.o'))
    live = {OBJ / 'rt' / s.relative_to(RT).with_suffix('.o') for s in runtime_sources()}
    live |= {OBJ / 'imgui' / (s.stem + '.o') for s in IMGUI}
    live |= {OBJ / 'gen' / s.parent.name / (s.stem + '.o') for s in gen_sources()}
    objs = [o for o in objs if o in live]
    objs.append(windows_manifest_object())
    rsp = OBJ / 'link.rsp'
    rsp.write_text('\n'.join('"' + str(o).replace('\\', '/') + '"' for o in objs), encoding='utf-8')
    exe = OUT / out_name  # (evermaiden-dev.exe while the player runs evermaiden.exe: a running exe can't be replaced)
    # (a window app: no console; runtime/platform/windows.c logs to lasrecomp.log when stderr isn't redirected)
    cmd = [str(CXX), '-fuse-ld=lld', '-pthread', '-g', '-Wl,--stack,16777216', '-Wl,--error-limit=0',
           '-Wl,--subsystem,windows', '-o', str(exe), '@' + str(rsp)] + LIBS
    print(f'linking {len(objs)} objects', flush=True)
    t1 = time.time()
    p = subprocess.run(cmd, capture_output=True, text=True, encoding='utf-8', errors='replace')
    if p.returncode:
        print(p.stdout + p.stderr)
        return 1
    print(f'linked {exe} ({exe.stat().st_size / 1e6:.0f} MB) in {time.time() - t1:.0f}s', flush=True)
    for dll in (DEPS / 'bin').glob('*.dll'):
        target = OUT / dll.name
        if not target.exists() or target.stat().st_size != dll.stat().st_size:
            shutil.copy2(dll, target)
    for dll in ('libwinpthread-1.dll', 'libc++.dll', 'libunwind.dll', 'libgcc_s_seh-1.dll', 'libstdc++-6.dll'):
        src = TOOL / dll
        if src.exists() and not (OUT / dll).exists():
            shutil.copy2(src, OUT / dll)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--only', choices=('rt', 'gen'))
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) - 4))
    ap.add_argument('--no-link', action='store_true')
    ap.add_argument('--out', default='evermaiden.exe')
    a = ap.parse_args()
    sys.exit(build(a.jobs, a.only, not a.no_link, a.out))


if __name__ == '__main__':
    main()
