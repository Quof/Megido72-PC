#pragma once
// Minimal Android/bionic-style loader for AArch64 ELF shared objects (port of explorer/elfload.py).
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/guest_memory.h"

namespace m72 {

class GuestLib {
public:
    // Loads PT_LOAD segments of `path` at guest address `base`. Returns false on error.
    bool load(GuestMemory& mem, const std::string& path, gaddr base);
    // Same, from an in-memory image (e.g. read straight out of the user's APK).
    bool load_image(GuestMemory& mem, const std::string& name, std::vector<char> image, gaddr base);

    // resolve(name, is_plt) -> guest address (0 = unresolved). Applies RELATIVE/ABS64/GLOB_DAT/JUMP_SLOT.
    std::vector<std::string> relocate(GuestMemory& mem, const std::function<gaddr(const std::string&, bool)>& resolve);

    // DT_INIT + DT_INIT_ARRAY entries (valid after relocate()).
    std::vector<gaddr> init_functions(const GuestMemory& mem) const;

    // Point this library's PLT slots (JUMP_SLOT) for `sym` at `target` (after relocate()), so its
    // calls through the PLT - including calls to its own exports - reach a host hook. Returns the
    // number of slots changed.
    int redirect_plt(GuestMemory& mem, const std::string& sym, gaddr target) const;

    gaddr export_addr(const std::string& name) const {
        auto it = exports.find(name);
        return it == exports.end() ? 0 : it->second;
    }

    std::string name, path;
    gaddr base = 0;
    std::uint64_t size = 0;
    std::unordered_map<std::string, gaddr> exports;
    std::vector<std::pair<gaddr, std::string>> functions;   // sorted, for symbolization
    std::vector<std::string> needed;

private:
    struct Sym { std::string name; std::uint64_t value; std::uint16_t shndx; std::uint8_t info; };
    struct Rela { std::uint64_t offset, info; std::int64_t addend; };
    std::vector<Sym> dynsym_;
    std::vector<Rela> relas_;
    std::uint64_t dt_init_ = 0, dt_init_array_ = 0, dt_init_arraysz_ = 0;
};

}  // namespace m72
