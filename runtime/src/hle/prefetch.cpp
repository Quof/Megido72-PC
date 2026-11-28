#include "hle/prefetch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/log.h"
#include "hle/vfs.h"
#include "platform/platform.h"

namespace fs = std::filesystem;

namespace m72::prefetch {

namespace {
constexpr int kChunkBits = 20;                    // 1 MiB
constexpr std::uint64_t kBudget = 768ull << 20;   // read ahead at most this much (and keep it listed)
constexpr const char* kHeader = "m72 prefetch 1";

struct Rec {
    std::uint64_t order = 0;          // first use in this run
    std::vector<std::uint64_t> bits;  // chunk bitmap
};
using List = std::vector<std::pair<std::string, std::vector<std::uint32_t>>>;

std::mutex g_mu;
std::unordered_map<std::string, Rec> g_files;   // read in this run
List g_previous;                                // the list of the earlier runs
std::uint64_t g_order = 0;
bool g_dirty = false;
std::string g_path;

fs::path P(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::vector<std::uint32_t> chunks_of(const Rec& r) {
    std::vector<std::uint32_t> out;
    for (std::size_t w = 0; w < r.bits.size(); ++w)
        for (int b = 0; b < 64; ++b)
            if (r.bits[w] >> b & 1) out.push_back(static_cast<std::uint32_t>(w * 64 + b));
    return out;
}

List load(const std::string& path) {
    List out;
    std::FILE* f = platform::fopen_utf8(path, "rb");
    if (!f) return out;
    std::string text;
    char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    std::size_t at = 0;
    auto line = [&](std::string& s) {
        if (at >= text.size()) return false;
        const std::size_t e = text.find('\n', at);
        s = text.substr(at, e == std::string::npos ? std::string::npos : e - at);
        at = e == std::string::npos ? text.size() : e + 1;
        return true;
    };
    std::string s;
    if (!line(s) || s != kHeader) return out;
    while (line(s)) {   // <path> TAB <first>-<last>,<chunk>,...
        const std::size_t tab = s.find('\t');
        if (tab == std::string::npos) continue;
        std::vector<std::uint32_t> chunks;
        for (std::size_t i = tab + 1; i < s.size();) {
            const std::size_t comma = std::min(s.find(',', i), s.size());
            unsigned long a = 0, b = 0;
            const std::string part = s.substr(i, comma - i);
            if (std::sscanf(part.c_str(), "%lu-%lu", &a, &b) == 2) {
                for (unsigned long c = a; c <= b && c - a < (1u << 20); ++c) chunks.push_back(static_cast<std::uint32_t>(c));
            } else if (std::sscanf(part.c_str(), "%lu", &a) == 1) {
                chunks.push_back(static_cast<std::uint32_t>(a));
            }
            i = comma + 1;
        }
        if (!chunks.empty()) out.emplace_back(s.substr(0, tab), std::move(chunks));
    }
    return out;
}

void read_ahead(List list) {
    platform::set_background_priority();
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::uint8_t> buf(std::size_t{1} << kChunkBits);
    std::uint64_t done = 0;
    std::size_t files = 0;
    for (auto& [path, chunks] : list) {
        if (done >= kBudget) break;
        // kept open for the game too (its first open of the file does not wait for the disk)
        auto h = vfs::instance().keep_open(path, true);   // (only game files are listed)
        if (!h) continue;
        ++files;
        for (const std::uint32_t c : chunks) {
            if (done >= kBudget) break;
            const std::int64_t got = platform::read_at(h->f, buf.data(), buf.size(), static_cast<std::int64_t>(c) << kChunkBits);
            if (got <= 0) break;
            done += static_cast<std::uint64_t>(got);
        }
    }
    LOG_I("prefetch: %llu MB of %zu game files read ahead in %.1f s", (unsigned long long)(done >> 20), files,
          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    for (;;) {   // the list is also saved now and then (a run that does not end normally keeps it too)
        std::this_thread::sleep_for(std::chrono::minutes(2));
        save();
    }
}
}  // namespace

void start(const std::string& list_path) {
    List list = load(list_path);
    {
        std::lock_guard lk(g_mu);
        g_path = list_path;
        g_previous = list;
    }
    std::thread(read_ahead, std::move(list)).detach();
}

void note_read(const std::string& host_path, std::int64_t offset, std::int64_t n) {
    if (n <= 0 || offset < 0) return;
    std::lock_guard lk(g_mu);
    if (g_path.empty()) return;
    auto [it, added] = g_files.try_emplace(host_path);
    Rec& r = it->second;
    if (added) r.order = g_order++;
    for (std::int64_t c = offset >> kChunkBits; c <= (offset + n - 1) >> kChunkBits; ++c) {
        const auto w = static_cast<std::size_t>(c >> 6);
        if (r.bits.size() <= w) r.bits.resize(w + 1);
        const std::uint64_t m = 1ull << (c & 63);
        if (!(r.bits[w] & m)) r.bits[w] |= m, g_dirty = true;
    }
}

void save() {
    List list;
    std::string path;
    {
        std::lock_guard lk(g_mu);
        if (g_path.empty() || !g_dirty) return;
        g_dirty = false;
        path = g_path;
        // this run's files in the order it first read them (with what earlier runs read of them),
        // then the rest of the earlier list; at most kBudget in all
        std::vector<std::pair<std::uint64_t, const std::string*>> order;
        for (auto& [p, r] : g_files) order.emplace_back(r.order, &p);
        std::sort(order.begin(), order.end());
        std::unordered_map<std::string, const std::vector<std::uint32_t>*> before;
        for (auto& [p, c] : g_previous) before.emplace(p, &c);
        std::unordered_set<std::string> listed;
        for (auto& [o, p] : order) {
            std::vector<std::uint32_t> c = chunks_of(g_files[*p]);
            if (auto it = before.find(*p); it != before.end()) {
                c.insert(c.end(), it->second->begin(), it->second->end());
                std::sort(c.begin(), c.end());
                c.erase(std::unique(c.begin(), c.end()), c.end());
            }
            list.emplace_back(*p, std::move(c));
            listed.insert(*p);
        }
        for (auto& [p, c] : g_previous)
            if (!listed.count(p)) list.emplace_back(p, c);
    }
    std::uint64_t total = 0;
    std::string text = std::string(kHeader) + "\n";
    for (auto& [p, chunks] : list) {
        if (total >= kBudget) break;
        std::string ranges;
        for (std::size_t i = 0; i < chunks.size() && total < kBudget;) {
            std::size_t j = i;
            while (j + 1 < chunks.size() && chunks[j + 1] == chunks[j] + 1) ++j;
            char buf[32];
            if (j > i) std::snprintf(buf, sizeof buf, "%u-%u", chunks[i], chunks[j]);
            else std::snprintf(buf, sizeof buf, "%u", chunks[i]);
            ranges += (ranges.empty() ? "" : ",") + std::string(buf);
            total += static_cast<std::uint64_t>(j - i + 1) << kChunkBits;
            i = j + 1;
        }
        text += p + "\t" + ranges + "\n";
    }
    std::error_code ec;
    fs::create_directories(P(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    std::FILE* f = platform::fopen_utf8(tmp, "wb");
    if (!f) return;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    std::fclose(f);
    if (ok) fs::rename(P(tmp), P(path), ec);
}

}  // namespace m72::prefetch
