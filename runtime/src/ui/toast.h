#pragma once
// The game's toast messages (Android: MyNativeActivity.LocalNotifShow, a small popup at the top of
// the screen for N seconds, e.g. mission-complete notices). Queued; shown one after another.
#include <string>

namespace m72::ui::toast {

void show(const std::string& text, int seconds);   // any thread
void tick();                                        // main thread

}  // namespace m72::ui::toast
