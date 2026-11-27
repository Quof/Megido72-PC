"""Browse the ext4 filesystem inside a BlueStacks Data.vhdx without mounting.
usage: vhdx_browse.py <vhdx> ls <path>
       vhdx_browse.py <vhdx> find <substring>
       vhdx_browse.py <vhdx> get <path> <outfile>
"""
import sys
from dissect.hypervisor.disk.vhdx import VHDX
from dissect.volume.disk import Disk
from dissect.extfs import ExtFS

def open_fs(path):
    fh = open(path, "rb")
    vhdx = VHDX(fh)
    disk = Disk(vhdx)
    for p in disk.partitions:
        try:
            return ExtFS(p.open())
        except Exception as e:
            print("partition skip:", p, e, file=sys.stderr)
    # unpartitioned
    return ExtFS(vhdx)

def walk(node, prefix, sub, depth=0, maxdepth=12):
    if depth > maxdepth:
        return
    try:
        entries = node.listdir()
    except Exception:
        return
    for name, inode in entries.items():
        if name in (".", ".."):
            continue
        full = prefix + "/" + name
        if sub in full:
            print(full)
        try:
            if inode.filetype == 0x4000 or inode.is_dir():
                walk(inode, full, sub, depth + 1, maxdepth)
        except Exception:
            pass

def main():
    fs = open_fs(sys.argv[1])
    cmd = sys.argv[2]
    if cmd == "ls":
        node = fs.get(sys.argv[3])
        for name, inode in sorted(node.listdir().items()):
            try:
                sz = inode.size
            except Exception:
                sz = "?"
            print(f"{sz:>12}  {name}")
    elif cmd == "find":
        walk(fs.root, "", sys.argv[3], maxdepth=int(sys.argv[4]) if len(sys.argv) > 4 else 8)
    elif cmd == "get":
        node = fs.get(sys.argv[3])
        with open(sys.argv[4], "wb") as out:
            fh = node.open()
            while True:
                b = fh.read(1 << 20)
                if not b:
                    break
                out.write(b)
        print("wrote", sys.argv[4])

main()
