"""Generate C for a whole NSO module.

Usage: gen.py <name> <nso> <base> <outdir> [--hle hle_symbols.txt] [--chunk N] [--simd asm|c]

--simd: FP/SIMD/CRC32 as AArch64 inline asm (default on arm64 hosts) or portable C (default elsewhere).
"""
import argparse
import bisect
import os
import platform
import re
import struct
import sys
import time
from collections import Counter

import unicorn as uc
from unicorn import arm64_const as A

from analyze import eh_frame_functions
from lifter import Insn, Lifter, Unsupported, bits, emit_asm_batch, hx, sext
from nso import Nso, R_AARCH64_RELATIVE

SCRATCH_MEM = 0x7300000000


def sext26(w):
    v = w & 0x03FFFFFF
    return v - 0x04000000 if v & 0x02000000 else v


def fname(a):
    return f'f_{a:x}'


def sanitize(sym):
    return 'hle_' + re.sub(r'[^A-Za-z0-9_]', '_', sym)


# JP v0's small std::string constructors take their prefix from rodata and
# embed the last UTF-8 bytes in MOVZ/MOVK instructions. Some basic blocks
# serve several literals. Copy the tail while the chosen source pointer is
# live, then omit the stale store. Bulk stores can overlap that tail by one
# byte, but they read the same byte from that same source.
# (prefix load, folded tail store, source register, tail offset, byte count)
UI_LITERAL_COPIES = (
    (0x4ac0c8, 0x4ac0e8, 10, 0x28, 2),
    (0x4acf10, 0x4acf28,  8, 0x20, 4),
    (0x4acf58, 0x4acf84, 10, 0x40, 2),
    (0x4ad0dc, 0x4ad0f8,  9, 0x17, 4),
    (0x4adcd8, 0x4adcfc, 10, 0x38, 1),
    (0x4b17d8, 0x4b17f8, 10, 0x28, 2),
    (0x4b201c, 0x4b204c, 10, 0x28, 2),
    (0x4b2220, 0x4b2248, 10, 0x40, 2),
    (0x4d0860, 0x4d0880, 10, 0x28, 2),
    (0x4d0f24, 0x4d0f44, 10, 0x28, 2),
    (0x4dec28, 0x4dec44,  8, 0x20, 4),
    (0x4e31bc, 0x4e31e4, 10, 0x40, 2),
    (0x53d5e0, 0x53d600, 10, 0x28, 2),
    (0x547f3c, 0x547f54,  8, 0x20, 1),
)


# Per-present UI observations from native v0 object updates. The original method
# still runs with its own arguments and return value (qa-state/RESULTS.md).
VN_SCREEN_METHODS = (
    0x4a4390,  # CBackLogManager
    0x4b9ad8,  # CCGThumbnail
    0x4bd454,  # CCheckWindow
    0x4c0590,  # CConfigMenu
    0x4d6880,  # CExtraMode
    0x501c60,  # CHelpMenu
    0x511db4,  # CMenuBg
    0x51c820,  # CMessageWindow
    0x51fc8c,  # CNovelSelectMenu
    0x54609c,  # slot input
    0x5b2424,  # CSelectMenu
    0x5b35b0,  # CSelectMenuManager
    0x5c794c,  # CSystemMenu
)


# Every ruby hook runs after its own original LDR, including when the next
# guest PC also has an incoming branch.
VN_RUBY_LOADS = {
    0x5c2b38: (0xb9400329, 9, 1), 0x5c2b5c: (0xb9400b29, 9, 1),
    0x5c2ca8: (0xb94f8d29, 9, 1), 0x5c343c: (0xb94f8d29, 9, 1),
    0x5c34ec: (0x294022e7, 7, 2), 0x5c379c: (0xb94f8508, 8, 1),
    0x5c37c8: (0xb94f8508, 8, 1), 0x5c37d0: (0xb94f8d29, 9, 1),
}


# Native archive thumbnail availability. Only the loaded W operand is adjusted;
# the original condition and every subsequent gallery action run unchanged.
VN_REVIEW_THUMB = {
    0x4a90e0: (9, 0xb8687929, 0x34000509),  # BGM
    0x4ba378: (8, 0xb8767908, 0x34000b88),  # CG
    0x4c91b4: (8, 0xb86a7908, 0x340006c8),  # Event
    0x5416e8: (10, 0xb86a796a, 0x34000fca),  # Replay
    0x4d46e4: (8, 0xb8737908, 0x34fffec8),  # CG viewer variants
    0x4ad8b8: (13, 0xb875794d, 0x350000cd),  # previous original BGM
    0x4d52d4: (13, 0xb873794d, 0x350000cd),  # next original BGM
}

VN_TEXT_BEFORE = {
    0x4c3d40: (0x9401da60, 'em_volume_sample_start', None),
    0x5bdbd8: (0x9400752e, 'evermaiden_localize_backlog', None),
    0x5beb24: (0xb4000ac8, 'evermaiden_text_canvas', None),
    0x4baf24: (0x97ed76d5, 'evermaiden_text_vector', None),
    0x4bb5c8: (0xb9400592, 'evermaiden_text_pixel', 3),
    0x4bb5f8: (0x0ab17e31, 'evermaiden_text_pixel', 2),
    0x4bb758: (0x0b0b0108, 'evermaiden_text_extent', None),
    0x4bb764: (0x0b0a0109, 'evermaiden_text_extent', None),
    0x051578: (0xd63f0100, 'evermaiden_text_sample', None),
}


def ui_literal_copies(name, nso, base):
    before, skip = {}, set()
    if name != 'main' or nso.build_id != 'add20901a5a416f25fe3839ea68034c05168b23c':
        return before, skip
    for read, write, reg, offset, width in UI_LITERAL_COPIES:
        load = nso.u32(read)
        # LDR Xt or LDP Xt, Xt2 from [source register, #offset].
        if (load & 0xffc00000) not in (0xf9400000, 0xa9400000) or (load >> 5 & 31) != reg:
            raise ValueError(f'Unexpected UI source register or load at {read:#x}')
        opcode = {1: 0x39000008, 2: 0x79000008, 4: 0xb9000008}[width]
        # STR[B/H] W8, [X0, #offset] or the unaligned STUR equivalent.
        store = nso.u32(write)
        scaled = offset % width == 0 and store == (opcode | ((offset // width) << 10))
        unscaled = store == ((opcode - 0x01000000) | (offset << 12))
        if not (scaled or unscaled):
            raise ValueError(f'Unexpected UI destination store at {write:#x}')
        bits = width * 8
        before[base + read] = f'ST{bits}(c->x[0] + {offset}, LD{bits}(c->x[{reg}] + {offset}));'
        skip.add(base + write)
    return before, skip


class Module:
    def __init__(self, name, path, base, simd='asm'):
        self.name = name
        self.nso = Nso(path)
        self.ui_copy_before, self.ui_skip_store = ui_literal_copies(name, self.nso, base)
        self.vn_screens = {base + rva for rva in VN_SCREEN_METHODS} if (
            name == "main" and self.nso.build_id == "add20901a5a416f25fe3839ea68034c05168b23c"
        ) else set()
        self.vn_speaker = base + 0x4e98d4 if self.vn_screens else None
        if self.vn_speaker and (self.nso.u32(0x4e98d4) != 0xd103c3ff or self.nso.u32(0x5a446c) != 0x97fd151a):
            raise ValueError("Unexpected EVERMAIDEN v0 speaker display ABI")
        self.vn_voice_text_ready = base + 0x5be174 if self.vn_screens else None
        if self.vn_voice_text_ready and (self.nso.u32(0x5be170) != 0x9400009a or self.nso.u32(0x5be174) != 0xf00012a8):
            raise ValueError("Unexpected EVERMAIDEN v0 CText voice display site")
        self.vn_config_title = base + 0x5d5a44 if self.vn_screens else None
        if self.vn_config_title and (self.nso.u32(0x5d5a40) != 0xeb0a005f or
                                     self.nso.u32(0x5d5a44) != 0x540039c1 or
                                     self.nso.u32(0x5d61a0) != 0x2a1f03f4):
            raise ValueError("Unexpected EVERMAIDEN v0 Config.dat title comparison")
        self.vn_voice_duck_load = base + 0x4a7a30 if self.vn_screens else None
        if self.vn_voice_duck_load and (self.nso.u32(0x4a7a30) != 0xb941126a or self.nso.u32(0x4a7a34) != 0x4b09014a):
            raise ValueError("Unexpected EVERMAIDEN v0 CBgm ducking load/subtraction")
        self.vn_voice_start = base + 0x5d13f4 if self.vn_screens else None
        if self.vn_voice_start and self.nso.u32(0x5d13f4) != 0xd101c3ff:
            raise ValueError("Unexpected EVERMAIDEN v0 CVoice constructor")
        self.vn_resume_slot = base + 0x54b3b4 if self.vn_screens else None
        if self.vn_resume_slot and (self.nso.u32(0x54b3b4)!=0x36f80055 or self.nso.u32(0x54b424)!=0x97fe8bc9):
            raise ValueError('Unexpected v0 native load callback')
        self.vn_png_rows = base + 0x5d9b0 if self.vn_screens else None
        if self.vn_png_rows and (self.nso.u32(0x5d9b8) != 0x9400b156 or
                                 self.nso.u32(0x5d9c4) != 0x9400b177 or self.nso.u32(0x8a900) != 0xa9158408):
            raise ValueError('Unexpected v0 PNG read-image, read-end or io_ptr layout')
        self.vn_stream_wake = base + 0x71cc4 if self.vn_screens else None
        self.vn_stream_seek_done = base + 0x71d1c if self.vn_screens else None
        if self.vn_stream_wake and (self.nso.u32(0x71cc4) != 0x97ffb1e5 or
                                    self.nso.u32(0x71d18) != 0xd63f0100 or
                                    self.nso.u32(0x71d1c) != 0xaa1303e0):
            raise ValueError("Unexpected EVERMAIDEN v0 streaming worker and decoder seek")
        self.vn_music_title = base + 0x5b7b64 if self.vn_screens else None
        if self.vn_music_title and self.nso.u32(0x5b7b64) != 0x97e92f46:
            raise ValueError('Unexpected v0 CSoundBar title sprite')
        self.vn_ex_flag = base + 0x55857c if self.vn_screens else None
        self.vn_desktop_action = base + 0x4abc78 if self.vn_screens else None
        if self.vn_desktop_action and (self.nso.u32(0x4abc78)!=0x54008c08 or self.nso.u32(0x4ad69c)==0):
            raise ValueError("Unexpected EVERMAIDEN v0 system command dispatcher")
        self.vn_script_reads = {}
        if self.vn_screens:
            # Adjust only the result of these v0 VM reads. Save data and the bytecode stay native.
            self.vn_script_reads = {
                base + 0x54b424: 'extern void em_review_restored(unsigned); em_review_restored((unsigned)c->x[0]&1);',
                base + 0x5583c8: 'extern uint32_t em_title_bank(uint64_t, uint32_t); c->x[9] = em_title_bank(c->x[21], (uint32_t)c->x[9]);',
            }
            if self.nso.u32(0x5583c8) != 0xb9401289 or self.nso.u32(0x55857c) != 0x37f80cb6:
                raise ValueError("Unexpected EVERMAIDEN v0 title or EX script instruction")
        self.vn_review_thumb = {base+addr: reg for addr, (reg, _, _)
                                in VN_REVIEW_THUMB.items()} if self.vn_screens else {}
        if self.vn_screens:
            for addr, (_, load, branch) in VN_REVIEW_THUMB.items():
                if self.nso.u32(addr-4) != load or self.nso.u32(addr) != branch:
                    raise ValueError(f'Unexpected EVERMAIDEN v0 thumbnail flag at {addr:#x}')
        self.vn_text_before = {base+addr: (name, arg) for addr, (_, name, arg)
                               in VN_TEXT_BEFORE.items()} if self.vn_screens else {}
        self.vn_text_layout = base + 0x5bdf3c if self.vn_screens else None
        self.vn_text_destroy = base + 0x5c4f3c if self.vn_screens else None
        self.vn_ruby_loads = {base+addr: (first, count) for addr, (_, first, count)
                              in VN_RUBY_LOADS.items()} if self.vn_screens else {}
        if self.vn_screens:
            expected = {addr: rule[0] for addr, rule in VN_RUBY_LOADS.items()}
            expected.update({addr: rule[0] for addr, rule in VN_TEXT_BEFORE.items()})
            expected.update({0x5bdf3c: 0x2940294c, 0x5c4f3c: 0xa9bd7bfd,
                             0x5bdbcc: 0xaa1503e1, 0x514720: 0x9402a479})
            for addr, word in expected.items():
                if self.nso.u32(addr) != word:
                    raise ValueError(f'Unexpected EVERMAIDEN v0 text instruction at {addr:#x}')
        self.vn_auto_compare = base + 0x4e87d4 if self.vn_screens else None
        if self.vn_auto_compare and self.nso.u32(0x4e87d4) != 0x6b19011f:
            raise ValueError("Unexpected EVERMAIDEN v0 automatic wait comparison")
        self.base = base
        n = self.nso
        self.lo = base + n.text[0]
        self.hi = base + n.text[0] + n.text[1]
        self.words = struct.unpack(f'<{n.text[1] // 4}I', bytes(n.image[n.text[0]:n.text[0] + n.text[1]]))
        self.lifter = Lifter(base, simd)
        self.cache = {}
        self.stats = Counter()
        self.mu = None
        # (fix4 N-06) function starts known before the partition fixpoint (symbols, eh_frame, relocations, BL / ADR /
        # ADRP targets): a jump table entry may go to one of them (a case that tail-calls). main() fills it.
        self.known_starts = frozenset()

    def in_text(self, a):
        return self.lo <= a < self.hi and a % 4 == 0

    def word(self, a):
        return self.words[(a - self.lo) // 4]

    def lift(self, a):
        ins = self.cache.get(a)
        if ins is None:
            try:
                ins = self.lifter.lift(self.word(a), a)
            except Unsupported as e:
                self.stats['unsupported'] += 1
                ins = Insn('trap', f'rt_udf(c, {hx(a)}); /* {e} */')
            self.cache[a] = ins
        return ins

    def boundaries(self):
        n, b = self.nso, self.base
        starts = set()
        for a in eh_frame_functions(n):
            starts.add(b + a)
        for name, info, shndx, value, size in n.syms:
            if shndx and (info & 0xF) == 2:
                starts.add(b + value)
        for off, typ, sym, add in n.relocs:
            if typ == R_AARCH64_RELATIVE:
                starts.add(b + add)
        starts = sorted(a for a in starts if self.in_text(a))
        return starts

    # ------------------------------------------------------------ jump tables

    def emu(self):
        if self.mu is None:
            mu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
            n = self.nso
            mu.mem_map(self.base, len(n.image))
            mu.mem_write(self.base, bytes(n.image))
            mu.mem_map(SCRATCH_MEM, 0x100000)
            mu.reg_write(A.UC_ARM64_REG_CPACR_EL1, 0x300000)
            self.mu = mu
        return self.mu

    def jump_table(self, br_pc, entry, end):
        """Resolve `br xN` targets from a jump table, or None."""
        r = self._jump_table_fallthrough(br_pc, entry, end)
        if r is None:
            r = self._jump_table_taken(br_pc, entry, end)
        if r is None:
            r = self._jump_table_unbounded(br_pc, entry, end)
        return r

    def _jump_table_unbounded(self, br_pc, entry, end):
        """Form: <table base> ; ldr{b,h,sw} wE, [xBase, xIdx, lsl #k] ; <address math> ; br - with no cmp guarding
        the index (the game checked it elsewhere, e.g. a state field). The entries are read in order while each
        lands on an instruction of this function or on a known function start (a case that tail-calls another
        function: the switch's default sends it to rt_dispatch, which finds it). Past the table's end it may take a
        few entries of the table after it - extra labels, harmless.
        (fix4 N-06) It used to stop at the first entry outside the function, a tail-calling case too: main's per-frame
        state steppers f_700048e61c / f_7000481f38 / f_7000482084 (cases 3-6 go to the next function) lost their cases
        7 and 8, which reached rt_dispatch with an address inside the function - FATAL "no function at"."""
        s = br_pc
        while s - 4 >= entry and br_pc - (s - 4) <= 4 * 12 and self.lift(s - 4).kind in ('op', 'asm'):
            s -= 4
        load = None
        for a in range(br_pc - 4, s - 4, -4):
            w = self.word(a)
            # LDR* (register offset), a load (opc != 00)
            if (w & 0x3F200C00) == 0x38200800 and bits(w, 22, 2) != 0:
                load = a
                break
        if load is None:
            return None
        idx = bits(self.word(load), 16, 5)
        if idx >= 31:
            return None
        mu = self.emu()
        rn = bits(self.word(br_pc), 5, 5)

        def step_to(frm, to):
            pc = frm
            for _ in range(64):
                if pc == to:
                    return True
                mu.emu_start(pc, 0, count=1)
                pc = mu.reg_read(A.UC_ARM64_REG_PC)
            return False

        targets = []
        try:
            for i in range(1024):
                for r in range(29):
                    mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                mu.reg_write(A.UC_ARM64_REG_SP, SCRATCH_MEM + 0x80000)
                a2 = entry
                while a2 < s:
                    w2 = self.word(a2)
                    if (w2 & 0x1F000000) == 0x10000000 or (w2 & 0xFF800000) == 0x91000000:
                        mu.emu_start(a2, 0, count=1)
                    a2 += 4
                # module addresses kept (the table base), everything else readable scratch
                for r in range(29):
                    v = mu.reg_read(A.UC_ARM64_REG_X0 + r)
                    if not (self.base <= v < self.base + len(self.nso.image)):
                        mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                if not step_to(s, load):
                    return None
                self._set_index(mu, [idx], i)
                if not step_to(load, br_pc):
                    return None
                t = mu.reg_read(A.UC_ARM64_REG_X0 + rn if rn < 29 else
                                (A.UC_ARM64_REG_X29 if rn == 29 else A.UC_ARM64_REG_X30))
                if t % 4 or not (entry <= t < end or t in self.known_starts):
                    break
                if entry <= t < end:
                    targets.append(t)
        except uc.UcError:
            pass
        if len(targets) < 2:
            return None
        self.stats['jumptables_unbounded'] += 1
        return sorted(set(targets))

    def _index_regs(self, start, at, idx):
        """The index register plus registers holding the same value in start..at: sources it was
        copied/masked from, and copies of those (the table lookup sometimes recomputes the index
        from another copy after the bounds check)."""
        def copy_src(w):
            if (w & 0x7F800000) == 0x12000000:  # AND (imm)
                return bits(w, 5, 5)
            if (w & 0x7FE0FFE0) == 0x2A0003E0:  # MOV (ORR with zr)
                return bits(w, 16, 5)
            if (w & 0x7F800000) in (0x53000000, 0x13000000):  # UBFM/SBFM (uxtb, uxth, sxtw...)
                return bits(w, 5, 5)
            return None
        regs = {idx}
        changed = True
        while changed:
            changed = False
            for a in range(start, at, 4):
                w = self.word(a)
                rd, src = w & 31, copy_src(w)
                if src is None or src >= 31 or rd >= 31:
                    continue
                for x, y in ((rd, src), (src, rd)):
                    if x in regs and y not in regs:
                        regs.add(y)
                        changed = True
        return sorted(regs)

    def _set_index(self, mu, regs, i):
        for r in regs:
            mu.reg_write(A.UC_ARM64_REG_X0 + r if r < 29 else A.UC_ARM64_REG_X29, i)

    def _emulate_table(self, br_pc, entry, end, start, idx, count, set_at):
        """Run start..br for each index value (set at address set_at), collect targets."""
        mu = self.emu()
        rn = bits(self.word(br_pc), 5, 5)

        def step_to(frm, to):
            pc = frm
            for _ in range(64):
                if pc == to:
                    return True
                mu.emu_start(pc, 0, count=1)
                pc = mu.reg_read(A.UC_ARM64_REG_PC)
            return False

        targets = []
        try:
            for i in range(count):
                for r in range(29):
                    mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                mu.reg_write(A.UC_ARM64_REG_SP, SCRATCH_MEM + 0x80000)
                a2 = entry
                while a2 < start:
                    w2 = self.word(a2)
                    if (w2 & 0x1F000000) == 0x10000000 or (w2 & 0xFF800000) == 0x91000000:
                        mu.emu_start(a2, 0, count=1)
                    a2 += 4
                if set_at != start and not step_to(start, set_at):
                    return None
                self._set_index(mu, [idx], i)
                if not step_to(set_at, br_pc):
                    return None
                t = mu.reg_read(A.UC_ARM64_REG_X0 + rn if rn < 29 else
                                (A.UC_ARM64_REG_X29 if rn == 29 else A.UC_ARM64_REG_X30))
                if not (entry <= t < end) or t % 4:
                    return None
                targets.append(t)
        except uc.UcError:
            return None
        return sorted(set(targets))

    def _jump_table_taken(self, br_pc, entry, end):
        """Form: cmp idx, #N ; b.ls/b.lo table ... table: <address math> ; br"""
        # start of the block holding the br
        s = br_pc
        while s - 4 >= entry and br_pc - (s - 4) <= 4 * 12 and self.lift(s - 4).kind in ('op', 'asm'):
            s -= 4
        for g in range(entry, end, 4):
            w = self.word(g)
            if (w & 0xFF000010) != 0x54000000 or bits(w, 0, 4) not in (9, 3):
                continue
            t = g + sext(bits(w, 5, 19), 19) * 4
            if t != s:
                continue
            cw = self.word(g - 4) if g - 4 >= entry else 0
            if (cw & 0x7F80001F) != 0x7100001F or bits(cw, 22, 1):
                continue
            limit = bits(cw, 10, 12)
            count = limit + 1 if bits(w, 0, 4) == 9 else limit
            if count <= 0 or count > 4096:
                continue
            return self._emulate_table(br_pc, entry, end, s, bits(cw, 5, 5), count, s)
        return None

    def _jump_table_fallthrough(self, br_pc, entry, end):
        rn = bits(self.word(br_pc), 5, 5)
        # find the guarding b.hi / b.hs and its cmp, scanning backwards
        a = br_pc - 4
        guard = cmp = None
        while a >= entry and br_pc - a <= 4 * 16:
            w = self.word(a)
            if (w & 0xFF000010) == 0x54000000 and bits(w, 0, 4) in (8, 2):
                guard = a
                break
            if self.lift(a).kind in ('b', 'bl', 'blr', 'br', 'ret', 'trap'):
                return None
            a -= 4
        if guard is None:
            return None
        a = guard - 4
        while a >= entry and guard - a <= 4 * 8:
            w = self.word(a)
            # SUBS (imm) with Rd = zr, i.e. CMP #imm
            if (w & 0x7F80001F) == 0x7100001F:
                cmp = a
                break
            if self.lift(a).kind != 'op':
                return None
            a -= 4
        if cmp is None:
            return None
        w = self.word(cmp)
        if bits(w, 22, 1):
            return None
        limit = bits(w, 10, 12)
        count = limit + 1 if bits(self.word(guard), 0, 4) == 8 else limit
        if count <= 0 or count > 4096:
            return None
        idx = bits(w, 5, 5)
        # window start: back from cmp to the first control-flow instruction
        start = cmp
        while start - 4 >= entry and cmp - (start - 4) <= 4 * 12 and self.lift(start - 4).kind in ('op', 'asm'):
            start -= 4
        idx_regs = self._index_regs(start, cmp, idx)
        mu = self.emu()
        targets = []

        def step_to(frm, to):
            # single-step: Unicorn's `until` is unreliable mid translation-block
            pc = frm
            for _ in range(64):
                if pc == to:
                    return True
                mu.emu_start(pc, 0, count=1)
                pc = mu.reg_read(A.UC_ARM64_REG_PC)
            return False

        def attempt(from_cmp):
            targets = []
            for i in range(count):
                for r in range(29):
                    mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                mu.reg_write(A.UC_ARM64_REG_SP, SCRATCH_MEM + 0x80000)
                # replay address materialization (ADRP/ADR/ADD-imm) from the function entry, so table
                # bases computed before loops or branches are known
                a2 = entry
                while a2 < (cmp if from_cmp else start):
                    w2 = self.word(a2)
                    if (w2 & 0x1F000000) == 0x10000000 or (w2 & 0xFF800000) == 0x91000000:
                        mu.emu_start(a2, 0, count=1)
                    a2 += 4
                if from_cmp:
                    # (EVERMAIDEN) the second try: the window before the cmp also loads real data through module
                    # pointers (index arithmetic, unrelated stores) and walks off mapped memory. Only the table base
                    # and the index matter after the cmp: module addresses kept, everything else readable scratch.
                    for r in range(29):
                        v = mu.reg_read(A.UC_ARM64_REG_X0 + r)
                        if not (self.base <= v < self.base + len(self.nso.image)):
                            mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                elif not step_to(start, cmp):
                    return None
                self._set_index(mu, idx_regs, i)
                if not step_to(cmp, br_pc):
                    return None
                t = mu.reg_read(A.UC_ARM64_REG_X0 + rn if rn < 29 else
                                (A.UC_ARM64_REG_X29 if rn == 29 else A.UC_ARM64_REG_X30))
                if not (entry <= t < end) or t % 4:
                    return None
                targets.append(t)
            return sorted(set(targets))

        for from_cmp in (False, True):
            try:
                r = attempt(from_cmp)
            except uc.UcError:
                r = None
            if r:
                return r
        return None

    # ------------------------------------------------------------ functions

    def computed_target(self, br_pc, entry):
        """True if the br register comes from address arithmetic (a table) rather than a load."""
        rn = bits(self.word(br_pc), 5, 5)
        a = br_pc - 4
        while a >= entry and br_pc - a <= 4 * 64:  # (fix4 C-09: 16 missed an add 19 back; still stops at control flow)
            w = self.word(a)
            ins = self.lift(a)
            if ins.kind not in ('op', 'asm'):
                return False
            if (w >> 25) & 7 == 7:  # (fix4 C-09) FP / SIMD data processing: its Rd is a vector register (sdk
                # 0x70024a9070's `mov v9.16b, v12.16b` read as a write of x9) unless it moves to a general one
                if ins.kind == 'op' and f'c->x[{rn}] =' not in ins.code:
                    a -= 4
                    continue
                if ins.kind == 'asm' and not any(pos == 0 and r == rn for pos, r in ins.asm.gprs):
                    a -= 4
                    continue
            if (w & 31) == rn:
                if (w & 0x1F000000) == 0x0B000000:  # ADD/SUB (shifted or extended register)
                    return True
                if (w & 0x9F000000) == 0x10000000:  # ADR
                    return True
                return False
            a -= 4
        return False

    def scan(self, entry, end):
        """Collect labels and external entries referenced by a function."""
        labels, ext, tables = {entry}, set(), {}
        terminated = False
        for a in range(entry, end, 4):
            ins = self.lift(a)
            if ins.kind in ('b', 'bcond'):
                t = ins.target
                if entry <= t < end:
                    labels.add(t)
                elif self.in_text(t):
                    ext.add(t)
            elif ins.kind == 'bl':
                if self.in_text(ins.target):
                    ext.add(ins.target)
            elif ins.kind == 'br':
                jt = self.jump_table(a, entry, end)
                if jt:
                    tables[a] = jt
                    labels.update(jt)
                    self.stats['jumptables'] += 1
                elif self.computed_target(a, entry):
                    # unresolved table jump: allow jumping to any instruction of the function
                    tables[a] = 'all'
                    self.stats['br_all_labels'] += 1
                else:
                    self.stats['br_dispatch'] += 1
            terminated = ins.kind in ('b', 'br', 'ret', 'trap')
        if not terminated and end < self.hi:
            ext.add(end)
        return labels, ext, tables

    def render_single(self, ins, a, jump, refs):
        """C for one lifted instruction (no batching); used for patch variants."""
        k = ins.kind
        if k == 'asm':
            return [emit_asm_batch([ins.asm])]
        if k in ('op', 'trap'):
            return [ins.code]
        if k == 'b':
            return [jump(ins.target)]
        if k == 'bcond':
            return [f'if ({ins.cond}) {{ {jump(ins.target)} }}']
        if k == 'bl':
            t = ins.target
            if self.in_text(t):
                refs.add(t)
                return [f'c->x[30] = {hx(a + 4)}; {fname(t)}(c);']
            return [f'c->x[30] = {hx(a + 4)}; c->pc = {hx(t)}; rt_dispatch(c);']
        if k == 'blr':
            return [f'c->pc = {ins.target}; c->x[30] = {hx(a + 4)}; rt_dispatch(c);']
        if k == 'br':
            return [f'c->pc = {ins.target}; __attribute__((musttail)) return rt_dispatch(c);']
        if k == 'ret':
            return ['return;']
        raise Unsupported(k)

    def emit_function(self, entry, end, labels, tables, hle):
        out = [f'void {fname(entry)}(Cpu *c) {{']
        if entry in hle:
            out.append(f'    {sanitize(hle[entry])}(c);')
            out.append('}')
            return out
        out.append(f'    FN_ENTER({hx(entry)});')
        if entry in self.vn_screens:
            out.append('    extern void vn_screen_event(uint64_t, uint64_t);')
            out.append(f'    vn_screen_event({hx(entry)}, c->x[0]);')
        if entry == self.vn_speaker:
            out.append('    extern void evermaiden_localize_speaker(Cpu *);')
            out.append('    evermaiden_localize_speaker(c);')
        if entry == self.vn_voice_start:
            out.append('    extern void em_voice_start(uint64_t, uint64_t);')
            out.append('    em_voice_start(c->x[0], c->x[1]);')
        if entry == self.vn_text_destroy:
            out.append('    extern void evermaiden_text_destroy(Cpu *);')
            out.append('    evermaiden_text_destroy(c);')
        batch = []
        refs = set()

        def flush():
            if batch:
                out.append('    ' + emit_asm_batch(batch))
                batch.clear()

        def jump(t):
            if entry <= t < end:
                return f'goto L_{t:x};'
            if not self.in_text(t):
                return f'c->pc = {hx(t)}; __attribute__((musttail)) return rt_dispatch(c);'
            refs.add(t)
            return f'__attribute__((musttail)) return {fname(t)}(c);'

        # Every instruction becomes a label (the all-instruction dispatch) only in functions with a table jump
        # that stays unresolved: elsewhere the labels are the branch and table targets, which lets the C compiler
        # keep values in registers across instructions (a giant function with every instruction labelled had to be
        # built at -O0). A resolved table's target outside its cases goes to rt_dispatch, which stops loudly.
        all_labels = any(t == 'all' for t in tables.values())
        if all_labels:
            labels = set(range(entry, end, 4))
        if self.vn_resume_slot is not None and entry <= self.vn_resume_slot < end:
            labels = labels | {self.base + 0x54b400}
        if self.vn_png_rows is not None and entry <= self.vn_png_rows < end:
            labels = set(labels) | {self.base + 0x5d9c8}  # regular row and png_info cleanup
        last = None
        for a in range(entry, end, 4):
            ins = self.lift(a)
            if a in labels:
                flush()
                out.append(f'L_{a:x}:;')
            if a == self.vn_config_title:
                # Versions were already checked. Both original title spellings
                # take the existing success arm; every other header uses the game comparison.
                flush()
                success = jump(self.base + 0x5d61a0)
                expected = hx(self.base + 0x811a58)
                out.append(f'    {{ extern _Bool em_save_title_alias(uint64_t, uint64_t); if (COND_NE(c) && em_save_title_alias(c->sp + 0x28, {expected})) {{ {success} }} }}')
            if a == self.vn_voice_duck_load:
                # Only this original LDR produces the CBgm quiet endpoint.
                flush()
                out.extend('    ' + line for line in self.render_single(ins, a, jump, refs))
                out.append('    { extern uint32_t em_voice_duck_target(uint32_t, uint32_t); c->x[10] = em_voice_duck_target((uint32_t)c->x[9], (uint32_t)c->x[10]); }')
                last = 'op'
                continue
            if a == self.vn_resume_slot:
                flush()
                load_slot = jump(self.base + 0x54b400)
                out.append(f'    {{ extern _Bool em_review_restore_slot(void); if ((uint32_t)c->x[21]==0 && em_review_restore_slot()) {{ {load_slot} }} }}')
            if a == self.vn_png_rows:
                flush()
                done = jump(self.base + 0x5d9c8)
                out.append(f'    {{ extern _Bool em_png_read_buffered_rows(Cpu *); if (em_png_read_buffered_rows(c)) {{ {done} }} }}')
            # The worker reads the same Ogg stream as the seek. Leave the new
            # worker parked until the synchronous seek has returned.
            if a == self.vn_stream_wake:
                flush()
                last = 'op'
                continue
            if a == self.vn_stream_seek_done:
                flush()
                out.append('    c->x[0] = c->x[22];')  # saved worker, still parked
                wake = self.lift(self.vn_stream_wake)
                out.extend('    ' + line for line in self.render_single(wake, a - 4, jump, refs))
            if a == self.vn_music_title:
                flush()
                out.append('    { extern int em_music_title(uint64_t); if (!em_music_title(c->x[21])) {')
                out.extend('        ' + line for line in self.render_single(ins, a, jump, refs))
                out.append('    } }')
                last = 'op'
                continue
            if a == self.vn_ex_flag:
                # Fresh profiles may not yet have a flag vector entry at 9 or 10.
                # This is fn103's index validation, before any normal or replay value is read.
                flush()
                finish = jump(self.base + 0x558714)
                out.append(f'    {{ uint32_t i=(uint32_t)c->x[22]; if (i==9 || i==10) {{ extern int em_review_ex_value(unsigned); int flag=em_review_ex_value(i); if (flag>=0) {{ c->x[20]=(uint32_t)flag; {finish} }} }} }}')
            if a == self.vn_desktop_action:
                flush()
                accepted = jump(self.base + 0x4ad69c)
                out.append(f'    {{ uint32_t row=(uint32_t)c->x[19]; if (row==529 || row==530) {{ extern void vn_menu_action(int); vn_menu_action((int)(row-529)); {accepted} }} }}')
            if a in self.vn_script_reads:
                flush()
                out.extend('    ' + line for line in self.render_single(ins, a, jump, refs))
                out.append('    { ' + self.vn_script_reads[a] + ' }')
                last = 'op'
                continue
            if a in self.vn_ruby_loads:
                flush()
                first, count = self.vn_ruby_loads[a]
                out.extend('    ' + line for line in self.render_single(ins, a, jump, refs))
                out.append(f'    {{ extern void evermaiden_text_ruby(Cpu *, int, int); evermaiden_text_ruby(c, {first}, {count}); }}')
                last = 'op'
                continue
            if a == self.vn_voice_text_ready:
                flush()
                out.append('    { extern void em_voice_text_ready(uint64_t, uint64_t); em_voice_text_ready(c->x[19], *(const uint64_t *)(uintptr_t)(c->x[29]+8)); }')
            if a in self.vn_review_thumb:
                flush()
                reg = self.vn_review_thumb[a]
                out.append(f'    {{ extern uint32_t em_review_saved_flag(uint32_t); c->x[{reg}] = em_review_saved_flag((uint32_t)c->x[{reg}]); }}')
            if a in self.vn_text_before:
                flush()
                name, value = self.vn_text_before[a]
                signature = 'Cpu *' if value is None else 'Cpu *, int'
                args = 'c' if value is None else f'c, {value}'
                out.append(f'    {{ extern void {name}({signature}); {name}({args}); }}')
            if a == self.vn_text_layout:
                flush()
                out.append('    { extern void evermaiden_text_layout(Cpu *); evermaiden_text_layout(c); }')
            if a == self.vn_auto_compare:
                # Only the inter-line delay is scaled. The original voice-finished
                # test follows this compare and remains authoritative.
                flush()
                out.append('    { extern int32_t vn_auto_wait_limit(int32_t); c->x[25] = (uint32_t)vn_auto_wait_limit((int32_t)c->x[25]); }')
            if a in self.ui_copy_before:
                flush()
                out.append('    ' + self.ui_copy_before[a])
            elif a in self.ui_skip_store:
                flush()
                last = 'op'
                continue
            k = ins.kind
            if k == 'asm':
                if len(batch) >= 24:
                    flush()
                batch.append(ins.asm)
                try:
                    emit_asm_batch(batch)
                except Unsupported:
                    batch.pop()
                    flush()
                    batch.append(ins.asm)
                last = k
                continue
            flush()
            if k == 'op' or k == 'trap':
                out.append('    ' + ins.code)
            elif k == 'b':
                out.append('    ' + jump(ins.target))
            elif k == 'bcond':
                out.append(f'    if ({ins.cond}) {{ {jump(ins.target)} }}')
            elif k == 'bl':
                t = ins.target
                if self.in_text(t):
                    refs.add(t)
                    out.append(f'    c->x[30] = {hx(a + 4)}; {fname(t)}(c);')
                else:
                    out.append(f'    c->x[30] = {hx(a + 4)}; c->pc = {hx(t)}; rt_dispatch(c);')
            elif k == 'blr':
                out.append(f'    c->pc = {ins.target}; c->x[30] = {hx(a + 4)}; rt_dispatch(c);')
            elif k == 'br':
                jt = tables.get(a)
                if jt == 'all':
                    out.append(f'    c->pc = {ins.target}; goto L_dispatch;')
                    continue
                if jt:
                    cases = ' '.join(f'case {hx(t)}: goto L_{t:x};' for t in jt)
                    out.append(f'    switch ({ins.target}) {{ {cases} default: break; }}')
                    out.append(f'    c->pc = {ins.target}; ' + ('goto L_dispatch;' if all_labels else
                                                                '__attribute__((musttail)) return rt_dispatch(c);'))
                    continue
                out.append(f'    c->pc = {ins.target}; __attribute__((musttail)) return rt_dispatch(c);')
            elif k == 'ret':
                out.append('    return;')
            last = k
        flush()
        if last not in ('b', 'br', 'ret', 'trap'):
            out.append('    ' + jump(end) if end < self.hi else f'    rt_udf(c, {hx(end)});')
        if all_labels:
            out.append('L_dispatch:')
            cases = ' '.join(f'case {hx(t)}: goto L_{t:x};' for t in range(entry, end, 4))
            out.append(f'    switch (c->pc) {{ {cases} default: break; }}')
            out.append('    __attribute__((musttail)) return rt_dispatch(c);')
        out.append('}')
        self._refs = refs
        return out


def write_if_changed(path, text):
    """Leaves unchanged chunks untouched so make only recompiles what a patch affected."""
    try:
        with open(path) as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    with open(path, 'w') as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('name')
    ap.add_argument('nso')
    ap.add_argument('base', type=lambda s: int(s, 0))
    ap.add_argument('outdir')
    ap.add_argument('--hle')
    ap.add_argument('--chunk', type=int, default=1500)  # functions per file at most
    ap.add_argument('--chunk-bytes', type=int, default=1500000)  # and about this much C (even compile times)
    ap.add_argument('--big-fn', type=int, default=100000)  # bytes of C from which a function gets its own file
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--simd', choices=('asm', 'c'),
                    default='asm' if platform.machine().lower() in ('arm64', 'aarch64') else 'c')
    args = ap.parse_args()

    t0 = time.time()
    m = Module(args.name, args.nso, args.base, args.simd)
    print(f'{args.name}: build {m.nso.build_id[:16]} at {args.base:#x} ({len(m.ui_skip_store)} localized literal copies)', file=sys.stderr)
    starts = m.boundaries()
    hle = {}
    if args.hle and os.path.exists(args.hle):
        want = {l.strip() for l in open(args.hle) if l.strip() and not l.startswith('#')}
        for name, info, shndx, value, size in m.nso.syms:
            if shndx and name in want:
                hle[args.base + value] = name

    # Partition text into functions; any branch/call target outside its function becomes a new
    # boundary (splitting the containing function) until a fixpoint is reached.
    start_set = set(starts)
    for i, w in enumerate(m.words):
        if (w & 0xFC000000) == 0x94000000:
            t = m.lo + i * 4 + sext26(w) * 4
            if m.in_text(t):
                start_set.add(t)
    # Code addresses materialized in registers (callbacks, vtables built at runtime): ADR, or
    # ADRP followed shortly by ADD on the same register.
    # (EVERMAIDEN) Not the base of a relative jump table: `adr xB, base; ...; add xB, xB, xI, lsl #2; br xB` (musl's
    # vfprintf and the SDK's other switch statements). Taking it for a function start split the function at the
    # table, so its targets landed in "another function" that dispatch can't find.
    # The br can be a dozen instructions on (the gallery's 0x24c780 moves three arguments in between: a window of
    # five split it and crashed on opening a heroine's page), so look up to 16 ahead, as far as other control flow.
    # (fix4 C-09) 16 was not enough either: subsdk0 0x70010549f8 and sdk 0x70024a9070 load a dozen and more argument
    # registers between the adr and the br (21 instructions): look up to 64 ahead, still only as far as control flow.
    def jump_table_base(i, rd):
        for j in range(i + 1, min(i + 65, len(m.words))):
            w2 = m.words[j]
            if (w2 & 0xFFFFFC1F) == 0xD61F0000:  # br
                return ((w2 >> 5) & 31) == rd
            if (w2 & 0x7C000000) == 0x14000000 or (w2 & 0xFFFFFC1F) in (0xD63F0000, 0xD65F0000):  # b / bl, blr, ret
                return False
        return False
    adrp_regs = {}
    for i, w in enumerate(m.words):
        pc = m.lo + i * 4
        if (w & 0x9F000000) == 0x10000000:  # ADR
            imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            if m.in_text(pc + imm) and not jump_table_base(i, w & 31):
                start_set.add(pc + imm)
        elif (w & 0x9F000000) == 0x90000000:  # ADRP
            imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            adrp_regs[w & 31] = ((pc & ~0xFFF) + (imm << 12), i)
        elif (w & 0xFFC00000) == 0x91000000:  # ADD (imm, 64-bit, no shift)
            rn, rd = (w >> 5) & 31, w & 31
            if rn in adrp_regs and i - adrp_regs[rn][1] <= 8:
                t = adrp_regs[rn][0] + ((w >> 10) & 0xFFF)
                if m.in_text(t):
                    start_set.add(t)
    m.known_starts = frozenset(start_set)  # (fix4 N-06) before the fixpoint: scans don't depend on its order
    scanned = {}
    rounds = 0
    while True:
        rounds += 1
        order = sorted(start_set)
        new = set()
        for i, a in enumerate(order):
            end = order[i + 1] if i + 1 < len(order) else m.hi
            key = (a, end)
            if key not in scanned:
                scanned[key] = m.scan(a, end)
            new |= scanned[key][1] - start_set
        if not new:
            break
        start_set |= new
    entries = {}
    for i, a in enumerate(order):
        end = order[i + 1] if i + 1 < len(order) else m.hi
        labels, ext, tables = scanned[(a, end)]
        entries[a] = (end, labels, tables)
    print(f'{args.name}: {len(starts)} boundaries, {len(entries)} functions, {rounds} rounds, {dict(m.stats)}, '
          f'{time.time() - t0:.0f}s', file=sys.stderr)

    os.makedirs(args.outdir, exist_ok=True)
    order = sorted(entries)
    if args.limit:
        order = order[:args.limit]
    nchunks = 0
    ci = 0
    pending = None  # (address, lines, refs) of a big function that starts the next file
    while ci < len(order) or pending:
        body, refs, size, fns = [], set(), 0, []
        while (pending or ci < len(order)) and len(fns) < args.chunk and size < args.chunk_bytes:
            if pending:
                a, lines, r = pending
                pending = None
            else:
                a = order[ci]
                ci += 1
                end, labels, tables = entries[a]
                lines = m.emit_function(a, end, labels, tables, hle)
                r = getattr(m, '_refs', set())
                m._refs = set()
            n = sum(len(l) + 1 for l in lines)
            if n > args.big_fn and fns:  # (a big function gets a file of its own: they compile in parallel)
                pending = (a, lines, r)
                break
            body += lines
            size += n
            fns.append(a)
            refs |= r
            if n > args.big_fn:
                break
        path = os.path.join(args.outdir, f'{args.name}_{nchunks:03d}.c')
        text = ['#include "cpu.h"\n' + ('#include "simd.h"\n' if m.lifter.sc else '')]
        text += [f'void {fname(r)}(Cpu *c);\n' for r in sorted(refs)]
        text += [f'void {sanitize(hle[a])}(Cpu *c);\n' for a in sorted(set(hle) & set(fns))]
        text += ['\n'.join(body), '\n']
        write_if_changed(path, ''.join(text))
        nchunks += 1
        # (the start screen's setup reads these for its progress bar: runtime/gamebuild.c)
        print(f'{args.name}: progress {ci}/{len(order)} files {nchunks}', file=sys.stderr, flush=True)
    for fn in os.listdir(args.outdir):  # an earlier run's extra chunks
        mm = re.fullmatch(re.escape(args.name) + r'_(\d{3})\.c', fn)
        if mm and int(mm.group(1)) >= nchunks:
            os.remove(os.path.join(args.outdir, fn))
    import io
    with io.StringIO() as f:
        f.write('#include "cpu.h"\n')
        for a in order:
            f.write(f'void {fname(a)}(Cpu *c);\n')
        f.write(f'const uint64_t {args.name}_fn_addrs[] = {{\n')
        f.write(',\n'.join(hx(a) for a in order))
        f.write('};\n')
        f.write(f'const GuestFn {args.name}_fn_ptrs[] = {{\n')
        f.write(',\n'.join(fname(a) for a in order))
        f.write('};\n')
        f.write(f'const uint64_t {args.name}_fn_count = {len(order)};\n')
        write_if_changed(os.path.join(args.outdir, f'{args.name}_table.c'), f.getvalue())
    write_if_changed(os.path.join(args.outdir, f'{args.name}_build_id.txt'), m.nso.build_id + '\n')
    print(f'{args.name}: wrote {nchunks} chunks, {time.time() - t0:.0f}s total', file=sys.stderr)


if __name__ == '__main__':
    main()
