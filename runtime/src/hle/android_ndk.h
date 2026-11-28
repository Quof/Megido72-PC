#pragma once
// Android NDK pieces shared between HLE modules and the app driver.
#include <cstdint>
#include <vector>

#include "core/guest_memory.h"

namespace m72::ndk {

// android.graphics.Bitmap payload (host side of a Java Bitmap object).
struct Bitmap {
    int width = 0, height = 0;
    int format = 1;            // AndroidBitmapFormat: 1 RGBA_8888, 8 A_8
    int bpp = 4;
    std::vector<std::uint8_t> pixels;
    gaddr locked = 0;          // guest copy while locked
};

// Touch / key events delivered through AInputQueue.
struct InputEvent {
    int type = 2;              // 1 key, 2 motion
    int action = 0;            // motion: 0 down, 1 up, 2 move; key: 0 down, 1 up
    float x = 0, y = 0;
    int keycode = 0;
};

gaddr input_queue_ptr();
gaddr native_window_ptr();
void push_input(const InputEvent& e);     // thread-safe; wakes loopers
void set_screen_size(int w, int h);
int screen_width();
int screen_height();
// The host's game coordinates (design space): 720x1280, or W x 1280 in widescreen. Screen pixels =
// design * screen_height() / 1280 on both axes.
void set_design_size(int w, int h);
int design_width();
int design_height();
float screen_per_design();

}  // namespace m72::ndk
