#include "app/native_lz.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/cpu.h"
#include "core/elf_loader.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"

namespace m72::app::native_lz {

namespace {
// libgk.so (Megido 72 2.0.1): lzfastest::Decompressor::decompress(const void* src, size_t src_len,
// void* dst, size_t dst_len) -> 0 ok, 1 bad header / sizes, 2 bad data. The port below follows the
// game's ARM64 code instruction by instruction (including its over-wide 4-byte copies, which stay
// inside the bounds the format guarantees), so it writes exactly the same bytes and returns the same
// codes, also for damaged data.
constexpr const char* kSymbol = "_ZN9lzfastest12Decompressor10decompressEPKvmPvm";
constexpr std::uint32_t kCodeSize = 0x2d4;
constexpr std::uint64_t kCodeHash = 0x17317aef7243fd79ull;   // FNV-1a of those bytes
// Its two tables, relative to the function's 4 KiB page (adrp): the match-token table is reached
// through a GOT slot, the literal-count table directly.
constexpr std::int64_t kTokenTableSlot = 0xf79570 - 0xbdf000;
constexpr std::int64_t kLiteralTable = 0xda3aaa - 0xbdf000;

gaddr g_original = 0, g_token_slot = 0, g_literal_table = 0;
bool g_verify = false;
std::atomic<std::uint64_t> g_calls{0}, g_mismatches{0};

inline std::uint32_t r32(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
inline std::uint16_t r16(const std::uint8_t* p) {
    std::uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}
inline void w32(std::uint8_t* p, std::uint32_t v) { std::memcpy(p, &v, 4); }

// token table entry (8 bytes): u32 offset mask, u8 offset shift, u8 length mask, u8 length shift,
// u8 token size in bytes. literal table (16 bytes): literals in a row for the low 4 flag bits.
int decompress(const std::uint8_t* src, std::uint64_t src_len, std::uint8_t* dst, std::uint64_t dst_len,
               const std::uint8_t* tokens, const std::uint8_t* literals) {
    if (src_len == 0) return 1;
    const std::uint8_t h = src[0];
    const unsigned field = (h >> 3) & 7;   // size fields are field+1 bytes wide (1, 2 or 4)
    const std::uint64_t width = field + 1;
    const std::uint64_t header = 1 | ((width & 0xf) << 1);
    if (header > src_len) return 1;
    std::uint64_t size, packed;
    switch (field) {
    case 0: size = src[1], packed = src[1 + width]; break;
    case 1: size = r16(src + 1), packed = r16(src + 1 + width); break;
    case 3: size = r32(src + 1), packed = r32(src + 1 + width); break;
    default: return 2;
    }
    if (packed > src_len || size > dst_len) return 1;
    const std::uint8_t* in = src + header;
    if (h & 0x80) {   // stored
        std::memcpy(dst, in, size);
        return 0;
    }
    const std::uintptr_t dst_at = reinterpret_cast<std::uintptr_t>(dst);
    std::uint8_t* const end = dst + size;
    const std::uint8_t* const in_end = src + packed;
    std::uint8_t* const limit = size > 8 ? end - 8 : dst;   // the last 8 bytes are plain literals
    if (in + 8 > in_end) return 2;
    std::uint32_t flags = 1;   // 1 = all flag bits used
    std::uint8_t* out = dst;
    for (;;) {
        if (flags == 1) {
            flags = r32(in);
            in += 4;
        }
        std::uint8_t* next;
        unsigned advance, used;
        if (flags & 1) {   // match
            const std::uint32_t tok = r32(in);
            const std::uint8_t* e = tokens + (tok & 7) * 8;
            const std::uint32_t off = (r32(e) & tok) >> (e[4] & 31);
            std::uintptr_t from = reinterpret_cast<std::uintptr_t>(out) - static_cast<std::uintptr_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(off)));
            if (from < dst_at) return 2;
            const std::uint32_t len = ((tok >> (e[6] & 31)) & e[5]) + 3;
            next = out + len;
            if (next > limit) return 2;
            advance = e[7];
            std::int64_t i = 0;
            if (static_cast<std::int32_t>(off) <= 3) {   // overlapping copy: the first 3 bytes one by one
                const auto* m = reinterpret_cast<const std::uint8_t*>(from);
                out[0] = m[0];
                out[1] = m[1];
                out[2] = m[2];
                from -= 2 | (off & 1);
                i = 3;
            }
            const auto* m = reinterpret_cast<const std::uint8_t*>(from);
            do {
                w32(out + i, r32(m + i));
                i += 4;
            } while (i < static_cast<std::int64_t>(len));
            used = 1;
        } else {   // literals
            if (out >= limit) {   // the end: one byte per flag bit
                if (out >= end) return 0;
                for (;;) {
                    if (in + 5 > in_end) return 2;
                    if (flags == 1) {
                        flags = r32(in);
                        in += 4;
                    }
                    *out++ = *in++;
                    flags >>= 1;
                    if (out >= end) return 0;
                }
            }
            const unsigned n = literals[flags & 0xf];
            w32(out, r32(in));
            next = out + n;
            advance = used = n;
        }
        in += advance;
        flags >>= (used & 31);
        if (in + 8 > in_end) return 2;
        out = next;
    }
}

HLE_NAMED(m72_lz_decompress, "m72::lzfastest::decompress") {
    const gaddr src = c.x(1), dst = c.x(3);
    const std::uint64_t src_len = c.x(2), dst_len = c.x(4);
    auto& mem = c.rt.mem;
    const gaddr tokens = mem.r64(g_token_slot);
    // Buffers outside guest memory (never seen) are left to the original, which faults like before.
    if (!mem.is_mapped(src, src_len ? src_len : 1) || !mem.is_mapped(dst, dst_len ? dst_len : 1) ||
        !mem.is_mapped(tokens, 64) || !mem.is_mapped(g_literal_table, 16)) {
        return c.ret(guest_call(g_original, {c.x(0), src, src_len, dst, dst_len}));
    }
    if (!g_verify) {
        return c.ret(static_cast<std::uint64_t>(decompress(mem.ptr<std::uint8_t>(src), src_len, mem.ptr<std::uint8_t>(dst),
                                                           dst_len, mem.ptr<std::uint8_t>(tokens),
                                                           mem.ptr<std::uint8_t>(g_literal_table))));
    }
    // Verify: the original into the real buffer, ours into a copy of it; same code and bytes?
    std::vector<std::uint8_t> mine(mem.ptr<std::uint8_t>(dst), mem.ptr<std::uint8_t>(dst) + dst_len);
    const int rc = decompress(mem.ptr<std::uint8_t>(src), src_len, mine.data(), dst_len, mem.ptr<std::uint8_t>(tokens),
                              mem.ptr<std::uint8_t>(g_literal_table));
    const auto orig = static_cast<int>(guest_call(g_original, {c.x(0), src, src_len, dst, dst_len}));
    const std::uint64_t n = ++g_calls;
    if (rc != orig || std::memcmp(mine.data(), mem.ptr<std::uint8_t>(dst), dst_len) != 0) {
        ++g_mismatches;
        LOG_E("lz verify: call %llu (%llu -> %llu bytes): native %d, original %d, bytes %s", (unsigned long long)n,
              (unsigned long long)src_len, (unsigned long long)dst_len, rc, orig,
              std::memcmp(mine.data(), mem.ptr<std::uint8_t>(dst), dst_len) == 0 ? "same" : "DIFFERENT");
    } else if ((n & (n - 1)) == 0) {
        LOG_I("lz verify: %llu calls match (%llu mismatches)", (unsigned long long)n, (unsigned long long)g_mismatches.load());
    }
    c.ret(static_cast<std::uint64_t>(orig));
}
}  // namespace

bool install(Runtime& r) {
    GuestLib* gk = r.lib("libgk.so");
    const gaddr fn = gk ? gk->export_addr(kSymbol) : 0;
    if (!fn || !r.mem.is_mapped(fn, kCodeSize)) return false;
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (std::uint32_t i = 0; i < kCodeSize; ++i) h = (h ^ r.mem.ptr<std::uint8_t>(fn)[i]) * 0x100000001b3ull;
    if (h != kCodeHash) {
        LOG_I("native lz: libgk.so's decompressor differs from the known one; the game's own is used");
        return false;
    }
    g_original = fn;
    g_token_slot = (fn & ~0xfffull) + kTokenTableSlot;
    g_literal_table = (fn & ~0xfffull) + kLiteralTable;
    g_verify = std::getenv("M72_LZ_VERIFY") != nullptr;
    if (gk->redirect_plt(r.mem, kSymbol, r.thunk("m72::lzfastest::decompress")) == 0) return false;
    LOG_I("native lz: asset decompression runs natively%s", g_verify ? " (verified against the original)" : "");
    return true;
}

}  // namespace m72::app::native_lz
