#include "app/game_files.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <vector>

#include "app/lang.h"
#include "core/log.h"
#include "hle/apk.h"
#include "miniz.h"
#include "platform/platform.h"

namespace m72::app::gamefiles {

namespace fs = std::filesystem;
using lang::tr;
using lang::trf;

namespace {
fs::path P(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }
std::string U(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}
bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}
// The canonical form of a path; the path as given where the drive cannot resolve it (some RAM disks
// and virtual drives) - never an exception.
fs::path canonical_or_same(const fs::path& p) {
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(p, ec);
    return ec || c.empty() ? p : c;
}

// What an APK holds (by content, not by name).
enum : unsigned { kApk = 1, kBase = 2, kLib = 4, kPack = 8, kSplits = 16 };
unsigned classify(const std::string& path) {
    apk::Zip z;
    if (!z.open(path)) return 0;
    const auto& e = z.entries();
    unsigned k = 0;
    if (e.count("AndroidManifest.xml")) k |= kApk;
    if (e.count("assets/GKDB_offline.android.mvgl")) k |= kBase;   // the offline build's master data
    if (e.count("lib/arm64-v8a/libgk.so")) k |= kLib;
    if (e.count("assets/offlinechecksumcache")) k |= kPack;
    for (auto& [name, en] : e)
        if (lower(name).ends_with(".apk")) k |= kSplits;              // an XAPK / APKS bundle
    return k;
}

// Roles of the APKs inside an XAPK / APKS / APKM bundle, by file name (their content is checked
// once extracted).
const char* role_of(const std::string& entry) {
    const std::string n = lower(entry.substr(entry.find_last_of('/') + 1));
    if (!n.ends_with(".apk")) return nullptr;
    if (n == "com.dena.a12021245.apk" || n == "base.apk") return "base";
    if (n.find("arm64_v8a") != std::string::npos) return "lib";         // config.arm64_v8a.apk, split_config.arm64_v8a.apk
    if (n.find("gk_asset_pack") != std::string::npos) return "pack";   // gk_asset_pack.apk, split_gk_asset_pack.apk
    return nullptr;
}

std::vector<std::string> split_package(const std::string& s) {
    std::vector<std::string> v;
    for (std::size_t p = 0; p <= s.size();) {
        const std::size_t q = std::min(s.find(kSep, p), s.size());
        if (q > p) v.push_back(s.substr(p, q - p));
        p = q + 1;
    }
    return v;
}
const char* cache_name(const std::string& role) {
    return role == "base" ? "com.dena.a12021245.apk" : role == "lib" ? "config.arm64_v8a.apk" : "gk_asset_pack.apk";
}

const char kNotOffline[] =
    "This is not the offline version (2.0.1) of Megido 72. The PC version needs version 2.0.1 "
    "(the last release, which plays without the servers).";

// Split APKs (or one merged APK): the `chosen` files first, then the other APKs in `folder`.
std::string apk_set(const fs::path& folder, const std::vector<std::string>& chosen, Apks& out, unsigned* missing) {
    out = {};
    std::vector<std::string> files = chosen;
    std::error_code ec;
    for (const auto& de : fs::directory_iterator(folder, ec))
        if (de.is_regular_file(ec) && lower(U(de.path().extension())) == ".apk") files.push_back(U(de.path()));
    bool foreign_build = false;
    for (const std::string& f : files) {
        if (!out.base.empty() && !out.lib.empty() && !out.pack.empty()) break;
        const unsigned k = classify(f);
        if (out.base.empty() && (k & kBase)) out.base = f;
        if (out.lib.empty() && (k & kLib)) out.lib = f;
        if (out.pack.empty() && (k & kPack)) out.pack = f;
        if ((k & kApk) && !(k & (kBase | kLib | kPack)) && lower(U(P(f).filename())).find("a12021245") != std::string::npos)
            foreign_build = true;
    }
    const unsigned miss = (out.base.empty() ? kPartBase : 0u) | (out.lib.empty() ? kPartLib : 0u) | (out.pack.empty() ? kPartPack : 0u);
    if (missing) *missing = foreign_build && out.base.empty() ? 0u : miss;
    if (out.base.empty()) return tr(foreign_build ? kNotOffline : "Megido 72's main APK (com.dena.a12021245.apk, version 2.0.1) was not found.");
    if (out.lib.empty())
        return tr("config.arm64_v8a.apk (the game's program code; on a phone split_config.arm64_v8a.apk) is missing. "
                  "It comes with the main APK in the XAPK.");
    if (out.pack.empty())
        return tr("gk_asset_pack.apk (the game's music and other assets; on a phone split_gk_asset_pack.apk) is missing. "
                  "It comes with the main APK in the XAPK.");
    return "";
}

bool files_dir(const fs::path& d, int* count) {
    if (!is_dir(d)) return false;
    int n = 0;
    std::error_code ec;
    for (const auto& de : fs::directory_iterator(d, ec)) {
        const std::string name = U(de.path().filename());
        if (name.rfind("DBGK", 0) == 0 && name.ends_with(".android.mvgl")) ++n;
    }
    if (count) *count = n;
    return n > 0;
}

std::string stamp_of(const fs::path& xapk) {
    const auto st = platform::stat_utf8(U(xapk));
    return U(xapk.filename()) + "\n" + std::to_string(st.size) + "\n" + std::to_string(st.mtime) + "\n";
}
std::string read_text(const fs::path& p) {
    std::string s;
    if (std::FILE* f = platform::fopen_utf8(U(p), "rb")) {
        char buf[4096];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) s.append(buf, n);
        std::fclose(f);
    }
    return s;
}
bool write_text(const fs::path& p, const std::string& s) {
    std::FILE* f = platform::fopen_utf8(U(p), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
    return std::fclose(f) == 0 && ok;
}

void search_rec(const fs::path& d, int depth, Found& f, std::string& xapk) {
    if (f.data.empty()) {
        std::string files;
        if (check_data(U(d), &files).empty()) f.data = files;
    }
    std::error_code ec;
    std::vector<fs::path> subdirs;
    for (const auto& de : fs::directory_iterator(d, ec)) {
        const fs::path p = de.path();
        if (de.is_directory(ec)) {
            const std::string n = lower(U(p.filename()));
            if (n == "saves" || n == "save" || n == "cache" || n == "assets" || n == "shots" || n == "files" ||
                n.starts_with("."))
                continue;   // ours, or already checked as a data folder
            subdirs.push_back(p);
            continue;
        }
        const std::string ext = lower(U(p.extension()));
        if (ext == ".apk" && f.package.empty()) {
            unsigned missing = 0;
            if (check_package(U(p), &missing).empty()) f.package = U(p);   // split / merged APKs: usable as they are
            else if (f.partial.empty() && missing != 0 && missing != kAllParts) f.partial = U(p);
        } else if ((ext == ".xapk" || ext == ".apks" || ext == ".apkm") && xapk.empty()) {
            if (check_package(U(p)).empty()) xapk = U(p);
        }
    }
    if (depth > 0)
        for (const fs::path& s : subdirs) search_rec(s, depth - 1, f, xapk);
}
}  // namespace

std::string first_path(const std::string& package) { return package.substr(0, package.find(kSep)); }

unsigned parts_in(const std::string& apk_file) {
    const unsigned k = classify(apk_file);
    return (k & kBase ? kPartBase : 0u) | (k & kLib ? kPartLib : 0u) | (k & kPack ? kPartPack : 0u);
}

const char* part_file_name(Part p) {
    return p == kPartBase ? "com.dena.a12021245.apk" : p == kPartLib ? "config.arm64_v8a.apk" : "gk_asset_pack.apk";
}

std::string check_package(const std::string& package, unsigned* missing) {
    if (missing) *missing = 0;
    const std::vector<std::string> paths = split_package(package);
    if (paths.empty()) return tr("No file was chosen.");
    Apks a;
    if (paths.size() > 1) {   // split APKs chosen one by one
        for (const std::string& f : paths)
            if (!is_file(P(f))) return trf("The file {0} does not exist.", {f});
        return apk_set(P(paths[0]).parent_path(), paths, a, missing);
    }
    const std::string& path = paths[0];
    const fs::path p = P(path);
    if (is_dir(p)) return apk_set(p, {}, a, missing);
    if (!is_file(p)) return tr("The file does not exist.");
    const unsigned k = classify(path);
    if (k == 0) return tr("This is not an APK or XAPK file.");
    if (k & kApk) return apk_set(p.parent_path(), {path}, a, missing);
    // XAPK / APKS bundle: the three APKs must be inside (their content is checked when extracted).
    apk::Zip z;
    z.open(path);
    bool base = false, lib = false, pack = false;
    for (auto& [name, e] : z.entries()) {
        const char* r = role_of(name);
        if (!r) continue;
        base |= std::string(r) == "base";
        lib |= std::string(r) == "lib";
        pack |= std::string(r) == "pack";
    }
    if (!base) return tr("This XAPK does not contain Megido 72 (com.dena.a12021245.apk).");
    if (!lib) return tr("This XAPK has no arm64 program files (config.arm64_v8a.apk). Use the XAPK for 64-bit ARM phones.");
    if (!pack) return tr(kNotOffline) + tr(" (gk_asset_pack.apk is missing.)");
    return "";
}

std::string check_data(const std::string& path, std::string* files) {
    const fs::path d = P(path);
    if (!is_dir(d)) return tr("The folder does not exist.");
    for (const fs::path& c : {d, d / "files", d / "com.dena.a12021245" / "files", d / "Android" / "data" / "com.dena.a12021245" / "files",
                              d / "data" / "com.dena.a12021245" / "files"}) {
        int n = 0;
        if (files_dir(c, &n)) {
            if (files) *files = U(canonical_or_same(c));
            if (n < 1000) LOG_W("game data folder %s has only %d data files (a complete copy has about 2,000)", U(c).c_str(), n);
            return "";
        }
    }
    return tr("This folder has no Megido 72 game data. Choose the folder Android/data/com.dena.a12021245/files copied "
              "from your phone (about 6 GB, with around 2,000 DBGK... .mvgl files).");
}

Found search(const std::string& dir, int depth) {
    Found f;
    std::string xapk;
    if (is_dir(P(dir))) search_rec(P(dir), depth, f, xapk);
    if (f.package.empty()) f.package = xapk;
    return f;
}

bool needs_extraction(const std::string& package, const std::string& cache_dir) {
    if (package.find(kSep) != std::string::npos) return false;   // split APKs
    const fs::path p = P(package);
    if (is_dir(p) || (classify(package) & kApk)) return false;   // split APKs are used in place
    const fs::path c = P(cache_dir);
    if (read_text(c / "source.txt") != stamp_of(p)) return true;
    for (const char* r : {"base", "lib", "pack"})
        if (!is_file(c / cache_name(r))) return true;
    return false;
}

std::string prepare(const std::string& package, const std::string& cache_dir, Apks& out,
                    const std::function<void(float, const std::string&)>& progress, const std::atomic<bool>* cancel) {
    const std::vector<std::string> paths = split_package(package);
    if (paths.size() > 1) return apk_set(P(paths[0]).parent_path(), paths, out, nullptr);
    const fs::path p = P(package);
    if (is_dir(p)) return apk_set(p, {}, out, nullptr);
    if (classify(package) & kApk) return apk_set(p.parent_path(), {package}, out, nullptr);

    // XAPK: its APKs are compressed inside it; the runtime needs them as plain files (the engine reads
    // stored assets straight out of an APK at their offsets, like Android does).
    const fs::path c = P(cache_dir);
    out.base = U(c / cache_name("base"));
    out.lib = U(c / cache_name("lib"));
    out.pack = U(c / cache_name("pack"));
    if (!needs_extraction(package, cache_dir)) {
        if (!(classify(out.base) & kBase)) return kNotOffline;
        return "";
    }
    std::error_code ec;
    fs::create_directories(c, ec);
    fs::remove(c / "source.txt", ec);
    for (const char* r : {"base", "lib", "pack"}) fs::remove(c / cache_name(r), ec);   // from another XAPK

    std::FILE* f = platform::fopen_utf8(package, "rb");
    if (!f) return trf("Cannot open {0}", {package});
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!mz_zip_reader_init_cfile(&zip, f, 0, 0)) {
        std::fclose(f);
        return tr("Cannot read the XAPK (damaged file?).");
    }
    struct Job { std::string role; mz_uint index; std::uint64_t size; };
    std::vector<Job> jobs;
    std::uint64_t total = 0;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        const char* r = role_of(st.m_filename);
        if (!r || std::any_of(jobs.begin(), jobs.end(), [&](const Job& j) { return j.role == r; })) continue;
        jobs.push_back({r, i, st.m_uncomp_size});
        total += st.m_uncomp_size;
    }
    // the main APK first: a wrong version is reported before the big extraction
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.role == "base" && b.role != "base"; });
    const auto space = fs::space(c, ec);
    if (!ec && space.available < total + (64ull << 20)) {
        mz_zip_reader_end(&zip);
        std::fclose(f);
        return trf("Not enough free disk space: the game files need {0} MB in {1}.", {std::to_string(total / (1u << 20) + 64), cache_dir});
    }
    LOG_I("extracting %zu APKs (%.0f MB) from %s to %s", jobs.size(), static_cast<double>(total) / 1e6, package.c_str(), cache_dir.c_str());

    struct Ctx {
        std::FILE* out = nullptr;
        std::uint64_t done = 0, total = 0, reported = 0;
        const std::function<void(float, const std::string&)>* progress;
        const std::atomic<bool>* cancel;
        std::string name;
        bool write_failed = false;
    } ctx;
    ctx.total = std::max<std::uint64_t>(1, total);
    ctx.progress = &progress;
    ctx.cancel = cancel;
    auto cb = [](void* opaque, mz_uint64, const void* buf, size_t n) -> size_t {
        auto* x = static_cast<Ctx*>(opaque);
        if (x->cancel && x->cancel->load()) return 0;
        if (std::fwrite(buf, 1, n, x->out) != n) {
            x->write_failed = true;
            return 0;
        }
        x->done += n;
        if (*x->progress && x->done - x->reported >= (8u << 20)) {
            x->reported = x->done;
            (*x->progress)(static_cast<float>(static_cast<double>(x->done) / static_cast<double>(x->total)), x->name);
        }
        return n;
    };
    std::string err;
    for (const Job& j : jobs) {
        const fs::path dst = c / cache_name(j.role), part = c / (std::string(cache_name(j.role)) + ".part");
        ctx.name = cache_name(j.role);
        ctx.out = platform::fopen_utf8(U(part), "wb");
        if (!ctx.out) {
            err = trf("Cannot write to {0}.", {cache_dir});
            break;
        }
        const bool ok = mz_zip_reader_extract_to_callback(&zip, j.index, cb, &ctx, 0);
        const bool closed = std::fclose(ctx.out) == 0;
        if (cancel && cancel->load()) {
            err = "cancelled";
        } else if (!ok || !closed || ctx.write_failed) {
            err = ctx.write_failed || !closed ? tr("Writing the game files failed (disk full?).")
                                              : trf("The XAPK is damaged: {0}", {mz_zip_get_error_string(mz_zip_get_last_error(&zip))});
        }
        if (err.empty()) {
            fs::rename(part, dst, ec);
            if (ec) err = trf("Cannot write to {0}.", {cache_dir});
        }
        if (!err.empty()) {
            fs::remove(part, ec);
            break;
        }
        LOG_I("extracted %s (%.0f MB)", ctx.name.c_str(), static_cast<double>(j.size) / 1e6);
        if (j.role == "base" && !(classify(U(dst)) & kBase)) {
            err = tr(kNotOffline);
            break;
        }
    }
    mz_zip_reader_end(&zip);
    std::fclose(f);
    if (err.empty()) {
        for (const char* r : {"lib", "pack"})
            if (!(classify(U(c / cache_name(r))) & (std::string(r) == "lib" ? kLib : kPack))) err = tr(kNotOffline);
    }
    if (!err.empty()) {
        for (const char* r : {"base", "lib", "pack"}) fs::remove(c / cache_name(r), ec);
        return err;
    }
    write_text(c / "source.txt", stamp_of(p));
    if (progress) progress(1.0f, "");
    return "";
}

bool has_phone_save(const std::string& files) {
    return is_file(P(files) / "_xxx_user_data");
}

std::string check_save(const std::string& path, std::string* files) {
    const fs::path d = P(path);
    if (!is_dir(d)) return tr("The folder does not exist.");
    for (const fs::path& c : {d, d / "files", d / "com.dena.a12021245" / "files", d / "Android" / "data" / "com.dena.a12021245" / "files",
                              d / "data" / "com.dena.a12021245" / "files"}) {
        if (is_file(c / "_xxx_user_data")) {
            if (files) *files = U(canonical_or_same(c));
            return "";
        }
    }
    return tr("There is no Megido 72 save in this folder. Choose the folder Android/data/com.dena.a12021245/files "
              "copied from your phone (it contains _xxx_user_data).");
}

}  // namespace m72::app::gamefiles
