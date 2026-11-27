#pragma once
// The game's text box (Android: EditBoxActivity, an EditText shown over the game with the soft
// keyboard). Here: a host-drawn box at the same place, fed by the keyboard / IME through SDL text
// input. Enter or a click outside = OK, Esc = cancel, Ctrl+V = paste, controller B = OK.
#include <string>

#include "platform/window.h"

namespace m72::ui::editbox {

// From the game (MyNativeActivity.ShowEditBox): box in screen pixels, initial text, font asset,
// font size in pixels (<= 0: fit the box), keyboard type ("normal", "num", ...), max characters.
void open(int x, int y, int w, int h, const std::string& text, const std::string& font, int font_px,
          const std::string& kind, int max_chars);
bool is_open();
std::string text();             // the box's final text once closed (GetEditBoxText)

// Main thread: start/stop SDL text input, caret blink, redraw.
void tick();
// Input while open (main thread).
void on_text(const std::string& utf8);
void on_composition(const std::string& utf8);
void on_edit_key(window::EditKey key);
void on_touch(int action, float gx, float gy);
void on_back();

}  // namespace m72::ui::editbox
