import sys
from itanium_demangler import parse as dm
out = open(sys.argv[2], "w", encoding="utf-8")
for line in open(sys.argv[1], encoding="utf-8"):
    parts = line.split()
    if len(parts) != 3:
        continue
    addr, typ, name = parts
    d = name
    if name.startswith("_Z"):
        try:
            r = dm(name)
            d = str(r) if r is not None else name
        except Exception:
            d = name
    out.write(f"{addr}\t{typ}\t{d}\n")
