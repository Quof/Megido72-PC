#pragma once
// The window's Settings menu: a three-line button in the frame's top-right corner (or F1) opens a
// panel with pages - Gameplay, Graphics, Sound, Controls, Saves (the save slots: change slot, new
// save, delete, import save data from a phone), Cheats. Changes apply at once and are saved to
// settings.ini.
#include <string>

#include "app/settings.h"

namespace m72::ui::settings_menu {

// Applies the saved settings (volume, cursor speed, background) and remembers where to save them.
// default_background: the built-in artwork (used when the setting is "default").
// `effective`: settings in use (incl. command-line overrides); `saved`: settings.ini as loaded. Only
// what the player changes in the menu is written back.
void init(const std::string& settings_path, const app::Settings& effective, const app::Settings& saved,
          const std::string& default_background);
// Resolves a background setting to an image path ("" = black).
std::string background_path(const std::string& setting);

void tick();                                       // main thread
bool on_click(int action, float px, float py);     // window pixels; true = consumed (not for the game)
void toggle();                                     // F1
// Mouse wheel / arrow keys / Esc while a menu dialog (the unit picker) is open: what = -1 previous
// page, +1 next page, 0 close. True = consumed (not for the game).
bool on_nav(int what);
void on_display_changed();                         // F11 / Alt+Enter: remember fullscreen

// The settings in effect now: the session's settings plus what the player changed in the menu.
app::Settings current();
// The game is starting with current() (render-scale changes made before this need no restart).
void game_started();
// Saves where the player's game files are (chosen in the first-start dialogs) to settings.ini.
void remember_game_files(const std::string& package, const std::string& data);
// Enables "Import save data" on the Saves page: new slots go to saves_root; the folder picker starts
// in pick_start.
void set_saves(const std::string& saves_root, const std::string& pick_start);
// The save slot this run plays (marked on the Saves page; "" = a test profile, no slot). While the
// game runs, the Saves page lists the slots: choosing another one, or "Start a new save", records it
// as the save in use (app::slots::set_current) and asks for a restart of the program into it.
void set_playing_slot(const std::string& id);
// True once the player chose another save slot: the caller closes the game and starts the program again.
bool restart_requested();

}  // namespace m72::ui::settings_menu
