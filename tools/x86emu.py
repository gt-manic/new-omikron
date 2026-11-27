#!/usr/bin/env python3
"""Small 32-bit x86 interpreter (capstone) that runs `Runtime.exe` functions outside the game.

Memory is the PE image plus a write overlay; external calls are hooks (`Machine.hooks`, by address). Only the instructions
used by the emulated functions are handled; any other raises. Golden generators use it for exact references where no trace
of the original exists."""

import math
import struct

import capstone
from capstone import x86_const as X

MASK32 = 0xFFFFFFFF
RET_SENTINEL = 0xDEAD0000
STACK_TOP = 0x7FF00000

REG32 = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]
SUB = {"ax": ("eax", 0, 16), "cx": ("ecx", 0, 16), "dx": ("edx", 0, 16), "bx": ("ebx", 0, 16), "al": ("eax", 0, 8), "cl": ("ecx", 0, 8), "dl": ("edx", 0, 8), "bl": ("ebx", 0, 8),
       "ah": ("eax", 8, 8), "ch": ("ecx", 8, 8), "dh": ("edx", 8, 8), "bh": ("ebx", 8, 8), "si": ("esi", 0, 16), "di": ("edi", 0, 16), "bp": ("ebp", 0, 16)}


class Machine:
    def __init__(self, pe):
        self.pe = pe
        self.mem = {}
        self.reg = {r: 0 for r in REG32}
        self.zf = self.sf = self.cf = self.of = False
        self.eip = 0
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.cs.detail = True
        self.decoded = {}
        self.hooks = {}
        self.st = []        # x87 stack, `st[-1]` is ST(0). Python floats (53 bits) vs 64-bit x87 precision: ~1e-16 relative error.
        self.cw = 0x027F    # x87 control word (bits 10-11: rounding)
        self.sw = 0         # x87 status word (C0 = bit 8, C2 = bit 10, C3 = bit 14)

    # --- memory -------------------------------------------------------------------------------
    def rd8(self, a):
        if a in self.mem:
            return self.mem[a]
        try:
            return self.pe.read(a, 1)[0]
        except ValueError:
            return 0

    def wr8(self, a, v):
        self.mem[a] = v & 0xFF

    def read(self, a, size):
        return int.from_bytes(bytes(self.rd8(a + i) for i in range(size)), "little")

    def write(self, a, v, size):
        for i in range(size):
            self.wr8(a + i, (v >> (8 * i)) & 0xFF)

    def load(self, a, data):
        for i, b in enumerate(data):
            self.mem[a + i] = b

    # --- registers --------------------------------------------------------------------------
    def get(self, name):
        if name in self.reg:
            return self.reg[name]
        full, shift, bits = SUB[name]
        return (self.reg[full] >> shift) & ((1 << bits) - 1)

    def set(self, name, v):
        if name in self.reg:
            self.reg[name] = v & MASK32
            return
        full, shift, bits = SUB[name]
        m = ((1 << bits) - 1) << shift
        self.reg[full] = (self.reg[full] & ~m & MASK32) | ((v << shift) & m)

    # --- operands ---------------------------------------------------------------------------
    def addr(self, op):
        m = op.mem
        a = m.disp
        if m.base:
            a += self.get(self.cs.reg_name(m.base))
        if m.index:
            a += self.get(self.cs.reg_name(m.index)) * m.scale
        return a & MASK32

    @staticmethod
    def sign(v, bits):
        v &= (1 << bits) - 1
        return v - (1 << bits) if v >> (bits - 1) else v

    def value(self, op, size=None):
        size = size or op.size
        if op.type == X.X86_OP_REG:
            return self.get(self.cs.reg_name(op.reg))
        if op.type == X.X86_OP_IMM:
            return op.imm & ((1 << (8 * size)) - 1)
        return self.read(self.addr(op), size)

    def store(self, op, v):
        if op.type == X.X86_OP_REG:
            self.set(self.cs.reg_name(op.reg), v)
        else:
            self.write(self.addr(op), v, op.size)

    def push(self, v):
        self.reg["esp"] = (self.reg["esp"] - 4) & MASK32
        self.write(self.reg["esp"], v, 4)

    def pop(self):
        v = self.read(self.reg["esp"], 4)
        self.reg["esp"] = (self.reg["esp"] + 4) & MASK32
        return v

    # --- flags -------------------------------------------------------------------------------
    def flags_logic(self, r, bits):
        r &= (1 << bits) - 1
        self.zf = r == 0
        self.sf = bool(r >> (bits - 1))
        self.cf = self.of = False

    def flags_add(self, a, b, bits):
        m = (1 << bits) - 1
        r = (a & m) + (b & m)
        res = r & m
        self.cf = r > m
        self.zf = res == 0
        self.sf = bool(res >> (bits - 1))
        sa, sb, sr = self.sign(a, bits), self.sign(b, bits), self.sign(res, bits)
        self.of = (sa >= 0) == (sb >= 0) and (sr >= 0) != (sa >= 0)
        return res

    def flags_sub(self, a, b, bits):
        m = (1 << bits) - 1
        res = (a - b) & m
        self.cf = (a & m) < (b & m)
        self.zf = res == 0
        self.sf = bool(res >> (bits - 1))
        sa, sb, sr = self.sign(a, bits), self.sign(b, bits), self.sign(res, bits)
        self.of = (sa >= 0) != (sb >= 0) and (sr >= 0) != (sa >= 0)
        return res

    # --- execution --------------------------------------------------------------------------
    def decode(self, a):
        if a not in self.decoded:
            code = bytes(self.rd8(a + i) for i in range(16))
            self.decoded[a] = next(self.cs.disasm(code, a))
        return self.decoded[a]

    def run(self, entry, args, max_steps=2_000_000):
        self.reg["esp"] = STACK_TOP
        for a in reversed(args):
            self.push(a & MASK32)
        self.push(RET_SENTINEL)
        self.eip = entry
        for _ in range(max_steps):
            if self.eip == RET_SENTINEL:
                return self.reg["eax"]
            if self.eip in self.hooks:
                self.hooks[self.eip](self)
                continue
            self.step()
        raise RuntimeError("x86emu: too many instructions")

    def cond(self, c):
        table = {"e": self.zf, "z": self.zf, "ne": not self.zf, "nz": not self.zf, "b": self.cf, "c": self.cf, "ae": not self.cf, "nc": not self.cf,
                 "a": not self.cf and not self.zf, "be": self.cf or self.zf, "g": not self.zf and self.sf == self.of, "ge": self.sf == self.of,
                 "l": self.sf != self.of, "le": self.zf or self.sf != self.of, "s": self.sf, "ns": not self.sf}
        return table[c]

    def string_op(self, mn):
        """String instructions (forward direction) with `rep` / `repe` / `repne` prefixes."""
        parts = mn.split()
        op = parts[-1]
        prefix = parts[0] if len(parts) > 1 else None
        if op == "cld":
            return
        size = {"movsb": 1, "movsw": 2, "movsd": 4, "stosb": 1, "stosw": 2, "stosd": 4, "scasb": 1, "cmpsb": 1, "lodsb": 1}[op]
        while True:
            if prefix and self.reg["ecx"] == 0:
                break
            if op.startswith("movs"):
                self.write(self.reg["edi"], self.read(self.reg["esi"], size), size)
                self.reg["esi"] = (self.reg["esi"] + size) & MASK32
                self.reg["edi"] = (self.reg["edi"] + size) & MASK32
            elif op.startswith("stos"):
                self.write(self.reg["edi"], self.get({1: "al", 2: "ax", 4: "eax"}[size]), size)
                self.reg["edi"] = (self.reg["edi"] + size) & MASK32
            elif op == "lodsb":
                self.set("al", self.read(self.reg["esi"], 1))
                self.reg["esi"] = (self.reg["esi"] + 1) & MASK32
            elif op == "scasb":
                self.flags_sub(self.get("al"), self.read(self.reg["edi"], 1), 8)
                self.reg["edi"] = (self.reg["edi"] + 1) & MASK32
            elif op == "cmpsb":
                self.flags_sub(self.read(self.reg["esi"], 1), self.read(self.reg["edi"], 1), 8)
                self.reg["esi"] = (self.reg["esi"] + 1) & MASK32
                self.reg["edi"] = (self.reg["edi"] + 1) & MASK32
            if not prefix:
                break
            self.reg["ecx"] = (self.reg["ecx"] - 1) & MASK32
            if prefix in ("repne", "repnz") and self.zf:
                break
            if prefix in ("repe", "repz") and not self.zf:
                break

    def step(self):
        i = self.decode(self.eip)
        nxt = self.eip + i.size
        mn = i.mnemonic
        ops = i.operands
        if mn == "mov":
            self.store(ops[0], self.value(ops[1], ops[0].size))
        elif mn == "movsx":
            self.store(ops[0], self.sign(self.value(ops[1]), 8 * ops[1].size) & MASK32)
        elif mn == "movzx":
            self.store(ops[0], self.value(ops[1]))
        elif mn == "lea":
            self.store(ops[0], self.addr(ops[1]))
        elif mn in ("xor", "and", "or", "test"):
            bits = 8 * ops[0].size
            a, b = self.value(ops[0]), self.value(ops[1], ops[0].size)
            if ops[1].type == X.X86_OP_IMM:
                b = ops[1].imm & ((1 << bits) - 1)
            r = {"xor": a ^ b, "and": a & b, "or": a | b, "test": a & b}[mn]
            self.flags_logic(r, bits)
            if mn != "test":
                self.store(ops[0], r)
        elif mn in ("add", "sub", "cmp"):
            bits = 8 * ops[0].size
            a = self.value(ops[0])
            b = ops[1].imm if ops[1].type == X.X86_OP_IMM else self.value(ops[1], ops[0].size)
            r = self.flags_add(a, b, bits) if mn == "add" else self.flags_sub(a, b, bits)
            if mn != "cmp":
                self.store(ops[0], r)
        elif mn in ("inc", "dec"):
            bits = 8 * ops[0].size
            keep = self.cf
            r = self.flags_add(self.value(ops[0]), 1, bits) if mn == "inc" else self.flags_sub(self.value(ops[0]), 1, bits)
            self.cf = keep
            self.store(ops[0], r)
        elif mn in ("shl", "shr", "sar"):
            bits = 8 * ops[0].size
            a = self.value(ops[0])
            n = ((self.value(ops[1], 1) if ops[1].type == X.X86_OP_REG else ops[1].imm) if len(ops) > 1 else 1) & 0x1F  # count: `CL` or an immediate
            if mn == "shl":
                r = (a << n) & ((1 << bits) - 1)
            elif mn == "shr":
                r = a >> n
            else:
                r = (self.sign(a, bits) >> n) & ((1 << bits) - 1)
            self.flags_logic(r, bits)
            self.store(ops[0], r)
        elif mn == "imul":
            if len(ops) == 1:
                p = self.sign(self.reg["eax"], 32) * self.sign(self.value(ops[0]), 32)
                self.reg["eax"] = p & MASK32
                self.reg["edx"] = (p >> 32) & MASK32
            elif len(ops) == 2:
                self.store(ops[0], (self.sign(self.value(ops[0]), 32) * self.sign(self.value(ops[1]), 32)) & MASK32)
            else:
                self.store(ops[0], (self.sign(self.value(ops[1]), 32) * self.sign(ops[2].imm, 32)) & MASK32)
        elif mn in ("idiv", "div"):
            divisor = self.value(ops[0], 4)
            dividend = (self.reg["edx"] << 32) | self.reg["eax"]
            if mn == "idiv":
                dividend = dividend - (1 << 64) if dividend >> 63 else dividend
                divisor = self.sign(divisor, 32)
                q = abs(dividend) // abs(divisor)
                q = -q if (dividend < 0) != (divisor < 0) else q
                rem = dividend - q * divisor
            else:
                q, rem = divmod(dividend, divisor)
            self.reg["eax"] = q & MASK32
            self.reg["edx"] = rem & MASK32
        elif mn == "not":
            self.store(ops[0], ~self.value(ops[0]))
        elif mn == "neg":
            bits = 8 * ops[0].size
            r = self.flags_sub(0, self.value(ops[0]), bits)
            self.store(ops[0], r)
        elif mn in ("sbb", "adc"):
            bits = 8 * ops[0].size
            a = self.value(ops[0])
            b = (ops[1].imm if ops[1].type == X.X86_OP_IMM else self.value(ops[1], ops[0].size)) + (1 if self.cf else 0)
            r = self.flags_sub(a, b, bits) if mn == "sbb" else self.flags_add(a, b, bits)
            self.store(ops[0], r)
        elif mn.startswith("set"):
            cond = mn[3:]
            self.store(ops[0], 1 if self.cond(cond) else 0)
        elif mn == "cdq":
            self.reg["edx"] = MASK32 if self.reg["eax"] >> 31 else 0
        elif mn == "push":
            self.push(ops[0].imm & MASK32 if ops[0].type == X.X86_OP_IMM else self.value(ops[0], 4))
        elif mn == "pop":
            self.store(ops[0], self.pop())
        elif mn == "call":
            self.push(nxt)
            nxt = ops[0].imm if ops[0].type == X.X86_OP_IMM else self.value(ops[0], 4)
        elif mn.split()[-1] in ("movsb", "movsw", "movsd", "stosb", "stosw", "stosd", "scasb", "cmpsb", "lodsb", "cld"):
            self.string_op(mn)
        elif mn == "ret":
            nxt = self.pop()
        elif mn == "jmp":
            nxt = ops[0].imm if ops[0].type == X.X86_OP_IMM else self.value(ops[0], 4)
        elif mn in ("je", "jz", "jne", "jnz", "jb", "jc", "jae", "jnc", "ja", "jbe", "jg", "jge", "jl", "jle", "js", "jns"):
            take = {"je": self.zf, "jz": self.zf, "jne": not self.zf, "jnz": not self.zf, "jb": self.cf, "jc": self.cf, "jae": not self.cf, "jnc": not self.cf,
                    "ja": not self.cf and not self.zf, "jbe": self.cf or self.zf, "jg": not self.zf and self.sf == self.of, "jge": self.sf == self.of,
                    "jl": self.sf != self.of, "jle": self.zf or self.sf != self.of, "js": self.sf, "jns": not self.sf}[mn]
            if take:
                nxt = ops[0].imm
        elif mn == "nop":
            pass
        elif mn.startswith("f"):
            self.fpu(i)
        else:
            raise RuntimeError(f"x86emu: unhandled instruction {i.address:#x} {mn} {i.op_str}")
        self.eip = nxt & MASK32



    # --- x87 (subset used by the projection and matrix functions) ---------------------------------------------------------
    def fp_read(self, op):
        """Float value of a 4- or 8-byte memory operand."""
        raw = self.read(self.addr(op), op.size)
        return struct.unpack("<f" if op.size == 4 else "<d", raw.to_bytes(op.size, "little"))[0]

    def fp_write(self, op, v):
        if op.size == 4:
            try:
                raw = struct.pack("<f", v)
            except OverflowError:
                raw = struct.pack("<f", math.copysign(math.inf, v))
        else:
            raw = struct.pack("<d", v)
        self.write(self.addr(op), int.from_bytes(raw, "little"), op.size)

    def st_index(self, op):
        return int(self.cs.reg_name(op.reg).split("(")[1].rstrip(")")) if "(" in self.cs.reg_name(op.reg) else 0

    def fp_round(self, v):
        mode = (self.cw >> 10) & 3
        if math.isnan(v) or math.isinf(v):
            return None
        if mode == 3:
            return math.trunc(v)
        if mode == 1:
            return math.floor(v)
        if mode == 2:
            return math.ceil(v)
        return round(v)  # to nearest, ties to even (Python round)

    def fp_compare(self, a, b):
        self.sw &= ~((1 << 8) | (1 << 10) | (1 << 14))
        if math.isnan(a) or math.isnan(b):
            self.sw |= (1 << 8) | (1 << 10) | (1 << 14)
        elif a > b:
            pass
        elif a < b:
            self.sw |= 1 << 8
        else:
            self.sw |= 1 << 14

    def fpu(self, i):
        mn, ops, st = i.mnemonic, i.operands, self.st
        top = lambda k=0: st[-1 - k]
        def setk(k, v):
            st[-1 - k] = v
        arith = {"add": lambda d, s: d + s, "sub": lambda d, s: d - s, "subr": lambda d, s: s - d, "mul": lambda d, s: d * s,
                 "div": lambda d, s: d / s if s != 0 else (math.copysign(math.inf, d) if d != 0 else math.nan), "divr": lambda d, s: s / d if d != 0 else (math.copysign(math.inf, s) if s != 0 else math.nan)}
        base = mn[1:]
        pop = base.endswith("p") and base[:-1] in arith
        name = base[:-1] if pop else base
        if mn == "fld":
            if ops[0].type == X.X86_OP_MEM:
                st.append(self.fp_read(ops[0]))
            else:
                st.append(top(self.st_index(ops[0])))
        elif mn == "fld1":
            st.append(1.0)
        elif mn == "fldz":
            st.append(0.0)
        elif mn == "fldpi":
            st.append(math.pi)
        elif mn == "fild":
            n = ops[0].size
            st.append(float(self.sign(self.read(self.addr(ops[0]), n), 8 * n)))
        elif mn in ("fst", "fstp"):
            if ops[0].type == X.X86_OP_MEM:
                self.fp_write(ops[0], top())
            else:
                setk(self.st_index(ops[0]), top())
            if mn == "fstp":
                st.pop()
        elif mn in ("fist", "fistp"):
            n = ops[0].size
            r = self.fp_round(top())
            lim = 1 << (8 * n - 1)
            if r is None or not -lim <= r < lim:
                r = -lim  # "integer indefinite"
            self.write(self.addr(ops[0]), r & ((1 << (8 * n)) - 1), n)
            if mn == "fistp":
                st.pop()
        elif mn == "fxch":
            k = self.st_index(ops[-1]) if ops and ops[-1].type == X.X86_OP_REG else 1
            if len(ops) == 2:
                k = self.st_index(ops[1]) or self.st_index(ops[0])
            st[-1], st[-1 - k] = st[-1 - k], st[-1]
        elif name in arith and (not base.startswith("i")):
            if ops[0].type == X.X86_OP_MEM:  # ST(0) = ST(0) op mem
                setk(0, arith[name](top(), self.fp_read(ops[0])))
            elif len(ops) == 2:  # explicit dest, src (DC / D8 depending on order)
                d, s = self.st_index(ops[0]), self.st_index(ops[1])
                setk(d, arith[name](top(d), top(s)))
                if pop:
                    st.pop()
            else:  # one operand: D8 (ST0 = ST0 op ST(i)) without pop; DE (ST(i) = ST(i) op ST0, then pop) with pop
                k = self.st_index(ops[0])
                if pop:
                    setk(k, arith[name](top(k), top()))
                    st.pop()
                else:
                    setk(0, arith[name](top(), top(k)))
        elif base.startswith("i") and name[1:] in arith and ops and ops[0].type == X.X86_OP_MEM:  # fiadd / fisub / fisubr / fimul / fidiv / fidivr: ST(0) = ST(0) op memory integer
            n = ops[0].size
            setk(0, arith[name[1:]](top(), float(self.sign(self.read(self.addr(ops[0]), n), 8 * n))))
        elif mn == "fchs":
            setk(0, -top())
        elif mn == "fabs":
            setk(0, abs(top()))
        elif mn == "fsqrt":
            setk(0, math.sqrt(top()) if top() >= 0 else math.nan)
        elif mn == "fsin":
            setk(0, math.sin(top()))
        elif mn == "fcos":
            setk(0, math.cos(top()))
        elif mn == "fsincos":
            v = top()
            setk(0, math.sin(v))
            st.append(math.cos(v))
        elif mn == "fptan":
            setk(0, math.tan(top()))
            st.append(1.0)
        elif mn == "fpatan":  # ST(1) = atan2(ST(1), ST(0)), pop
            y, x = top(1), top()
            st.pop()
            setk(0, math.atan2(y, x))
        elif mn in ("fcom", "fcomp", "fucom", "fucomp", "ftst", "fcompp", "fucompp"):
            if mn == "ftst":
                other = 0.0
            elif ops and ops[0].type == X.X86_OP_MEM:
                other = self.fp_read(ops[0])
            elif ops:
                other = top(self.st_index(ops[0]))
            else:
                other = top(1)
            self.fp_compare(top(), other)
            if mn in ("fcomp", "fucomp"):
                st.pop()
            elif mn in ("fcompp", "fucompp"):
                st.pop()
                st.pop()
        elif mn == "fnstsw":
            self.set("ax", self.sw)
        elif mn == "fnstcw":
            self.write(self.addr(ops[0]), self.cw, 2)
        elif mn == "fldcw":
            self.cw = self.read(self.addr(ops[0]), 2)
        elif mn in ("fnclex", "fwait", "wait", "fnop"):
            pass
        else:
            raise RuntimeError(f"x86emu: unhandled x87 instruction {i.address:#x} {mn} {i.op_str}")
