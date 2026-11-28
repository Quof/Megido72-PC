// m72host — native runtime for Megido 72 (offline build 2.0.1) on Windows and Linux.
//
// Start-up: find the player's game files (next to the program, settings.ini, or chosen in dialogs),
// prepare them (an XAPK's APKs are extracted once), pick a save slot (launcher screen), then load the
// game's ARM64 libraries and run it.
//
// Stages:
//   init : load the game's ARM64 libraries, bind imports, run static constructors + JNI_OnLoad.
//   boot : init, then play the Android lifecycle and let the game run (default).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

#include "app/android_app.h"
#include "app/frame_rate.h"
#include "app/game_files.h"
#include "app/game_patches.h"
#include "app/save_slots.h"
#include "core/cpu.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/android_ndk.h"
#include "hle/apk.h"
#include "hle/java_android.h"
#include "hle/jni.h"
#include "hle/vfs.h"
#include "platform/platform.h"
#include "platform/window.h"
#include "ui/launcher.h"
#include "ui/settings_menu.h"

using namespace m72;
namespace fs = std::filesystem;
namespace gf = app::gamefiles;

static std::string to_utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
static fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// Development checkout: the project folder with work/apk2/xapk (split APKs) and com.dena.a12021245/files.
static std::string find_project_root(const std::string& start) {
    fs::path p = from_utf8(start);
    for (int i = 0; i < 6 && !p.empty(); ++i, p = p.parent_path())
        if (fs::exists(p / "work" / "apk2" / "xapk" / "com.dena.a12021245.apk")) return to_utf8(p);
    return "";
}

static bool writable(const std::string& dir) {
    std::error_code ec;
    fs::create_directories(from_utf8(dir), ec);
    const std::string probe = to_utf8(from_utf8(dir) / ".m72_write_test");
    std::FILE* f = platform::fopen_utf8(probe, "wb");
    if (!f) return false;
    std::fclose(f);
    fs::remove(from_utf8(probe), ec);
    return true;
}

static void usage() {
    std::puts(
        "usage: m72host [options]\n"
        "  Put your Megido 72 2.0.1 XAPK and your game data folder (Android/data/com.dena.a12021245/files)\n"
        "  next to m72host, or choose them when asked on the first start.\n"
        "  --game FILE           the XAPK / APKS / APKM, a merged APK, or split APKs (their folder, or\n"
        "                        --game once per file)\n"
        "  --data DIR            the game data folder\n"
        "  --slot ID             play this save slot (skips the launcher screen)\n"
        "  --stage init|boot     init: static constructors only; boot: run the game (default)\n"
        "  --headless            no window (GL stubs) - for tests\n"
        "  --background          open the window behind other windows without taking focus (tests)\n"
        "  --frames N            stop after N rendered frames\n"
        "  --seconds S           stop after S seconds (window mode: default = until closed)\n"
        "  --taps F:X:Y,...      inject a tap at game coordinates (X,Y) on frame F (720x1280 portrait)\n"
        "  --screenshot F:FILE   save frame F as PNG (repeatable)\n"
        "  --type F:TEXT         type TEXT into an open text box on frame F (<enter>, <esc>)\n"
        "  --launcher-script S   drive the launcher screen (tests): steps separated by ';' -\n"
        "                        wait:FRAMES, tap:X:Y (720x1280), key:back, shot:FILE\n"
        "  --window WxH|fullscreen   window size in pixels (default 1920x1080; saved in settings.ini)\n"
        "  --scale fit|native    game picture: fill the window height, or 720x1280 at 1:1 when it fits\n"
        "  --fps 30|60|120|display   frame rate (default 60)\n"
        "  --msaa 0|2|4|8        multisample anti-aliasing (default 4)\n"
        "  --render-scale S      720x1280 x S (1, 1.5, 2, 3; default 3) or match (draw at the on-screen size)\n"
        "  --new-game            new game from the prologue in the \"newgame\" folder (skips the launcher)\n"
        "  --profile NAME        use save folder NAME (e.g. a throwaway one for testing; skips the launcher)\n"
        "  --fresh-save          wipe that save folder first\n"
        "  --root DIR            development checkout (auto-detected)\n"
        "  --trace-imports       log every host call (very slow)\n"
        "  --py FILE             also run this Python 2.7 file inside the game (debugging)\n"
        "  --log FILE            log file (default: m72host.log next to settings.ini)\n"
        "controls: F1 = Settings menu, F11 = fullscreen, mouse = touch, right click / Esc = Back; controller: stick/D-pad = cursor, A = tap,\n"
        "          B = Back, right stick = swipe");
}

namespace {
const char kTitle[] = "Megido 72";

// What each part of the game is, for the player.
const char* part_description(gf::Part p) {
    return p == gf::kPartBase ? "the main APK (com.dena.a12021245.apk, on a phone base.apk)"
         : p == gf::kPartLib  ? "the game's program code (config.arm64_v8a.apk, on a phone split_config.arm64_v8a.apk)"
                              : "the music and other assets (gk_asset_pack.apk, on a phone split_gk_asset_pack.apk)";
}

// An APK of the game whose other parts are missing (e.g. only the base APK): asks for each missing
// part. Returns the complete package ("a.apk|b.apk|c.apk"), "" to choose another file, or "quit".
std::string complete_package(std::string package) {
    for (;;) {
        unsigned missing = 0;
        const std::string why = gf::check_package(package, &missing);
        if (why.empty()) return package;
        if (missing == 0 || missing == gf::kAllParts) {
            LOG_W("chosen package %s: %s", package.c_str(), why.c_str());
            window::message_box(kTitle, "This file can't be used:\n\n" + why, {"OK"}, true);
            return "";
        }
        const gf::Part part = (missing & gf::kPartBase) ? gf::kPartBase : (missing & gf::kPartLib) ? gf::kPartLib : gf::kPartPack;
        std::string have, need;
        for (gf::Part p : {gf::kPartBase, gf::kPartLib, gf::kPartPack})
            (missing & p ? need : have) += std::string("\n- ") + part_description(p);
        LOG_I("package %s: missing parts %u, asking for %s", package.c_str(), missing, gf::part_file_name(part));
        const int r = window::message_box(
            kTitle,
            "Megido 72 comes in three parts. Found so far:" + have + "\n\nStill needed:" + need +
                "\n\nThey are all inside the 2.0.1 XAPK (or APKS / APKM bundle), so you can choose that instead. "
                "From a phone with the game installed they can be copied with adb "
                "(adb shell pm path com.dena.a12021245, then adb pull each file).",
            {std::string("Select ") + gf::part_file_name(part) + "...", "Choose another file...", "Quit"});
        if (r == 2 || r < 0) return "quit";
        if (r == 1) return "";
        const fs::path first = from_utf8(gf::first_path(package));
        const std::string p = window::pick_file(std::string("Select ") + gf::part_file_name(part), "APK file", "apk",
                                                to_utf8(first.parent_path()));
        if (p.empty()) continue;
        if (!(gf::parts_in(p) & part)) {
            window::message_box(kTitle, std::string("This file is not ") + part_description(part) + " of Megido 72 version 2.0.1.", {"OK"}, true);
            continue;
        }
        package += gf::kSep + p;
    }
}

// First start: ask for the game (XAPK, APKs). `partial`: an incomplete APK set found next to the
// program, completed first. "" = the player quit.
std::string ask_package(const std::string& start_dir, const std::string& partial) {
    if (!partial.empty()) {
        const std::string p = complete_package(partial);
        if (p == "quit") return "";
        if (!p.empty()) return p;
    }
    for (;;) {
        const int r = window::message_box(
            kTitle,
            "Megido 72 needs your own copy of the game.\n\n"
            "Select the Megido 72 XAPK file, version 2.0.1 (the offline version). APKS / APKM bundles, "
            "a merged APK, or the split APK files (the main APK first) work too.\n\n"
            "Tip: put the XAPK and your game data folder in the program's folder and they are found "
            "automatically.",
            {"Select game file...", "Quit"});
        if (r != 0) return "";
        const std::string p = window::pick_file("Select the Megido 72 XAPK or APK (version 2.0.1)", "Megido 72 XAPK or APK",
                                                "xapk;apks;apkm;apk", start_dir);
        if (p.empty()) continue;
        const std::string done = complete_package(p);
        if (done == "quit") return "";
        if (!done.empty()) return done;
    }
}

// First start: ask for the data folder. "" = the player quit.
std::string ask_data(const std::string& start_dir) {
    for (;;) {
        const int r = window::message_box(
            kTitle,
            "Now select your Megido 72 game data folder.\n\n"
            "Copy it from your phone: Android/data/com.dena.a12021245/files (about 6 GB - the downloaded game "
            "data and your save).\n\nThis folder is only read, never changed: everything the PC version "
            "saves goes to its own save slots.",
            {"Select folder...", "Quit"});
        if (r != 0) return "";
        const std::string p = window::pick_folder("Select the game data folder (com.dena.a12021245/files)", start_dir);
        if (p.empty()) continue;
        std::string files;
        const std::string why = gf::check_data(p, &files);
        if (why.empty()) return files;
        LOG_W("chosen data folder %s: %s", p.c_str(), why.c_str());
        window::message_box(kTitle, "This folder can't be used:\n\n" + why, {"OK"}, true);
    }
}

// Extracts an XAPK's APKs (first start) with a progress screen. "" = ready.
std::string prepare_package(const std::string& package, const std::string& cache, bool window, gf::Apks& apks) {
    if (!window || !gf::needs_extraction(package, cache)) return gf::prepare(package, cache, apks, nullptr, nullptr);
    std::atomic<float> frac{0};
    std::atomic<bool> cancel{false}, done{false};
    std::string err;
    std::thread worker([&] {
        err = gf::prepare(package, cache, apks, [&](float f, const std::string&) { frac = f; }, &cancel);
        done = true;
    });
    bool fonts = false;
    const std::string base = to_utf8(from_utf8(cache) / "com.dena.a12021245.apk");
    while (!done) {
        if (!fonts && fs::exists(from_utf8(base))) fonts = apk::assets().add_apk(base);   // titles in the game's font
        const bool open = ui::launcher::progress("Preparing the game files", "Unpacking the XAPK (first start only)", frac);
        if (!open) cancel = true;
    }
    worker.join();
    return cancel ? "cancelled" : err;
}
}  // namespace

int main(int argc, char** argv) {
    Options opt;
    opt.stage = "boot";
    app::BootOptions boot;
    bool fresh = false, new_game = false;
    std::string profile, slot_id, cli_game, cli_data;
    std::string cli_window, cli_scale, cli_fps, cli_render_scale, cli_msaa;
    std::vector<std::string> launcher_script;
    platform::attach_parent_console();
    const std::vector<std::string> args = platform::utf8_args(argc, argv);
    const int nargs = static_cast<int>(args.size());
    for (int i = 1; i < nargs; ++i) {
        std::string a = args[static_cast<std::size_t>(i)];
        auto next = [&]() -> std::string { return i + 1 < nargs ? args[static_cast<std::size_t>(++i)] : ""; };
        if (a == "--root") opt.root = next();
        else if (a == "--game") cli_game += (cli_game.empty() ? "" : std::string(1, gf::kSep)) + next();   // repeatable: split APKs
        else if (a == "--data") cli_data = next();
        else if (a == "--slot") slot_id = next();
        else if (a == "--stage") opt.stage = next();
        else if (a == "--log") opt.log_path = next();
        else if (a == "--trace-imports") opt.trace_imports = true;
        else if (a == "--frames") boot.stop_after_frames = std::stoull(next());
        else if (a == "--seconds") boot.stop_after_seconds = std::stod(next());
        else if (a == "--fresh-save") fresh = true;
        else if (a == "--new-game") new_game = true;
        else if (a == "--profile") profile = next();
        else if (a == "--headless") boot.window = false;
        else if (a == "--background") boot.background_window = true;
        else if (a == "--window") cli_window = next();
        else if (a == "--scale") cli_scale = next();
        else if (a == "--fps") cli_fps = next();
        else if (a == "--msaa") cli_msaa = next();
        else if (a == "--render-scale") cli_render_scale = next();
        else if (a == "--launcher-script") {
            const std::string s = next();
            for (std::size_t p = 0; p <= s.size();) {
                const std::size_t q = std::min(s.find(';', p), s.size());
                if (q > p) launcher_script.push_back(s.substr(p, q - p));
                p = q + 1;
            }
        }
        else if (a == "--py") {
            const fs::path p = from_utf8(next());
            std::ifstream in(p, std::ios::binary);
            if (!in) { std::fprintf(stderr, "cannot read %s\n", to_utf8(p).c_str()); return 2; }
            app::patches::add_script(to_utf8(p.filename()),
                                     std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
        }
        else if (a == "--screenshot") {
            std::string s = next();
            const auto colon = s.find(':');
            if (colon != std::string::npos) boot.screenshots.emplace_back(std::stoull(s.substr(0, colon)), s.substr(colon + 1));
        }
        else if (a == "--click") {
            unsigned long long f;
            float x, y;
            if (std::sscanf(next().c_str(), "%llu:%f:%f", &f, &x, &y) == 3) boot.clicks.push_back({f, x, y});
        }
        else if (a == "--type") {
            std::string s = next();
            const auto colon = s.find(':');
            if (colon != std::string::npos) boot.typing.emplace_back(std::stoull(s.substr(0, colon)), s.substr(colon + 1));
        }
        else if (a == "--taps") {
            std::string s = next();
            for (std::size_t p = 0; p < s.size();) {
                std::size_t q = s.find(',', p);
                std::string t = s.substr(p, q == std::string::npos ? std::string::npos : q - p);
                unsigned long long f;
                float x, y;
                if (std::sscanf(t.c_str(), "%llu:%f:%f", &f, &x, &y) == 3) boot.taps.push_back({f, x, y});
                if (q == std::string::npos) break;
                p = q + 1;
            }
        } else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
    }

    // ---- where this program keeps its files
    // Standalone: next to the program (portable), or the per-user data folder when that is read-only.
    // Development checkout (no game files next to the program): runtime/settings.ini, runtime/save/.
    const std::string exe_dir = platform::executable_dir();
    const gf::Found next_to = gf::search(exe_dir, 2);   // the player's game files in the program's folder
    std::string dev_root = opt.root;
    if (dev_root.empty() && next_to.package.empty() && next_to.data.empty()) {
        dev_root = find_project_root(exe_dir);
        if (dev_root.empty()) dev_root = find_project_root(to_utf8(fs::current_path()));
    }
    opt.root = dev_root;
    std::string home, saves;
    if (!dev_root.empty()) {
        home = dev_root + "/runtime";
        saves = home + "/save";
    } else {
        home = writable(exe_dir) ? exe_dir : platform::user_data_dir();
        saves = home + "/saves";
    }
    const std::string cache = home + "/cache/apk";
    if (opt.log_path.empty()) opt.log_path = home + "/m72host.log";
    boot.settings_path = home + "/settings.ini";
    boot.display = app::load_settings(boot.settings_path);
    boot.saved_display = boot.display;   // command-line overrides below are for this session only
    boot.default_background = exe_dir + "/assets/background.jpg";
    if (cli_window == "fullscreen") boot.display.fullscreen = true;
    else if (int w = 0, h = 0; std::sscanf(cli_window.c_str(), "%dx%d", &w, &h) == 2) {
        boot.display.window_w = w;
        boot.display.window_h = h;
        boot.display.fullscreen = false;
    }
    if (!cli_scale.empty()) boot.display.native_scale = cli_scale == "native";
    if (!cli_fps.empty()) boot.display.fps = cli_fps == "display" ? 0 : std::max(30, std::atoi(cli_fps.c_str()));
    if (!cli_msaa.empty()) boot.display.msaa = std::max(0, std::min(8, std::atoi(cli_msaa.c_str())));
    if (!cli_render_scale.empty())
        boot.display.render_scale = cli_render_scale == "match" ? 0.0f : std::max(1.0f, std::min(3.0f, static_cast<float>(std::atof(cli_render_scale.c_str()))));

    log_open(opt.log_path.c_str());
    log_set_echo(true);
    LOG_I("m72host 0.3 — stage %s", opt.stage.c_str());
    LOG_I("home: %s%s", home.c_str(), dev_root.empty() ? "" : " (development checkout)");
    const bool interactive = boot.window && opt.stage == "boot";
    auto fail = [&](const std::string& msg) {
        LOG_E("%s", msg.c_str());
        if (interactive && window::available()) window::message_box(kTitle, msg, {"OK"}, true);
        log_close();
        std::fflush(nullptr);
        return 1;
    };

    // ---- the player's game files: command line, the program's folder, settings.ini, the dev checkout
    std::string package = cli_game, data;
    if (!package.empty()) {
        if (const std::string why = gf::check_package(package); !why.empty()) return fail("--game " + package + ": " + why);
    }
    if (!cli_data.empty()) {
        if (const std::string why = gf::check_data(cli_data, &data); !why.empty()) return fail("--data " + cli_data + ": " + why);
    }
    if (package.empty() || data.empty()) {
        const gf::Found& f = next_to;
        if (package.empty() && !f.package.empty()) LOG_I("game package found next to the program: %s", f.package.c_str());
        if (data.empty() && !f.data.empty()) LOG_I("game data found next to the program: %s", f.data.c_str());
        if (package.empty()) package = f.package;
        if (data.empty()) data = f.data;
    }
    if (package.empty() && !boot.display.game_package.empty() && gf::check_package(boot.display.game_package).empty())
        package = boot.display.game_package;
    if (data.empty() && !boot.display.game_data.empty()) gf::check_data(boot.display.game_data, &data);
    if (!dev_root.empty()) {
        if (package.empty() && gf::check_package(dev_root + "/work/apk2/xapk").empty()) package = dev_root + "/work/apk2/xapk";
        if (data.empty()) gf::check_data(dev_root + "/com.dena.a12021245/files", &data);
    }

    // Anything missing is asked for in the window (first start).
    if (interactive && !app::open_window(boot)) return 1;
    if (interactive) ui::launcher::progress("", "", -1);   // the window's look behind the dialogs
    bool chosen = false;
    gf::Apks apks;
    for (;;) {
        if (package.empty()) {
            if (!interactive) {
                if (!next_to.partial.empty()) return fail(next_to.partial + ": " + gf::check_package(next_to.partial));
                return fail("Megido 72's XAPK was not found. Put it next to m72host or use --game FILE.");
            }
            LOG_I("asking for the game package");
            package = ask_package(exe_dir, chosen ? "" : next_to.partial);
            if (package.empty()) return 0;
            chosen = true;
        }
        LOG_I("game package: %s", package.c_str());
        const std::string err = prepare_package(package, cache, interactive, apks);
        if (err.empty()) break;
        if (err == "cancelled") return 0;
        LOG_E("game package %s: %s", package.c_str(), err.c_str());
        if (!interactive) return fail(err);
        if (window::message_box(kTitle, "The game files could not be prepared:\n\n" + err, {"Choose another file...", "Quit"}, true) != 0)
            return 0;
        package.clear();
        if (!chosen && !boot.display.game_package.empty()) ui::settings_menu::remember_game_files("", boot.display.game_data);
    }
    apk::assets().add_apk(apks.base);
    apk::assets().add_apk(apks.pack);
    if (data.empty()) {
        if (!interactive) return fail("Megido 72's game data folder was not found. Put it next to m72host or use --data DIR.");
        LOG_I("asking for the game data folder");
        ui::launcher::progress("First start", "Select your game data folder", -1);
        // usually next to the XAPK
        const fs::path pp = from_utf8(gf::first_path(package));
        data = ask_data(to_utf8(fs::is_directory(pp) ? pp : pp.parent_path()));
        if (data.empty()) return 0;
        chosen = true;
    }
    if (chosen) ui::settings_menu::remember_game_files(package, data);
    opt.base_apk = apks.base;
    opt.lib_apk = apks.lib;
    opt.pack_apk = apks.pack;
    opt.lib_dir = dev_root.empty() ? "" : dev_root + "/work/apk2/lib/arm64-v8a";
    opt.game_files = data;
    LOG_I("game files (read-only): %s", opt.game_files.c_str());

    // ---- save slot
    bool hide_phone_save = new_game;
    app::slots::Slot slot;
    if (!profile.empty() || new_game) {
        opt.save_dir = saves + "/" + (!profile.empty() ? profile : "newgame");   // test profiles / old layout
    } else if (!slot_id.empty()) {
        for (const auto& s : app::slots::list(saves))
            if (s.id == slot_id) slot = s;
        if (slot.id.empty()) return fail("no save slot \"" + slot_id + "\" in " + saves);
    } else if (interactive) {
        ui::launcher::Options lo;
        lo.saves_root = saves;
        lo.phone_save = gf::has_phone_save(data);
        lo.script = launcher_script;
        const ui::launcher::Result r = ui::launcher::run(lo);
        if (r.quit) {
            LOG_I("launcher: quit");
            log_close();
            return 0;
        }
        slot = r.slot;
    } else {
        opt.save_dir = saves + "/continue";   // headless tests: the imported save
    }
    if (!slot.id.empty()) {
        opt.save_dir = slot.dir;
        hide_phone_save = !slot.imported;
        LOG_I("save slot %s \"%s\" (%s)", slot.id.c_str(), slot.label.c_str(), slot.imported ? "continues the phone save" : "new game");
    }
    LOG_I("save folder: %s", opt.save_dir.c_str());
    if (fresh) {
        std::error_code ec;
        fs::remove_all(from_utf8(opt.save_dir), ec);
        LOG_I("--fresh-save: save folder cleared");
    }
    fs::create_directories(from_utf8(opt.save_dir));
    if (!slot.id.empty()) app::slots::mark_played(slot);
    if (interactive) {
        boot.display = ui::settings_menu::current();   // incl. changes made in the menu before the game started
        ui::launcher::progress("Loading...", slot.id.empty() ? std::string() : slot.label, -1);
    }
    const auto t0 = std::chrono::steady_clock::now();

    Runtime runtime(opt);
    if (!runtime.init() || !runtime.load_libraries()) return fail("The game's program files could not be loaded (see m72host.log).");
    jni::Jni::get().init(runtime.mem);
    app::patches::install(runtime);
    app::framerate::install(runtime);

    // File system, assets, Java side.
    const std::string pkg = "com.dena.a12021245";
    auto& v = vfs::instance();
    v.set_save_root(opt.save_dir);
    if (hide_phone_save) {
        v.hide_original_prefix("_xxx_");   // the save keys + the offline-start account snapshot (os_data)
        LOG_I("new game: the phone save is hidden; the game starts from the prologue");
    }
    v.mount("/storage/emulated/0/Android/data/" + pkg + "/files", opt.game_files);
    v.mount("/sdcard/Android/data/" + pkg + "/files", opt.game_files);
    v.mount("/data/user/0/" + pkg, "");
    v.mount("/data/data/" + pkg, "");
    v.mount("/data/app/" + pkg, to_utf8(from_utf8(opt.base_apk).parent_path()));
    v.load_mtime_table(opt.game_files + "/hashcache");
    java::AppInfo ai;
    ai.base_apk_host = opt.base_apk;
    ai.apk_guest_path = "/data/app/" + pkg + "/" + to_utf8(from_utf8(opt.base_apk).filename());
    java::install(ai);
    // The game is portrait 720x1280 (its design size); its own UI scales with the screen it is given
    // (DisplayInfo: screen / design size). Fixed scales are set here; "match" is resolved once the
    // window exists (app::run).
    if (boot.window && boot.display.render_scale > 0) {
        const float k = boot.display.render_scale;
        const int rw = static_cast<int>(720 * k + 0.5f) & ~1, rh = static_cast<int>(1280 * k + 0.5f) & ~1;
        ndk::set_screen_size(rw, rh);
        LOG_I("render resolution %dx%d (x%g)", rw, rh, static_cast<double>(k));
    } else {
        ndk::set_screen_size(720, 1280);
    }

    platform::set_thread_name("main(ui)");
    attach_guest_thread("main(ui)", 8u << 20);

    // Same order as MyNativeActivity's static block: loadLibrary("mobageemoji"), ("sakasho"), ("gk").
    std::size_t ctors = 0;
    for (const char* name : {"libmobageemoji.so", "libsakasho.so", "libgk.so"}) {
        GuestLib* l = runtime.lib(name);
        for (gaddr f : l->init_functions(runtime.mem)) {
            guest_call(f);
            if (runtime.fatal()) break;
            ++ctors;
        }
        if (runtime.fatal()) break;
        if (gaddr onload = l->export_addr("JNI_OnLoad")) guest_call(onload, {jni::Jni::get().vm(), 0});
        if (runtime.fatal()) break;
    }
    LOG_I("%zu static constructors + JNI_OnLoad done in %.2f s", ctors,
          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());

    int code = runtime.fatal() ? 1 : 0;
    if (interactive) ui::launcher::close();
    if (code == 0 && opt.stage == "boot") code = app::run(runtime, boot);
    else runtime.print_stats();
    log_close();
    std::fflush(nullptr);
    // Game threads are still running inside the JIT; leave without running their destructors.
    std::_Exit(code);
}
