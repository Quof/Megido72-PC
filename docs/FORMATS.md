# Megido 72 file formats (working notes)

All little-endian. Tools referenced live in `tools/scripts/`.

## MDB1 archive (`*.android.mvgl`) — `mdb1.py`
Media.Vision container (32-bit field variant, as in Digimon Story CS on Vita/PS4).
```
0x00 char[4] "MDB1"
0x04 u16 treeCount       binary-search tree nodes (node 0 = root sentinel)
0x06 u16 nameCount
0x08 u32 dataCount
0x0C u32 dataStart       absolute offset of payload area
0x10 u32 totalSize       == file size
0x14 Tree[treeCount]     {u16 compareBit, u16 dataId (0xFFFF = none), u16 left, u16 right}
     Name[nameCount]     {char ext[4] space-padded, char name[0x3C]}   (name uses '\' or '/')
     Data[dataCount]     {u32 offset, u32 fullSize, u32 compSize}
payload at dataStart + offset; compressed when fullSize != compSize (doboz)
```
Archive name groups: `DBGK1xx` UI/common, `DBGK111_*` scenario figures, `DBGK130_icon_*` icons,
`DBGK200_*` jobs/skills, `DBGK4xx` maps, `DBGK600_*` battle fx, `DBGK_chr####` characters,
`DBGK_m###` monsters, `DBGK_vo_*` voices, `DBGK_BGM*`/`DBGK_SE*` audio, `DBGKBIN` scripts,
`GKDB_offline*` SQLite master data. `checksumcache` / `hashcache` = text lists `name crc` / `name size mtime hash`.

## doboz compression — `doboz.py`
Header: `attr` byte (bits0-2 version=0, bits3-5 = sizeBytes-1, bit7 stored) then
`uncompressedSize`, `compressedSize` (each sizeBytes, compressedSize includes header).
Body: 32-bit control words (LSB first, sentinel bit), 0 = literal byte, 1 = match.
Match encoding chosen by low 3 bits of the next u32 (see LUT in doboz.py), min match 3.

## Scripts (`*.scrp` in DBGKBIN)
doboz-compressed standard CPython **2.7** `.pyc` (magic `03 F3 0D 0A`). `co_filename` keeps the
original path `.\SourceGK\DBGKBIN\scripts\<dir>\<module>.py`. Decompile: `decompile_all.py` (uncompyle6).

## Textures (`*.img`)
PVR v3 container (`PVR\x03`), pixel format 6 = ETC1 for most; some uncompressed. Some `.img`
entries are stored uncompressed in the archive (already compressed GPU data).

## Shaders (`*.shad`)
GLSL ES 1.00 source text. File name encodes the shader-generator feature key
(`08800000_00000111_00000000_00400000_fp.shad`), `_vp` / `_fp`.

## Audio
`*.snd` = Ogg Vorbis (BGM, voice). `*.sndc` = unknown SE codec/packing (todo).

## Models / animation
`*.geom` (version 100), `*.skel` (magic `20SE`), `*.anim` (magic `40AE`), `*.name` (bone/name
table), `*.note` (animation event markers, e.g. `stay=0_120`). Related to the DSCS formats, which
have community documentation (Blender DSCS tools) — verify field-by-field.

## Particles (`*.sprk`)
`SPAK` header followed by `NODE` chunks.

## SQLite master data
`GKDB_offline` → `gk_param_editor.db` (559 tables, game parameters);
`GKDB_offline_episode` → `gk_episode.db` (story text/commands per episode table `gk_eXXXXXXXX`);
`GKDB_offline_win` → tiny db (`free_gacha`, `special_event`).

## Save files (`files/_xxx_*`)
Encrypted by the client (high entropy, sizes multiple of 16 → likely a block cipher).
Key derivation lives in `libgk.so` (todo: locate via `mvge.textEncrypt` / `ghjkhgf`).
