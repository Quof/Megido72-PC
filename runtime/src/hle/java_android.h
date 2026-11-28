#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace m72::java {

// Text with the game's own fonts (stb_truetype), for host-drawn UI such as the text box.
// Draws `cps` into an RGBA image (top-left origin) at (x, top) with height `px` and colour 0xRRGGBB.
// Returns the caret positions: x before each codepoint, then the end (size = cps.size() + 1).
std::vector<float> draw_text(std::vector<std::uint8_t>& rgba, int w, int h, float x, float top, int px,
                             const std::string& font_asset, const std::vector<std::uint32_t>& cps,
                             std::uint32_t rgb);
// The program's own UI font (assets/ui_font.ttf: M PLUS 1p, Latin + kana + symbols), for the
// launcher, dialogs and Settings menu: pass kUiFont as font_asset. Characters it lacks come from the
// game's font once the game's APK is loaded. Before that, every font request falls back to it.
inline constexpr char kUiFont[] = "ui";
void set_ui_font(const std::string& host_path);
bool have_font();   // true when text can be drawn (the UI font or the game's)
std::vector<std::uint32_t> utf8_decode(const std::string& s);
std::string utf8_encode(const std::vector<std::uint32_t>& cps);

struct AppInfo {
    std::string package = "com.dena.a12021245";
    std::string version_name = "2.0.1";
    int version_code = 2011;
    std::string base_apk_host;      // host path of the user's base APK
    std::string apk_guest_path;     // what GetAPKPath() reports (mounted to the base APK's folder)
};

// Registers the host implementations of the Java methods the game calls (MyNativeActivity, Storage,
// Context, PackageManager, Build, Text2Bitmap2, ...).
void install(const AppInfo& info);

}  // namespace m72::java
