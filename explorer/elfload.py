"""Minimal Android/bionic-style ELF loader for AArch64 shared objects (guest side)."""
import struct

from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection

from emu import align_up, align_down, PAGE, UC_PROT_ALL

R_AARCH64_ABS64, R_AARCH64_GLOB_DAT, R_AARCH64_JUMP_SLOT, R_AARCH64_RELATIVE = 257, 1025, 1026, 1027


class GuestLib:
    def __init__(self, emu, path, base, name=None):
        self.emu, self.path, self.base = emu, path, base
        self.name = name or path.replace("\\", "/").rsplit("/", 1)[-1]
        self.fh = open(path, "rb")
        self.elf = e = ELFFile(self.fh)
        loads = [p for p in e.iter_segments() if p["p_type"] == "PT_LOAD"]
        lo = align_down(min(p["p_vaddr"] for p in loads))
        hi = align_up(max(p["p_vaddr"] + p["p_memsz"] for p in loads))
        self.size = hi - lo
        emu.uc.mem_map(base, self.size, UC_PROT_ALL)
        for p in loads:
            emu.w(base + p["p_vaddr"], p.data()[: p["p_filesz"]])
        dyn = e.get_section_by_name(".dynamic")
        self.tags = {}
        for t in dyn.iter_tags():
            self.tags.setdefault(t.entry.d_tag, t.entry.d_val)
        self.needed = [t.needed for t in dyn.iter_tags() if t.entry.d_tag == "DT_NEEDED"]
        self.dynsym = list(e.get_section_by_name(".dynsym").iter_symbols())
        self.exports = {}
        self.func_symbols = []
        for s in self.dynsym:
            if s.name and s["st_shndx"] != "SHN_UNDEF" and s["st_info"]["bind"] != "STB_LOCAL":
                self.exports[s.name] = base + s["st_value"]
                if s["st_info"]["type"] == "STT_FUNC":
                    self.func_symbols.append((base + s["st_value"], s.name))
        emu.libs.append(self)
        emu.add_symbols(self)

    def relocate(self, resolve):
        """resolve(name, is_plt) -> address. Applies all dynamic relocations."""
        emu, base = self.emu, self.base
        unresolved = set()
        writes = {}
        for sec in self.elf.iter_sections():
            if not isinstance(sec, RelocationSection):
                continue
            for r in sec.iter_relocations():
                t, off = r["r_info_type"], r["r_offset"]
                addend = r["r_addend"] if r.is_RELA() else 0
                if t == R_AARCH64_RELATIVE:
                    val = base + addend
                else:
                    sym = self.dynsym[r["r_info_sym"]]
                    if sym["st_shndx"] != "SHN_UNDEF":
                        s = base + sym["st_value"]
                    else:
                        s = resolve(sym.name, t == R_AARCH64_JUMP_SLOT)
                        if s is None:
                            unresolved.add(sym.name)
                            s = 0
                    val = s + addend if t in (R_AARCH64_ABS64, R_AARCH64_GLOB_DAT) else s
                writes[base + off] = val
        # batch write: group contiguous 8-byte slots
        for addr in sorted(writes):
            emu.w64(addr, writes[addr])
        return unresolved

    def init_functions(self):
        fns = []
        if "DT_INIT" in self.tags and self.tags["DT_INIT"]:
            fns.append(self.base + self.tags["DT_INIT"])
        if "DT_INIT_ARRAY" in self.tags:
            arr, n = self.base + self.tags["DT_INIT_ARRAY"], self.tags.get("DT_INIT_ARRAYSZ", 0) // 8
            for i in range(n):
                f = self.emu.r64(arr + 8 * i)
                if f not in (0, 0xFFFFFFFFFFFFFFFF):
                    fns.append(f)
        return fns
