// m72host — native runtime for Megido 72 (offline build 2.0.1) on Windows and Linux.
//
// Stages:
//   init : load the game's ARM64 libraries, bind imports, run static constructors + JNI_OnLoad.
//   boot : init, then play the Android lifecycle and let the game run (Phase 2: no window yet).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "app/android_app.h"
#include "app/frame_rate.h"
#include "app/game_patches.h"
#include "core/cpu.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/android_ndk.h"
#include "hle/apk.h"
#include "hle/java_android.h"
#include "hle/jni.h"
#include "hle/vfs.h"
#include "platform/platform.h"

using namespace m72;
namespace fs = std::filesystem;

static std::string to_utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
static fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

static std::string find_project_root(const std::string& start) {
    fs::path p = from_utf8(start);
    for (int i = 0; i < 6 && !p.empty(); ++i, p = p.parent_path())
        if (fs::exists(p / "work" / "apk2" / "xapk" / "com.dena.a12021245.apk")) return to_utf8(p);
    return "";
}

static void usage() {
    std::puts(
        "usage: m72host [options]\n"
        "  --stage init|boot     init: static constructors only; boot: run the game (default)\n"
        "  --headless            no window (GL stubs) - for tests\n"
        "  --background          open the window behind other windows without taking focus (tests)\n"
        "  --frames N            stop after N rendered frames\n"
        "  --seconds S           stop after S seconds (window mode: default = until closed)\n"
        "  --taps F:X:Y,...      inject a tap at game coordinates (X,Y) on frame F (720x1280 portrait)\n"
        "  --screenshot F:FILE   save frame F as PNG (repeatable)\n"
        "  --type F:TEXT         type TEXT into an open text box on frame F (<enter>, <esc>)\n"
        "  --window WxH|fullscreen   window size in pixels (default 1920x1080; saved in settings.ini)\n"
        "  --scale fit|native    game picture: fill the window height, or 720x1280 at 1:1 when it fits\n"
        "  --fps 30|60|120|display   frame rate (default 60)\n"
        "  --msaa 0|2|4|8        multisample anti-aliasing (default 4)\n"
        "  --render-scale S      720x1280 x S (1, 1.5, 2, 3; default 3) or match (draw at the on-screen size)\n"
        "  --new-game            new game from the prologue (own save profile; imported save untouched)\n"
        "  --fresh-save          wipe the current profile's save folder first\n"
        "  --profile NAME        save profile runtime/save/NAME instead (e.g. a throwaway one for testing)\n"
        "  --root DIR            project folder (auto-detected)\n"
        "  --trace-imports       log every host call (very slow)\n"
        "  --py FILE             also run this Python 2.7 file inside the game (debugging)\n"
        "  --log FILE            log file (default runtime/m72host.log)\n"
        "controls: F1 = Settings menu, F11 = fullscreen, mouse = touch, right click / Esc = Back; controller: stick/D-pad = cursor, A = tap,\n"
        "          B = Back, right stick = swipe");
}

int main(int argc, char** argv) {
    Options opt;
    opt.stage = "boot";
    app::BootOptions boot;
    bool fresh = false, new_game = false;
    std::string profile;   // save profile name (default: continue / newgame)
    std::string cli_window, cli_scale, cli_fps, cli_render_scale, cli_msaa;
    const std::vector<std::string> args = platform::utf8_args(argc, argv);
    const int nargs = static_cast<int>(args.size());
    for (int i = 1; i < nargs; ++i) {
        std::string a = args[static_cast<std::size_t>(i)];
        auto next = [&]() -> std::string { return i + 1 < nargs ? args[static_cast<std::size_t>(++i)] : ""; };
        if (a == "--root") opt.root = next();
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
    if (opt.root.empty()) opt.root = find_project_root(platform::executable_dir());
    if (opt.root.empty()) opt.root = find_project_root(to_utf8(fs::current_path()));
    if (opt.root.empty()) {
        std::fprintf(stderr, "cannot find the project folder (work/apk2/xapk). Use --root.\n");
        return 2;
    }
    // Inputs: the user's own XAPK pieces and data folder (read-only).
    const std::string xapk = opt.root + "/work/apk2/xapk";
    opt.lib_apk = xapk + "/config.arm64_v8a.apk";
    opt.base_apk = xapk + "/com.dena.a12021245.apk";
    opt.pack_apk = xapk + "/gk_asset_pack.apk";
    opt.lib_dir = opt.root + "/work/apk2/lib/arm64-v8a";
    opt.game_files = opt.root + "/com.dena.a12021245/files";
    // Save profiles: "continue" builds on the imported save; "newgame" hides it and starts the prologue.
    opt.save_dir = opt.root + "/runtime/save/" + (!profile.empty() ? profile : new_game ? "newgame" : "continue");
    if (opt.log_path.empty()) opt.log_path = opt.root + "/runtime/m72host.log";
    // Display settings (the in-window Display menu saves them; the command line overrides them).
    boot.settings_path = opt.root + "/runtime/settings.ini";
    boot.display = app::load_settings(boot.settings_path);
    boot.saved_display = boot.display;   // command-line overrides below are for this session only
    boot.default_background = platform::executable_dir() + "/assets/background.jpg";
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
    LOG_I("m72host 0.2 — stage %s", opt.stage.c_str());
    LOG_I("game files (read-only): %s", opt.game_files.c_str());
    LOG_I("save folder: %s", opt.save_dir.c_str());
    if (fresh) {
        std::error_code ec;
        fs::remove_all(from_utf8(opt.save_dir), ec);
        LOG_I("--fresh-save: save folder cleared");
    }
    fs::create_directories(from_utf8(opt.save_dir));
    const auto t0 = std::chrono::steady_clock::now();

    Runtime runtime(opt);
    if (!runtime.init() || !runtime.load_libraries()) return 1;
    jni::Jni::get().init(runtime.mem);
    app::patches::install(runtime);
    app::framerate::install(runtime);

    // File system, assets, Java side.
    const std::string pkg = "com.dena.a12021245";
    auto& v = vfs::instance();
    v.set_save_root(opt.save_dir);
    if (new_game) {
        v.hide_original_prefix("_xxx_");   // the save keys + the offline-start account snapshot (os_data)
        LOG_I("new game: imported save data hidden; the game will start from the prologue");
    }
    v.mount("/storage/emulated/0/Android/data/" + pkg + "/files", opt.game_files);
    v.mount("/sdcard/Android/data/" + pkg + "/files", opt.game_files);
    v.mount("/data/user/0/" + pkg, "");
    v.mount("/data/data/" + pkg, "");
    v.mount("/data/app/" + pkg, to_utf8(from_utf8(opt.base_apk).parent_path()));
    v.load_mtime_table(opt.game_files + "/hashcache");
    apk::assets().add_apk(opt.base_apk);
    apk::assets().add_apk(opt.pack_apk);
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
    if (code == 0 && opt.stage == "boot") code = app::run(runtime, boot);
    else runtime.print_stats();
    log_close();
    std::fflush(nullptr);
    // Game threads are still running inside the JIT; leave without running their destructors.
    std::_Exit(code);
}
