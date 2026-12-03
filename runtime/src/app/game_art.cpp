#include "app/game_art.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>

#include "core/log.h"
#include "platform/platform.h"

namespace m72::app::game_art {

namespace {

constexpr const char* kArchive = "DBGK111_ep0001.android.mvgl";
constexpr const char* kEntry = "images/bg_e12.img";
constexpr int kDim = 192;   // brightness, of 256: beside the game it should not draw the eye

// One file of an MDB1 archive (docs/FORMATS.md), as stored: doboz-compressed when its full size
// differs from its stored size.
bool read_entry(const std::string& path, const std::string& want, std::vector<std::uint8_t>& out, std::uint32_t& full) {
    std::FILE* f = platform::fopen_utf8(path, "rb");
    if (!f) return false;
    struct Closer {
        std::FILE* f;
        ~Closer() { std::fclose(f); }
    } closer{f};
    std::uint8_t hdr[0x14];
    if (std::fread(hdr, 1, sizeof hdr, f) != sizeof hdr || std::memcmp(hdr, "MDB1", 4) != 0) return false;
    auto u16 = [](const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0] | p[1] << 8); };
    auto u32 = [](const std::uint8_t* p) {
        return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
               static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
    };
    const std::uint32_t n_tree = u16(hdr + 4), n_names = u16(hdr + 6), n_data = u32(hdr + 8), data_start = u32(hdr + 12);
    if (n_data > 0x100000) return false;
    std::vector<std::uint8_t> toc(std::size_t{n_tree} * 8 + std::size_t{n_names} * 0x40 + std::size_t{n_data} * 12);
    if (std::fread(toc.data(), 1, toc.size(), f) != toc.size()) return false;
    const std::uint8_t* tree = toc.data();
    const std::uint8_t* names = tree + std::size_t{n_tree} * 8;
    const std::uint8_t* data = names + std::size_t{n_names} * 0x40;
    for (std::uint32_t i = 0; i < n_tree && i < n_names; ++i) {
        const std::uint32_t id = u16(tree + i * 8 + 2);
        if (id == 0xFFFF || id >= n_data) continue;
        const std::uint8_t* ne = names + std::size_t{i} * 0x40;   // char ext[4] (space padded), char name[0x3C]
        std::string ext(reinterpret_cast<const char*>(ne), 4);
        ext.erase(ext.find_last_not_of(" \0", std::string::npos, 2) + 1);
        std::string name(reinterpret_cast<const char*>(ne + 4), strnlen(reinterpret_cast<const char*>(ne + 4), 0x3C));
        std::replace(name.begin(), name.end(), '\\', '/');
        if (name + (ext.empty() ? "" : "." + ext) != want) continue;
        const std::uint8_t* de = data + std::size_t{id} * 12;
        const std::uint64_t off = std::uint64_t{data_start} + u32(de);
        full = u32(de + 4);
        const std::uint32_t stored = u32(de + 8);
        if (off > LONG_MAX || stored > (64u << 20) || std::fseek(f, static_cast<long>(off), SEEK_SET) != 0) return false;
        out.resize(stored);
        return std::fread(out.data(), 1, out.size(), f) == out.size();
    }
    return false;
}

// doboz (Attila T. Afra's format, tools/scripts/doboz.py): a header, then 32-bit control words (31 flag
// bits + a sentinel; 0 = a literal byte, 1 = a match coded by its low 3 bits).
bool doboz(const std::vector<std::uint8_t>& s, std::vector<std::uint8_t>& out) {
    const std::size_t n = s.size();
    if (n < 3 || (s[0] & 0x47) != 0) return false;   // version 0, bit 6 unused
    const unsigned sz = ((s[0] >> 3) & 7) + 1;      // width of the two size fields
    if (sz != 1 && sz != 2 && sz != 4 && sz != 8) return false;
    std::size_t pos = 1 + 2 * std::size_t{sz};
    if (pos > n) return false;
    std::uint64_t unc = 0;
    for (unsigned i = 0; i < sz; ++i) unc |= std::uint64_t{s[1 + i]} << (8 * i);
    if (unc > (64u << 20)) return false;
    if (s[0] & 0x80) {   // stored
        if (pos + unc > n) return false;
        out.assign(s.begin() + static_cast<std::ptrdiff_t>(pos), s.begin() + static_cast<std::ptrdiff_t>(pos + unc));
        return true;
    }
    struct Code { std::uint32_t mask; int off_shift; std::uint32_t len_mask; int len_shift, size; };
    static constexpr Code kCodes[8] = {
        {0xFF, 2, 0, 0, 1},  {0xFFFF, 2, 0, 0, 2},  {0xFFFF, 6, 15, 2, 2},  {0xFFFFFF, 8, 31, 3, 3},
        {0xFF, 2, 0, 0, 1},  {0xFFFF, 2, 0, 0, 2},  {0xFFFF, 6, 15, 2, 2},  {0xFFFFFFFF, 11, 255, 3, 4},
    };
    auto rd32 = [&](std::size_t p) {   // bytes past the end read as 0 (the last code may be shorter than 4)
        std::uint32_t v = 0;
        for (std::size_t i = 0; i < 4 && p + i < n; ++i) v |= static_cast<std::uint32_t>(s[p + i]) << (8 * i);
        return v;
    };
    out.clear();
    out.reserve(unc);
    std::uint32_t cw = 1;
    while (out.size() < unc) {
        if (cw == 1) {
            if (pos + 4 > n) return false;
            cw = rd32(pos);
            pos += 4;
        }
        if ((cw & 1) == 0) {
            if (pos >= n) return false;
            out.push_back(s[pos++]);
        } else {
            const std::uint32_t word = rd32(pos);
            const Code& c = kCodes[word & 7];
            const std::size_t off = (word & c.mask) >> c.off_shift;
            const std::size_t len = ((word >> c.len_shift) & c.len_mask) + 3;
            pos += static_cast<std::size_t>(c.size);
            if (pos > n || off == 0 || off > out.size()) return false;
            const std::size_t start = out.size() - off;
            for (std::size_t i = 0; i < len; ++i) out.push_back(out[start + i]);   // may overlap itself
        }
        cw >>= 1;
    }
    out.resize(unc);
    return true;
}

// ETC1 (the texture format of most of the game's images): 4x4 blocks of 64 bits, big endian.
void etc1_block(const std::uint8_t* b, std::uint8_t* rgb, int stride) {
    static constexpr int kMods[8][4] = {{2, 8, -2, -8},     {5, 17, -5, -17},   {9, 29, -9, -29},   {13, 42, -13, -42},
                                        {18, 60, -18, -60}, {24, 80, -24, -80}, {33, 106, -33, -106}, {47, 183, -47, -183}};
    int c[2][3];
    if (b[3] & 2) {   // differential: a 5-bit colour and a signed 3-bit difference
        for (int k = 0; k < 3; ++k) {
            const int base = b[k] >> 3, d = ((b[k] & 7) ^ 4) - 4;
            const int c2 = base + d;
            c[0][k] = (base << 3) | (base >> 2);
            c[1][k] = ((c2 & 31) << 3) | ((c2 & 31) >> 2);
        }
    } else {          // individual: two 4-bit colours
        for (int k = 0; k < 3; ++k) {
            c[0][k] = (b[k] >> 4) * 17;
            c[1][k] = (b[k] & 15) * 17;
        }
    }
    const int table[2] = {b[3] >> 5, (b[3] >> 2) & 7};
    const bool flip = b[3] & 1;
    const std::uint32_t msb = static_cast<std::uint32_t>(b[4] << 8 | b[5]), lsb = static_cast<std::uint32_t>(b[6] << 8 | b[7]);
    for (int x = 0; x < 4; ++x) {
        for (int y = 0; y < 4; ++y) {
            const int i = x * 4 + y;   // pixel indices run down the columns
            const int sub = flip ? (y >= 2) : (x >= 2);
            const int idx = static_cast<int>(((msb >> i) & 1) << 1 | ((lsb >> i) & 1));
            std::uint8_t* p = rgb + y * stride + x * 3;
            for (int k = 0; k < 3; ++k) p[k] = static_cast<std::uint8_t>(std::clamp(c[sub][k] + kMods[table[sub]][idx], 0, 255));
        }
    }
}

// PVR v3 container with ETC1 data -> RGB rows (as stored: the game's story backgrounds are upside down).
bool decode_pvr_etc1(const std::vector<std::uint8_t>& f, int& w, int& h, std::vector<std::uint8_t>& rgb) {
    auto u32 = [&](std::size_t p) {
        return static_cast<std::uint32_t>(f[p]) | static_cast<std::uint32_t>(f[p + 1]) << 8 |
               static_cast<std::uint32_t>(f[p + 2]) << 16 | static_cast<std::uint32_t>(f[p + 3]) << 24;
    };
    if (f.size() < 52 || std::memcmp(f.data(), "PVR\x03", 4) != 0) return false;
    if (u32(8) != 6 || u32(12) != 0) return false;   // pixel format 6 = ETC1
    h = static_cast<int>(u32(24));
    w = static_cast<int>(u32(28));
    const std::size_t at = 52 + std::size_t{u32(48)};
    if (w <= 0 || h <= 0 || w % 4 || h % 4 || w > 4096 || h > 4096) return false;
    if (at + std::size_t(w) * std::size_t(h) / 2 > f.size()) return false;
    rgb.assign(std::size_t(w) * std::size_t(h) * 3, 0);
    const std::uint8_t* b = f.data() + at;
    for (int by = 0; by < h; by += 4)
        for (int bx = 0; bx < w; bx += 4, b += 8) etc1_block(b, rgb.data() + (std::size_t(by) * std::size_t(w) + std::size_t(bx)) * 3, w * 3);
    return true;
}

}  // namespace

Image window_background(const std::string& data_dir) {
    Image img;
    std::vector<std::uint8_t> packed, file, tex;
    std::uint32_t full = 0;
    const std::string path = data_dir + "/" + kArchive;
    if (!read_entry(path, kEntry, packed, full)) {
        LOG_W("window background: %s not found in %s", kEntry, path.c_str());
        return img;
    }
    if (full != packed.size()) {
        if (!doboz(packed, file) || file.size() != full) {
            LOG_W("window background: %s could not be unpacked", kEntry);
            return img;
        }
    } else {
        file.swap(packed);
    }
    int tw = 0, th = 0;
    if (!decode_pvr_etc1(file, tw, th, tex) || tw != 1024 || th != 1024) {
        LOG_W("window background: %s is not the 1024x1024 ETC1 image expected", kEntry);
        return img;
    }
    // The panorama (1355x512) is in two strips, each upside down: its left 683 columns are the bottom
    // half's columns 340..1022, its right 672 the top half's columns 2..673 (they meet seamlessly there).
    constexpr int kW = 1355, kH = 512, kSplit = 683;
    auto px = std::make_shared<std::vector<std::uint8_t>>(std::size_t{kW} * kH * 4);
    for (int y = 0; y < kH; ++y) {
        std::uint8_t* o = px->data() + std::size_t(y) * kW * 4;
        for (int x = 0; x < kW; ++x, o += 4) {
            const int sy = x < kSplit ? 1023 - y : 511 - y;
            const int sx = x < kSplit ? 340 + x : 2 + (x - kSplit);
            const std::uint8_t* s = tex.data() + (std::size_t(sy) * 1024 + std::size_t(sx)) * 3;
            for (int k = 0; k < 3; ++k) o[k] = static_cast<std::uint8_t>(s[k] * kDim / 256);
            o[3] = 255;
        }
    }
    img.w = kW;
    img.h = kH;
    img.rgba = std::move(px);
    LOG_I("window background: %s from %s (%dx%d)", kEntry, kArchive, kW, kH);
    return img;
}

}  // namespace m72::app::game_art
