"""Resolve Address Library IDs in SkyrimSE.exe and read/disassemble the result.

Lets you check a claim about engine internals against the shipped binary instead
of trusting a comment or a wiki page. Read-only: never writes to the game folder.

The versionlib-*.bin parser follows CommonLibSSE-NG `src/REL/IDDB.cpp`
(`unpack_file` / `header_v2_t`), formats 1 and 2.

Paths come from, in order: the --exe / --db arguments, the environment variables
SKYRIM_EXE / SKYRIM_VERSIONLIB, then the DEFAULT_* values below. Point those at
your own install; nothing here is specific to one machine beyond the defaults.

Requires: pip install pefile capstone
"""

import os
import struct

import capstone
import pefile

# No built-in paths: point SKYRIM_EXE and SKYRIM_VERSIONLIB at your own install,
# or pass --exe / --db.
DEFAULT_EXE = ""
DEFAULT_DB = ""


def exe_path(override=None):
    p = override or os.environ.get("SKYRIM_EXE") or DEFAULT_EXE
    if not p:
        raise SystemExit("Set SKYRIM_EXE or pass --exe (path to SkyrimSE.exe)")
    return p


def db_path(override=None):
    p = override or os.environ.get("SKYRIM_VERSIONLIB") or DEFAULT_DB
    if not p:
        raise SystemExit(
            "Set SKYRIM_VERSIONLIB or pass --db (path to versionlib-*.bin)")
    return p


class _Reader:
    def __init__(self, data):
        self.d = data
        self.p = 0

    def take(self, n):
        v = self.d[self.p:self.p + n]
        if len(v) != n:
            raise EOFError("truncated versionlib")
        self.p += n
        return v

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack("<H", self.take(2))[0]

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def i32(self):
        return struct.unpack("<i", self.take(4))[0]

    def u64(self):
        return struct.unpack("<Q", self.take(8))[0]


def load_db(path=None, verbose=False):
    """Parse versionlib-*.bin -> {address-library id: RVA}."""
    path = db_path(path)
    with open(path, "rb") as f:
        r = _Reader(f.read())

    fmt = r.i32()
    version = [r.i32() for _ in range(4)]
    name_len = r.i32()
    r.take(name_len)
    ptr_size = r.i32()
    count = r.i32()
    if fmt not in (1, 2):
        raise ValueError(f"unsupported versionlib format {fmt}")
    if verbose:
        print(f"[db] format={fmt} version={version} ptrSize={ptr_size} count={count}")

    out = {}
    prev_id = 0
    prev_off = 0
    for _ in range(count):
        t = r.u8()
        lo, hi = t & 0xF, t >> 4

        if lo == 0:
            ident = r.u64()
        elif lo == 1:
            ident = prev_id + 1
        elif lo == 2:
            ident = prev_id + r.u8()
        elif lo == 3:
            ident = prev_id - r.u8()
        elif lo == 4:
            ident = prev_id + r.u16()
        elif lo == 5:
            ident = prev_id - r.u16()
        elif lo == 6:
            ident = r.u16()
        elif lo == 7:
            ident = r.u32()
        else:
            raise ValueError(f"bad id encoding {lo}")

        tmp = (prev_off // ptr_size) if (hi & 8) else prev_off
        h = hi & 7
        if h == 0:
            off = r.u64()
        elif h == 1:
            off = tmp + 1
        elif h == 2:
            off = tmp + r.u8()
        elif h == 3:
            off = tmp - r.u8()
        elif h == 4:
            off = tmp + r.u16()
        elif h == 5:
            off = tmp - r.u16()
        elif h == 6:
            off = r.u16()
        elif h == 7:
            off = r.u32()
        else:
            raise ValueError(f"bad offset encoding {h}")
        if hi & 8:
            off *= ptr_size

        out[ident] = off
        prev_id, prev_off = ident, off
    return out


class Image:
    """Read-only view of SkyrimSE.exe addressed by RVA or VA."""

    def __init__(self, path=None, verbose=False):
        path = exe_path(path)
        self.pe = pefile.PE(path, fast_load=True)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        with open(path, "rb") as f:
            self.data = f.read()
        if verbose:
            print(f"[exe] {path}\n[exe] imagebase=0x{self.base:X}")

    # -- address translation ------------------------------------------------
    def to_rva(self, addr):
        """Accept either an RVA or a full VA; return an RVA."""
        return addr - self.base if addr >= self.base else addr

    def rva_to_file(self, rva):
        for s in self.pe.sections:
            start = s.VirtualAddress
            end = start + max(s.Misc_VirtualSize, s.SizeOfRawData)
            if start <= rva < end:
                return s.PointerToRawData + (rva - start)
        return None

    def section_of(self, rva):
        for s in self.pe.sections:
            start = s.VirtualAddress
            end = start + max(s.Misc_VirtualSize, s.SizeOfRawData)
            if start <= rva < end:
                return s.Name.rstrip(b"\x00").decode()
        return "?"

    # -- reads ---------------------------------------------------------------
    def read(self, addr, n):
        off = self.rva_to_file(self.to_rva(addr))
        return None if off is None else self.data[off:off + n]

    def u8(self, addr):
        b = self.read(addr, 1)
        return b[0] if b else None

    def u32(self, addr):
        b = self.read(addr, 4)
        return struct.unpack("<I", b)[0] if b and len(b) == 4 else None

    def u64(self, addr):
        b = self.read(addr, 8)
        return struct.unpack("<Q", b)[0] if b and len(b) == 8 else None

    def cstr(self, addr, limit=256):
        b = self.read(addr, limit) or b""
        return b.split(b"\x00")[0].decode(errors="replace")

    # -- RTTI ----------------------------------------------------------------
    def vtable_type_name(self, vtable_addr):
        """Decorated type name from the MSVC Complete Object Locator.

        Use this to confirm a vtable address really belongs to the class you
        think it does before you read anything through it. The COL pointer sits
        immediately before vtable[0]; the TypeDescriptor's name starts at +0x10.
        """
        col = self.u64(self.to_rva(vtable_addr) - 8)
        if col is None:
            return None
        type_rva = self.u32(self.to_rva(col) + 12)
        if type_rva is None:
            return None
        return self.cstr(type_rva + 16, 128)

    def vtable_slot(self, vtable_addr, slot):
        return self.u64(self.to_rva(vtable_addr) + slot * 8)


def disasm(img, addr, length=400, label="", stop_at_ret=True, mark=None):
    """Print disassembly; `mark` is an optional fn(insn) -> comment string."""
    rva = img.to_rva(addr)
    code = img.read(rva, length)
    if code is None:
        print(f"!! address 0x{addr:X} is not in any section")
        return
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    head = f"=== {label} " if label else "=== "
    print(f"\n{head}rva=0x{rva:X} va=0x{img.base + rva:X} ({img.section_of(rva)}) ===")
    for ins in md.disasm(code, img.base + rva):
        note = (mark(ins) if mark else "") or ""
        print(f"  {ins.address:#x}  {ins.mnemonic:<10} {ins.op_str}{note}")
        if stop_at_ret and ins.mnemonic == "ret":
            break


def jump_table_target(img, index_table, offset_table, index, base=None):
    """Resolve one entry of an MSVC switch jump table.

    index_table / offset_table are RVAs; `base` defaults to the image base,
    which is what the compiler uses for these tables in SkyrimSE.exe.
    """
    sel = img.u8(index_table + index)
    off = img.u32(offset_table + sel * 4)
    if sel is None or off is None:
        return None, None
    return sel, (base if base is not None else img.base) + off
