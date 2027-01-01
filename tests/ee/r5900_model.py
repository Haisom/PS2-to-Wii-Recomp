#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An independent reference model of the R5900 (PS2 EE) for the conformance suite.

It interprets the instruction words of the suite's ELF and gives the RAM the suite
writes. It is written from the public descriptions of the EE, not from the
recompiler under test:
  - the EE Core Instruction Set Manual's semantics as PCSX2 implements them
    (pcsx2/R5900OpcodeImpl.cpp, pcsx2/MMI.cpp, pcsx2/FPU.cpp, pcsx2/VU0.cpp,
    pcsx2/VUops.cpp),
  - ps2tek (psi-rockin.github.io/ps2tek: "EE Core", "EE FPU", "VU0 macro mode").
The model covers only what the suite uses; anything else raises.

PS2 float rules (ps2tek "EE FPU" / "VU floating point"): no infinities or NaNs, a value
with exponent 255 is an ordinary (huge) number, a denormal input counts as zero of its
sign, a result is truncated (rounded toward zero), a result above the largest float is
+/-0x7FFFFFFF (overflow) and one below the smallest normal is +/-0 (underflow).
"""
from fractions import Fraction
import math
import struct

M32 = 0xFFFFFFFF
M64 = 0xFFFFFFFFFFFFFFFF
M128 = (1 << 128) - 1
# Fmax: the EE Core User's Manual (FPU) gives +/-Fmax = 0x7FFFFFFF, exponent 255 being an
# ordinary exponent; PCSX2 uses 0x7F7FFFFF only because its host floats cannot hold it.
FMAX = 0x7FFFFFFF


def sext(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


def s32to64(v):
    return sext(v, 32) & M64


def lanes(v, bits, n=None):
    n = n or 128 // bits
    m = (1 << bits) - 1
    return [(v >> (i * bits)) & m for i in range(n)]


def pack(vals, bits):
    m = (1 << bits) - 1
    r = 0
    for i, x in enumerate(vals):
        r |= (x & m) << (i * bits)
    return r


def sat(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


# ---------------------------------------------------------------- PS2 floats
def fval(bits):
    """Exact value of a PS2 float: (Fraction, sign). Denormals are zero (ps2tek)."""
    s = bits >> 31
    e = (bits >> 23) & 0xFF
    if e == 0:
        return Fraction(0), s
    m = (bits & 0x7FFFFF) | 0x800000
    v = Fraction(m) * (Fraction(2) ** (e - 150))
    return (-v if s else v), s


def fbits(v, zero_sign=0):
    """Round toward zero to a PS2 float. Returns (bits, overflow, underflow)."""
    if v == 0:
        return zero_sign << 31, False, False
    s = 1 if v < 0 else 0
    a = -v if s else v
    e = math.floor(math.log2(a.numerator) - math.log2(a.denominator))
    # fix the estimate exactly
    while Fraction(2) ** e > a:
        e -= 1
    while Fraction(2) ** (e + 1) <= a:
        e += 1
    be = e + 127
    if be > 255:
        return (s << 31) | FMAX, True, False
    if be < 1:
        return s << 31, False, True
    m = math.floor(a / (Fraction(2) ** (e - 23)))
    return (s << 31) | (be << 23) | (m & 0x7FFFFF), False, False


def fsqrt_frac(a):
    """sqrt of a non-negative Fraction, truncated to 60 fractional bits (enough for 24)."""
    if a == 0:
        return Fraction(0)
    scale = 1 << 120
    n = a.numerator * scale * scale // a.denominator
    return Fraction(math.isqrt(n), scale)


class Fpu:
    """Result of one PS2 float operation: bits plus flags (O, U, D, I)."""

    @staticmethod
    def arith(op, a, b):
        va, sa = fval(a)
        vb, sb = fval(b)
        if op == 'add':
            r = va + vb
            zs = sa & sb  # +0 unless both are -0
        elif op == 'sub':
            r = va - vb
            zs = sa & (sb ^ 1)
        elif op == 'mul':
            r = va * vb
            zs = sa ^ sb
        else:
            raise ValueError(op)
        bits, o, u = fbits(r, zs)
        return bits, o, u

    @staticmethod
    def div(a, b):
        va, sa = fval(a)
        vb, sb = fval(b)
        if vb == 0:
            # ps2tek / PCSX2 FPU.cpp DIV_S: x/0 -> +/-Fmax, D flag; 0/0 -> I flag
            return ((sa ^ sb) << 31) | FMAX, va != 0, va == 0
        bits, _, _ = fbits(va / vb, sa ^ sb)
        return bits, False, False

    @staticmethod
    def sqrt(b):
        vb, sb = fval(b)
        bits, _, _ = fbits(fsqrt_frac(abs(vb)))
        return bits, sb == 1 and vb != 0  # I flag on a negative input, result sqrt(|x|)

    @staticmethod
    def rsqrt(a, b):
        va, sa = fval(a)
        vb, sb = fval(b)
        if vb == 0:
            return (sa << 31) | FMAX
        root = fsqrt_frac(abs(vb))
        bits, _, _ = fbits(va / root, sa)
        return bits


def cvt_w_s(bits):
    """CVT.W.S: truncate; |x| >= 2^31 saturates (PCSX2 FPU.cpp CVT_W)."""
    if (bits & 0x7F800000) <= 0x4E800000:
        v, _ = fval(bits)
        return int(v) & M32  # int() truncates toward zero
    return 0x80000000 if bits >> 31 else 0x7FFFFFFF


def cvt_s_w(v):
    bits, _, _ = fbits(Fraction(sext(v, 32)))
    return bits


def fcmp(a, b):
    va, _ = fval(a)
    vb, _ = fval(b)
    return (va > vb) - (va < vb)


# ---------------------------------------------------------------- the machine
class Fault(Exception):
    pass


class Machine:
    def __init__(self, segments, entry, ram_size=32 << 20):
        self.mem = bytearray(ram_size)
        for addr, data, memsz in segments:
            self.mem[addr:addr + len(data)] = data
        self.pc = entry
        self.r = [0] * 32
        self.hi = 0
        self.lo = 0
        self.sa = 0
        self.f = [0] * 32
        self.facc = 0
        self.fcr31 = 0
        self.vf = [[0, 0, 0, 0] for _ in range(32)]
        self.vf[0] = [0, 0, 0, 0x3F800000]
        self.vacc = [0, 0, 0, 0]
        self.vi = [0] * 16
        self.q = 0
        self.vi_i = 0
        self.mac = 0
        self.status = 0
        self.clip = 0
        self.halted = False
        self.steps = 0

    # -- memory (little endian, physical = virtual & 0x1FFFFFFF for kseg0/1)
    def phys(self, a):
        return a & 0x1FFFFFFF

    def ld(self, a, n):
        p = self.phys(a)
        if p % n and n <= 8:
            raise Fault(f'unaligned load {n} at {a:08X}')
        return int.from_bytes(self.mem[p:p + n], 'little')

    def st(self, a, n, v):
        p = self.phys(a)
        if p % n and n <= 8:
            raise Fault(f'unaligned store {n} at {a:08X}')
        self.mem[p:p + n] = (v & ((1 << (8 * n)) - 1)).to_bytes(n, 'little')

    # -- registers
    def g(self, i):
        return self.r[i] & M64

    def gs(self, i):
        return sext(self.r[i], 64)

    def g128(self, i):
        return self.r[i]

    def set64(self, i, v):
        # A 64-bit write leaves the upper half alone (PCSX2 writes UD[0] only).
        if i:
            self.r[i] = (self.r[i] & ~M64 & M128) | (v & M64)

    def set32(self, i, v):
        self.set64(i, s32to64(v))

    def set128(self, i, v):
        if i:
            self.r[i] = v & M128

    def run(self, limit=2_000_000):
        while not self.halted:
            self.step()
            self.steps += 1
            if self.steps > limit:
                raise Fault('step limit')

    def step(self):
        pc = self.pc
        word = self.ld(pc, 4)
        target = self.execute(word, pc)
        if target is None:
            self.pc = pc + 4
            return
        taken, dest, likely = target
        if taken:
            self.execute_slot(pc + 4)
            self.pc = dest
        elif likely:
            self.pc = pc + 8  # a likely branch not taken skips its delay slot
        else:
            self.execute_slot(pc + 4)
            self.pc = pc + 8

    def execute_slot(self, pc):
        word = self.ld(pc, 4)
        if self.execute(word, pc) is not None:
            raise Fault(f'branch in delay slot at {pc:08X}')

    # -- one instruction; returns None or (taken, target, likely)
    def execute(self, w, pc):
        op = w >> 26
        rs = (w >> 21) & 31
        rt = (w >> 16) & 31
        rd = (w >> 11) & 31
        sa = (w >> 6) & 31
        fn = w & 63
        imm = sext(w, 16)
        uimm = w & 0xFFFF
        btarget = (pc + 4 + (imm << 2)) & M32
        if op == 0:
            return self.special(w, rs, rt, rd, sa, fn, pc)
        if op == 1:
            return self.regimm(w, rs, rt, imm, btarget, pc)
        if op in (2, 3):
            t = ((pc + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
            if op == 3:
                self.set64(31, pc + 8)
            return (True, t, False)
        if op in (4, 5, 6, 7, 20, 21, 22, 23):
            a, b = self.gs(rs), self.gs(rt)
            cond = {4: a == b, 5: a != b, 6: a <= 0, 7: a > 0}[op & ~16]
            return (cond, btarget, op >= 20)
        if op in (8, 9):  # ADDI, ADDIU (no overflow cases in the suite)
            self.set32(rt, (self.g(rs) + imm) & M32)
            return None
        if op in (24, 25):  # DADDI, DADDIU
            self.set64(rt, self.g(rs) + imm)
            return None
        if op == 10:
            self.set64(rt, int(self.gs(rs) < imm))
            return None
        if op == 11:
            self.set64(rt, int(self.g(rs) < (imm & M64)))
            return None
        if op == 12:
            self.set64(rt, self.g(rs) & uimm)
            return None
        if op == 13:
            self.set64(rt, self.g(rs) | uimm)
            return None
        if op == 14:
            self.set64(rt, self.g(rs) ^ uimm)
            return None
        if op == 15:
            self.set32(rt, uimm << 16)
            return None
        addr = (self.g(rs) + imm) & M32
        if op == 32:
            self.set64(rt, sext(self.ld(addr, 1), 8))
        elif op == 36:
            self.set64(rt, self.ld(addr, 1))
        elif op == 33:
            self.set64(rt, sext(self.ld(addr, 2), 16))
        elif op == 37:
            self.set64(rt, self.ld(addr, 2))
        elif op == 35:
            self.set32(rt, self.ld(addr, 4))
        elif op == 39:
            self.set64(rt, self.ld(addr, 4))
        elif op == 55:
            self.set64(rt, self.ld(addr, 8))
        elif op == 30:  # LQ: the low four address bits are ignored
            self.set128(rt, self.ld(addr & ~15, 16))
        elif op == 40:
            self.st(addr, 1, self.g(rt))
        elif op == 41:
            self.st(addr, 2, self.g(rt))
        elif op == 43:
            self.st(addr, 4, self.g(rt))
        elif op == 63:
            self.st(addr, 8, self.g(rt))
        elif op == 31:  # SQ
            self.st(addr & ~15, 16, self.g128(rt))
        elif op in (34, 38, 26, 27, 42, 46, 44, 45):
            self.unaligned(op, rt, addr)
        elif op == 49:  # LWC1
            self.f[rt] = self.ld(addr, 4)
        elif op == 57:  # SWC1
            self.st(addr, 4, self.f[rt])
        elif op == 54:  # LQC2
            v = self.ld(addr & ~15, 16)
            if rt:
                self.vf[rt] = lanes(v, 32)
        elif op == 62:  # SQC2
            self.st(addr & ~15, 16, pack(self.vf[rt], 32))
        elif op == 17:
            return self.cop1(w, rs, rt, rd, sa, fn, btarget)
        elif op == 18:
            return self.cop2(w, rs, rt, rd, sa, fn, btarget)
        elif op == 28:
            self.mmi(w, rs, rt, rd, sa, fn)
        else:
            raise Fault(f'opcode {op} at {pc:08X}')
        return None

    # -- LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR, little-endian (PCSX2 R5900OpcodeImpl.cpp tables)
    def unaligned(self, op, rt, addr):
        if op in (34, 38, 42, 46):
            sh = addr & 3
            mem = self.ld(addr & ~3, 4)
            reg = self.g(rt) & M32
            if op == 34:  # LWL
                mask = (0x00FFFFFF, 0x0000FFFF, 0x000000FF, 0)[sh]
                self.set32(rt, (reg & mask) | ((mem << (24 - 8 * sh)) & M32))
            elif op == 38:  # LWR: the full word sign-extends, a part keeps the upper half
                mask = (0, 0xFF000000, 0xFFFF0000, 0xFFFFFF00)[sh]
                v = (reg & mask) | (mem >> (8 * sh))
                if sh == 0:
                    self.set32(rt, v)
                else:
                    self.set64(rt, (self.g(rt) & ~M32) | v)
            elif op == 42:  # SWL
                mask = (0xFFFFFF00, 0xFFFF0000, 0xFF000000, 0)[sh]
                self.st(addr & ~3, 4, (reg >> (24 - 8 * sh)) | (mem & mask))
            else:  # SWR
                mask = (0, 0xFF, 0xFFFF, 0xFFFFFF)[sh]
                self.st(addr & ~3, 4, ((reg << (8 * sh)) & M32) | (mem & mask))
            return
        sh = addr & 7
        mem = self.ld(addr & ~7, 8)
        reg = self.g(rt)
        if op == 26:  # LDL
            mask = M64 >> (8 * (sh + 1)) if sh < 7 else 0
            self.set64(rt, (reg & mask) | ((mem << (56 - 8 * sh)) & M64))
        elif op == 27:  # LDR
            mask = (M64 << (64 - 8 * sh)) & M64 if sh else 0
            self.set64(rt, (reg & mask) | (mem >> (8 * sh)))
        elif op == 44:  # SDL
            mask = (M64 << (8 * (sh + 1))) & M64 if sh < 7 else 0
            self.st(addr & ~7, 8, (reg >> (56 - 8 * sh)) | (mem & mask))
        else:  # SDR
            mask = M64 >> (64 - 8 * sh) if sh else 0
            self.st(addr & ~7, 8, ((reg << (8 * sh)) & M64) | (mem & mask))

    def special(self, w, rs, rt, rd, sa, fn, pc):
        g, gs = self.g, self.gs
        if fn == 0:
            self.set32(rd, (g(rt) << sa) & M32)
        elif fn == 2:
            self.set32(rd, (g(rt) & M32) >> sa)
        elif fn == 3:
            self.set32(rd, sext(g(rt), 32) >> sa)
        elif fn == 4:
            self.set32(rd, (g(rt) << (g(rs) & 31)) & M32)
        elif fn == 6:
            self.set32(rd, (g(rt) & M32) >> (g(rs) & 31))
        elif fn == 7:
            self.set32(rd, sext(g(rt), 32) >> (g(rs) & 31))
        elif fn == 20:
            self.set64(rd, g(rt) << (g(rs) & 63))
        elif fn == 22:
            self.set64(rd, g(rt) >> (g(rs) & 63))
        elif fn == 23:
            self.set64(rd, gs(rt) >> (g(rs) & 63))
        elif fn == 56:
            self.set64(rd, g(rt) << sa)
        elif fn == 58:
            self.set64(rd, g(rt) >> sa)
        elif fn == 59:
            self.set64(rd, gs(rt) >> sa)
        elif fn == 60:
            self.set64(rd, g(rt) << (sa + 32))
        elif fn == 62:
            self.set64(rd, g(rt) >> (sa + 32))
        elif fn == 63:
            self.set64(rd, gs(rt) >> (sa + 32))
        elif fn == 8:  # JR
            return (True, g(rs) & M32, False)
        elif fn == 9:  # JALR
            t = g(rs) & M32
            self.set64(rd, pc + 8)
            return (True, t, False)
        elif fn == 10:
            if g(rt) == 0:
                self.set64(rd, g(rs))
        elif fn == 11:
            if g(rt) != 0:
                self.set64(rd, g(rs))
        elif fn == 12:  # SYSCALL: $v1 holds the number; 4 = Exit
            if g(3) & M32 == 4:
                self.halted = True
            else:
                raise Fault(f'syscall {g(3)}')
        elif fn == 15:
            pass  # SYNC
        elif fn == 16:
            self.set64(rd, self.hi & M64)
        elif fn == 17:
            self.hi = (self.hi & ~M64) | g(rs)
        elif fn == 18:
            self.set64(rd, self.lo & M64)
        elif fn == 19:
            self.lo = (self.lo & ~M64) | g(rs)
        elif fn in (24, 25):  # MULT, MULTU: rd gets LO too (R5900)
            a, b = (sext(g(rs), 32), sext(g(rt), 32)) if fn == 24 else (g(rs) & M32, g(rt) & M32)
            self.mul_pipe(0, a * b, rd)
        elif fn in (26, 27):
            self.div_pipe(0, g(rs), g(rt), fn == 26)
        elif fn in (32, 33):
            self.set32(rd, g(rs) + g(rt))
        elif fn in (34, 35):
            self.set32(rd, g(rs) - g(rt))
        elif fn in (44, 45):
            self.set64(rd, g(rs) + g(rt))
        elif fn in (46, 47):
            self.set64(rd, g(rs) - g(rt))
        elif fn == 36:
            self.set64(rd, g(rs) & g(rt))
        elif fn == 37:
            self.set64(rd, g(rs) | g(rt))
        elif fn == 38:
            self.set64(rd, g(rs) ^ g(rt))
        elif fn == 39:
            self.set64(rd, ~(g(rs) | g(rt)))
        elif fn == 42:
            self.set64(rd, int(gs(rs) < gs(rt)))
        elif fn == 43:
            self.set64(rd, int(g(rs) < g(rt)))
        elif fn == 40:  # MFSA
            self.set64(rd, self.sa)
        elif fn == 41:  # MTSA
            self.sa = g(rs) & 0xFF
        else:
            raise Fault(f'special {fn} at {pc:08X}')
        return None

    def regimm(self, w, rs, rt, imm, btarget, pc):
        a = self.gs(rs)
        if rt in (0, 1, 2, 3, 16, 17, 18, 19):
            cond = a < 0 if rt & 1 == 0 else a >= 0
            if rt >= 16:
                self.set64(31, pc + 8)
            return (cond, btarget, bool(rt & 2))
        if rt == 24:  # MTSAB: SA = (rs ^ imm) & 15 bytes (PCSX2 MTSAB)
            self.sa = ((self.g(rs) & 15) ^ (imm & 15)) * 8
            return None
        if rt == 25:  # MTSAH: halfwords
            self.sa = ((self.g(rs) & 7) ^ (imm & 7)) * 16
            return None
        raise Fault(f'regimm {rt} at {pc:08X}')

    # HI/LO pipes: pipe 0 = low 64 bits, pipe 1 = upper 64 bits (MULT1, ...)
    def get_hl(self, pipe):
        s = 64 * pipe
        return (self.hi >> s) & M64, (self.lo >> s) & M64

    def set_hl(self, pipe, hi, lo):
        s = 64 * pipe
        self.hi = (self.hi & ~(M64 << s)) | ((hi & M64) << s)
        self.lo = (self.lo & ~(M64 << s)) | ((lo & M64) << s)

    def mul_pipe(self, pipe, prod, rd):
        lo = s32to64(prod & M32)
        hi = s32to64((prod >> 32) & M32)
        self.set_hl(pipe, hi, lo)
        self.set64(rd, lo)

    def madd_pipe(self, pipe, prod, rd):
        hi, lo = self.get_hl(pipe)
        acc = ((hi & M32) << 32) | (lo & M32)
        self.mul_pipe(pipe, acc + prod, rd)

    def div_pipe(self, pipe, a, b, signed):
        # PCSX2 DIV/DIVU, including x/0 and 0x80000000/-1
        if signed:
            a, b = sext(a, 32), sext(b, 32)
            if b == 0:
                q, r = (-1 if a >= 0 else 1), a
            elif a == -0x80000000 and b == -1:
                q, r = -0x80000000, 0
            else:
                q = abs(a) // abs(b)
                if (a < 0) != (b < 0):
                    q = -q
                r = a - q * b
        else:
            a, b = a & M32, b & M32
            if b == 0:
                q, r = -1, a
            else:
                q, r = a // b, a % b
        self.set_hl(pipe, s32to64(r), s32to64(q))

    # ---------------------------------------------------------------- MMI
    def mmi(self, w, rs, rt, rd, sa, fn):
        g, A, B = self.g, self.g128(rs), self.g128(rt)
        if fn in (0, 1, 32, 33):  # MADD, MADDU, MADD1, MADDU1
            pipe = 1 if fn >= 32 else 0
            x, y = (sext(g(rs), 32), sext(g(rt), 32)) if fn in (0, 32) else (g(rs) & M32, g(rt) & M32)
            self.madd_pipe(pipe, x * y, rd)
        elif fn == 4:  # PLZCW: leading bits equal to the sign, minus one
            out = []
            for x in lanes(g(rs), 32, 2):
                if x >> 31:
                    x = ~x & M32
                out.append((32 - x.bit_length()) - 1)
            self.set64(rd, pack(out, 32))
        elif fn == 16:
            self.set64(rd, self.hi >> 64)
        elif fn == 17:
            self.hi = (self.hi & M64) | (g(rs) << 64)
        elif fn == 18:
            self.set64(rd, self.lo >> 64)
        elif fn == 19:
            self.lo = (self.lo & M64) | (g(rs) << 64)
        elif fn in (24, 25):
            x, y = (sext(g(rs), 32), sext(g(rt), 32)) if fn == 24 else (g(rs) & M32, g(rt) & M32)
            self.mul_pipe(1, x * y, rd)
        elif fn in (26, 27):
            self.div_pipe(1, g(rs), g(rt), fn == 26)
        elif fn == 8:
            self.mmi0(sa, A, B, rd)
        elif fn == 40:
            self.mmi1(sa, A, B, rd)
        elif fn == 9:
            self.mmi2(sa, A, B, rd, rs, rt)
        elif fn == 41:
            self.mmi3(sa, A, B, rd, rs, rt)
        elif fn == 48:
            self.pmfhl(sa, rd)
        elif fn == 49:  # PMTHL.LW
            a = lanes(A, 32)
            lo, hi = lanes(self.lo, 32), lanes(self.hi, 32)
            lo[0], hi[0], lo[2], hi[2] = a[0], a[1], a[2], a[3]
            self.lo, self.hi = pack(lo, 32), pack(hi, 32)
        elif fn in (52, 54, 55):  # PSLLH, PSRLH, PSRAH
            s = sa & 15
            x = lanes(B, 16)
            if fn == 52:
                r = [v << s for v in x]
            elif fn == 54:
                r = [v >> s for v in x]
            else:
                r = [sext(v, 16) >> s for v in x]
            self.set128(rd, pack(r, 16))
        elif fn in (60, 62, 63):  # PSLLW, PSRLW, PSRAW
            x = lanes(B, 32)
            if fn == 60:
                r = [v << sa for v in x]
            elif fn == 62:
                r = [v >> sa for v in x]
            else:
                r = [sext(v, 32) >> sa for v in x]
            self.set128(rd, pack(r, 32))
        else:
            raise Fault(f'mmi funct {fn}')

    def mmi0(self, sub, A, B, rd):
        def lanewise(bits, f):
            self.set128(rd, pack([f(a, b) for a, b in zip(lanes(A, bits), lanes(B, bits))], bits))

        def signed(bits, f):
            lanewise(bits, lambda a, b: f(sext(a, bits), sext(b, bits)))
        mx = {32: 0x7FFFFFFF, 16: 0x7FFF, 8: 0x7F}
        for bits, base in ((32, 0), (16, 4), (8, 8)):
            if sub == base:
                return lanewise(bits, lambda a, b: a + b)
            if sub == base + 1:
                return lanewise(bits, lambda a, b: a - b)
            if sub == base + 2:
                return signed(bits, lambda a, b: -1 if a > b else 0)
            if sub == base + 3 and bits != 8:
                return signed(bits, max)
        for bits, base in ((32, 16), (16, 20), (8, 24)):
            m = mx[bits]
            if sub == base:
                return signed(bits, lambda a, b: sat(a + b, -m - 1, m))
            if sub == base + 1:
                return signed(bits, lambda a, b: sat(a - b, -m - 1, m))
        a32, b32 = lanes(A, 32), lanes(B, 32)
        a16, b16 = lanes(A, 16), lanes(B, 16)
        a8, b8 = lanes(A, 8), lanes(B, 8)
        if sub == 18:  # PEXTLW
            return self.set128(rd, pack([b32[0], a32[0], b32[1], a32[1]], 32))
        if sub == 22:  # PEXTLH
            return self.set128(rd, pack([x for i in range(4) for x in (b16[i], a16[i])], 16))
        if sub == 26:  # PEXTLB
            return self.set128(rd, pack([x for i in range(8) for x in (b8[i], a8[i])], 8))
        if sub == 19:  # PPACW
            return self.set128(rd, pack([b32[0], b32[2], a32[0], a32[2]], 32))
        if sub == 23:  # PPACH
            return self.set128(rd, pack(b16[0::2] + a16[0::2], 16))
        if sub == 27:  # PPACB
            return self.set128(rd, pack(b8[0::2] + a8[0::2], 8))
        if sub == 30:  # PEXT5: 1-5-5-5 -> 8-8-8-8
            out = []
            for x in b32:
                out.append(((x & 0x1F) << 3) | (((x >> 5) & 0x1F) << 11) | (((x >> 10) & 0x1F) << 19) | (((x >> 15) & 1) << 31))
            return self.set128(rd, pack(out, 32))
        if sub == 31:  # PPAC5
            out = []
            for x in b32:
                out.append(((x >> 3) & 0x1F) | (((x >> 11) & 0x1F) << 5) | (((x >> 19) & 0x1F) << 10) | ((x >> 31) << 15))
            return self.set128(rd, pack(out, 32))
        raise Fault(f'mmi0 {sub}')

    def mmi1(self, sub, A, B, rd):
        def lanewise(bits, f):
            self.set128(rd, pack([f(a, b) for a, b in zip(lanes(A, bits), lanes(B, bits))], bits))

        def signed(bits, f):
            lanewise(bits, lambda a, b: f(sext(a, bits), sext(b, bits)))
        if sub == 1:  # PABSW: 0x80000000 -> 0x7FFFFFFF
            return self.set128(rd, pack([min(abs(sext(b, 32)), 0x7FFFFFFF) for b in lanes(B, 32)], 32))
        if sub == 5:
            return self.set128(rd, pack([min(abs(sext(b, 16)), 0x7FFF) for b in lanes(B, 16)], 16))
        if sub == 2:
            return lanewise(32, lambda a, b: -1 if a == b else 0)
        if sub == 6:
            return lanewise(16, lambda a, b: -1 if a == b else 0)
        if sub == 10:
            return lanewise(8, lambda a, b: -1 if a == b else 0)
        if sub == 3:
            return signed(32, min)
        if sub == 7:
            return signed(16, min)
        if sub == 4:  # PADSBH: low four halfwords subtract, high four add
            a, b = lanes(A, 16), lanes(B, 16)
            return self.set128(rd, pack([a[i] - b[i] for i in range(4)] + [a[i] + b[i] for i in range(4, 8)], 16))
        for bits, base in ((32, 16), (16, 20), (8, 24)):
            m = (1 << bits) - 1
            if sub == base:
                return lanewise(bits, lambda a, b: min(a + b, m))
            if sub == base + 1:
                return lanewise(bits, lambda a, b: max(a - b, 0))
        a32, b32 = lanes(A, 32), lanes(B, 32)
        a16, b16 = lanes(A, 16), lanes(B, 16)
        a8, b8 = lanes(A, 8), lanes(B, 8)
        if sub == 18:  # PEXTUW
            return self.set128(rd, pack([b32[2], a32[2], b32[3], a32[3]], 32))
        if sub == 22:
            return self.set128(rd, pack([x for i in range(4, 8) for x in (b16[i], a16[i])], 16))
        if sub == 26:
            return self.set128(rd, pack([x for i in range(8, 16) for x in (b8[i], a8[i])], 8))
        if sub == 27:  # QFSRV: (rs:rt) >> SA bits
            return self.set128(rd, (((A << 128) | B) >> self.sa) & M128)
        raise Fault(f'mmi1 {sub}')

    def mmi2(self, sub, A, B, rd, rs, rt):
        a32, b32 = lanes(A, 32), lanes(B, 32)
        a16, b16 = [sext(x, 16) for x in lanes(A, 16)], [sext(x, 16) for x in lanes(B, 16)]
        lo, hi = lanes(self.lo, 64), lanes(self.hi, 64)
        if sub in (0, 4, 12):  # PMADDW, PMSUBW, PMULTW: lanes 0 and 2
            out = [0, 0]
            for k, i in enumerate((0, 2)):
                prod = sext(a32[i], 32) * sext(b32[i], 32)
                acc = sext(((hi[k] & M32) << 32) | (lo[k] & M32), 64)
                t = acc + prod if sub == 0 else acc - prod if sub == 4 else prod
                lo[k], hi[k] = s32to64(t), s32to64(t >> 32)
                out[k] = t & M64
            self.lo, self.hi = pack(lo, 64), pack(hi, 64)
            return self.set128(rd, pack(out, 64))
        if sub in (2, 3):  # PSLLVW, PSRLVW: lanes 0 and 2, sign-extended
            out = []
            for i in (0, 2):
                s = a32[i] & 31
                v = (b32[i] << s) & M32 if sub == 2 else b32[i] >> s
                out.append(s32to64(v))
            return self.set128(rd, pack(out, 64))
        if sub == 8:
            return self.set128(rd, self.hi)
        if sub == 9:
            return self.set128(rd, self.lo)
        if sub == 10:  # PINTH
            ha, hb = lanes(A, 16), lanes(B, 16)
            return self.set128(rd, pack([x for i in range(4) for x in (hb[i], ha[i + 4])], 16))
        if sub == 13:  # PDIVW (no zero divisors in the suite)
            q, r = [], []
            for i in (0, 2):
                x, y = sext(a32[i], 32), sext(b32[i], 32)
                qq = abs(x) // abs(y) * (1 if (x < 0) == (y < 0) else -1)
                q.append(s32to64(qq))
                r.append(s32to64(x - qq * y))
            self.lo, self.hi = pack(q, 64), pack(r, 64)
            return
        if sub == 14:  # PCPYLD
            return self.set128(rd, ((A & M64) << 64) | (B & M64))
        if sub in (16, 20, 28):  # PMADDH, PMSUBH, PMULTH
            L, H = lanes(self.lo, 32), lanes(self.hi, 32)
            p = [a16[i] * b16[i] for i in range(8)]
            order = [(L, 0), (L, 1), (H, 0), (H, 1), (L, 2), (L, 3), (H, 2), (H, 3)]
            for i, (reg, j) in enumerate(order):
                cur = sext(reg[j], 32)
                reg[j] = (cur + p[i] if sub == 16 else cur - p[i] if sub == 20 else p[i]) & M32
            self.lo, self.hi = pack(L, 32), pack(H, 32)
            return self.set128(rd, pack([L[0], H[0], L[2], H[2]], 32))
        if sub in (17, 21):  # PHMADH, PHMSBH: rd only is checked by the suite
            out = []
            for i in range(0, 8, 2):
                if sub == 17:
                    out.append(a16[i + 1] * b16[i + 1] + a16[i] * b16[i])
                else:
                    out.append(a16[i + 1] * b16[i + 1] - a16[i] * b16[i])
            L, H = lanes(self.lo, 32), lanes(self.hi, 32)
            L[0], H[0], L[2], H[2] = [x & M32 for x in out]
            self.lo, self.hi = pack(L, 32), pack(H, 32)
            return self.set128(rd, pack(out, 32))
        if sub == 18:
            return self.set128(rd, A & B)
        if sub == 19:
            return self.set128(rd, A ^ B)
        h = lanes(B, 16)
        if sub == 26:  # PEXEH
            return self.set128(rd, pack([h[2], h[1], h[0], h[3], h[6], h[5], h[4], h[7]], 16))
        if sub == 27:  # PREVH
            return self.set128(rd, pack([h[3], h[2], h[1], h[0], h[7], h[6], h[5], h[4]], 16))
        if sub == 29:  # PDIVBW: each word / rt.h0
            y = b16[0]
            q, r = [], []
            for x in a32:
                x = sext(x, 32)
                qq = abs(x) // abs(y) * (1 if (x < 0) == (y < 0) else -1)
                q.append(qq & M32)
                r.append(sext(x - qq * y, 16) & M32)
            self.lo, self.hi = pack(q, 32), pack(r, 32)
            return
        if sub == 30:  # PEXEW
            return self.set128(rd, pack([b32[2], b32[1], b32[0], b32[3]], 32))
        if sub == 31:  # PROT3W
            return self.set128(rd, pack([b32[1], b32[2], b32[0], b32[3]], 32))
        raise Fault(f'mmi2 {sub}')

    def mmi3(self, sub, A, B, rd, rs, rt):
        a32, b32 = lanes(A, 32), lanes(B, 32)
        lo, hi = lanes(self.lo, 64), lanes(self.hi, 64)
        if sub in (0, 12):  # PMADDUW, PMULTUW
            out = [0, 0]
            for k, i in enumerate((0, 2)):
                prod = a32[i] * b32[i]
                acc = ((hi[k] & M32) << 32) | (lo[k] & M32)
                t = (acc + prod if sub == 0 else prod) & M64
                lo[k], hi[k] = s32to64(t), s32to64(t >> 32)
                out[k] = t
            self.lo, self.hi = pack(lo, 64), pack(hi, 64)
            return self.set128(rd, pack(out, 64))
        if sub == 3:  # PSRAVW
            return self.set128(rd, pack([s32to64(sext(b32[i], 32) >> (a32[i] & 31)) for i in (0, 2)], 64))
        if sub == 8:
            self.hi = A
            return
        if sub == 9:
            self.lo = A
            return
        if sub == 10:  # PINTEH
            ha, hb = lanes(A, 16), lanes(B, 16)
            return self.set128(rd, pack([x for i in range(0, 8, 2) for x in (hb[i], ha[i])], 16))
        if sub == 13:  # PDIVUW
            q, r = [], []
            for i in (0, 2):
                q.append(s32to64(a32[i] // b32[i]))
                r.append(s32to64(a32[i] % b32[i]))
            self.lo, self.hi = pack(q, 64), pack(r, 64)
            return
        if sub == 14:  # PCPYUD
            return self.set128(rd, (A >> 64) | ((B >> 64) << 64))
        if sub == 18:
            return self.set128(rd, A | B)
        if sub == 19:
            return self.set128(rd, ~(A | B))
        h = lanes(B, 16)
        if sub == 26:  # PEXCH
            return self.set128(rd, pack([h[0], h[2], h[1], h[3], h[4], h[6], h[5], h[7]], 16))
        if sub == 27:  # PCPYH
            return self.set128(rd, pack([h[0]] * 4 + [h[4]] * 4, 16))
        if sub == 30:  # PEXCW
            return self.set128(rd, pack([b32[0], b32[2], b32[1], b32[3]], 32))
        raise Fault(f'mmi3 {sub}')

    def pmfhl(self, fmt, rd):
        L, H = lanes(self.lo, 32), lanes(self.hi, 32)
        if fmt == 0:  # LW
            return self.set128(rd, pack([L[0], H[0], L[2], H[2]], 32))
        if fmt == 1:  # UW
            return self.set128(rd, pack([L[1], H[1], L[3], H[3]], 32))
        if fmt == 2:  # SLW: HI:LO saturated to 32 bits, sign-extended
            out = []
            for k in (0, 2):
                v = sext((H[k] << 32) | L[k], 64)
                out.append(sat(v, -0x80000000, 0x7FFFFFFF) & M64)
            return self.set128(rd, pack(out, 64))
        if fmt == 3:  # LH
            l16, h16 = lanes(self.lo, 16), lanes(self.hi, 16)
            return self.set128(rd, pack([l16[0], l16[2], h16[0], h16[2], l16[4], l16[6], h16[4], h16[6]], 16))
        if fmt == 4:  # SH
            vals = [L[0], L[1], H[0], H[1], L[2], L[3], H[2], H[3]]
            return self.set128(rd, pack([sat(sext(v, 32), -0x8000, 0x7FFF) for v in vals], 16))
        raise Fault(f'pmfhl {fmt}')

    # ---------------------------------------------------------------- COP1
    def cop1(self, w, rs, rt, rd, sa, fn, btarget):
        fs, ft, fd = rd, rt, sa
        if rs == 0:
            self.set32(rt, self.f[fs])
            return None
        if rs == 4:
            self.f[fs] = self.g(rt) & M32
            return None
        if rs == 2:  # CFC1
            self.set32(rt, self.fcr31 if fs == 31 else 0x2E30 if fs == 0 else 0)
            return None
        if rs == 6:
            if fs == 31:
                self.fcr31 = self.g(rt) & M32
            return None
        if rs == 8:  # BC1F/BC1T/BC1FL/BC1TL
            c = bool(self.fcr31 & (1 << 23))
            return (c == bool(rt & 1), btarget, bool(rt & 2))
        if rs == 20 and fn == 32:  # CVT.S.W
            self.f[fd] = cvt_s_w(self.f[fs])
            return None
        if rs != 16:
            raise Fault(f'cop1 rs {rs}')
        a, b = self.f[fs], self.f[ft]
        if fn in (0, 1, 2):
            self.f[fd] = Fpu.arith(('add', 'sub', 'mul')[fn], a, b)[0]
        elif fn == 3:
            self.f[fd] = Fpu.div(a, b)[0]
        elif fn == 4:
            self.f[fd] = Fpu.sqrt(b)[0]
        elif fn == 5:
            self.f[fd] = a & 0x7FFFFFFF
        elif fn == 6:
            self.f[fd] = a
        elif fn == 7:
            self.f[fd] = a ^ 0x80000000
        elif fn == 22:  # RSQRT.S: fs / sqrt(ft)
            self.f[fd] = Fpu.rsqrt(a, b)
        elif fn in (24, 25, 26):  # ADDA, SUBA, MULA
            self.facc = Fpu.arith(('add', 'sub', 'mul')[fn - 24], a, b)[0]
        elif fn in (28, 29):  # MADD.S, MSUB.S: fd = ACC +/- fs*ft
            p = Fpu.arith('mul', a, b)[0]
            self.f[fd] = Fpu.arith('add' if fn == 28 else 'sub', self.facc, p)[0]
        elif fn in (30, 31):  # MADDA, MSUBA
            p = Fpu.arith('mul', a, b)[0]
            self.facc = Fpu.arith('add' if fn == 30 else 'sub', self.facc, p)[0]
        elif fn == 36:
            self.f[fd] = cvt_w_s(a)
        elif fn == 40:
            self.f[fd] = a if fcmp(a, b) >= 0 else b
        elif fn == 41:
            self.f[fd] = a if fcmp(a, b) <= 0 else b
        elif fn in (48, 50, 52, 54):  # C.F, C.EQ, C.LT, C.LE
            c = fcmp(a, b)
            res = {48: False, 50: c == 0, 52: c < 0, 54: c <= 0}[fn]
            self.fcr31 = (self.fcr31 & ~(1 << 23)) | (int(res) << 23)
        else:
            raise Fault(f'cop1.s funct {fn}')
        return None

    # ---------------------------------------------------------------- COP2 (VU0 macro mode)
    def cop2(self, w, rs, rt, rd, sa, fn, btarget):
        if rs == 1:  # QMFC2
            self.set128(rt, pack(self.vf[rd], 32))
            return None
        if rs == 5:  # QMTC2
            if rd:
                self.vf[rd] = lanes(self.g128(rt), 32)
            return None
        if rs == 2:  # CFC2
            self.set32(rt, self.ctrl_read(rd))
            return None
        if rs == 6:  # CTC2
            self.ctrl_write(rd, self.g(rt) & M32)
            return None
        if rs < 16:
            raise Fault(f'cop2 rs {rs}')
        dest = (w >> 21) & 15
        ft, fs, fd = rt, rd, sa
        if fn >= 60:
            return self.vu_special(((sa << 2) | (fn & 3)), dest, ft, fs, w)
        bc = fn & 3
        vfs, vft = self.vf[fs], self.vf[ft]
        if fn < 28:
            kind = fn >> 2
            b = [vft[bc]] * 4
            if kind == 0:
                return self.vu_fmac(dest, fd, vfs, b, 'add')
            if kind == 1:
                return self.vu_fmac(dest, fd, vfs, b, 'sub')
            if kind == 2:
                return self.vu_fmac(dest, fd, vfs, b, 'madd')
            if kind == 3:
                return self.vu_fmac(dest, fd, vfs, b, 'msub')
            if kind == 4:
                return self.vu_minmax(dest, fd, vfs, b, max)
            if kind == 5:
                return self.vu_minmax(dest, fd, vfs, b, min)
            if kind == 6:
                return self.vu_fmac(dest, fd, vfs, b, 'mul')
        table = {
            28: ('mul', 'q'), 30: ('mul', 'i'), 32: ('add', 'q'), 33: ('madd', 'q'), 34: ('add', 'i'),
            35: ('madd', 'i'), 36: ('sub', 'q'), 37: ('msub', 'q'), 38: ('sub', 'i'), 39: ('msub', 'i'),
            40: ('add', 'v'), 41: ('madd', 'v'), 42: ('mul', 'v'), 44: ('sub', 'v'), 45: ('msub', 'v'),
        }
        if fn in table:
            k, src = table[fn]
            b = vft if src == 'v' else [self.q] * 4 if src == 'q' else [self.vi_i] * 4
            return self.vu_fmac(dest, fd, vfs, b, k)
        if fn == 43:
            return self.vu_minmax(dest, fd, vfs, vft, max)
        if fn == 47:
            return self.vu_minmax(dest, fd, vfs, vft, min)
        if fn == 46:  # VOPMSUB: fd.xyz = ACC - fs.yzx*ft.zxy (with VOPMULA before)
            b = [vft[2], vft[0], vft[1], 0]
            a = [vfs[1], vfs[2], vfs[0], 0]
            return self.vu_fmac(0b1110, fd, a, b, 'msub')
        id_, is_, it = sa, rd, rt
        if fn == 48:  # VIADD
            self.vi_set(id_, self.vi[is_] + self.vi[it])
        elif fn == 49:
            self.vi_set(id_, self.vi[is_] - self.vi[it])
        elif fn == 50:  # VIADDI it, is, imm5
            self.vi_set(it, self.vi[is_] + sext(sa, 5))
        elif fn == 52:
            self.vi_set(id_, self.vi[is_] & self.vi[it])
        elif fn == 53:
            self.vi_set(id_, self.vi[is_] | self.vi[it])
        else:
            raise Fault(f'cop2 funct {fn}')
        return None

    def vi_set(self, i, v):
        if i:
            self.vi[i] = v & 0xFFFF

    def ctrl_read(self, i):
        if i < 16:
            return self.vi[i]
        return {16: self.status, 17: self.mac, 18: self.clip, 20: 0, 21: self.vi_i, 22: self.q}.get(i, 0)

    def ctrl_write(self, i, v):
        if i < 16:
            self.vi_set(i, v)
        elif i == 16:  # only the sticky flags are writable (ps2tek)
            self.status = (self.status & 0x3F) | (v & 0xFC0)
        elif i == 18:
            self.clip = v & 0xFFFFFF
        elif i == 21:
            self.vi_i = v
        elif i == 22:
            self.q = v

    def vu_result(self, dest, fd, vals, to_acc=False):
        """vals: per-lane (bits, o, u) for lanes in dest. Sets MAC and status."""
        mac = 0
        out = list(self.vacc if to_acc else self.vf[fd])
        for lane in range(4):
            if not (dest >> (3 - lane)) & 1:
                continue
            bits, o, u = vals[lane]
            out[lane] = bits
            bit = 3 - lane
            if bits & 0x7FFFFFFF == 0:
                mac |= 1 << bit
            if bits >> 31:
                mac |= 1 << (bit + 4)
            if u:
                mac |= 1 << (bit + 8)
            if o:
                mac |= 1 << (bit + 12)
        if to_acc:
            self.vacc = out
        elif fd:
            self.vf[fd] = out
        self.mac = mac
        flags = sum(1 << k for k in range(4) if mac >> (4 * k) & 15)
        # status: Z S U O (bits 0-3) follow the last op, ZS SS US OS (6-9) are sticky
        self.status = (self.status & 0xFF0) | flags | (flags << 6)

    def vu_fmac(self, dest, fd, a, b, kind, to_acc=False):
        vals = []
        for lane in range(4):
            if kind in ('add', 'sub', 'mul'):
                vals.append(Fpu.arith(kind, a[lane], b[lane]))
            else:
                p = Fpu.arith('mul', a[lane], b[lane])[0]
                vals.append(Fpu.arith('add' if kind == 'madd' else 'sub', self.vacc[lane], p))
        self.vu_result(dest, fd, vals, to_acc)
        return None

    def vu_minmax(self, dest, fd, a, b, f):
        # VMAX/VMINI compare as floats, flags untouched (ps2tek)
        out = list(self.vf[fd])
        for lane in range(4):
            if (dest >> (3 - lane)) & 1:
                x = f(fval(a[lane])[0], fval(b[lane])[0])
                out[lane] = a[lane] if fval(a[lane])[0] == x else b[lane]
        if fd:
            self.vf[fd] = out
        return None

    def vu_special(self, op, dest, ft, fs, w):
        vfs, vft = self.vf[fs], self.vf[ft]
        fsf, ftf = (w >> 21) & 3, (w >> 23) & 3
        if op in (0, 1, 2, 3):  # VADDAbc
            return self.vu_fmac(dest, 0, vfs, [vft[op]] * 4, 'add', True)
        if op in (8, 9, 10, 11):  # VMADDAbc
            return self.vu_fmac(dest, 0, vfs, [vft[op & 3]] * 4, 'madd', True)
        if op in (24, 25, 26, 27):  # VMULAbc
            return self.vu_fmac(dest, 0, vfs, [vft[op & 3]] * 4, 'mul', True)
        if op == 0x2A:  # VMULA
            return self.vu_fmac(dest, 0, vfs, vft, 'mul', True)
        if op == 0x28:  # VADDA
            return self.vu_fmac(dest, 0, vfs, vft, 'add', True)
        if op == 0x29:  # VMADDA
            return self.vu_fmac(dest, 0, vfs, vft, 'madd', True)
        if op == 0x2E:  # VOPMULA: ACC.xyz = fs.yzx * ft.zxy
            a = [vfs[1], vfs[2], vfs[0], 0]
            b = [vft[2], vft[0], vft[1], 0]
            return self.vu_fmac(0b1110, 0, a, b, 'mul', True)
        if op in (0x10, 0x11, 0x12, 0x13):  # VITOF0/4/12/15
            sh = (0, 4, 12, 15)[op & 3]
            vals = [(fbits(Fraction(sext(x, 32), 1 << sh))[0], False, False) for x in vfs]
            return self.vu_store(dest, ft, [v[0] for v in vals])
        if op in (0x14, 0x15, 0x16, 0x17):  # VFTOI0/4/12/15: truncate and saturate
            sh = (0, 4, 12, 15)[op & 3]
            out = []
            for x in vfs:
                v = int(fval(x)[0] * (1 << sh))
                out.append(sat(v, -0x80000000, 0x7FFFFFFF) & M32)
            return self.vu_store(dest, ft, out)
        if op == 0x1D:  # VABS
            return self.vu_store(dest, ft, [x & 0x7FFFFFFF for x in vfs])
        if op == 0x1F:  # VCLIP: fs.xyz against |ft.w|
            wv = abs(fval(vft[3])[0])
            flags = 0
            for k in range(3):
                v = fval(vfs[k])[0]
                if v > wv:
                    flags |= 1 << (2 * k)
                if v < -wv:
                    flags |= 1 << (2 * k + 1)
            self.clip = ((self.clip << 6) | flags) & 0xFFFFFF
            return None
        if op == 0x30:  # VMOVE
            return self.vu_store(dest, ft, list(vfs))
        if op == 0x31:  # VMR32
            return self.vu_store(dest, ft, [vfs[1], vfs[2], vfs[3], vfs[0]])
        if op == 0x38:  # VDIV Q = fs.fsf / ft.ftf
            self.q = Fpu.div(vfs[fsf], vft[ftf])[0]
            return None
        if op == 0x39:  # VSQRT Q = sqrt(|ft.ftf|)
            self.q = Fpu.sqrt(vft[ftf])[0]
            return None
        if op == 0x3A:  # VRSQRT Q = fs.fsf / sqrt(ft.ftf)
            self.q = Fpu.rsqrt(vfs[fsf], vft[ftf])
            return None
        if op in (0x3B, 0x2F):  # VWAITQ, VNOP
            return None
        if op == 0x3C:  # VMTIR it, fs.fsf
            self.vi_set(ft, vfs[fsf] & 0xFFFF)
            return None
        if op == 0x3D:  # VMFIR ft.dest, is: sign-extended
            v = sext(self.vi[fs], 16) & M32
            return self.vu_store(dest, ft, [v] * 4)
        raise Fault(f'vu special {op:#x}')

    def vu_store(self, dest, ft, vals):
        if ft:
            out = list(self.vf[ft])
            for lane in range(4):
                if (dest >> (3 - lane)) & 1:
                    out[lane] = vals[lane]
            self.vf[ft] = out
        return None


def load_elf(path):
    data = open(path, 'rb').read()
    entry, phoff = struct.unpack_from('<II', data, 24)
    phentsize, phnum = struct.unpack_from('<HH', data, 42)
    segs = []
    for i in range(phnum):
        p_type, off, vaddr, _, filesz, memsz, _, _ = struct.unpack_from('<8I', data, phoff + i * phentsize)
        if p_type == 1:
            segs.append((vaddr & 0x1FFFFFFF, data[off:off + filesz], memsz))
    return segs, entry


def run_elf(path):
    segs, entry = load_elf(path)
    m = Machine(segs, entry)
    m.run()
    return m
