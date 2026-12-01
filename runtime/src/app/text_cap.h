#pragma once
// Big text boxes stay within memory. Every text box in the game is an MVGL::Draw::TextRenderer2 sized
// in pixels of the render resolution, which keeps up to three pixel buffers (up to 12 bytes a pixel) in
// the game's memory plus a texture. At 3x render scale that is 9 times what the phone used, and the
// end credits' tall columns (~26 boxes of ~22 megapixels) asked for ~3.4 GB. A box bigger than
// kMaxPixels is built smaller before its buffers are made: its size, font size, line pitch, offsets and
// letter spacing are scaled together, so the layout is the same and the texture is stretched over the
// same spot on screen (a little softer). Smaller boxes - all ordinary UI text - are untouched.
namespace m72 {
class Runtime;
}

namespace m72::app::text_cap {

// Hooks TextRenderer2::FinishInitialize (its vtable slot and PLT calls) in libgk.so.
bool install(Runtime& r);

}  // namespace m72::app::text_cap
