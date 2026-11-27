"""Pure-Python doboz decompressor (format by Attila T. Afra), as used inside MDB1 (.mvgl) archives.

Header: 1 attribute byte (bits0-2 version, bits3-5 sizeCodedSize-1, bit7 isStored)
        then uncompressedSize and compressedSize, each sizeCodedSize bytes LE.
        compressedSize counts the whole blob including the header.
Body:   32-bit LE control words (31 flag bits + sentinel), flag 0 = literal byte, 1 = match.
"""
import struct

_LUT = [
    # mask, offsetShift, lengthMask, lengthShift, size
    (0xFF, 2, 0, 0, 1),
    (0xFFFF, 2, 0, 0, 2),
    (0xFFFF, 6, 15, 2, 2),
    (0xFFFFFF, 8, 31, 3, 3),
    (0xFF, 2, 0, 0, 1),
    (0xFFFF, 2, 0, 0, 2),
    (0xFFFF, 6, 15, 2, 2),
    (0xFFFFFFFF, 11, 255, 3, 4),
]
MIN_MATCH = 3


def header(buf):
    attr = buf[0]
    sz = ((attr >> 3) & 7) + 1
    fmt = {1: "<BB", 2: "<HH", 4: "<II", 8: "<QQ"}[sz]
    unc, comp = struct.unpack_from(fmt, buf, 1)
    return {"version": attr & 7, "stored": bool(attr & 0x80), "unc": unc, "comp": comp, "hdr": 1 + 2 * sz}


def is_doboz(buf, expect_unc=None, expect_comp=None):
    if len(buf) < 3 or buf[0] & 0x47 != 0:  # version must be 0, bit6 unused
        return False
    try:
        h = header(buf)
    except (KeyError, struct.error):
        return False
    if expect_unc is not None and h["unc"] != expect_unc:
        return False
    if expect_comp is not None and h["comp"] != expect_comp:
        return False
    return True


def decompress(buf):
    h = header(buf)
    pos = h["hdr"]
    unc = h["unc"]
    if h["stored"]:
        return bytes(buf[pos:pos + unc])
    out = bytearray()
    src = buf if isinstance(buf, (bytes, bytearray)) else bytes(buf)
    src = src + b"\0\0\0\0"  # pad so 4-byte reads near the end are safe
    cw = 1
    while len(out) < unc:
        if cw == 1:
            cw = struct.unpack_from("<I", src, pos)[0]
            pos += 4
        if cw & 1 == 0:
            out.append(src[pos])
            pos += 1
        else:
            word = struct.unpack_from("<I", src, pos)[0]
            mask, oshift, lmask, lshift, size = _LUT[word & 7]
            off = (word & mask) >> oshift
            length = ((word >> lshift) & lmask) + MIN_MATCH
            pos += size
            start = len(out) - off
            if off <= 0 or start < 0:
                raise ValueError(f"bad match offset {off} at out={len(out)}")
            if off >= length:
                out += out[start:start + length]
            else:
                for i in range(length):
                    out.append(out[start + i])
        cw >>= 1
    if len(out) != unc:
        out = out[:unc]
    return bytes(out)
