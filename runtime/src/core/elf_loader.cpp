#include "core/elf_loader.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

#include "core/log.h"

namespace m72 {

namespace {
// ELF64 structures (little-endian AArch64). Defined here so no system <elf.h> is needed (Windows).
struct Ehdr { unsigned char ident[16]; std::uint16_t type, machine; std::uint32_t version;
              std::uint64_t entry, phoff, shoff; std::uint32_t flags;
              std::uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Phdr { std::uint32_t type, flags; std::uint64_t offset, vaddr, paddr, filesz, memsz, align; };
struct Shdr { std::uint32_t name, type; std::uint64_t flags, addr, offset, size;
              std::uint32_t link, info; std::uint64_t addralign, entsize; };
struct ESym { std::uint32_t name; unsigned char info, other; std::uint16_t shndx; std::uint64_t value, size; };
struct ERela { std::uint64_t offset, info; std::int64_t addend; };
struct EDyn { std::int64_t tag; std::uint64_t val; };
constexpr std::uint32_t PT_LOAD = 1, PT_DYNAMIC = 2, SHT_RELA = 4, SHT_DYNSYM = 11;
constexpr std::int64_t DT_NEEDED = 1, DT_STRTAB = 5, DT_INIT = 12, DT_INIT_ARRAY = 25, DT_INIT_ARRAYSZ = 27;
constexpr std::uint32_t R_ABS64 = 257, R_GLOB_DAT = 1025, R_JUMP_SLOT = 1026, R_RELATIVE = 1027;
constexpr std::uint8_t STT_FUNC = 2, STB_LOCAL = 0;

template <class T>
T at(const std::vector<char>& f, std::uint64_t off) {
    T v;
    std::memcpy(&v, f.data() + off, sizeof v);
    return v;
}
}  // namespace

bool GuestLib::load(GuestMemory& mem, const std::string& file, gaddr load_base) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        LOG_E("cannot open %s", file.c_str());
        return false;
    }
    std::vector<char> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    path = file;
    return load_image(mem, file.substr(file.find_last_of("/\\") + 1), std::move(f), load_base);
}

bool GuestLib::load_image(GuestMemory& mem, const std::string& lib_name, std::vector<char> f, gaddr load_base) {
    name = lib_name;
    base = load_base;
    if (f.size() < sizeof(Ehdr)) {
        LOG_E("%s: empty image", lib_name.c_str());
        return false;
    }
    auto eh = at<Ehdr>(f, 0);
    if (std::memcmp(eh.ident, "\x7f" "ELF", 4) != 0 || eh.ident[4] != 2 || eh.machine != 183) {
        LOG_E("%s is not an AArch64 ELF64 object", lib_name.c_str());
        return false;
    }
    std::uint64_t lo = ~0ull, hi = 0, dyn_off = 0, dyn_size = 0;
    std::vector<Phdr> loads;
    for (int i = 0; i < eh.phnum; ++i) {
        auto ph = at<Phdr>(f, eh.phoff + std::uint64_t(i) * eh.phentsize);
        if (ph.type == PT_LOAD) {
            loads.push_back(ph);
            lo = std::min(lo, align_down(ph.vaddr));
            hi = std::max(hi, align_up(ph.vaddr + ph.memsz));
        } else if (ph.type == PT_DYNAMIC) {
            dyn_off = ph.offset;
            dyn_size = ph.filesz;
        }
    }
    size = hi - lo;
    if (!mem.map(base, size)) return false;
    for (auto& ph : loads) mem.copy_in(base + ph.vaddr, f.data() + ph.offset, ph.filesz);

    // dynamic section
    std::uint64_t strtab_addr = 0;
    std::vector<std::uint64_t> needed_offs;
    for (std::uint64_t o = dyn_off; o + sizeof(EDyn) <= dyn_off + dyn_size; o += sizeof(EDyn)) {
        auto d = at<EDyn>(f, o);
        if (d.tag == 0) break;
        if (d.tag == DT_NEEDED) needed_offs.push_back(d.val);
        if (d.tag == DT_STRTAB) strtab_addr = d.val;
        if (d.tag == DT_INIT) dt_init_ = d.val;
        if (d.tag == DT_INIT_ARRAY) dt_init_array_ = d.val;
        if (d.tag == DT_INIT_ARRAYSZ) dt_init_arraysz_ = d.val;
    }
    for (auto off : needed_offs) needed.emplace_back(mem.cstr(base + strtab_addr + off));

    // sections: dynsym (+ its string table) and RELA tables
    for (int i = 0; i < eh.shnum; ++i) {
        auto sh = at<Shdr>(f, eh.shoff + std::uint64_t(i) * eh.shentsize);
        if (sh.type == SHT_DYNSYM) {
            auto str = at<Shdr>(f, eh.shoff + std::uint64_t(sh.link) * eh.shentsize);
            for (std::uint64_t o = sh.offset; o < sh.offset + sh.size; o += sizeof(ESym)) {
                auto s = at<ESym>(f, o);
                dynsym_.push_back({std::string(f.data() + str.offset + s.name), s.value, s.shndx, s.info});
            }
        } else if (sh.type == SHT_RELA) {
            for (std::uint64_t o = sh.offset; o < sh.offset + sh.size; o += sizeof(ERela)) {
                auto r = at<ERela>(f, o);
                relas_.push_back({r.offset, r.info, r.addend});
            }
        }
    }
    for (auto& s : dynsym_) {
        if (s.name.empty() || s.shndx == 0 || (s.info >> 4) == STB_LOCAL) continue;
        exports[s.name] = base + s.value;
        if ((s.info & 0xF) == STT_FUNC) functions.emplace_back(base + s.value, s.name);
    }
    std::sort(functions.begin(), functions.end());
    LOG_I("loaded %s at %#llx size %#llx: %zu exports, %zu relocations", name.c_str(),
          (unsigned long long)base, (unsigned long long)size, exports.size(), relas_.size());
    return true;
}

std::vector<std::string> GuestLib::relocate(GuestMemory& mem, const std::function<gaddr(const std::string&, bool)>& resolve) {
    std::vector<std::string> unresolved;
    for (auto& r : relas_) {
        const std::uint32_t type = static_cast<std::uint32_t>(r.info & 0xFFFFFFFF);
        const std::uint32_t symi = static_cast<std::uint32_t>(r.info >> 32);
        std::uint64_t val;
        if (type == R_RELATIVE) {
            val = base + r.addend;
        } else if (type == R_ABS64 || type == R_GLOB_DAT || type == R_JUMP_SLOT) {
            const Sym& s = dynsym_[symi];
            gaddr target;
            if (s.shndx != 0) target = base + s.value;
            else {
                target = resolve(s.name, type == R_JUMP_SLOT);
                if (!target) unresolved.push_back(s.name);
            }
            val = (type == R_JUMP_SLOT) ? target : target + r.addend;
        } else {
            LOG_W("%s: unsupported relocation type %u", name.c_str(), type);
            continue;
        }
        mem.w64(base + r.offset, val);
    }
    return unresolved;
}

int GuestLib::redirect_plt(GuestMemory& mem, const std::string& sym, gaddr target) const {
    int n = 0;
    for (auto& r : relas_) {
        if (static_cast<std::uint32_t>(r.info & 0xFFFFFFFF) != R_JUMP_SLOT) continue;
        if (dynsym_[static_cast<std::uint32_t>(r.info >> 32)].name != sym) continue;
        mem.w64(base + r.offset, target);
        ++n;
    }
    return n;
}

std::vector<gaddr> GuestLib::init_functions(const GuestMemory& mem) const {
    std::vector<gaddr> out;
    if (dt_init_) out.push_back(base + dt_init_);
    for (std::uint64_t i = 0; i < dt_init_arraysz_ / 8; ++i) {
        gaddr fn = mem.r64(base + dt_init_array_ + 8 * i);
        if (fn != 0 && fn != ~0ull) out.push_back(fn);
    }
    return out;
}

}  // namespace m72
