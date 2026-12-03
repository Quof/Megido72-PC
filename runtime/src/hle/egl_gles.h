#pragma once
// EGL + OpenGL ES 2.0 for the game. With a window: real GLES on the host (default framebuffer
// virtualized at the game resolution, scaled into the window). Headless: state-tracking stubs.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace m72::gles {

// Host-drawn images shown over the game (movie frames, the text box), placed in game coordinates.
// Set from any thread; drawn by eglSwapBuffers / present_now().
struct OverlayImage {
    std::shared_ptr<const std::vector<std::uint8_t>> rgba;   // w*h*4, top-left origin
    int w = 0, h = 0;
    std::uint64_t version = 0;              // change it whenever the pixels change
    float x = 0, y = 0, dw = 0, dh = 0;     // destination rectangle (game coordinates)
    bool backdrop = false;                  // first fill the whole game area with black
    bool screen = false;                    // x/y/dw/dh are window pixels (top-left), not game space
};
// (drawn in this order; kLayerMenuDialog: a question box over the Settings menu)
enum OverlayLayer { kLayerMovie = 0, kLayerMovieSkip, kLayerEditBox, kLayerToast, kLayerLauncher, kLayerMenu, kLayerMenuDialog,
                    kOverlayLayers };
void set_overlay(int layer, const OverlayImage& img);
void clear_overlay(int layer);
// Window background around the game: "black"/"" = none, otherwise an image file (PNG/JPG), drawn
// to fill the window. Decoded on the calling thread, uploaded on the next present.
bool set_background(const std::string& image_path);
// The same from pixels (RGBA rows, top first; null = black). Shared, not copied: keep them unchanged.
bool set_background_image(int w, int h, std::shared_ptr<const std::vector<std::uint8_t>> rgba);
// True on the thread that holds the game's GL context (real GL only).
bool on_gl_thread();
// Multisample anti-aliasing for the game's 3D render targets and the screen: 0 (off), 2, 4, 8.
// Clamped to what the GPU supports; takes effect at the next framebuffer bind.
void set_msaa(int samples);
// Called on the GL thread before each game frame is shown (frame pacing).
void set_frame_pacer(void (*fn)());
// GL thread only: show the last game frame plus overlays again (used while the game is held).
void present_now();
// Main thread, before the game has started (setup and save-select screens): show the window
// background, the frame and the overlays, without a game picture. Optionally saves the window as PNG.
void present_host(const std::string& capture_png = "");

// Widescreen: a backdrop (the previous frame's scene, blurred) under the game's 3D scenes, for what
// they leave empty beyond their modelled area. Allowed (widescreen) and wanted by the scene (the
// game patch: m72://widescreen-fill/1 or /0, the quest maps) - both are needed.
void set_void_fill(bool allowed);
void set_scene_fill(bool on);
// Widescreen: the bottom bands carried on past the column (the game patch: m72://widescreen-bands/
// "off" or "unit,xs,slope,land,foot_y,foot_alpha,foot_end_x,foot_end_y,panel_y,panel_alpha,
// panel_end_x,panel_end_y", UI units; alpha 0 = that band is not shown).
void set_bands(const std::string& args);
// Render resolution (the game's screen) and the virtual 720x1280 space overlays are placed in.
void set_game_resolution(int w, int h, int virtual_w, int virtual_h);
std::uint64_t frames_swapped();
std::uint64_t draws_last_frame();
std::uint64_t shader_count();
// Save the frame rendered on frame number `frame` as a PNG (real GL only).
void request_screenshot(std::uint64_t frame, const std::string& png_path);

}  // namespace m72::gles
