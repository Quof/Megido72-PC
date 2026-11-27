#pragma once
// Frame rate. The engine (libgk) paces itself: android_main sleeps each frame to its target FPS when
// the target is 60 or less, and leaves pacing to the display otherwise. Game time is measured per
// frame, unless the "fixed frame rate" flag is set (then every frame counts as 1/target s).
//
// The game asks for 30. Here the engine's SetTargetFPS/SetFPS (called through libgk's PLT) are hooked
// so the player's choice wins - 30 (original), 60, 120, or the display's refresh rate - always with
// measured time, so the game runs at the right speed even when a frame is late. Above 60 the runtime
// paces frames itself (precise sleep in eglSwapBuffers); "display" uses vsync.
namespace m72 {
class Runtime;
}

namespace m72::app::framerate {

bool install(Runtime& r);       // after the libraries are loaded and relocated
void set_target(int fps);       // 30, 60, 120, or 0 = the display's refresh rate (vsync)
void set_display_refresh(int hz);
int target();
void pace();                    // GL thread, once per frame before the swap

}  // namespace m72::app::framerate
