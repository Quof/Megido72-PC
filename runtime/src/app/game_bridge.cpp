#include "app/game_bridge.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>

#include "core/log.h"
#include "platform/platform.h"

namespace m72::app::bridge {

namespace {
namespace fs = std::filesystem;
std::mutex g_mu;
std::string g_dir;   // <save>/data_user_0_com.dena.a12021245/files
int g_seq = 0;

std::string read_text(const std::string& path) {
    std::string s;
    if (std::FILE* f = platform::fopen_utf8(path, "rb")) {
        char buf[4096];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) s.append(buf, n);
        std::fclose(f);
    }
    return s;
}
// Written to a temporary name first, so the game never reads half a file.
void write_text(const std::string& path, const std::string& text) {
    const std::string part = path + ".part";
    std::FILE* f = platform::fopen_utf8(part, "wb");
    if (!f) {
        LOG_W("bridge: cannot write %s", path.c_str());
        return;
    }
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
    std::error_code ec;
    const fs::path to(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size()));
    const fs::path from(std::u8string(reinterpret_cast<const char8_t*>(part.data()), part.size()));
    fs::rename(from, to, ec);
    if (ec) {   // e.g. the game is reading it this instant: write it in place instead
        fs::remove(from, ec);
        if (std::FILE* g = platform::fopen_utf8(path, "wb")) {
            std::fwrite(text.data(), 1, text.size(), g);
            std::fclose(g);
        }
    }
}
std::string value(const std::string& text, const std::string& key) {
    const std::string k = key + "=";
    for (std::size_t p = 0; p < text.size();) {
        std::size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(p, e - p);
        if (line.rfind(k, 0) == 0) return line.substr(k.size());
        p = e + 1;
    }
    return "";
}
}  // namespace

void start(const std::string& save_dir) {
    std::lock_guard lk(g_mu);
    g_dir = save_dir + "/data_user_0_com.dena.a12021245/files";
    std::error_code ec;
    fs::create_directories(fs::path(std::u8string(reinterpret_cast<const char8_t*>(g_dir.data()), g_dir.size())), ec);
    // Commands from an earlier session are not run again; numbering continues after them.
    g_seq = std::atoi(value(read_text(g_dir + "/m72_command.txt"), "seq").c_str());
}

bool started() {
    std::lock_guard lk(g_mu);
    return !g_dir.empty();
}

void write_options(const Settings& s) {
    std::lock_guard lk(g_mu);
    if (g_dir.empty()) return;
    write_text(g_dir + "/m72_options.txt", std::string("no_random_gacha=") + (s.no_random_gacha ? "1" : "0") +
                                               "\ninfinite_st=" + (s.infinite_st ? "1" : "0") +
                                               "\nhard_mode=" + (s.hard_mode ? "1" : "0") +
                                               "\nevent_order=" + (s.story_event_order ? "1" : "0") +
                                               "\nstory_mode=" + (s.story_mode ? "1" : "0") +
                                               "\nfree_sopia_shop=" + (s.free_sopia_shop ? "1" : "0") +
                                               "\nno_gacha_popups=" + (s.no_gacha_popups ? "1" : "0") + "\n");
}

int send(const std::string& command) {
    std::lock_guard lk(g_mu);
    if (g_dir.empty()) return 0;
    ++g_seq;
    write_text(g_dir + "/m72_command.txt", "seq=" + std::to_string(g_seq) + "\ncmd=" + command + "\n");
    LOG_I("bridge: command %d: %s", g_seq, command.c_str());
    return g_seq;
}

std::string result(int seq) {
    std::lock_guard lk(g_mu);
    if (g_dir.empty() || seq <= 0) return "";
    const std::string t = read_text(g_dir + "/m72_result.txt");
    if (std::atoi(value(t, "seq").c_str()) != seq) return "";
    return value(t, "text");
}

bool max_all() {
    std::lock_guard lk(g_mu);
    return !g_dir.empty() && value(read_text(g_dir + "/m72_max_levels.txt"), "all") == "1";
}

std::vector<Unit> units() {
    std::string text;
    {
        std::lock_guard lk(g_mu);
        if (g_dir.empty()) return {};
        text = read_text(g_dir + "/m72_units.txt");
    }
    std::vector<Unit> out;
    for (std::size_t p = 0; p < text.size();) {
        std::size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(p, e - p);
        p = e + 1;
        Unit u;
        char name[512] = {};
        if (std::sscanf(line.c_str(), "%d\t%d\t%d\t%d\t%d\t%511[^\n]", &u.id, &u.level, &u.max_level, &u.switches, &u.own_level,
                        name) >= 5) {   // (a list in an older build's format is skipped; the game rewrites it)
            u.name = name;
            out.push_back(u);
        }
    }
    return out;
}

}  // namespace m72::app::bridge
