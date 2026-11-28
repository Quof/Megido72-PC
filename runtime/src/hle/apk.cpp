#include "hle/apk.h"
#include "hle/prefetch.h"

#include <cstring>

#include "core/log.h"
#include "core/perf.h"
#include "miniz.h"
#include "platform/platform.h"

namespace m72::apk {

namespace {
std::uint16_t u16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16)) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool read_at(std::FILE* f, std::uint64_t off, void* buf, std::size_t n) {
#ifdef _WIN32
    if (_fseeki64(f, static_cast<long long>(off), SEEK_SET) != 0) return false;
#else
    if (fseeko(f, static_cast<off_t>(off), SEEK_SET) != 0) return false;
#endif
    return std::fread(buf, 1, n, f) == n;
}

std::uint64_t file_size(std::FILE* f) {
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    return static_cast<std::uint64_t>(_ftelli64(f));
#else
    fseeko(f, 0, SEEK_END);
    return static_cast<std::uint64_t>(ftello(f));
#endif
}
}  // namespace

bool Zip::open(const std::string& path) {
    path_ = path;
    std::FILE* f = platform::fopen_utf8(path, "rb");
    if (!f) {
        LOG_E("cannot open %s", path.c_str());
        return false;
    }
    const std::uint64_t size = file_size(f);
    // End of central directory: last 22..(22+65535) bytes.
    const std::uint64_t tail = std::min<std::uint64_t>(size, 22 + 65535);
    std::vector<std::uint8_t> buf(tail);
    read_at(f, size - tail, buf.data(), tail);
    std::int64_t eocd = -1;
    for (std::int64_t i = static_cast<std::int64_t>(tail) - 22; i >= 0; --i)
        if (u32(&buf[static_cast<std::size_t>(i)]) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) {
        std::fclose(f);
        LOG_E("%s: not a zip/APK file", path.c_str());
        return false;
    }
    const std::uint8_t* e = &buf[static_cast<std::size_t>(eocd)];
    const std::uint32_t cd_size = u32(e + 12), cd_off = u32(e + 16);
    std::vector<std::uint8_t> cd(cd_size);
    read_at(f, cd_off, cd.data(), cd_size);
    for (std::size_t p = 0; p + 46 <= cd.size() && u32(&cd[p]) == 0x02014b50;) {
        const std::uint16_t method = u16(&cd[p + 10]);
        const std::uint32_t csize = u32(&cd[p + 20]), usize = u32(&cd[p + 24]);
        const std::uint16_t nlen = u16(&cd[p + 28]), xlen = u16(&cd[p + 30]), clen = u16(&cd[p + 32]);
        const std::uint32_t lho = u32(&cd[p + 42]);
        std::string name(reinterpret_cast<const char*>(&cd[p + 46]), nlen);
        std::uint8_t lh[30];
        if (read_at(f, lho, lh, 30) && u32(lh) == 0x04034b50) {
            Entry en;
            en.apk_path = path;
            en.method = method;
            en.size = usize;
            en.comp_size = csize;
            en.data_offset = lho + 30ull + u16(lh + 26) + u16(lh + 28);
            entries_[name] = en;
        }
        p += 46ull + nlen + xlen + clen;
    }
    std::fclose(f);
    return true;
}

std::vector<std::uint8_t> read_entry(const Entry& e) {
    perf::Scope timing(perf::kFileRead);
    perf::counters().bytes += static_cast<std::int64_t>(e.comp_size);
    prefetch::note_read(e.apk_path, static_cast<std::int64_t>(e.data_offset), static_cast<std::int64_t>(e.comp_size));
    std::vector<std::uint8_t> out;
    std::FILE* f = platform::fopen_utf8(e.apk_path, "rb");
    if (!f) return out;
    std::vector<std::uint8_t> comp(e.comp_size);
    read_at(f, e.data_offset, comp.data(), comp.size());
    std::fclose(f);
    if (e.method == 0) return comp;
    out.resize(e.size);
    const std::size_t n = tinfl_decompress_mem_to_mem(out.data(), out.size(), comp.data(), comp.size(), 0);
    if (n != e.size) {
        LOG_E("inflate failed (%zu of %llu bytes)", n, (unsigned long long)e.size);
        out.clear();
    }
    return out;
}

std::vector<std::uint8_t> Zip::read(const std::string& name) const {
    auto it = entries_.find(name);
    return it == entries_.end() ? std::vector<std::uint8_t>{} : read_entry(it->second);
}

AssetIndex& assets() {
    static AssetIndex a;
    return a;
}

bool AssetIndex::add_apk(const std::string& path) {
    Zip z;
    if (!z.open(path)) return false;
    std::size_t n = 0;
    for (auto& [name, e] : z.entries()) {
        if (name.rfind("assets/", 0) != 0 || name.back() == '/') continue;
        assets_[name.substr(7)] = e;
        ++n;
    }
    LOG_I("asset index: %zu assets from %s", n, path.c_str());
    return true;
}

const Entry* AssetIndex::find(const std::string& name) const {
    auto it = assets_.find(name);
    return it == assets_.end() ? nullptr : &it->second;
}

std::vector<std::uint8_t> AssetIndex::read(const std::string& name) const {
    const Entry* e = find(name);
    return e ? read_entry(*e) : std::vector<std::uint8_t>{};
}

// ------------------------------------------------------------------------------ PKCS#7 certificate
namespace {
// Minimal DER reader: returns {tag, header_len, content_len} at p.
bool der(const std::vector<std::uint8_t>& b, std::size_t p, std::uint8_t& tag, std::size_t& hl, std::size_t& len) {
    if (p + 2 > b.size()) return false;
    tag = b[p];
    std::size_t l = b[p + 1];
    hl = 2;
    if (l & 0x80) {
        const std::size_t nb = l & 0x7F;
        if (nb == 0 || nb > 4 || p + 2 + nb > b.size()) return false;
        l = 0;
        for (std::size_t i = 0; i < nb; ++i) l = (l << 8) | b[p + 2 + i];
        hl += nb;
    }
    len = l;
    return p + hl + len <= b.size();
}
}  // namespace

std::vector<std::uint8_t> signing_certificate(const std::string& apk_path) {
    Zip z;
    if (!z.open(apk_path)) return {};
    std::vector<std::uint8_t> p7;
    for (auto& [name, e] : z.entries()) {
        if (name.rfind("META-INF/", 0) == 0 &&
            (name.ends_with(".RSA") || name.ends_with(".DSA") || name.ends_with(".EC"))) {
            p7 = read_entry(e);
            break;
        }
    }
    // ContentInfo ::= SEQ { OID signedData, [0] EXPLICIT SignedData ::= SEQ { version, digestAlgs SET,
    //   contentInfo SEQ, [0] IMPLICIT certificates SET OF Certificate, ... } }
    std::uint8_t tag;
    std::size_t hl, len, p = 0;
    if (!der(p7, p, tag, hl, len) || tag != 0x30) return {};
    p += hl;                                   // into ContentInfo
    if (!der(p7, p, tag, hl, len)) return {};
    p += hl + len;                             // skip OID
    if (!der(p7, p, tag, hl, len) || tag != 0xA0) return {};
    p += hl;                                   // into [0]
    if (!der(p7, p, tag, hl, len) || tag != 0x30) return {};
    p += hl;                                   // into SignedData
    for (int i = 0; i < 3; ++i) {              // version, digestAlgorithms, contentInfo
        if (!der(p7, p, tag, hl, len)) return {};
        p += hl + len;
    }
    if (!der(p7, p, tag, hl, len) || tag != 0xA0) return {};
    p += hl;                                   // into certificates
    if (!der(p7, p, tag, hl, len) || tag != 0x30) return {};
    return std::vector<std::uint8_t>(p7.begin() + static_cast<std::ptrdiff_t>(p),
                                     p7.begin() + static_cast<std::ptrdiff_t>(p + hl + len));
}

}  // namespace m72::apk
