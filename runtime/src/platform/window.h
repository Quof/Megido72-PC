#pragma once
// Game window + OpenGL ES context (SDL3; same code on Windows and Linux).
// The window and context are created on the main thread; the game's render thread makes the context
// current when it calls eglMakeCurrent and presents from eglSwapBuffers.
#include <functional>
#include <string>
#include <vector>

namespace m72::window {

struct Rect { float x, y, w, h; };

// Editing keys delivered while text input is active (see start_text_input).
enum EditKey { kEditEnter = 1, kEditCancel, kEditBackspace, kEditDelete, kEditLeft, kEditRight, kEditHome, kEditEnd };

struct WindowOptions {
    int width = 1920, height = 1080;   // pixels; shrunk to fit the screen if needed
    bool fullscreen = false;
    bool native_scale = false;         // game at its own size (1:1 pixels) when it fits, else fit
    bool background = false;           // testing: open behind other windows without taking focus
};
// Create the window (main thread). game_w/h: the size the game renders at (portrait); it is framed
// inside the (landscape) window.
bool create(int game_w, int game_h, const char* title, const WindowOptions& o);
// Changes the game's size (its aspect ratio: widescreen makes it landscape) before the game starts.
void set_game_size(int game_w, int game_h);
bool available();
void destroy();

// GL context (created together with the window).
bool make_current(bool on);              // render thread
void swap();                             // render thread
void set_swap_interval(int interval);    // render thread: 1 = vsync, 0 = off
int refresh_rate();                      // the window's display, Hz (0 = unknown)
void* gl_proc(const char* name);         // after make_current(true)
const char* context_description();

// Where the game image goes inside the window, in drawable pixels / in window coordinates.
Rect letterbox_pixels();
Rect letterbox_window();
void drawable_size(int* w, int* h);

// Display options (main thread).
void set_window_size(int w, int h);   // pixels; leaves fullscreen
void set_fullscreen(bool on);
bool fullscreen();
void set_native_scale(bool on);
void minimize();
bool native_scale();

// Input/events (main thread). Callbacks receive game-space coordinates.
struct Handlers {
    std::function<void(int action, float x, float y)> touch;     // 0 down, 1 up, 2 move
    std::function<void(int keycode, bool down)> key;             // Android keycodes
    std::function<void()> quit;
    // While text input is active: committed text (typing, IME commit, Ctrl+V paste), the IME's
    // in-progress composition ("" when none), and editing keys.
    std::function<void(const std::string& utf8)> text;
    std::function<void(const std::string& utf8)> composition;
    std::function<void(EditKey key)> edit_key;
    // Window UI: left-button presses/releases in drawable pixels before the game sees them (return
    // true to keep them from the game), F1, and display changes made by hotkeys (F11, Alt+Enter).
    std::function<bool(int action, float px, float py)> frame_click;
    std::function<void()> menu_key;
    std::function<void()> display_changed;
    // Mouse wheel (up -1 / down +1), Left / Page Up (-1), Right / Page Down (+1) and Esc (0) before the
    // game sees them; return true while a window dialog uses them.
    std::function<bool(int what)> menu_nav;
};
// Process pending events, waiting at most `timeout_ms`. Returns false once the user closed the window.
bool pump(const Handlers& h, int timeout_ms);

// Dialogs (main thread; parented to the window once it exists). message_box returns the index of the
// chosen button (Enter = buttons[enter_button], Esc = the last one) or -1. The pickers return "" when
// cancelled; patterns: "xapk;apk" (extensions, no dots).
int message_box(const std::string& title, const std::string& text, const std::vector<std::string>& buttons,
                bool warning = false, int enter_button = 0);
std::string pick_file(const std::string& title, const std::string& filter_name, const std::string& patterns,
                      const std::string& start_dir);
std::string pick_folder(const std::string& title, const std::string& start_dir);
// Why the last pick_file / pick_folder showed nothing at all ("" = it was shown: chosen or cancelled),
// e.g. a Linux desktop with no file chooser (SDL needs xdg-desktop-portal or zenity).
std::string last_dialog_error();
// Same, without waiting (while the game runs): `done` gets the folder ("" = cancelled), on any thread.
void pick_folder_async(const std::string& title, const std::string& start_dir, std::function<void(const std::string&)> done);
void set_title(const std::string& title);

// Keyboard/IME text entry (main thread). `game_rect` places the IME candidate window.
void start_text_input(Rect game_rect);
void stop_text_input();

// Controller support: a virtual cursor in game coordinates. Left stick / D-pad move it, A taps (hold to
// drag), B = Back, right stick swipes. Visible while a controller is the last-used input.
bool controller_cursor(float* x, float* y, bool* pressed);
// The mouse pointer in drawable pixels (main thread). False while it is outside the window.
bool mouse_pixels(float* px, float* py);
// Testing: mouse_pixels reports this position from now on (drawable pixels; negative = outside).
void set_test_mouse(float px, float py);
void set_cursor_speed(float game_pixels_per_second);   // default 900

}  // namespace m72::window
