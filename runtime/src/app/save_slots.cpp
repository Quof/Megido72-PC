#include "app/save_slots.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>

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
                             "\ncreated = " + std::to_string(s.created) + "\nlast_played = " + std::to_string(s.last_played) + "\n";
    if (std::FILE* f = platform::fopen_utf8(U(P(s.dir) / "slot.ini"), "wb")) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }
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
    const auto st = platform::stat_utf8(U(d / "storage_emulated_0_Android_data_com.dena.a12021245_files" / "_xxx_user_data"));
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
    int n = 1;
    while (fs::exists(root / ("slot" + std::to_string(n)), ec)) ++n;
    Slot s;
    s.id = "slot" + std::to_string(n);
    s.dir = U(root / s.id);
    s.label = label.empty() ? "Save " + std::to_string(n) : label;
    s.imported = imported;
    s.created = s.last_played = now();
    fs::create_directories(P(s.dir), ec);
    save_meta(s);
    LOG_I("save slots: created %s (%s)", s.id.c_str(), imported ? "continues the phone save" : "new game");
    return s;
}

bool remove(const Slot& s, bool permanent) {
    const fs::path d = P(s.dir);
    std::error_code ec;
    if (s.dir.empty() || !fs::exists(d / "slot.ini", ec)) return false;   // only ever slot folders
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
