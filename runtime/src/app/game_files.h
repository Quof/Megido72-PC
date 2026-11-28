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

// A "package" is what the player has: an XAPK / APKS / APKM bundle, a folder of split APKs, one
// merged (universal) APK, or one APK of the split set (the others are looked for in its folder).
// Split APKs from different folders are joined with kSep: "base.apk|config.arm64_v8a.apk|...".
constexpr char kSep = '|';
std::string first_path(const std::string& package);

// The three parts the game needs; an APK can hold several (a merged APK holds all three).
enum Part : unsigned { kPartBase = 1, kPartLib = 2, kPartPack = 4, kAllParts = 7 };
unsigned parts_in(const std::string& apk_file);
const char* part_file_name(Part p);   // "config.arm64_v8a.apk", ...

// Checks a package the player chose or that was found. Returns "" when usable, else a short reason
// for the player; *missing gets the parts that were not found (0 when the package is unusable for
// another reason, e.g. the wrong version).
std::string check_package(const std::string& package, unsigned* missing = nullptr);
// Checks a data folder: the "files" folder itself, or a folder containing it (com.dena.a12021245,
// Android/data/com.dena.a12021245, ...). On success sets *files to the "files" folder.
std::string check_data(const std::string& path, std::string* files);

// Looks for a package and a data folder in `dir` and its subfolders, `depth` levels down.
// `partial`: an APK of the game whose other parts are missing (e.g. only the base APK).
struct Found { std::string package, data, partial; };
Found search(const std::string& dir, int depth);

// True when the package is an XAPK whose APKs are not in cache_dir yet (first start).
bool needs_extraction(const std::string& package, const std::string& cache_dir);
// Makes the APKs ready. Split / merged APKs are used where they are; an XAPK's are compressed inside it, so
// they are extracted once to cache_dir. Runs on any thread; progress gets 0..1 and the name of the
// APK being extracted. `cancel` stops it. Returns "" on success, else an error for the player.
std::string prepare(const std::string& package, const std::string& cache_dir, Apks& out,
                    const std::function<void(float, const std::string&)>& progress, const std::atomic<bool>* cancel);

// True if the data folder holds a phone save (the game's "_xxx_" save keys).
bool has_phone_save(const std::string& files_dir);
// Checks a folder chosen as save data: the phone's "files" folder (or a folder containing it, like
// check_data) with _xxx_user_data. On success sets *files to the folder holding the save files.
std::string check_save(const std::string& path, std::string* files);

}  // namespace m72::app::gamefiles
