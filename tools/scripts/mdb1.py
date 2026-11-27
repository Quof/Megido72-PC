"""MDB1 (.mvgl) archive reader for Megido 72 (Media.Vision MVGL engine container).

Layout (little endian, 32-bit "Android" variant, same family as Digimon Story CS):
  0x00 char[4]  magic "MDB1"
  0x04 u16      fileEntryCount   (binary-tree nodes, incl. root sentinel)
  0x06 u16      fileNameCount
  0x08 u32      dataEntryCount
  0x0C u32      dataStart        (absolute offset of payload area)
  0x10 u32      totalSize        (== file size)
  0x14 TreeEntry[fileEntryCount]   {u16 compareBit, u16 dataId, u16 left, u16 right}
  ...  NameEntry[fileNameCount]    {char ext[4] (space padded), char name[0x3C]}
  ...  DataEntry[dataEntryCount]   {u32 offset, u32 fullSize, u32 compSize}
  payload at dataStart + offset

usage:
  mdb1.py list <archive>
  mdb1.py extract <archive> <outdir> [--raw]
  mdb1.py info <archive>          (header + compression stats)
"""
import os
import struct
import sys


class MDB1:
    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")
        hdr = self.f.read(0x14)
        magic, self.n_tree, self.n_names, self.n_data, self.data_start, self.total = struct.unpack("<4sHHIII", hdr)
        if magic != b"MDB1":
            raise ValueError(f"{path}: bad magic {magic!r}")
        self.tree = [struct.unpack("<HHHH", self.f.read(8)) for _ in range(self.n_tree)]
        self.names = []
        for _ in range(self.n_names):
            raw = self.f.read(0x40)
            ext = raw[:4].rstrip(b" \0").decode("ascii", "replace")
            name = raw[4:].split(b"\0", 1)[0].decode("utf-8", "replace")
            self.names.append((name, ext))
        self.data = [struct.unpack("<III", self.f.read(12)) for _ in range(self.n_data)]

    def entries(self):
        """Yield (path, dataId, offset, fullSize, compSize) for every real file."""
        for i, (cbit, did, left, right) in enumerate(self.tree):
            if did == 0xFFFF or i >= len(self.names):
                continue
            name, ext = self.names[i]
            if not name and not ext:
                continue
            off, full, comp = self.data[did]
            path = name.replace("\\", "/") + ("." + ext if ext else "")
            yield path, did, off, full, comp

    def read_raw(self, off, comp):
        self.f.seek(self.data_start + off)
        return self.f.read(comp)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return
    cmd, arc = sys.argv[1], sys.argv[2]
    m = MDB1(arc)
    if cmd == "info":
        print(f"tree={m.n_tree} names={m.n_names} data={m.n_data} dataStart=0x{m.data_start:x} total={m.total} filesize={os.path.getsize(arc)}")
        ncomp = sum(1 for e in m.entries() if e[3] != e[4])
        print(f"entries={sum(1 for _ in m.entries())} compressed={ncomp}")
        exts = {}
        for p, *_ in m.entries():
            exts[p.rsplit('.', 1)[-1]] = exts.get(p.rsplit('.', 1)[-1], 0) + 1
        print("ext counts:", exts)
    elif cmd == "list":
        for p, did, off, full, comp in m.entries():
            print(f"{did:5d} {off:10d} {full:10d} {comp:10d} {'Z' if full != comp else ' '} {p}")
    elif cmd == "extract":
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import doboz
        out = sys.argv[3]
        raw_only = "--raw" in sys.argv
        n = fails = 0
        for p, did, off, full, comp in m.entries():
            dst = os.path.join(out, p)
            if p.endswith(".scrp"):
                dst = dst[:-5] + ".pyc"
            os.makedirs(os.path.dirname(dst) or out, exist_ok=True)
            data = m.read_raw(off, comp)
            suffix = ""
            if full != comp and not raw_only:
                if doboz.is_doboz(data, expect_unc=full):
                    data = doboz.decompress(data)
                else:
                    suffix = ".unknown_cmp"
                    fails += 1
            with open(dst + suffix, "wb") as o:
                o.write(data)
            n += 1
        print(f"extracted {n} files ({fails} with unrecognised compression)")


if __name__ == "__main__":
    main()
