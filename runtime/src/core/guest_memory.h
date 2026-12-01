#pragma once
// Guest (ARM64) address space: one reserved host arena of 2^kAddressBits bytes. Guest address g lives at
// host address base()+g, which is exactly dynarmic's "fastmem" layout. Pages are committed on demand.
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace m72 {

using gaddr = std::uint64_t;

// ---- guest memory map (the Python explorer's layout, except the bigger malloc arena) ------------
// The malloc arena is address space only: pages are committed as the game uses them. It used to be
// 2 GiB at 0x100000000, which the game's text buffers at 3x render scale could run out of (end credits).
inline constexpr gaddr kPage = 0x1000;
inline constexpr gaddr kThunkBase = 0x0F000000, kThunkSize = 0x00020000;   // 8 bytes per thunk
inline constexpr gaddr kDataBase = 0x0F100000, kDataSize = 0x00100000;     // imported data objects
inline constexpr gaddr kLibBase = 0x10000000;                               // guest .so images
inline constexpr gaddr kMmapBase = 0x180000000, kMmapSize = 0x80000000;    // mmap, stacks, TLS, asset buffers
inline constexpr gaddr kHeapBase = 0x200000000, kHeapSize = 0x400000000;   // malloc arena (16 GiB)

constexpr gaddr align_up(gaddr v, gaddr a = kPage) { return (v + a - 1) & ~(a - 1); }
constexpr gaddr align_down(gaddr v, gaddr a = kPage) { return v & ~(a - 1); }

class GuestMemory;

// Allocator over a guest range. Small blocks: segregated size classes; large blocks: page-granular
// first fit with coalescing. Commits backing memory as it grows. Thread-safe.
class GuestAllocator {
public:
    GuestAllocator(GuestMemory& mem, gaddr base, gaddr size) : mem_(mem), base_(base), end_(base + size), top_(base) {}
    gaddr alloc(std::uint64_t n, std::uint64_t align = 16);
    void free(gaddr p);
    std::uint64_t usable_size(gaddr p);
    std::uint64_t live_bytes();
    gaddr top() const { return top_; }
    gaddr base() const { return base_; }

private:
    static std::uint64_t size_class(std::uint64_t n);
    gaddr bump(std::uint64_t n, std::uint64_t align);
    void insert_free(gaddr s, std::uint64_t sz);

    GuestMemory& mem_;
    gaddr base_, end_, top_, committed_ = 0;
    std::mutex mu_;
    std::unordered_map<gaddr, std::int64_t> sizes_;          // >0 small class, <0 large size
    std::unordered_map<std::uint64_t, std::vector<gaddr>> small_free_;
    std::map<gaddr, std::uint64_t> large_free_;              // start -> size
};

class GuestMemory {
public:
    static constexpr int kAddressBits = 36;                   // 64 GiB guest address space
    static constexpr std::uint64_t kArenaSize = 1ull << kAddressBits;

    bool init();
    std::uint8_t* base() const { return base_; }

    // Commit [a, a+n) (page aligned internally). Idempotent.
    bool map(gaddr a, std::uint64_t n);
    bool is_mapped(gaddr a, std::uint64_t n = 1) const;

    template <class T = std::uint8_t>
    T* ptr(gaddr a) const { return reinterpret_cast<T*>(base_ + a); }

    template <class T>
    T read(gaddr a) const { T v; std::memcpy(&v, base_ + a, sizeof v); return v; }
    template <class T>
    void write(gaddr a, T v) { std::memcpy(base_ + a, &v, sizeof v); }
    std::uint64_t r64(gaddr a) const { return read<std::uint64_t>(a); }
    std::uint32_t r32(gaddr a) const { return read<std::uint32_t>(a); }
    void w64(gaddr a, std::uint64_t v) { write(a, v); }
    void w32(gaddr a, std::uint32_t v) { write(a, v); }
    void copy_in(gaddr dst, const void* src, std::size_t n) { std::memcpy(base_ + dst, src, n); }
    void copy_out(void* dst, gaddr src, std::size_t n) const { std::memcpy(dst, base_ + src, n); }
    std::string_view cstr(gaddr a) const {
        if (!a) return {};
        return std::string_view(reinterpret_cast<const char*>(base_ + a));
    }

    // Allocators
    GuestAllocator& heap() { return *heap_; }
    GuestAllocator& mmap() { return *mmap_; }
    gaddr alloc_data(std::uint64_t n, std::uint64_t align = 16);     // permanent small objects
    gaddr new_cstr(std::string_view s);                                // heap copy, NUL terminated

private:
    std::uint8_t* base_ = nullptr;
    std::vector<std::uint64_t> committed_bits_;                       // 1 bit per 4 KiB page
    mutable std::mutex map_mu_;
    std::unique_ptr<GuestAllocator> heap_, mmap_;
    std::mutex data_mu_;
    gaddr data_top_ = kDataBase;
};

}  // namespace m72
