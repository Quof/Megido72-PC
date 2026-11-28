// Host implementations of the Java methods/fields the game reaches through JNI.
// Values mirror what the explorer validated (explorer/hle_android.py).
#include "hle/java_android.h"

#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_error.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include "core/log.h"
#include "hle/android_ndk.h"
#include "hle/apk.h"
#include "hle/egl_gles.h"
#include "hle/jni.h"
#include "media/movie.h"
#include "app/android_app.h"
#include "hle/vfs.h"
#include "platform/platform.h"
#include "ui/edit_box.h"
#include "ui/toast.h"

#include <filesystem>
#include <fstream>

namespace m72::java {

using jni::make_object;
using jni::make_string;
using jni::Object;
using jni::Ref;
using jni::register_java;
using jni::Value;

namespace {
AppInfo g_app;
const char* kAct = "local/mediav/MyNativeActivity";
const char* kStorage = "local/mediav/Storage";
const char* kCtx = "android/content/Context";
const char* kPm = "android/content/pm/PackageManager";

std::string ext_files() { return "/storage/emulated/0/Android/data/" + g_app.package + "/files"; }
std::string int_files() { return "/data/user/0/" + g_app.package + "/files"; }

Value S(const std::string& s) { return Value::O(make_string(s)); }
std::string arg_str(const std::vector<Value>& a, std::size_t i) {
    return i < a.size() && a[i].obj ? a[i].obj->str : std::string();
}

Ref file_obj(const std::string& path) {
    auto f = make_object("java/io/File");
    f->str = path;
    return f;
}

Ref app_info_obj() {
    static Ref ai;
    if (!ai) {
        ai = make_object("android/content/pm/ApplicationInfo");
        ai->fields["sourceDir"] = S(g_app.apk_guest_path);
        ai->fields["publicSourceDir"] = S(g_app.apk_guest_path);
        ai->fields["packageName"] = S(g_app.package);
        ai->fields["nativeLibraryDir"] = S("/data/app/" + g_app.package + "/lib/arm64");
        ai->fields["dataDir"] = S("/data/user/0/" + g_app.package);
        ai->fields["flags"] = Value::I(0);
    }
    return ai;
}

const std::vector<std::uint8_t>& signing_cert() {
    static std::vector<std::uint8_t> der;
    static std::once_flag once;
    std::call_once(once, [] {
        der = apk::signing_certificate(g_app.base_apk_host);
        LOG_I("signing certificate: %zu bytes (from the user's APK)", der.size());
    });
    return der;
}

// ---- Text2Bitmap2 (stb_truetype port of the Java Paint/Canvas logic) --------------------------
struct Font {
    std::vector<std::uint8_t> data;
    stbtt_fontinfo info{};
    int ascent = 0, descent = 0, line_gap = 0;
    bool ok = false;
};
std::mutex g_font_mu;
std::unordered_map<std::string, std::unique_ptr<Font>> g_fonts;
std::string g_ui_font_path;
std::unique_ptr<Font> g_ui_font;

Font* ui_font_locked() {
    if (!g_ui_font && !g_ui_font_path.empty()) {
        g_ui_font = std::make_unique<Font>();
        if (std::FILE* fp = platform::fopen_utf8(g_ui_font_path, "rb")) {
            std::uint8_t buf[65536];
            for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, fp)) > 0;) g_ui_font->data.insert(g_ui_font->data.end(), buf, buf + n);
            std::fclose(fp);
        }
        Font& f = *g_ui_font;
        f.ok = !f.data.empty() && stbtt_InitFont(&f.info, f.data.data(), stbtt_GetFontOffsetForIndex(f.data.data(), 0));
        if (f.ok) stbtt_GetFontVMetrics(&f.info, &f.ascent, &f.descent, &f.line_gap);
        LOG_I("UI font %s: %s", g_ui_font_path.c_str(), f.ok ? "loaded" : "FAILED");
    }
    return g_ui_font && g_ui_font->ok ? g_ui_font.get() : nullptr;
}

Font* font(const std::string& asset) {
    std::lock_guard lk(g_font_mu);
    if (asset == kUiFont || apk::assets().size() == 0) return ui_font_locked();   // ours, or no game APK yet
    auto& f = g_fonts[asset];
    if (!f) {
        f = std::make_unique<Font>();
        f->data = apk::assets().read(asset.empty() ? "FOT-SkipStd-B.otf" : asset);
        if (f->data.empty()) f->data = apk::assets().read("FOT-SkipStd-B.otf");
        f->ok = !f->data.empty() && stbtt_InitFont(&f->info, f->data.data(), stbtt_GetFontOffsetForIndex(f->data.data(), 0));
        if (f->ok) stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->line_gap);
        LOG_I("font %s: %s", asset.c_str(), f->ok ? "loaded" : "FAILED");
    }
    return f->ok ? f.get() : ui_font_locked();
}

std::vector<std::uint32_t> utf8_codepoints(const std::string& s) {
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<std::uint8_t>(s[i]);
        std::uint32_t cp;
        int n;
        if (b < 0x80) { cp = b; n = 1; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; n = 2; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; n = 3; }
        else { cp = b & 0x07; n = 4; }
        for (int k = 1; k < n && i + static_cast<std::size_t>(k) < s.size(); ++k)
            cp = (cp << 6) | (static_cast<std::uint8_t>(s[i + static_cast<std::size_t>(k)]) & 0x3F);
        out.push_back(cp);
        i += static_cast<std::size_t>(n);
    }
    return out;
}

// Java: iterate textSize until (int)(|ascent|+|descent|+0.5) == px.
struct Metrics { float scale, ascent, descent; int height; };
Metrics metrics_for(Font* f, int px) {
    float size = static_cast<float>(px);
    Metrics m{};
    for (int it = 0; it < 16; ++it) {
        m.scale = stbtt_ScaleForMappingEmToPixels(&f->info, size);
        m.ascent = static_cast<float>(f->ascent) * m.scale;
        m.descent = static_cast<float>(-f->descent) * m.scale;
        m.height = static_cast<int>(std::fabs(m.ascent) + std::fabs(m.descent) + 0.5f);
        if (m.height == px || m.height == 0) break;
        size *= static_cast<float>(px) / static_cast<float>(m.height);
    }
    return m;
}

float measure(Font* f, const Metrics& m, const std::vector<std::uint32_t>& cps) {
    float x = 0;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&f->info, static_cast<int>(cps[i]), &adv, &lsb);
        x += static_cast<float>(adv) * m.scale;
        if (i + 1 < cps.size())
            x += static_cast<float>(stbtt_GetCodepointKernAdvance(&f->info, static_cast<int>(cps[i]), static_cast<int>(cps[i + 1]))) * m.scale;
    }
    return x;
}

Value char2bitmap(Object*, std::vector<Value>& a) {
    const std::string text = arg_str(a, 0);
    const int px = a.size() > 1 ? static_cast<int>(a[1].i) : 16;
    static const bool trace = std::getenv("M72_TEXT_TRACE") != nullptr;
    if (trace) LOG_I("Char2Bitmap px=%d font=%s \"%s\"", px, arg_str(a, 2).c_str(), text.c_str());
    Font* f = font(arg_str(a, 2));
    if (!f || px <= 0) return {};
    const Metrics m = metrics_for(f, px);
    const auto cps = utf8_codepoints(text);
    const int w = static_cast<int>(measure(f, m, cps) + 0.5f);
    if (w == 0 || m.height == 0) return {};
    auto bmp = std::make_shared<ndk::Bitmap>();
    bmp->width = w;
    bmp->height = m.height;
    bmp->format = 8;   // ALPHA_8
    bmp->bpp = 1;
    bmp->pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(m.height), 0);
    const float baseline = static_cast<float>(m.height) - m.descent;
    float x = 0;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        const int cp = static_cast<int>(cps[i]);
        int adv, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
        const float fx = x - std::floor(x);
        stbtt_GetCodepointBitmapBoxSubpixel(&f->info, cp, m.scale, m.scale, fx, 0, &x0, &y0, &x1, &y1);
        const int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            std::vector<std::uint8_t> g(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh));
            stbtt_MakeCodepointBitmapSubpixel(&f->info, g.data(), gw, gh, gw, m.scale, m.scale, fx, 0, cp);
            const int ox = static_cast<int>(std::floor(x)) + x0, oy = static_cast<int>(baseline) + y0;
            for (int yy = 0; yy < gh; ++yy)
                for (int xx = 0; xx < gw; ++xx) {
                    const int X = ox + xx, Y = oy + yy;
                    if (X < 0 || Y < 0 || X >= w || Y >= m.height) continue;
                    auto& dst = bmp->pixels[static_cast<std::size_t>(Y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(X)];
                    dst = std::max(dst, g[static_cast<std::size_t>(yy) * static_cast<std::size_t>(gw) + static_cast<std::size_t>(xx)]);
                }
        }
        x += static_cast<float>(adv) * m.scale;
        if (i + 1 < cps.size()) x += static_cast<float>(stbtt_GetCodepointKernAdvance(&f->info, cp, static_cast<int>(cps[i + 1]))) * m.scale;
    }
    auto obj = make_object("android/graphics/Bitmap");
    obj->host = bmp;
    return Value::O(obj);
}

}  // namespace

void set_ui_font(const std::string& host_path) {
    std::lock_guard lk(g_font_mu);
    g_ui_font_path = host_path;
    g_ui_font.reset();
}

bool have_font() { return font(kUiFont) != nullptr || apk::assets().size() > 0; }

std::vector<std::uint32_t> utf8_decode(const std::string& s) { return utf8_codepoints(s); }

std::string utf8_encode(const std::vector<std::uint32_t>& cps) {
    std::string out;
    for (std::uint32_t c : cps) {
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::vector<float> draw_text(std::vector<std::uint8_t>& rgba, int w, int h, float x, float top, int px,
                             const std::string& font_asset, const std::vector<std::uint32_t>& cps,
                             std::uint32_t rgb) {
    std::vector<float> stops;
    stops.reserve(cps.size() + 1);
    Font* f = font(font_asset);
    if (!f || px <= 0) {
        stops.assign(cps.size() + 1, x);
        return stops;
    }
    // The UI font has no kanji: those come from the game's font when it is loaded.
    Font* alt = font_asset == kUiFont && apk::assets().size() > 0 ? font("") : nullptr;
    if (alt == f) alt = nullptr;
    const Metrics m = metrics_for(f, px);
    const Metrics ma = alt ? metrics_for(alt, px) : m;
    const float baseline = top + static_cast<float>(m.height) - m.descent;
    const float cr = static_cast<float>((rgb >> 16) & 0xFF), cg = static_cast<float>((rgb >> 8) & 0xFF),
                cb = static_cast<float>(rgb & 0xFF);
    for (std::size_t i = 0; i < cps.size(); ++i) {
        stops.push_back(x);
        const int cp = static_cast<int>(cps[i]);
        Font* gf = f;
        const Metrics* gm = &m;
        if (alt && stbtt_FindGlyphIndex(&f->info, cp) == 0 && stbtt_FindGlyphIndex(&alt->info, cp) != 0) {
            gf = alt;
            gm = &ma;
        }
        int adv, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&gf->info, cp, &adv, &lsb);
        const float fx = x - std::floor(x);
        stbtt_GetCodepointBitmapBoxSubpixel(&gf->info, cp, gm->scale, gm->scale, fx, 0, &x0, &y0, &x1, &y1);
        const int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            std::vector<std::uint8_t> g(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh));
            stbtt_MakeCodepointBitmapSubpixel(&gf->info, g.data(), gw, gh, gw, gm->scale, gm->scale, fx, 0, cp);
            const int ox = static_cast<int>(std::floor(x)) + x0, oy = static_cast<int>(baseline) + y0;
            for (int yy = 0; yy < gh; ++yy)
                for (int xx = 0; xx < gw; ++xx) {
                    const int X = ox + xx, Y = oy + yy;
                    if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
                    const float a = g[static_cast<std::size_t>(yy) * static_cast<std::size_t>(gw) + static_cast<std::size_t>(xx)] / 255.0f;
                    if (a <= 0) continue;
                    std::uint8_t* d = &rgba[(static_cast<std::size_t>(Y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(X)) * 4];
                    d[0] = static_cast<std::uint8_t>(d[0] + (cr - d[0]) * a);
                    d[1] = static_cast<std::uint8_t>(d[1] + (cg - d[1]) * a);
                    d[2] = static_cast<std::uint8_t>(d[2] + (cb - d[2]) * a);
                    d[3] = 255;
                }
        }
        x += static_cast<float>(adv) * gm->scale;
        if (i + 1 < cps.size() && gf == f)
            x += static_cast<float>(stbtt_GetCodepointKernAdvance(&f->info, cp, static_cast<int>(cps[i + 1]))) * m.scale;
    }
    stops.push_back(x);
    return stops;
}

namespace {
// SharedPreferences: "key\tvalue" lines (tabs/newlines escaped) in the save area.
std::mutex g_prefs_mu;
std::unordered_map<std::string, std::string> g_prefs;
bool g_prefs_loaded = false;
std::string prefs_path() { return vfs::instance().resolve("/data/user/0/com.dena.a12021245/shared_prefs/m72_prefs.txt", true); }
std::string esc(const std::string& s, bool back) {
    std::string o;
    if (!back) {
        for (char ch : s) o += ch == '\\' ? "\\\\" : ch == '\t' ? "\\t" : ch == '\n' ? "\\n" : std::string(1, ch);
    } else {
        for (std::size_t i = 0; i < s.size(); ++i)
            if (s[i] == '\\' && i + 1 < s.size()) {
                const char n = s[++i];
                o += n == 't' ? '\t' : n == 'n' ? '\n' : n;
            } else o += s[i];
    }
    return o;
}
void prefs_load() {
    if (g_prefs_loaded) return;
    g_prefs_loaded = true;
    std::ifstream in(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(prefs_path().data()), prefs_path().size())));
    for (std::string line; std::getline(in, line);) {
        const auto t = line.find('\t');
        if (t != std::string::npos) g_prefs[esc(line.substr(0, t), true)] = esc(line.substr(t + 1), true);
    }
}
void prefs_store() {
    std::ofstream out(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(prefs_path().data()), prefs_path().size())));
    for (auto& [k, v] : g_prefs) out << esc(k, false) << '\t' << esc(v, false) << '\n';
}
std::string prefs_get(const std::string& k) {
    std::lock_guard lk(g_prefs_mu);
    prefs_load();
    auto it = g_prefs.find(k);
    return it == g_prefs.end() ? std::string() : it->second;
}
void prefs_set(const std::string& k, const std::string& v, bool del) {
    std::lock_guard lk(g_prefs_mu);
    prefs_load();
    if (del) g_prefs.erase(k);
    else g_prefs[k] = v;
    prefs_store();
}
void prefs_clear() {
    std::lock_guard lk(g_prefs_mu);
    g_prefs.clear();
    g_prefs_loaded = true;
    prefs_store();
}

Value char2bitmap_w(Object*, std::vector<Value>& a) {
    Font* f = font(arg_str(a, 2));
    const int px = a.size() > 1 ? static_cast<int>(a[1].i) : 16;
    if (!f || px <= 0) return Value::I(0);
    const Metrics m = metrics_for(f, px);
    return Value::I(static_cast<std::int64_t>(measure(f, m, utf8_codepoints(arg_str(a, 0))) + 0.5f));
}
}  // namespace

void install(const AppInfo& info) {
    g_app = info;
    const std::string act = kAct, st = kStorage, ctx = kCtx, pm = kPm;

    // ---- local.mediav.MyNativeActivity (static helpers) ----
    register_java(act + ".GetAPKPath", [](Object*, auto&) { return S(g_app.apk_guest_path); });
    register_java(act + ".GetAssetManager", [](Object*, auto&) {
        static Ref am = make_object("android/content/res/AssetManager");
        return Value::O(am);
    });
    register_java(act + ".GetAssetOffset", [](Object*, std::vector<Value>& a) {
        const auto* e = apk::assets().find(arg_str(a, 0));
        return Value::I(e && e->stored() && e->apk_path == g_app.base_apk_host ? static_cast<std::int64_t>(e->data_offset) : 0);
    });
    register_java(act + ".getDeviceModel", [](Object*, auto&) { return S("m72port-PC"); });
    register_java(act + ".GetBatteryLevel", [](Object*, auto&) { return Value::I(100); });
    register_java(act + ".GetBootTime", [](Object*, auto&) {
        using namespace std::chrono;
        return Value::I(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    });
    register_java(act + ".GetNetworkType", [](Object*, auto&) { return Value::I(1); });
    register_java(act + ".IsOtherAudioPlaying", [](Object*, auto&) { return Value::I(0); });
    register_java(act + ".getMyVersion", [](Object*, auto&) { return S(g_app.version_name); });
    register_java(act + ".getMyVersionCode", [](Object*, auto&) { return S(std::to_string(g_app.version_code)); });
    // Web views (help pages, terms): logged for now.
    for (const char* n : {"ShowWebView", "OpenWebViewPopup", "OpenHTMLWebViewPopup"})
        register_java(act + "." + n, [n](Object*, std::vector<Value>& a) {
            std::string args;
            for (std::size_t i = 0; i < a.size(); ++i)
                args += (i ? ", " : "") + (a[i].obj ? "\"" + a[i].obj->str.substr(0, 300) + "\"" : std::to_string(a[i].i));
            LOG_W("web view %s(%s) - not implemented yet", n, args.c_str());
            return Value{};
        });
    // ---- app control, toasts
    register_java(act + ".appclose", [](Object*, auto&) { app::request_quit(); return Value{}; });
    register_java(act + ".appcloseconfirm", [](Object*, auto&) { app::request_quit_confirm(); return Value{}; });
    register_java(act + ".appsleep", [](Object*, auto&) { app::request_minimize(); return Value{}; });
    register_java(act + ".LocalNotifShow", [](Object*, std::vector<Value>& a) {
        ui::toast::show(arg_str(a, 0), a.size() > 1 ? static_cast<int>(a[1].i) : 3);
        return Value{};
    });
    register_java(act + ".getDeviceOSVer", [](Object*, auto&) { return S("9"); });
    register_java(act + ".getProxyHost", [](Object*, auto&) { return S(""); });
    // Phone-only or online-only services: nothing to do on a PC (push notifications, vibration,
    // Google Play Games, analytics/ads SDKs, Bluetooth multiplayer, store review, walkthrough button,
    // screen-always-on).
    for (const char* n : {"SetScreenAlwaysON", "KouryakuButtonShow", "Vibrate", "LocalNotifAdd", "LocalNotifDel",
                          "gcSendScore", "gcShowAchievementUI", "gcShowScoresUI", "gcSignIn", "gcSignOut", "gcState",
                          "gcStepAchievement", "gcUnlockAchievement", "adjustsdk_sendevent", "adjustsdk_sendkakin",
                          "adjustsdk_setplayerid", "smartbeat_setuserid", "sakashoad_init", "openAppReview", "getProxyPort",
                          "p2pEnableBT", "p2pFinish", "p2pGetBTState", "p2pGetConnectedPeers", "p2pGetFoundPeers",
                          "p2pInvite", "p2pReceive", "p2pSend", "p2pSetBrowser", "p2pSetSearchable", "p2pSetup"})
        register_java(act + "." + n, [](Object*, auto&) { return Value::I(0); });

    // ---- SharedPreferences (file-backed in the save area)
    register_java("local/mediav/SharedPref.Get", [](Object*, std::vector<Value>& a) { return S(prefs_get(arg_str(a, 1))); });
    register_java("local/mediav/SharedPref.Save", [](Object*, std::vector<Value>& a) {
        prefs_set(arg_str(a, 1), arg_str(a, 2), false);
        return Value{};
    });
    register_java("local/mediav/SharedPref.Del", [](Object*, std::vector<Value>& a) {
        prefs_set(arg_str(a, 1), "", true);
        return Value{};
    });
    register_java("local/mediav/SharedPref.DelAll", [](Object*, auto&) {
        prefs_clear();
        return Value{};
    });
    register_java(st + ".GetFreeSpace", [](Object*, auto&) {
        std::error_code ec;
        const auto sp = std::filesystem::space(".", ec);
        return Value::I(ec ? (64ll << 30) : static_cast<std::int64_t>(sp.available));
    });

    // The game's crash reporter (Crittercism): its error reports end up in our log.
    register_java(act + ".crittercism_sendError", [](Object*, std::vector<Value>& a) {
        LOG_E("game error report: %s | %s | %s", arg_str(a, 0).c_str(), arg_str(a, 1).c_str(), arg_str(a, 2).c_str());
        return Value{};
    });
    // Links open in the PC's browser. "m72://shot/NAME" (debug scripts) saves a screenshot instead.
    register_java(act + ".openURL", [](Object*, std::vector<Value>& a) {
        const std::string url = arg_str(a, 0);
        if (url.rfind("m72://shot/", 0) == 0) {
            gles::request_screenshot(gles::frames_swapped() + 1, "shots/" + url.substr(11) + ".png");
        } else if (url.rfind("m72://tap/", 0) == 0) {   // debug scripts: tap at design coordinates X/Y
            float x = 0, y = 0;
            if (std::sscanf(url.c_str() + 10, "%f/%f", &x, &y) == 2) {
                const float sx = ndk::screen_per_design(), sy = sx;
                std::thread([x, y, sx, sy] {
                    ndk::push_input({2, 0, x * sx, y * sy, 0});
                    std::this_thread::sleep_for(std::chrono::milliseconds(120));
                    ndk::push_input({2, 1, x * sx, y * sy, 0});
                }).detach();
                LOG_I("debug tap at (%.0f, %.0f)", x, y);
            }
        } else if (url.rfind("m72://widescreen-bands/", 0) == 0) {   // the game patch: the bottom bands' shoulders
            gles::set_bands(url.substr(23));
        } else if (url.rfind("m72://widescreen-fill/", 0) == 0) {   // the game patch: a backdrop under this scene
            gles::set_scene_fill(url.size() > 22 && url[22] == '1');
        } else if (std::getenv("M72_NO_URL")) {
            LOG_I("openURL %s (not opened: M72_NO_URL)", url.c_str());
        } else {
            LOG_I("openURL %s", url.c_str());
            if (!SDL_OpenURL(url.c_str())) LOG_W("could not open %s: %s", url.c_str(), SDL_GetError());
        }
        return Value{};
    });
    for (const char* n : {"GetPickerText", "GetTextBoxText", "WebViewPopupGetURL", "getAppOpenUrlQuery"})
        register_java(act + "." + n, [](Object*, auto&) { return S(""); });

    // ---- text box (EditBoxActivity) ----
    register_java(act + ".ShowEditBox", [](Object*, std::vector<Value>& a) {
        auto I = [&](std::size_t i) { return i < a.size() ? static_cast<int>(a[i].i) : 0; };
        const float k = 1.0f / ndk::screen_per_design();   // screen -> design space
        auto S = [&](std::size_t i) { return static_cast<int>(static_cast<float>(I(i)) * k + 0.5f); };
        ui::editbox::open(S(0), S(1), S(2), S(3), arg_str(a, 4), arg_str(a, 5), I(6) > 0 ? S(6) : I(6), arg_str(a, 8), I(9));
        return Value{};
    });
    register_java(act + ".IsOpenEditBox", [](Object*, auto&) { return Value::I(ui::editbox::is_open() ? 1 : 0); });
    register_java(act + ".GetEditBoxText", [](Object*, auto&) { return S(ui::editbox::text()); });

    // ---- movies (MoviePlayer -> MediaPlayerActivity) ----
    const std::string mp = "local/mediav/MoviePlayer";
    register_java(mp + ".SetMovie", [](Object*, std::vector<Value>& a) {
        if (!arg_str(a, 1).empty()) LOG_W("movie subtitles are not shown yet");
        media::set_movie(arg_str(a, 0), 0, 0, a.size() > 4 ? a[4].i != 0 : true);
        return Value{};
    });
    register_java(mp + ".SetMovieDB", [](Object*, std::vector<Value>& a) {
        media::set_movie(arg_str(a, 0), a.size() > 3 ? static_cast<std::uint64_t>(a[3].i) : 0,
                         a.size() > 4 ? static_cast<std::uint64_t>(a[4].i) : 0, true);
        return Value{};
    });
    register_java(mp + ".SetVolume", [](Object*, std::vector<Value>& a) {
        media::set_volume(a.empty() ? 1.0f : static_cast<float>(a[0].d));
        return Value{};
    });
    register_java(mp + ".Play", [](Object*, auto&) {
        media::play();
        return Value{};
    });
    register_java(mp + ".IsPlaying", [](Object*, auto&) { return Value::I(0); });
    register_java(mp + ".GetCurrentTime", [](Object*, auto&) { return Value::I(-1); });
    register_java(mp + ".Show", [](Object*, auto&) { return Value{}; });
    register_java(mp + ".Stop", [](Object*, auto&) { return Value{}; });

    // ---- local.mediav.Storage ----
    register_java(st + ".GetInternalFilesDirPath", [](Object*, auto&) { return S(int_files()); });
    register_java(st + ".GetExternalFilesDirPath", [](Object*, auto&) { return S(ext_files()); });
    register_java(st + ".GetObbFilesDirPath", [](Object*, auto&) { return S("/storage/emulated/0/Android/obb/" + g_app.package); });
    register_java(st + ".GetObbMainFileName", [](Object*, auto&) {
        return S("main." + std::to_string(g_app.version_code) + "." + g_app.package + ".obb");
    });
    register_java(st + ".GetObbPatchFileName", [](Object*, auto&) {
        return S("patch." + std::to_string(g_app.version_code) + "." + g_app.package + ".obb");
    });
    register_java(st + ".GetPackageName", [](Object*, auto&) { return S(g_app.package); });
    register_java(st + ".Initialize", [](Object*, auto&) { return Value::I(1); });
    register_java(st + ".GetAssetManager", [](Object*, auto&) {
        static Ref am = make_object("android/content/res/AssetManager");
        return Value::O(am);
    });

    // ---- android.content.Context ----
    register_java(ctx + ".getPackageName", [](Object*, auto&) { return S(g_app.package); });
    register_java(ctx + ".getFilesDir", [](Object*, auto&) { return Value::O(file_obj(int_files())); });
    register_java(ctx + ".getExternalFilesDir", [](Object*, auto&) { return Value::O(file_obj(ext_files())); });
    register_java(ctx + ".getCacheDir", [](Object*, auto&) { return Value::O(file_obj("/data/user/0/" + g_app.package + "/cache")); });
    register_java(ctx + ".getClassLoader", [](Object*, auto&) {
        static Ref cl = make_object("java/lang/ClassLoader");
        return Value::O(cl);
    });
    register_java(ctx + ".getPackageManager", [](Object*, auto&) {
        static Ref p = make_object("android/content/pm/PackageManager");
        return Value::O(p);
    });
    register_java(ctx + ".getApplicationInfo", [](Object*, auto&) { return Value::O(app_info_obj()); });
    register_java("java/lang/ClassLoader.loadClass", [](Object*, std::vector<Value>& a) {
        std::string n = arg_str(a, 0);
        for (auto& ch : n)
            if (ch == '.') ch = '/';
        return Value::O(jni::class_object(n));
    });
    register_java("java/io/File.getAbsolutePath", [](Object* self, auto&) { return S(self ? self->str : ""); });
    register_java("java/io/File.getPath", [](Object* self, auto&) { return S(self ? self->str : ""); });
    register_java("java/lang/Object.toString", [](Object* self, auto&) { return S(self ? self->str : "null"); });

    // ---- PackageManager: answer like an unmodified install of the genuine APK ----
    const std::string nnf = "android/content/pm/PackageManager$NameNotFoundException";
    register_java(pm + ".getApplicationInfo", [nnf](Object*, std::vector<Value>& a) -> Value {
        if (arg_str(a, 0) != g_app.package) throw jni::Throw{nnf, arg_str(a, 0)};   // root/cheat apps: not installed
        return Value::O(app_info_obj());
    });
    register_java(pm + ".getPackageInfo", [nnf](Object*, std::vector<Value>& a) -> Value {
        if (arg_str(a, 0) != g_app.package) throw jni::Throw{nnf, arg_str(a, 0)};
        auto pi = make_object("android/content/pm/PackageInfo");
        pi->fields["packageName"] = S(g_app.package);
        pi->fields["versionName"] = S(g_app.version_name);
        pi->fields["versionCode"] = Value::I(g_app.version_code);
        auto sig = make_object("android/content/pm/Signature");
        sig->bytes = signing_cert();
        auto sigs = make_object("[Landroid/content/pm/Signature;");
        sigs->elems.push_back(sig);
        pi->fields["signatures"] = Value::O(sigs);
        pi->fields["applicationInfo"] = Value::O(app_info_obj());
        return Value::O(pi);
    });
    register_java(pm + ".getInstallerPackageName", [](Object*, auto&) { return S("com.android.vending"); });
    register_java("android/content/pm/Signature.toByteArray", [](Object* self, auto&) {
        auto arr = make_object("[B");
        if (self) arr->bytes = self->bytes;
        return Value::O(arr);
    });
    register_java("android/content/pm/Signature.hashCode", [](Object* self, auto&) {
        std::int32_t h = 0;   // java.util.Arrays.hashCode(byte[])
        if (self)
            for (std::uint8_t b : self->bytes) h = 31 * h + static_cast<std::int8_t>(b);
        return Value::I(h);
    });
    register_java("android/os/Debug.isDebuggerConnected", [](Object*, auto&) { return Value::I(0); });

    // ---- android.os.Build: identifies the port honestly, without emulator/root markers ----
    const std::pair<const char*, const char*> build[] = {
        {"FINGERPRINT", "m72port/pc/pc:9/PQ3A.190801.002/2011:user/release-keys"}, {"MODEL", "m72port-PC"},
        {"MANUFACTURER", "m72port"}, {"BRAND", "m72port"}, {"DEVICE", "pc"}, {"PRODUCT", "pc"}, {"HARDWARE", "pc"},
        {"BOARD", "pc"}, {"TAGS", "release-keys"}, {"TYPE", "user"}, {"HOST", "m72port"}};
    for (auto& [k, v] : build) jni::register_static_field("android/os/Build", k, S(v));
    jni::register_static_field("android/os/Build$VERSION", "SDK_INT", Value::I(28));
    jni::register_static_field("android/os/Build$VERSION", "RELEASE", S("9"));

    // ---- text rendering ----
    register_java("local/mediav/Text2Bitmap2.Char2Bitmap", char2bitmap);
    register_java("local/mediav/Text2Bitmap2.Char2BitmapW", char2bitmap_w);
}

}  // namespace m72::java
