#include "platform/window.h"

#include <SDL3/SDL.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/log.h"
#include "platform/platform.h"
#include "stb_image.h"   // implementation lives in hle/egl_gles.cpp

namespace m72::window {

namespace {
SDL_Window* g_win = nullptr;
SDL_GLContext g_ctx = nullptr;
int g_game_w = 720, g_game_h = 1280;
bool g_mouse_down = false;
std::atomic<float> g_cursor_speed{900.0f};   // controller cursor, game pixels per second
bool g_text_input = false;   // SDL text input on (an edit box is open)
std::string g_desc;

// ---- controller virtual cursor ----
struct PadState {
    std::atomic<float> x{360}, y{640};
    std::atomic<bool> visible{false}, pressed{false};
    bool swiping = false;
    float swipe_x = 0, swipe_y = 0;
    std::uint64_t last_ns = 0;
} g_pad;

std::atomic<bool> g_native{false};   // show the game at its own size (1:1) when it fits

float density() {
    const float d = g_win ? SDL_GetWindowPixelDensity(g_win) : 1.0f;
    return d > 0 ? d : 1.0f;
}

// Where the game goes in a drawable of pw x ph pixels: the full height ("fit"), or the game's own
// size with 1:1 pixels ("native") whenever the drawable is big enough. Whole pixels, centred.
Rect layout_px(float pw, float ph) {
    float s = std::min(pw / static_cast<float>(g_game_w), ph / static_cast<float>(g_game_h));
    if (g_native && s >= 1.0f) s = 1.0f;
    const float w = std::round(static_cast<float>(g_game_w) * s), h = std::round(static_cast<float>(g_game_h) * s);
    return {std::floor((pw - w) / 2), std::floor((ph - h) / 2), w, h};
}

bool to_game(float mx, float my, float& gx, float& gy) {
    const Rect r = letterbox_window();
    gx = (mx - r.x) * static_cast<float>(g_game_w) / r.w;
    gy = (my - r.y) * static_cast<float>(g_game_h) / r.h;
    const bool inside = gx >= 0 && gy >= 0 && gx < static_cast<float>(g_game_w) && gy < static_cast<float>(g_game_h);
    gx = std::clamp(gx, 0.0f, static_cast<float>(g_game_w - 1));
    gy = std::clamp(gy, 0.0f, static_cast<float>(g_game_h - 1));
    return inside;
}

// Title-bar / taskbar icon from a PNG next to the exe (Windows also has it as an exe resource).
void set_icon(const std::string& path) {
    std::FILE* f = platform::fopen_utf8(path, "rb");
    if (!f) return;
    std::vector<unsigned char> data;
    unsigned char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) data.insert(data.end(), buf, buf + n);
    std::fclose(f);
    int w = 0, h = 0, comp = 0;
    stbi_uc* px = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &comp, 4);
    if (!px) return;
    if (SDL_Surface* s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4)) {
        SDL_SetWindowIcon(g_win, s);
        SDL_DestroySurface(s);
    }
    stbi_image_free(px);
}

// Window size in pixels -> window coordinates, kept inside the screen (same aspect ratio), centred.
void size_window(int pw, int ph) {
    const float d = density();
    float w = static_cast<float>(pw) / d, h = static_cast<float>(ph) / d;
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(g_win), &usable)) {
        const float maxw = static_cast<float>(usable.w), maxh = static_cast<float>(usable.h) - 40;   // title bar
        const float k = std::min({1.0f, maxw / w, maxh / h});
        if (k < 1.0f) LOG_I("window %dx%d does not fit the screen; using %.0fx%.0f", pw, ph, w * k * d, h * k * d);
        w *= k;
        h *= k;
    }
    SDL_SetWindowSize(g_win, static_cast<int>(w), static_cast<int>(h));
    SDL_SetWindowPosition(g_win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

bool try_context(int major, int minor) {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
    g_ctx = SDL_GL_CreateContext(g_win);
    if (!g_ctx) LOG_W("OpenGL ES %d.%d context not available: %s", major, minor, SDL_GetError());
    return g_ctx != nullptr;
}
}  // namespace

bool create(int game_w, int game_h, const char* title, const WindowOptions& o) {
    g_game_w = game_w;
    g_game_h = game_h;
    g_native = o.native_scale;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        LOG_E("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    // Controllers and sound are optional: the game still runs without them (e.g. a Linux system with
    // no audio libraries at all; the game's sound is then silent, see hle/opensl.cpp).
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) LOG_W("controllers unavailable: %s", SDL_GetError());
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) LOG_W("audio unavailable: %s", SDL_GetError());
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    // The game's colors are already display-encoded: a sRGB window framebuffer would gamma-encode them
    // a second time on present (washed-out image).
    SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 0);

    g_win = SDL_CreateWindow(title, o.width, o.height,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (!g_win) {
        LOG_E("SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    SDL_SetWindowMinimumSize(g_win, 360, 360);
    set_icon(platform::executable_dir() + "/assets/icon.png");
    SDL_Rect db{};
    SDL_GetDisplayBounds(SDL_GetDisplayForWindow(g_win), &db);
    LOG_I("display %dx%d (scale %.2f)", db.w, db.h, SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(g_win)));
    size_window(o.width, o.height);
    if (o.fullscreen) SDL_SetWindowFullscreen(g_win, true);
    if (o.background) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    SDL_ShowWindow(g_win);
#ifdef _WIN32
    if (o.background) {   // below everything else, never activated (keeps rendering for screenshots)
        if (void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(g_win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))
            SetWindowPos(static_cast<HWND>(hwnd), HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
#endif
    SDL_SyncWindow(g_win);   // final size known now (the "match" render resolution depends on it)
    int ww = 0, wh = 0;
    SDL_GetWindowSizeInPixels(g_win, &ww, &wh);
    if (!try_context(3, 0) && !try_context(2, 0)) {
        LOG_E("no OpenGL ES context available (Windows: update the GPU driver; ANGLE fallback is planned)");
        return false;
    }
    SDL_GL_SetSwapInterval(1);
    using GetStr = const unsigned char* (*)(unsigned);
    auto get = reinterpret_cast<GetStr>(SDL_GL_GetProcAddress("glGetString"));
    char buf[512];
    std::snprintf(buf, sizeof buf, "%s | %s | %s", get ? reinterpret_cast<const char*>(get(0x1F02)) : "?",
                  get ? reinterpret_cast<const char*>(get(0x1F01)) : "?", SDL_GetCurrentVideoDriver());
    g_desc = buf;
    SDL_GL_MakeCurrent(g_win, nullptr);   // the game's render thread takes it over
    LOG_I("window %dx%d, GL: %s", ww, wh, g_desc.c_str());
    return true;
}

void set_game_size(int game_w, int game_h) {
    g_game_w = std::max(1, game_w);
    g_game_h = std::max(1, game_h);
    g_pad.x = static_cast<float>(g_game_w) / 2;
    g_pad.y = static_cast<float>(g_game_h) / 2;
}

bool available() { return g_win != nullptr; }

void destroy() {
    if (g_ctx) SDL_GL_DestroyContext(g_ctx);
    if (g_win) SDL_DestroyWindow(g_win);
    g_ctx = nullptr;
    g_win = nullptr;
    SDL_Quit();
}

bool make_current(bool on) { return SDL_GL_MakeCurrent(g_win, on ? g_ctx : nullptr); }
void swap() { SDL_GL_SwapWindow(g_win); }
void set_swap_interval(int interval) { SDL_GL_SetSwapInterval(interval); }
int refresh_rate() {
    const SDL_DisplayMode* m = g_win ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g_win)) : nullptr;
    return m ? static_cast<int>(m->refresh_rate + 0.5f) : 0;
}
void* gl_proc(const char* name) { return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name)); }
const char* context_description() { return g_desc.c_str(); }

void drawable_size(int* w, int* h) { SDL_GetWindowSizeInPixels(g_win, w, h); }

Rect letterbox_pixels() {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(g_win, &w, &h);
    return layout_px(static_cast<float>(w), static_cast<float>(h));
}

Rect letterbox_window() {
    const Rect r = letterbox_pixels();
    const float d = density();
    return {r.x / d, r.y / d, r.w / d, r.h / d};
}

void set_window_size(int w, int h) {
    if (!g_win) return;
    SDL_SetWindowFullscreen(g_win, false);
    SDL_SyncWindow(g_win);
    size_window(w, h);
}
void set_fullscreen(bool on) {
    if (!g_win) return;
    SDL_SetWindowFullscreen(g_win, on);
    SDL_SyncWindow(g_win);
}
bool fullscreen() { return g_win && (SDL_GetWindowFlags(g_win) & SDL_WINDOW_FULLSCREEN) != 0; }
void set_native_scale(bool on) { g_native = on; }
void minimize() {
    if (g_win) SDL_MinimizeWindow(g_win);
}
void set_cursor_speed(float v) { g_cursor_speed = v; }
bool native_scale() { return g_native; }

namespace {
bool g_test_mouse = false;   // set_test_mouse (scripted tests)
float g_test_mx = -1, g_test_my = -1;
}  // namespace

void set_test_mouse(float px, float py) {
    g_test_mouse = true;
    g_test_mx = px;
    g_test_my = py;
}

bool mouse_pixels(float* px, float* py) {
    if (g_test_mouse) {
        *px = g_test_mx;
        *py = g_test_my;
        return g_test_mx >= 0 && g_test_my >= 0;
    }
    if (!g_win || SDL_GetMouseFocus() != g_win) return false;
    float mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    *px = mx * density();
    *py = my * density();
    return true;
}

bool controller_cursor(float* x, float* y, bool* pressed) {
    *x = g_pad.x;
    *y = g_pad.y;
    *pressed = g_pad.pressed;
    return g_pad.visible;
}

namespace {
float axis(SDL_Gamepad* p, SDL_GamepadAxis a) {
    const float v = static_cast<float>(SDL_GetGamepadAxis(p, a)) / 32767.0f;
    const float dz = 0.18f;   // dead zone
    if (std::fabs(v) < dz) return 0;
    return (v - std::copysign(dz, v)) / (1 - dz);
}

// Continuous part of controller input: stick-driven cursor motion and right-stick swipes.
void update_pads(const Handlers& h) {
    const std::uint64_t now = SDL_GetTicksNS();
    const float dt = g_pad.last_ns ? std::min(0.05f, static_cast<float>(now - g_pad.last_ns) / 1e9f) : 0;
    g_pad.last_ns = now;
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    float lx = 0, ly = 0, rx = 0, ry = 0;
    for (int i = 0; i < n; ++i) {
        SDL_Gamepad* p = SDL_GetGamepadFromID(ids[i]);
        if (!p) continue;
        lx += axis(p, SDL_GAMEPAD_AXIS_LEFTX);
        ly += axis(p, SDL_GAMEPAD_AXIS_LEFTY);
        rx += axis(p, SDL_GAMEPAD_AXIS_RIGHTX);
        ry += axis(p, SDL_GAMEPAD_AXIS_RIGHTY);
        // D-pad: constant-speed fine movement
        lx += (SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) ? 0.45f : 0) - (SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_DPAD_LEFT) ? 0.45f : 0);
        ly += (SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_DPAD_DOWN) ? 0.45f : 0) - (SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_DPAD_UP) ? 0.45f : 0);
    }
    SDL_free(ids);
    if (lx != 0 || ly != 0) {
        const float speed = g_cursor_speed.load();   // game pixels per second at full deflection (quadratic response)
        const float mag = std::min(1.0f, std::sqrt(lx * lx + ly * ly));
        g_pad.x = std::clamp(g_pad.x + lx * mag * speed * dt, 0.0f, static_cast<float>(g_game_w - 1));
        g_pad.y = std::clamp(g_pad.y + ly * mag * speed * dt, 0.0f, static_cast<float>(g_game_h - 1));
        g_pad.visible = true;
        if (g_pad.pressed && h.touch) h.touch(2, g_pad.x, g_pad.y);   // dragging with A held
    }
    // Right stick: swipe from the cursor (press, move, release) for scrolling lists.
    if (rx != 0 || ry != 0) {
        if (!g_pad.swiping && !g_pad.pressed) {
            g_pad.swiping = true;
            g_pad.swipe_x = g_pad.x;
            g_pad.swipe_y = g_pad.y;
            if (h.touch) h.touch(0, g_pad.swipe_x, g_pad.swipe_y);
        }
        if (g_pad.swiping) {
            g_pad.swipe_x = std::clamp(g_pad.swipe_x - rx * 1400.0f * dt, 0.0f, static_cast<float>(g_game_w - 1));
            g_pad.swipe_y = std::clamp(g_pad.swipe_y - ry * 1400.0f * dt, 0.0f, static_cast<float>(g_game_h - 1));
            if (h.touch) h.touch(2, g_pad.swipe_x, g_pad.swipe_y);
        }
        g_pad.visible = true;
    } else if (g_pad.swiping) {
        g_pad.swiping = false;
        if (h.touch) h.touch(1, g_pad.swipe_x, g_pad.swipe_y);
    }
}
}  // namespace

bool pump(const Handlers& h, int timeout_ms) {
    update_pads(h);
    SDL_Event e;
    if (!SDL_WaitEventTimeout(&e, timeout_ms)) return true;
    do {
        float gx, gy;
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (h.quit) h.quit();
            return false;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            g_pad.visible = false;   // mouse in use: hide the controller cursor
            if (e.button.button == SDL_BUTTON_LEFT && h.frame_click &&
                h.frame_click(0, e.button.x * density(), e.button.y * density()))
                break;   // the window's own UI (Display menu) took it
            if (e.button.button == SDL_BUTTON_LEFT && to_game(e.button.x, e.button.y, gx, gy)) {
                g_mouse_down = true;
                if (h.touch) h.touch(0, gx, gy);
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT && !g_mouse_down && h.frame_click) {
                h.frame_click(1, e.button.x * density(), e.button.y * density());
                break;
            }
            if (e.button.button == SDL_BUTTON_LEFT && g_mouse_down) {
                g_mouse_down = false;
                to_game(e.button.x, e.button.y, gx, gy);
                if (h.touch) h.touch(1, gx, gy);
            } else if (e.button.button == SDL_BUTTON_RIGHT && h.key) {   // right click = Android Back
                h.key(4, true);
                h.key(4, false);
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (g_mouse_down) {
                to_game(e.motion.x, e.motion.y, gx, gy);
                if (h.touch) h.touch(2, gx, gy);
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (h.menu_nav && e.wheel.y != 0) h.menu_nav(e.wheel.y > 0 ? -1 : 1);
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (g_text_input && h.text) h.text(e.text.text);
            break;
        case SDL_EVENT_TEXT_EDITING:
            if (g_text_input && h.composition) h.composition(e.edit.text ? e.edit.text : "");
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (g_text_input) {
                if (e.type != SDL_EVENT_KEY_DOWN) break;
                const bool ctrl = (e.key.mod & SDL_KMOD_CTRL) != 0;
                if (ctrl && e.key.key == SDLK_V) {
                    if (char* clip = SDL_GetClipboardText()) {
                        if (h.text) h.text(clip);
                        SDL_free(clip);
                    }
                    break;
                }
                EditKey k{};
                switch (e.key.key) {
                case SDLK_RETURN: case SDLK_KP_ENTER: k = kEditEnter; break;
                case SDLK_ESCAPE: k = kEditCancel; break;
                case SDLK_BACKSPACE: k = kEditBackspace; break;
                case SDLK_DELETE: k = kEditDelete; break;
                case SDLK_LEFT: k = kEditLeft; break;
                case SDLK_RIGHT: k = kEditRight; break;
                case SDLK_HOME: k = kEditHome; break;
                case SDLK_END: k = kEditEnd; break;
                default: break;
                }
                if (k && h.edit_key) h.edit_key(k);
                break;
            }
            if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)))) {
                set_fullscreen(!fullscreen());
                if (h.display_changed) h.display_changed();
                break;
            }
            if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F1) {
                if (h.menu_key) h.menu_key();
                break;
            }
            if (h.menu_nav) {   // a window dialog (Settings menu unit picker) takes paging keys and Esc
                static bool esc_taken = false;   // its Esc release must not reach the game as Back either
                if (e.type == SDL_EVENT_KEY_UP && e.key.key == SDLK_ESCAPE && esc_taken) {
                    esc_taken = false;
                    break;
                }
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    const SDL_Keycode kc = e.key.key;
                    const int what = kc == SDLK_LEFT || kc == SDLK_PAGEUP ? -1 : kc == SDLK_RIGHT || kc == SDLK_PAGEDOWN ? 1
                                   : kc == SDLK_ESCAPE && !e.key.repeat                                         ? 0
                                                                                                                 : 2;
                    if (what != 2 && h.menu_nav(what)) {
                        if (what == 0) esc_taken = true;
                        break;
                    }
                }
            }
            if (e.key.repeat || !h.key) break;
            if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_BACKSPACE)
                h.key(4, e.type == SDL_EVENT_KEY_DOWN);    // AKEYCODE_BACK
            else if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER)
                h.key(66, e.type == SDL_EVENT_KEY_DOWN);   // AKEYCODE_ENTER
            else if (e.key.key == SDLK_SPACE)
                h.key(62, e.type == SDL_EVENT_KEY_DOWN);   // AKEYCODE_SPACE
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            if (SDL_Gamepad* p = SDL_OpenGamepad(e.gdevice.which))
                LOG_I("controller connected: %s", SDL_GetGamepadName(p));
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (SDL_Gamepad* p = SDL_GetGamepadFromID(e.gdevice.which)) SDL_CloseGamepad(p);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            const bool down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            g_pad.visible = true;
            switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_SOUTH:    // A / Cross: tap (hold to drag)
                if (down != g_pad.pressed && !g_pad.swiping) {
                    g_pad.pressed = down;
                    if (h.touch) h.touch(down ? 0 : 1, g_pad.x, g_pad.y);
                }
                break;
            case SDL_GAMEPAD_BUTTON_EAST:     // B / Circle: Back
            case SDL_GAMEPAD_BUTTON_BACK:
                if (h.key) h.key(4, down);
                break;
            case SDL_GAMEPAD_BUTTON_START:
                if (h.key) h.key(108, down);   // AKEYCODE_BUTTON_START
                break;
            default:
                break;
            }
            break;
        }
        default:
            break;
        }
    } while (SDL_PollEvent(&e));
    return true;
}

namespace {
struct DialogState {
    std::atomic<bool> done{false};
    std::string result, error;
};
std::string g_dialog_error;   // of the last blocking picker (main thread)
void SDLCALL dialog_done(void* user, const char* const* files, int) {
    auto* st = static_cast<DialogState*>(user);
    if (files && files[0]) st->result = files[0];
    else if (!files) {
        st->error = SDL_GetError();
        if (st->error.empty()) st->error = "no file chooser";
        LOG_W("file dialog: %s", st->error.c_str());
    }
    st->done = true;
}
std::string run_dialog(SDL_FileDialogType type, const std::string& title, const SDL_DialogFileFilter* filters, int nfilters,
                       const std::string& start_dir) {
    DialogState st;
    const SDL_PropertiesID p = SDL_CreateProperties();
    if (g_win) SDL_SetPointerProperty(p, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, g_win);
    if (filters) {
        SDL_SetPointerProperty(p, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, const_cast<SDL_DialogFileFilter*>(filters));
        SDL_SetNumberProperty(p, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, nfilters);
    }
    if (!start_dir.empty()) SDL_SetStringProperty(p, SDL_PROP_FILE_DIALOG_LOCATION_STRING, start_dir.c_str());
    SDL_SetStringProperty(p, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
    SDL_SetBooleanProperty(p, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, false);
    SDL_ShowFileDialogWithProperties(type, dialog_done, &st, p);
    while (!st.done) {   // the dialog runs on its own; keep this window responsive meanwhile
        SDL_PumpEvents();
        SDL_Delay(15);
    }
    SDL_DestroyProperties(p);
    g_dialog_error = st.error;
    return st.result;
}
}  // namespace

std::string last_dialog_error() { return g_dialog_error; }

int message_box(const std::string& title, const std::string& text, const std::vector<std::string>& buttons, bool warning,
                int enter_button) {
    std::vector<SDL_MessageBoxButtonData> b;
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        SDL_MessageBoxButtonData d{};
        d.buttonID = static_cast<int>(i);
        d.text = buttons[i].c_str();
        if (static_cast<int>(i) == enter_button) d.flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
        if (i + 1 == buttons.size() && buttons.size() > 1) d.flags |= SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
        b.push_back(d);
    }
    SDL_MessageBoxData box{};
    box.flags = (warning ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION) | SDL_MESSAGEBOX_BUTTONS_LEFT_TO_RIGHT;
    box.window = g_win;
    box.title = title.c_str();
    box.message = text.c_str();
    box.numbuttons = static_cast<int>(b.size());
    box.buttons = b.data();
    int id = -1;
    if (!SDL_ShowMessageBox(&box, &id)) {
        LOG_W("message box: %s", SDL_GetError());
        return -1;
    }
    return id;
}

std::string pick_file(const std::string& title, const std::string& filter_name, const std::string& patterns,
                      const std::string& start_dir) {
    const SDL_DialogFileFilter f[] = {{filter_name.c_str(), patterns.c_str()}, {"All files", "*"}};
    return run_dialog(SDL_FILEDIALOG_OPENFILE, title, f, 2, start_dir);
}

std::string pick_folder(const std::string& title, const std::string& start_dir) {
    return run_dialog(SDL_FILEDIALOG_OPENFOLDER, title, nullptr, 0, start_dir);
}

void pick_folder_async(const std::string& title, const std::string& start_dir, std::function<void(const std::string&)> done) {
    struct Async {
        std::function<void(const std::string&)> done;
        SDL_PropertiesID props;
    };
    auto* a = new Async{std::move(done), SDL_CreateProperties()};
    if (g_win) SDL_SetPointerProperty(a->props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, g_win);
    if (!start_dir.empty()) SDL_SetStringProperty(a->props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, start_dir.c_str());
    SDL_SetStringProperty(a->props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
    SDL_ShowFileDialogWithProperties(
        SDL_FILEDIALOG_OPENFOLDER,
        [](void* user, const char* const* files, int) {
            std::unique_ptr<Async> a(static_cast<Async*>(user));
            if (!files) LOG_W("folder dialog: %s", SDL_GetError());
            a->done(files && files[0] ? files[0] : "");
            SDL_DestroyProperties(a->props);
        },
        a, a->props);
}

void set_title(const std::string& title) {
    if (g_win) SDL_SetWindowTitle(g_win, title.c_str());
}

void start_text_input(Rect game_rect) {
    if (!g_win) return;
    const Rect r = letterbox_window();
    const float s = r.w / static_cast<float>(g_game_w);
    const SDL_Rect area{static_cast<int>(r.x + game_rect.x * s), static_cast<int>(r.y + game_rect.y * s),
                        static_cast<int>(game_rect.w * s), static_cast<int>(game_rect.h * s)};
    SDL_SetTextInputArea(g_win, &area, 0);
    SDL_StartTextInput(g_win);
    g_text_input = true;
}

void stop_text_input() {
    if (!g_win) return;
    SDL_StopTextInput(g_win);
    g_text_input = false;
}

}  // namespace m72::window
