"""Summarize an Android ELF .so: needed libs, imported/exported dynamic symbols, sections."""
import sys
from elftools.elf.elffile import ELFFile
from elftools.elf.dynamic import DynamicSection
from elftools.elf.sections import SymbolTableSection

f = open(sys.argv[1], "rb")
e = ELFFile(f)
mode = sys.argv[2] if len(sys.argv) > 2 else "summary"
print("machine", e["e_machine"], "class", e.elfclass)
dyn = e.get_section_by_name(".dynamic")
needed = [t.needed for t in dyn.iter_tags() if t.entry.d_tag == "DT_NEEDED"]
print("NEEDED:", needed)
print("sections:", [s.name for s in e.iter_sections()])
dsym = e.get_section_by_name(".dynsym")
imp, exp = [], []
for s in dsym.iter_symbols():
    if not s.name:
        continue
    if s["st_shndx"] == "SHN_UNDEF":
        imp.append(s.name)
    else:
        exp.append((s.name, s["st_info"]["type"], s["st_value"]))
symtab = e.get_section_by_name(".symtab")
print(f"imports={len(imp)} exports={len(exp)} symtab={'yes %d' % symtab.num_symbols() if symtab else 'no'}")
if mode == "imports":
    for n in sorted(imp):
        print(n)
elif mode == "exports":
    for n, t, v in sorted(exp, key=lambda x: x[2]):
        print(f"{v:#x} {t} {n}")
