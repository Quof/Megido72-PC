#pragma once
// Host-side audio controls shared by the game's sound (OpenSL ES) and movies.
namespace m72::audio {

// Master volume 0..1 for everything the game plays (applied on top of the game's own settings).
void set_master_volume(float v);
float master_volume();

}  // namespace m72::audio
