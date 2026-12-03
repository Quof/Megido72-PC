#include "app/save_slots.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <filesystem>

#include "app/lang.h"
#include "core/log.h"
#include "platform/platform.h"

namespace m72::app::slots {

namespace fs = std::filesystem;

namespace {
fs::path P(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }
std::string U(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
std::int64_t now() { return static_cast<std::int64_t>(std::time(nullptr)); }
std::atomic<unsigned> g_generation{0};
// The save area's copy of the game data folder (guest /storage/emulated/0/Android/data/<pkg>/files).
const char kFilesArea[] = "storage_emulated_0_Android_data_com.dena.a12021245_files";
// In the saves folder: the id of the slot the program starts in.
const char kCurrentFile[] = "current.txt";

std::string read_text(const fs::path& p) {
    std::string s;
    if (std::FILE* f = platform::fopen_utf8(U(p), "rb")) {
        char buf[4096];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) s.append(buf, n);
        std::fclose(f);
    }
    return s;
}
// "key = value" / "key=value" lines
std::string value(const std::string& text, const std::string& key) {
    std::size_t p = 0;
    while (p < text.size()) {
        std::size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        std::string line = text.substr(p, e - p);
        p = e + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        while (!v.empty() && v.front() == ' ') v.erase(0, 1);
        if (k == key) return v;
    }
    return "";
}
std::int64_t num(const std::string& s) {
    try {
        return s.empty() ? 0 : std::stoll(s);
    } catch (...) {
        return 0;
    }
}

void save_meta(const Slot& s) {
    const std::string text = "# m72host save slot\nlabel = " + s.label + "\nkind = " + (s.imported ? "imported" : "new") +
                             (s.own_copy ? "\ncopy = 1" : "") + "\ncreated = " + std::to_string(s.created) +
                             "\nlast_played = " + std::to_string(s.last_played) + "\n";
    // in one step: a crash or a full disk never leaves an empty slot.ini (the slot would not be listed)
    if (!platform::write_file_atomic(U(P(s.dir) / "slot.ini"), text)) LOG_W("save slots: could not write %s/slot.ini", s.dir.c_str());
}

// Slot folder names are never used twice: a deleted slot sits in the Recycle Bin under its folder
// name, and restoring it must not land inside a newer slot. The highest number given so far is kept
// in a small file next to the slots.
const char kCounterFile[] = "slot_counter.txt";
int next_slot_number(const fs::path& root) {
    int n = static_cast<int>(num(read_text(root / kCounterFile)));
    std::error_code ec;
    for (const auto& de : fs::directory_iterator(root, ec)) {
        const std::string name = U(de.path().filename());
        if (name.rfind("slot", 0) == 0 && de.is_directory(ec)) n = std::max(n, static_cast<int>(num(name.substr(4))));
    }
    return n + 1;
}

// The game patch writes the player's name and rank here (guest /data/user/0/<pkg>/files/m72_slot.txt).
void load_game_info(Slot& s) {
    const std::string t = read_text(P(s.dir) / "data_user_0_com.dena.a12021245" / "files" / "m72_slot.txt");
    s.player = value(t, "name");
    s.rank = static_cast<int>(num(value(t, "rank")));
}

std::int64_t folder_time(const fs::path& d) {
    // newest of the folder and the game's main save file
    std::int64_t t = platform::stat_utf8(U(d)).mtime;
    const auto st = platform::stat_utf8(U(d / kFilesArea / "_xxx_user_data"));
    if (st.exists) t = std::max(t, st.mtime);
    return t > 0 ? t : now();
}

// Save profiles from before slots existed: "continue" (the phone save) and "newgame".
void migrate(const fs::path& root) {
    for (const char* name : {"continue", "newgame"}) {
        const fs::path d = root / name;
        std::error_code ec;
        if (!fs::is_directory(d, ec) || fs::exists(d / "slot.ini", ec)) continue;
        Slot s;
        s.id = name;
        s.dir = U(d);
        s.imported = std::string(name) == "continue";
        s.label = s.imported ? "Phone save" : "New game";
        s.created = s.last_played = folder_time(d);
        save_meta(s);
        LOG_I("save slots: \"%s\" is now a slot (%s)", name, s.label.c_str());
    }
}
}  // namespace

std::vector<Slot> list(const std::string& root_s) {
    const fs::path root = P(root_s);
    std::vector<Slot> out;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    migrate(root);
    for (const auto& de : fs::directory_iterator(root, ec)) {
        if (!de.is_directory(ec)) continue;
        const std::string meta = read_text(de.path() / "slot.ini");
        if (meta.empty()) continue;   // not a slot (e.g. a test profile)
        Slot s;
        s.id = U(de.path().filename());
        s.dir = U(de.path());
        s.label = value(meta, "label");
        s.imported = value(meta, "kind") == "imported";
        s.own_copy = value(meta, "copy") == "1";
        s.created = num(value(meta, "created"));
        s.last_played = num(value(meta, "last_played"));
        if (s.label.empty()) s.label = s.id;
        load_game_info(s);
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const Slot& a, const Slot& b) {
        return a.last_played != b.last_played ? a.last_played > b.last_played : a.id < b.id;
    });
    return out;
}

Slot create(const std::string& root_s, bool imported, const std::string& label) {
    const fs::path root = P(root_s);
    std::error_code ec;
    fs::create_directories(root, ec);
    int n = next_slot_number(root);
    while (fs::exists(root / ("slot" + std::to_string(n)), ec) || ec) ++n;   // (an unreadable name counts as taken)
    platform::write_file_atomic(U(root / kCounterFile), std::to_string(n) + "\n");
    Slot s;
    s.id = "slot" + std::to_string(n);
    s.dir = U(root / s.id);
    s.label = label.empty() ? "Save " + std::to_string(n) : label;
    s.imported = imported;
    s.created = s.last_played = now();
    fs::create_directories(P(s.dir), ec);
    save_meta(s);
    ++g_generation;
    LOG_I("save slots: created %s (%s)", s.id.c_str(), imported ? "continues the phone save" : "new game");
    return s;
}

std::string import_save(const std::string& root_s, const std::string& files_dir, Slot* out) {
    const fs::path src = P(files_dir);
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& de : fs::directory_iterator(src, ec))
        if (de.is_regular_file(ec) && U(de.path().filename()).rfind("_xxx_", 0) == 0) files.push_back(de.path());
    if (std::none_of(files.begin(), files.end(), [](const fs::path& f) { return f.filename() == "_xxx_user_data"; }))
        return "This folder has no Megido 72 save (_xxx_user_data).";
    // "Phone save", "Phone save 2", ...
    std::string label = "Phone save";
    const std::vector<Slot> existing = list(root_s);
    for (int n = 2; std::any_of(existing.begin(), existing.end(), [&](const Slot& s) { return s.label == label; }); ++n)
        label = "Phone save " + std::to_string(n);
    Slot s = create(root_s, true, label);
    s.own_copy = true;
    const fs::path dst = P(s.dir) / kFilesArea;
    fs::create_directories(dst, ec);
    for (const fs::path& f : files) {
        fs::copy_file(f, dst / f.filename(), fs::copy_options::overwrite_existing, ec);
        if (ec) {
            LOG_E("save import: copying %s failed: %s", U(f).c_str(), ec.message().c_str());
            fs::remove_all(P(s.dir), ec);
            ++g_generation;
            return "The save could not be copied (" + U(f.filename()) + ").";
        }
    }
    save_meta(s);
    ++g_generation;
    LOG_I("save slots: imported %zu save files from %s into %s \"%s\"", files.size(), files_dir.c_str(), s.id.c_str(), s.label.c_str());
    if (out) *out = s;
    return "";
}

std::string current(const std::string& root) {
    std::string id = read_text(P(root) / kCurrentFile);
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' ')) id.pop_back();
    return id;
}

void set_current(const std::string& root, const std::string& id) {
    if (current(root) == id) return;
    if (platform::write_file_atomic(U(P(root) / kCurrentFile), id + "\n")) {
        LOG_I("save slots: %s is now the save in use", id.c_str());
    } else {
        LOG_W("save slots: could not record %s as the save in use", id.c_str());
    }
}

unsigned generation() { return g_generation.load(); }

bool remove(const Slot& s, bool permanent) {
    const fs::path d = P(s.dir);
    std::error_code ec;
    if (s.dir.empty() || !fs::exists(d / "slot.ini", ec)) return false;   // only ever slot folders
    ++g_generation;
    if (!permanent) {
        const bool ok = platform::move_to_trash(s.dir);
        LOG_I("save slots: %s %s", s.id.c_str(), ok ? "moved to the trash" : "could not be moved to the trash");
        return ok;
    }
    fs::remove_all(d, ec);
    LOG_I("save slots: %s deleted%s", s.id.c_str(), ec ? " (with errors)" : "");
    return !ec;
}

void mark_played(Slot& s) {
    s.last_played = now();
    save_meta(s);
}

std::string shown_label(const std::string& label) {
    if (label == "New game" || label == "Phone save") return lang::tr(label);
    for (const std::string prefix : {"Save ", "Phone save "})
        if (label.size() > prefix.size() && label.compare(0, prefix.size(), prefix) == 0 &&
            label.find_first_not_of("0123456789", prefix.size()) == std::string::npos)
            return lang::trf(prefix + "{0}", {label.substr(prefix.size())});
    return label;
}

std::string format_time(std::int64_t t) {
    if (t <= 0) return "-";
    const std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tm);
    return buf;
}

}  // namespace m72::app::slots
