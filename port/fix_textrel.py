"""Remove text relocations from the 2011 iNavi libraries.

Android refuses to load a library with DT_TEXTREL when targetSdkVersion >= 23. In these
libraries every text relocation sits in three non-PIC libgcc unwinder functions, so each
absolute-address load is replaced by a same-size PC-relative instruction.
"""
import struct
import sys

DT_REL, DT_RELSZ, DT_TEXTREL, DT_RELCOUNT = 17, 18, 22, 0x6FFFFFFA
DT_SYMTAB, DT_STRTAB = 6, 5
R_ARM_ABS32, R_ARM_RELATIVE = 2, 23


class Elf:
    def __init__(self, data):
        self.d = bytearray(data)
        e = struct.unpack_from("<16sHHIIIIIHHHHHH", self.d, 0)
        assert e[0][:5] == b"\x7fELF\x01" and e[2] == 40, "not a 32-bit ARM ELF"
        self.ph = [struct.unpack_from("<8I", self.d, e[5] + i * e[9]) for i in range(e[10])]
        self.shoff, self.shentsize = e[6], e[11]
        self.sh = [struct.unpack_from("<10I", self.d, e[6] + i * e[11]) for i in range(e[12])]
        names = self.sh[e[13]][4]
        self.sec = {self.cstr(names + s[0]): i for i, s in enumerate(self.sh)}
        dyn = next(p for p in self.ph if p[0] == 2)
        self.dynoff, self.dyncount = dyn[1], dyn[4] // 8
        self.dyn = []
        for i in range(self.dyncount):
            entry = struct.unpack_from("<II", self.d, self.dynoff + 8 * i)
            if entry[0] == 0:
                break
            self.dyn.append(entry)

    def cstr(self, o):
        return self.d[o : self.d.index(b"\0", o)].decode()

    def off(self, va):
        return next(va - p[2] + p[1] for p in self.ph if p[0] == 1 and p[2] <= va < p[2] + p[4])

    def word(self, va):
        return struct.unpack_from("<I", self.d, self.off(va))[0]

    def put(self, va, value):
        struct.pack_into("<I", self.d, self.off(va), value)

    def tag(self, t):
        return next((v for k, v in self.dyn if k == t), None)

    def function(self, name):
        symtab, strtab = self.sh[self.sec[".symtab"]], self.sh[self.sec[".strtab"]]
        hits = set()
        for o in range(symtab[4], symtab[4] + symtab[5], 16):
            n, val, size, info, _, shn = struct.unpack_from("<IIIBBH", self.d, o)
            if info & 15 == 2 and shn and self.cstr(strtab[4] + n) == name:
                hits.add((val, size))
        assert len(hits) == 1, f"{name}: expected one definition, found {len(hits)}"
        return hits.pop()

    def text_relocs(self):
        text = [p for p in self.ph if p[0] == 1 and not p[6] & 2]
        base = self.off(self.tag(DT_REL))
        out = []
        for i in range(self.tag(DT_RELSZ) // 8):
            where, info = struct.unpack_from("<II", self.d, base + 8 * i)
            if any(p[2] <= where < p[2] + p[5] for p in text):
                out.append((i, where, info))
        return out


def arm_imm(v):
    for rot in range(16):
        r = 2 * rot
        rotated = ((v << r) | (v >> (32 - r))) & 0xFFFFFFFF if r else v
        if rotated < 256:
            return rot << 8 | rotated
    raise ValueError(f"{v:#x} does not fit an ARM immediate")


def expect(elf, va, value):
    got = elf.word(va)
    assert got == value, f"{va:#x}: expected {value:#010x}, found {got:#010x}"


def patch(data):
    elf = Elf(data)
    if elf.tag(DT_TEXTREL) is None:
        return None
    relocs = elf.text_relocs()

    entry, size = elf.function("get_eit_entry")
    pop, pop_size = elf.function("_Unwind_VRS_Pop")
    common, common_size = elf.function("__gnu_unwind_pr_common")
    assert (size, pop_size, common_size) == (0x134, 0x36C, 0x3B0)
    known = {entry + 0x11C + 4 * i for i in range(6)} | {pop + 0x1C + 4 * i for i in range(5)} | {common + 0x3AC}
    assert {r[1] for r in relocs} == known, "text relocations outside the known unwinder functions"

    # Personality routines: load literal -> adr. (offset, old opcode, cond|Rd, target)
    for at, old, cond_rd, name in (
        (0xC8, 0x059F2058, 0x024F2000, "__aeabi_unwind_cpp_pr0"),
        (0xD8, 0x059F304C, 0x024F3000, "__aeabi_unwind_cpp_pr1"),
        (0xEC, 0xE59F303C, 0xE24F3000, "__aeabi_unwind_cpp_pr2"),
    ):
        target = elf.function(name)[0]
        expect(elf, entry + at, old)
        elf.put(entry + at, cond_rd | arm_imm(entry + at + 8 - target))

    # Only compared against NULL before a PLT call; bionic always exports the symbol on ARM.
    expect(elf, entry, 0xE59F3114)
    elf.put(entry + 0x11C, 1)

    # Switch table of absolute addresses -> table of branches.
    expect(elf, pop + 0x14, 0x979FF101)
    elf.put(pop + 0x14, 0x908FF101)
    for i in range(5):
        slot = pop + 0x1C + 4 * i
        case = elf.word(slot)
        assert pop < case < pop + pop_size and case % 4 == 0
        elf.put(slot, 0xEA000000 | ((case - (slot + 8)) >> 2 & 0xFFFFFF))

    # Weak __cxa_call_unexpected: no Android release exports it, so the literal stays 0.
    expect(elf, common + 0x3AC, 0)

    rel, relsz = elf.off(elf.tag(DT_REL)), elf.tag(DT_RELSZ)
    drop = {r[0] for r in relocs}
    kept = b"".join(bytes(elf.d[rel + 8 * i : rel + 8 * i + 8]) for i in range(relsz // 8) if i not in drop)
    elf.d[rel : rel + relsz] = kept.ljust(relsz, b"\0")
    relative = sum(1 for r in relocs if r[2] & 0xFF == R_ARM_RELATIVE)

    dyn = []
    for t, v in elf.dyn:
        if t == DT_TEXTREL:
            continue
        dyn.append((t, len(kept) if t == DT_RELSZ else v - relative if t == DT_RELCOUNT else v))
    blob = b"".join(struct.pack("<II", *x) for x in dyn)
    elf.d[elf.dynoff : elf.dynoff + 8 * elf.dyncount] = blob.ljust(8 * elf.dyncount, b"\0")
    struct.pack_into("<I", elf.d, elf.shoff + elf.sec[".rel.dyn"] * elf.shentsize + 20, len(kept))

    done = Elf(elf.d)
    assert not done.text_relocs() and done.tag(DT_TEXTREL) is None
    assert len(elf.d) == len(data)
    return bytes(elf.d)


if __name__ == "__main__":
    for path in sys.argv[1:]:
        with open(path, "rb") as f:
            original = f.read()
        fixed = patch(original)
        if fixed is None:
            print(f"{path}: no text relocations, unchanged")
            continue
        with open(path, "wb") as f:
            f.write(fixed)
        changed = sum(a != b for a, b in zip(original, fixed))
        print(f"{path}: fixed ({changed} bytes differ)")
