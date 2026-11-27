#pragma once
// The player's own copy of the game (read-only): the offline 2.0.1 XAPK (or its split APKs) and the
// data folder from the phone (Android/data/com.dena.a12021245/files: downloaded data + save).
// Found next to the program, remembered in settings.ini, or picked by the player.
#include <atomic>
#include <functional>
#include <string>

namespace m72::app::gamefiles {

// The three APKs the runtime reads (host paths).
struct Apks {
    std::string base;   // com.dena.a12021245.apk: scripts, master data, fonts, opening movie
    std::string lib;    // config.arm64_v8a.apk: the native libraries
    std::string pack;   // gk_asset_pack.apk: music, HTML cards
};

// Checks a package the player chose or that was found: an .xapk, one APK of the split set (the
// others must be in the same folder), or a folder holding the split APKs. Returns "" when usable,
// else a short reason for the player.
std::string check_package(const std::string& path);
// Checks a data folder: the "files" folder itself, or a folder containing it (com.dena.a12021245,
// Android/data/com.dena.a12021245, ...). On success sets *files to the "files" folder.
std::string check_data(const std::string& path, std::string* files);

// Looks for a package and a data folder in `dir` and its subfolders, `depth` levels down.
struct Found { std::string package, data; };
Found search(const std::string& dir, int depth);

// True when the package is an XAPK whose APKs are not in cache_dir yet (first start).
bool needs_extraction(const std::string& package, const std::string& cache_dir);
// Makes the APKs ready. Split APKs are used where they are; an XAPK's are compressed inside it, so
// they are extracted once to cache_dir. Runs on any thread; progress gets 0..1 and the name of the
// APK being extracted. `cancel` stops it. Returns "" on success, else an error for the player.
std::string prepare(const std::string& package, const std::string& cache_dir, Apks& out,
                    const std::function<void(float, const std::string&)>& progress, const std::atomic<bool>* cancel);

// True if the data folder holds a phone save (the game's "_xxx_" save keys).
bool has_phone_save(const std::string& files_dir);

}  // namespace m72::app::gamefiles
