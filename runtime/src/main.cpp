// m72host — native runtime for Megido 72 (offline build 2.0.1) on Windows and Linux.
//
// Start-up: find the player's game files (next to the program, settings.ini, or chosen in dialogs),
// prepare them (an XAPK's APKs are extracted once), open the save slot in use (the first start asks:
// import a phone save, or start a new game; Settings > Saves changes slots later), then load the game's
// ARM64 libraries and run it.
//
// Stages:
//   init : load the game's ARM64 libraries, bind imports, run static constructors + JNI_OnLoad.
//   boot : init, then play the Android lifecycle and let the game run (default).
#include <algorithm>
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
#include "app/game_bridge.h"
#include "app/game_files.h"
#include "app/game_patches.h"
#include "app/lang.h"
#include "app/text_cap.h"
#include "app/native_lz.h"
#include "app/save_slots.h"
#include "core/cpu.h"
#include "core/log.h"
#include "core/profiler.h"
#include "core/runtime.h"
#include "hle/android_ndk.h"
#include "hle/apk.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "hle/jni.h"
#include "hle/prefetch.h"
#include "hle/vfs.h"
#include "platform/platform.h"
#include "platform/window.h"
#include "ui/launcher.h"
#include "ui/settings_menu.h"

using namespace m72;
namespace fs = std::filesystem;
namespace gf = app::gamefiles;
using app::lang::tr;
using app::lang::trf;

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
        "  --slot ID             play this save slot in this run (default: the save in use; Settings >\n"
        "                        Saves changes it)\n"
        "  --launcher            show the save launcher first (new save / select / delete a save), e.g.\n"
        "                        when the save in use does not load\n"
        "  --stage init|boot     init: static constructors only; boot: run the game (default)\n"
        "  --headless            no window (GL stubs) - for tests\n"
        "  --background          open the window behind other windows without taking focus (tests;\n"
        "                        also muted unless --sound)\n"
        "  --mute / --sound      game sound off / on for this run (default: settings.ini)\n"
        "  --frames N            stop after N rendered frames\n"
        "  --seconds S           stop after S seconds (window mode: default = until closed)\n"
        "  --taps F:X:Y,...      inject a tap at game coordinates (X,Y) on frame F (design space: 1280 high)\n"
        "  --screenshot F:FILE   save frame F as PNG (repeatable)\n"
        "  --type F:TEXT         type TEXT into an open text box on frame F (<enter>, <esc>)\n"
        "  --launcher-script S   drive the launcher screen (tests): steps separated by ';' -\n"
        "                        wait:FRAMES, tap:X:Y (720x1280), key:back, shot:FILE\n"
        "  --window WxH|fullscreen   window size in pixels (default 1920x1080; saved in settings.ini)\n"
        "  --scale fit|native    game picture: fill the window height, or its own size at 1:1 when it fits\n"
        "  --fps 30|60|120|display   frame rate (default 60)\n"
        "  --msaa 0|2|4|8        multisample anti-aliasing (default 4)\n"
        "  --render-scale S      720x1280 x S (1, 1.5, 2, 3; default 3) or match (draw at the on-screen size)\n"
        "  --screen tablet|phone|widescreen   the game's screen shape: 3:4, the original 720x1280, or the\n"
        "                        window's shape (beta) (default: settings.ini, else tablet)\n"
        "  --widescreen on|off   same as --screen widescreen / --screen tablet\n"
        "  --language english|japanese|auto   this program's own screens (default: settings.ini, else the\n"
        "                        system's language)\n"
        "  --new-game            new game from the prologue in the \"newgame\" folder (no save slot)\n"
        "  --profile NAME        use save folder NAME (e.g. a throwaway one for testing; no save slot)\n"
        "  --fresh-save          wipe that save folder first (only with --profile or --new-game)\n"
        "  --root DIR            development checkout (auto-detected)\n"
        "  --trace-imports       log every host call (very slow)\n"
        "  --py FILE             also run this Python 2.7 file inside the game (debugging)\n"
        "  --log FILE            log file (default: m72host.log next to settings.ini)\n"
        "controls: F1 = Settings menu, F11 = fullscreen, mouse = touch, right click / Esc = Back; controller: stick/D-pad = cursor, A = tap,\n"
        "          B = Back, right stick = swipe");
}

namespace {
namespace lu = ui::launcher;

const char kNeeds[] = "The game needs two components to run: the APK and the offline data.";

// The checklist under the first-start questions.
std::vector<std::pair<std::string, bool>> setup_steps(bool apk, bool data) { return {{"APK", apk}, {tr("Offline data"), data}}; }

// A message in the window with an OK button.
void tell(const std::string& heading, const std::string& text) { lu::ask({heading, text, {}, {tr("OK")}}); }

// After a picker returned nothing: if it could not even open (a Linux desktop without a file chooser),
// say so, instead of asking the same question again.
void tell_if_no_picker() {
    if (window::last_dialog_error().empty()) return;   // (the reason is in the log)
    tell(tr("The file chooser could not be opened"),
         tr("This system has no file chooser for programs (on Linux: xdg-desktop-portal or zenity).\n\n"
            "Put the APK and the offline data (or links to them) in this program's folder, up to two folders "
            "deep: they are then found automatically."));
}

const char* part_role(gf::Part p) {
    return p == gf::kPartBase ? "the main APK" : p == gf::kPartLib ? "the game's program code" : "the music and other assets";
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
            tell(tr("This file can't be used"), why);
            return "";
        }
        const gf::Part part = (missing & gf::kPartBase) ? gf::kPartBase : (missing & gf::kPartLib) ? gf::kPartLib : gf::kPartPack;
        const std::string name = gf::part_file_name(part);
        LOG_I("package %s: missing parts %u, asking for %s", package.c_str(), missing, name.c_str());
        const int r = lu::ask([&] {   // (made again when the language is changed meanwhile)
            lu::Dialog d;
            d.text = trf("This APK is only one part of the game. Please also select {0} ({1}).\n\nThe XAPK contains "
                         "every part, so you can select that instead.",
                         {name, tr(part_role(part))});
            for (gf::Part p : {gf::kPartBase, gf::kPartLib, gf::kPartPack})
                d.steps.push_back({gf::part_file_name(p), !(missing & p)});
            d.buttons = {trf("Select {0}", {name}), tr("Choose a different file"), tr("Quit")};
            return d;
        });
        if (r == 2 || r < 0) return "quit";
        if (r == 1) return "";
        const fs::path first = from_utf8(gf::first_path(package));
        const std::string p = window::pick_file(trf("Select {0}", {name}), tr("APK file"), "apk", to_utf8(first.parent_path()));
        if (p.empty()) {
            tell_if_no_picker();
            continue;
        }
        if (!(gf::parts_in(p) & part)) {
            tell(tr("Wrong file"), trf("This is not {0} from Megido 72 version 2.0.1.", {name}));
            continue;
        }
        package += gf::kSep + p;
    }
}

// First start: ask for the APK (or XAPK). `partial`: an incomplete APK set found next to the program,
// completed first. "" = the player quit.
std::string ask_package(const std::string& start_dir, const std::string& partial, bool have_data) {
    if (!partial.empty()) {
        const std::string p = complete_package(partial);
        if (p == "quit") return "";
        if (!p.empty()) return p;
    }
    for (;;) {
        if (lu::ask([&] {
                return lu::Dialog{"", tr(kNeeds) + "\n\n" + tr("Please select the location of the APK."),
                                  setup_steps(false, have_data), {tr("Select APK"), tr("Quit")}};
            }) != 0)
            return "";
        const std::string p = window::pick_file(tr("Select the Megido 72 APK or XAPK (version 2.0.1)"), tr("Megido 72 APK / XAPK"),
                                                "xapk;apks;apkm;apk", start_dir);
        if (p.empty()) {
            tell_if_no_picker();
            continue;
        }
        const std::string done = complete_package(p);
        if (done == "quit") return "";
        if (!done.empty()) return done;
    }
}

// First start: ask for the offline data (the phone's Android/data/com.dena.a12021245/files folder).
// "" = the player quit.
std::string ask_data(const std::string& start_dir) {
    for (;;) {
        if (lu::ask([&] {
                return lu::Dialog{"", tr(kNeeds) + "\n\n" + tr("Please select the location of the offline data."),
                                  setup_steps(true, false), {tr("Select offline data"), tr("Quit")}};
            }) != 0)
            return "";
        const std::string p = window::pick_folder(tr("Select the offline data (Android/data/com.dena.a12021245/files)"), start_dir);
        if (p.empty()) {
            tell_if_no_picker();
            continue;
        }
        std::string files;
        const std::string why = gf::check_data(p, &files);
        if (why.empty()) return files;
        LOG_W("chosen data folder %s: %s", p.c_str(), why.c_str());
        tell(tr("This folder can't be used"), why);
    }
}

// First start (no save slots yet): import the phone's save into a slot, or start a new game.
// false = the player closed the window.
bool ask_save(const std::string& saves, const std::string& start_dir, app::slots::Slot& slot) {
    for (;;) {
        const int r = lu::ask([] {
            return lu::Dialog{"", tr("Optionally, you can import save data from your phone. Please select save data, or press "
                                     "skip to start a new game."),
                              {}, {tr("Select save data"), tr("Skip")}};
        });
        if (r < 0) return false;
        if (r == 1) {
            LOG_I("first start: new game");
            slot = app::slots::create(saves, false);
            return true;
        }
        const std::string p = window::pick_folder(tr("Select your save data (com.dena.a12021245/files from your phone)"), start_dir);
        if (p.empty()) {
            tell_if_no_picker();
            continue;
        }
        std::string files;
        std::string why = gf::check_save(p, &files);
        if (why.empty()) why = app::slots::import_save(saves, files, &slot);
        if (why.empty()) return true;
        LOG_W("save import from %s: %s", p.c_str(), why.c_str());
        tell(tr("No save data found"), why);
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
    while (!done) {
        const bool open = lu::progress(tr("Preparing the game files"), tr("Unpacking the APKs (first start only)"), frac);
        if (!open) cancel = true;
    }
    worker.join();
    return cancel ? "cancelled" : err;
}

// The arguments for the restart into another save slot (Settings > Saves): this run's, without the
// ones that choose a save or script a test (the new run would repeat the scripted clicks).
std::vector<std::string> restart_args(const std::vector<std::string>& args) {
    static const char* const kWithValue[] = {"--slot", "--profile", "--launcher-script", "--taps", "--click",
                                             "--type", "--screenshot", "--py"};
    static const char* const kAlone[] = {"--new-game", "--fresh-save", "--launcher"};
    std::vector<std::string> out;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto is = [&](const char* name) { return a == name; };
        if (std::any_of(std::begin(kWithValue), std::end(kWithValue), is)) ++i;   // and its value
        else if (std::none_of(std::begin(kAlone), std::end(kAlone), is)) out.push_back(a);
    }
    return out;
}
}  // namespace

int main(int argc, char** argv) {
    Options opt;
    opt.stage = "boot";
    app::BootOptions boot;
    bool fresh = false, new_game = false, show_launcher = false;
    std::string profile, slot_id, cli_game, cli_data;
    std::string cli_window, cli_scale, cli_fps, cli_render_scale, cli_msaa, cli_screen, cli_language;
    int cli_mute = -1;   // -1: settings.ini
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
        else if (a == "--launcher") show_launcher = true;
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
        else if (a == "--mute") cli_mute = 1;
        else if (a == "--sound") cli_mute = 0;
        else if (a == "--window") cli_window = next();
        else if (a == "--scale") cli_scale = next();
        else if (a == "--fps") cli_fps = next();
        else if (a == "--msaa") cli_msaa = next();
        else if (a == "--render-scale") cli_render_scale = next();
        else if (a == "--widescreen") {
            const std::string v = next();
            cli_screen = v == "on" || v == "yes" || v == "1" ? "widescreen" : "tablet";
        }
        else if (a == "--screen") cli_screen = next();
        else if (a == "--language") cli_language = next();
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

    if (fresh && profile.empty() && !new_game) {   // it would wipe the save slot in use
        std::fprintf(stderr, "--fresh-save clears the save folder, so it needs --profile NAME or --new-game "
                             "(it never clears a save slot)\n");
        return 2;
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
    if (cli_window == "fullscreen") boot.display.fullscreen = true;
    else if (int w = 0, h = 0; std::sscanf(cli_window.c_str(), "%dx%d", &w, &h) == 2) {
        boot.display.window_w = w;
        boot.display.window_h = h;
        boot.display.fullscreen = false;
    }
    if (cli_mute < 0 && boot.background_window) cli_mute = 1;   // test runs are silent unless --sound
    if (cli_mute >= 0) boot.display.mute = cli_mute == 1;
    if (!cli_scale.empty()) boot.display.native_scale = cli_scale == "native";
    if (!cli_fps.empty()) boot.display.fps = cli_fps == "display" ? 0 : std::max(30, std::atoi(cli_fps.c_str()));
    if (!cli_msaa.empty()) boot.display.msaa = std::max(0, std::min(8, std::atoi(cli_msaa.c_str())));
    if (!cli_render_scale.empty())
        boot.display.render_scale = cli_render_scale == "match" ? 0.0f : std::max(1.0f, std::min(3.0f, static_cast<float>(std::atof(cli_render_scale.c_str()))));
    if (!cli_screen.empty())
        boot.display.screen = cli_screen == "widescreen" ? app::Screen::Widescreen
                            : cli_screen == "phone"      ? app::Screen::Phone
                                                         : app::Screen::Tablet;
    if (!cli_language.empty())
        boot.display.language = cli_language == "japanese" || cli_language == "ja" ? "japanese"
                              : cli_language == "english" || cli_language == "en" ? "english"
                                                                                  : "auto";
    // this program's own screens (the game itself is always Japanese)
    app::lang::set(app::lang::resolve(boot.display.language));

    log_open(opt.log_path.c_str());
    log_set_echo(true);
    LOG_I("m72host %s — stage %s", M72_VERSION, opt.stage.c_str());
    LOG_I("home: %s%s", home.c_str(), dev_root.empty() ? "" : " (development checkout)");
    LOG_I("language: %s (setting %s; system language \"%s\")", app::lang::japanese() ? "Japanese" : "English",
          boot.display.language.c_str(), platform::ui_language().c_str());
    const bool interactive = boot.window && opt.stage == "boot";
    java::set_ui_font(exe_dir + "/assets/ui_font.ttf");   // the launcher / dialog / Settings menu font
    bool window_open = false;
    auto fail = [&](const std::string& msg) {
        LOG_E("%s", msg.c_str());
        if (window_open) lu::ask({tr("Megido 72 can't start"), msg, {}, {tr("Quit")}});
        else if (interactive && window::available()) window::message_box("Megido 72", msg, {"OK"}, true);   // no window yet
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
    if (interactive) {
        if (!app::open_window(boot)) return 1;
        window_open = true;
        ui::settings_menu::set_game_art(data);   // the window background, from the game's own files
        lu::set_script(launcher_script);
        lu::progress("", "", -1);   // the launcher's look while the files are checked
    }
    bool chosen = false;
    gf::Apks apks;
    for (;;) {
        if (package.empty()) {
            if (!interactive) {
                if (!next_to.partial.empty()) return fail(next_to.partial + ": " + gf::check_package(next_to.partial));
                return fail("Megido 72's XAPK was not found. Put it next to m72host or use --game FILE.");
            }
            LOG_I("asking for the game package");
            package = ask_package(exe_dir, chosen ? "" : next_to.partial, !data.empty());
            if (package.empty()) return 0;
            chosen = true;
        }
        LOG_I("game package: %s", package.c_str());
        const std::string err = prepare_package(package, cache, interactive, apks);
        if (err.empty()) break;
        if (err == "cancelled") return 0;
        LOG_E("game package %s: %s", package.c_str(), err.c_str());
        if (!interactive) return fail(err);
        if (lu::ask({tr("The game files could not be prepared"), err, {}, {tr("Choose a different file"), tr("Quit")}}) != 0) return 0;
        package.clear();
        if (!chosen && !boot.display.game_package.empty()) ui::settings_menu::remember_game_files("", boot.display.game_data);
    }
    apk::assets().add_apk(apks.base);
    apk::assets().add_apk(apks.pack);
    if (data.empty()) {
        if (!interactive) return fail("Megido 72's game data folder was not found. Put it next to m72host or use --data DIR.");
        LOG_I("asking for the game data folder");
        // usually next to the APK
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
    if (boot.window) ui::settings_menu::set_game_art(data);   // (once per folder)
    LOG_I("game files (read-only): %s", opt.game_files.c_str());

    if (interactive) ui::settings_menu::set_saves(saves, data);   // Settings > Saves > Import save data

    // ---- save slot
    bool hide_phone_save = new_game;
    app::slots::Slot slot;
    if (!profile.empty() || new_game) {
        opt.save_dir = saves + "/" + (!profile.empty() ? profile : "newgame");   // test profiles / old layout
    } else if (!slot_id.empty()) {
        for (const auto& s : app::slots::list(saves))
            if (s.id == slot_id) slot = s;
        if (slot.id.empty()) return fail("no save slot \"" + slot_id + "\" in " + saves);
    } else if (interactive && app::slots::list(saves).empty()) {
        // first start: import the save from the phone, or start a new game
        if (!ask_save(saves, data, slot)) {
            log_close();
            return 0;
        }
    } else if (interactive && show_launcher) {
        lu::Options lo;
        lo.saves_root = saves;
        const lu::Result r = lu::run(lo);
        if (r.quit) {
            LOG_I("launcher: quit");
            log_close();
            return 0;
        }
        slot = r.slot;
    } else if (interactive) {
        // Straight into the save in use: the one chosen last. Saves from before that was recorded (or
        // after its folder was removed by hand): the most recently played one.
        const std::vector<app::slots::Slot> all = app::slots::list(saves);
        const std::string in_use = app::slots::current(saves);
        slot = all.front();
        for (const auto& s : all)
            if (s.id == in_use) slot = s;
    } else {
        opt.save_dir = saves + "/continue";   // headless tests: the imported save
    }
    if (!slot.id.empty()) {
        if (slot_id.empty()) app::slots::set_current(saves, slot.id);   // (--slot: this run only)
        if (interactive) ui::settings_menu::set_playing_slot(slot.id);
        opt.save_dir = slot.dir;
        hide_phone_save = !slot.uses_data_folder_save();
        LOG_I("save slot %s \"%s\" (%s)", slot.id.c_str(), slot.label.c_str(),
              !slot.imported ? "new game" : slot.own_copy ? "imported phone save" : "continues the save in the data folder");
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
        lu::progress(tr("Loading..."), slot.id.empty() ? std::string() : app::slots::shown_label(slot.label), -1);
    }
    app::bridge::start(opt.save_dir);   // test-mode options and Cheats commands for the game patch
    app::bridge::write_options(boot.display);
    const auto t0 = std::chrono::steady_clock::now();
    profiler::start([] { return gles::frames_swapped(); });   // debugging: M72_PROFILE=<file>

    Runtime runtime(opt);
    profiler::set_symbolizer([&runtime](std::uint64_t pc) { return runtime.sym(pc); });
    profiler::set_requester([](void* cpu) { static_cast<GuestCpu*>(cpu)->request_sample(); });
    if (!runtime.init() || !runtime.load_libraries()) return fail(tr("The game's program files could not be loaded (see m72host.log)."));
    jni::Jni::get().init(runtime.mem);
    app::patches::install(runtime);
    app::native_lz::install(runtime);
    app::framerate::install(runtime);
    app::text_cap::install(runtime);

    // File system, assets, Java side.
    const std::string pkg = "com.dena.a12021245";
    auto& v = vfs::instance();
    v.set_open_file_limit(platform::raise_open_file_limit());   // the game's archives stay open once read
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
    // Answers to the game's slow database queries, kept across screens and runs (m72_patches.py,
    // section 10). One folder per copy of the game's database, so a different APK starts afresh.
    if (const apk::Entry* db = apk::assets().find("GKDB_offline.android.mvgl")) {
        // ("sql2": the second cache format - answers come back in the game's own row and column order.)
        char id[64];
        std::snprintf(id, sizeof id, "sql2_%llx_%llx_%llx", (unsigned long long)db->size,
                      (unsigned long long)db->comp_size, (unsigned long long)db->data_offset);
        v.mount_direct("/m72cache", home + "/cache/" + id);
        // Query caches of an older format or of another copy of the database are of no use any more.
        std::error_code ec;
        for (const auto& de : fs::directory_iterator(from_utf8(home + "/cache"), ec)) {
            const std::string name = to_utf8(de.path().filename());
            if (name.rfind("sql", 0) != 0 || name == id || !de.is_directory(ec)) continue;
            std::error_code rm;
            fs::remove_all(de.path(), rm);
            LOG_I("removed the outdated query cache %s", name.c_str());
        }
    }
    // Reads ahead what earlier runs read of the game files (in the background) and notes this run's.
    prefetch::start(home + "/cache/prefetch.txt");
    java::AppInfo ai;
    ai.base_apk_host = opt.base_apk;
    ai.apk_guest_path = "/data/app/" + pkg + "/" + to_utf8(from_utf8(opt.base_apk).filename());
    java::install(ai);
    // The game is portrait 720x1280 (its design size); its own UI scales with the screen it is given
    // (DisplayInfo: screen / design size). Fixed scales are set here; "match" is resolved once the
    // window exists (app::run), and so are the tablet and widescreen shapes.
    if (boot.window && boot.display.render_scale > 0 && boot.display.screen == app::Screen::Phone) {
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
    if (interactive) lu::close();
    if (code == 0 && opt.stage == "boot") code = app::run(runtime, boot);
    else runtime.print_stats();
    // The game's threads are still running: a save that is being written this instant gets to finish.
    for (int i = 0; i < 200 && vfs::instance().saving(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    prefetch::save();
    // Settings > Saves chose another save slot (already recorded as the one in use): start again.
    const bool restart = interactive && code == 0 && ui::settings_menu::restart_requested();
    if (restart) LOG_I("restarting into the chosen save slot");
    log_close();
    std::fflush(nullptr);
    if (restart && !platform::relaunch(restart_args(args)))
        window::message_box("Megido 72", tr("The game could not restart by itself. Please start it again."), {"OK"}, true);
    // Game threads are still running inside the JIT; leave without running their destructors.
    std::_Exit(code);
}
