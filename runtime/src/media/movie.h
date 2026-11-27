#pragma once
// Full-screen movies (Android: MoviePlayer -> MediaPlayerActivity, a separate screen that pauses the
// game until the movie ends). Here: FFmpeg decodes, SDL plays the sound, frames are drawn over the
// game, and play() holds the calling game thread until the movie ends or is skipped.
#include <cstdint>
#include <string>

namespace m72::media {

bool movie_support();   // built with FFmpeg

// MoviePlayer.SetMovie / SetMovieDB / SetVolume. `path` is the game's path; when it does not exist
// the file is taken from the APK's assets by name (as the Java side does). offset/length select a
// part of a bigger file (SetMovieDB); 0/0 = whole file.
void set_movie(const std::string& path, std::uint64_t offset, std::uint64_t length, bool skippable);
void set_volume(float v);
// MoviePlayer.Play: plays to the end (or until skipped) and returns.
void play();

bool movie_active();
void movie_skip();
void movie_touch(int action, float gx, float gy);   // the skip button

}  // namespace m72::media
