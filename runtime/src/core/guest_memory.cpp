#include "core/guest_memory.h"

#include <bit>
#include <memory>

#include "core/log.h"
#include "platform/platform.h"

namespace m72 {

// ================================================================================ GuestMemory
bool GuestMemory::init() {
    base_ = static_cast<std::uint8_t*>(platform::reserve(kArenaSize));
    if (!base_) {
        LOG_E("could not reserve %llu GiB of address space for the guest", (unsigned long long)(kArenaSize >> 30));
        return false;
    }
    committed_bits_.assign((kArenaSize / kPage) / 64, 0);
    heap_ = std::make_unique<GuestAllocator>(*this, kHeapBase, kHeapSize);
    mmap_ = std::make_unique<GuestAllocator>(*this, kMmapBase, kMmapSize);
    if (!map(kDataBase, kDataSize)) return false;
    LOG_I("guest arena reserved at host %p (%llu GiB)", static_cast<void*>(base_),
          (unsigned long long)(kArenaSize >> 30));
    return true;
}

bool GuestMemory::map(gaddr a, std::uint64_t n) {
    if (n == 0) return true;
    const gaddr lo = align_down(a), hi = align_up(a + n);
    if (hi > kArenaSize) return false;
    std::lock_guard lk(map_mu_);
    gaddr run_start = 0;
    bool in_run = false;
    for (gaddr p = lo; p <= hi; p += kPage) {
        const bool need = p < hi && !((committed_bits_[(p / kPage) >> 6] >> ((p / kPage) & 63)) & 1);
        if (need && !in_run) { run_start = p; in_run = true; }
        if (!need && in_run) {
            if (!platform::commit(base_ + run_start, p - run_start)) {
                LOG_E("commit failed for guest range %#llx-%#llx", (unsigned long long)run_start, (unsigned long long)p);
                return false;
            }
            for (gaddr q = run_start; q < p; q += kPage) committed_bits_[(q / kPage) >> 6] |= 1ull << ((q / kPage) & 63);
            in_run = false;
        }
    }
    return true;
}

bool GuestMemory::is_mapped(gaddr a, std::uint64_t n) const {
    if (a + n > kArenaSize || a + n < a) return false;
    for (gaddr p = align_down(a); p < a + n; p += kPage)
        if (!((committed_bits_[(p / kPage) >> 6] >> ((p / kPage) & 63)) & 1)) return false;
    return true;
}

gaddr GuestMemory::alloc_data(std::uint64_t n, std::uint64_t align) {
    std::lock_guard lk(data_mu_);
    gaddr p = align_up(data_top_, align);
    if (p + n > kDataBase + kDataSize) {
        LOG_E("guest data region exhausted");
        return 0;
    }
    data_top_ = p + n;
    return p;
}

gaddr GuestMemory::new_cstr(std::string_view s) {
    gaddr p = heap_->alloc(s.size() + 1);
    copy_in(p, s.data(), s.size());
    ptr<char>(p)[s.size()] = 0;
    return p;
}

// ================================================================================ GuestAllocator
static constexpr std::uint64_t kSmallMax = 1 << 16;
static constexpr std::uint64_t kCommitChunk = 16 << 20;

std::uint64_t GuestAllocator::size_class(std::uint64_t n) {
    n = n < 16 ? 16 : n;
    if (n <= 128) return (n + 15) & ~15ull;
    const std::uint64_t p = std::bit_ceil(n);   // 4 classes between p/2 and p
    const std::uint64_t step = p / 8;
    return (n + step - 1) / step * step;
}

gaddr GuestAllocator::bump(std::uint64_t n, std::uint64_t align) {
    gaddr p = align_up(top_, align);
    if (p + n > end_) return 0;
    top_ = p + n;
    if (top_ > base_ + committed_) {
        const gaddr want = align_up(top_ - base_, kCommitChunk);
        if (!mem_.map(base_ + committed_, want - committed_)) return 0;
        committed_ = want;
    }
    return p;
}

void GuestAllocator::insert_free(gaddr s, std::uint64_t sz) {
    auto next = large_free_.lower_bound(s);
    if (next != large_free_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == s) {
            s = prev->first;
            sz += prev->second;
            large_free_.erase(prev);
        }
    }
    if (next != large_free_.end() && s + sz == next->first) {
        sz += next->second;
        large_free_.erase(next);
    }
    large_free_[s] = sz;
}

gaddr GuestAllocator::alloc(std::uint64_t n, std::uint64_t align) {
    std::lock_guard lk(mu_);
    if (n <= kSmallMax && align <= 16) {
        const std::uint64_t c = size_class(n);
        auto& lst = small_free_[c];
        gaddr p;
        if (!lst.empty()) {
            p = lst.back();
            lst.pop_back();
        } else if (!(p = bump(c, 16))) {
            LOG_E("guest allocator exhausted (small %llu)", (unsigned long long)n);
            return 0;
        }
        sizes_[p] = static_cast<std::int64_t>(c);
        return p;
    }
    const std::uint64_t size = align_up(n < 16 ? 16 : n);
    align = align < kPage ? kPage : align;
    for (auto it = large_free_.begin(); it != large_free_.end(); ++it) {
        const gaddr s = it->first, sz = it->second, a = align_up(s, align);
        if (a + size <= s + sz) {
            large_free_.erase(it);
            if (a > s) insert_free(s, a - s);
            if (a + size < s + sz) insert_free(a + size, s + sz - a - size);
            sizes_[a] = -static_cast<std::int64_t>(size);
            return a;
        }
    }
    gaddr p = bump(size, align);
    if (!p) {
        LOG_E("guest allocator exhausted (large %llu)", (unsigned long long)n);
        return 0;
    }
    sizes_[p] = -static_cast<std::int64_t>(size);
    return p;
}

void GuestAllocator::free(gaddr p) {
    std::lock_guard lk(mu_);
    auto it = sizes_.find(p);
    if (it == sizes_.end()) return;
    const std::int64_t n = it->second;
    sizes_.erase(it);
    if (n > 0) small_free_[static_cast<std::uint64_t>(n)].push_back(p);
    else insert_free(p, static_cast<std::uint64_t>(-n));
}

std::uint64_t GuestAllocator::usable_size(gaddr p) {
    std::lock_guard lk(mu_);
    auto it = sizes_.find(p);
    if (it == sizes_.end()) return 0;
    return static_cast<std::uint64_t>(it->second < 0 ? -it->second : it->second);
}

std::uint64_t GuestAllocator::live_bytes() {
    std::lock_guard lk(mu_);
    std::uint64_t t = 0;
    for (auto& [p, n] : sizes_) t += static_cast<std::uint64_t>(n < 0 ? -n : n);
    return t;
}

}  // namespace m72
