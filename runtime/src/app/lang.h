#pragma once
// The language of this program's own screens (Settings menu, first-start setup, launcher, its own
// messages): English or Japanese (Settings > Gameplay > Language; settings.ini "language"; at first
// the system's language). The game itself is always Japanese. Texts are written in English in the
// code; with Japanese on, tr() looks them up in the table in lang.cpp.
#include <initializer_list>
#include <string>

namespace m72::app::lang {

enum class Lang { English, Japanese };

// The system's language: Japanese when the OS's display language is Japanese, else English.
Lang system();
// settings.ini's value: "english", "japanese", or "auto" / "" = the system's language.
Lang resolve(const std::string& setting);
void set(Lang l);
Lang current();
inline bool japanese() { return current() == Lang::Japanese; }
// Changes each time the language changes (screens drawn in the old one redraw).
unsigned generation();

// `en` in the current language (itself in English, or when the table has no translation).
std::string tr(const std::string& en);
// tr(pattern) with {0}, {1}, ... replaced by `args` (inserted as given).
std::string trf(const std::string& en_pattern, std::initializer_list<std::string> args);
// A whole message made in English elsewhere (the game patch's answers, e.g. "X is back at Lv 12."):
// matched against the table's {0} patterns, in the current language. Unknown messages stay as they are.
std::string tr_message(const std::string& en);

}  // namespace m72::app::lang
