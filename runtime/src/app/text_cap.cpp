#include "app/text_cap.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <set>
#include <utility>

#include "core/cpu.h"
#include "core/elf_loader.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"

namespace m72::app::text_cap {

namespace {
constexpr std::uint64_t kMaxPixels = 4u << 20;   // 4 megapixels (2048x2048): up to ~48 MB of buffers

// MVGL::Draw::TextRenderer2 fields (libgk 2.0.1; constructor arguments in brackets):
constexpr gaddr kFontSize = 0x70;      // [3] font size, px (also the line height)
constexpr gaddr kWidth = 0x74;         // [1] buffer / texture width, px
constexpr gaddr kHeight = 0x78;        // [2] buffer / texture height, px
constexpr gaddr kLinePitch = 0x7c;     // [4] extra space between lines, px
constexpr gaddr kOffsetX = 0x80;       // [5] where lines start, px
constexpr gaddr kOffsetY = 0x84;       // [6] where the first line starts, px
constexpr gaddr kSpacing = 0xb8;       // [9] extra space between letters, px
// ([7] at 0x88 is the font id, [8] and [10] are flags: not sizes.)

gaddr g_real_finish = 0;
std::mutex g_log_mu;
std::set<std::pair<std::uint32_t, std::uint32_t>> g_logged;   // sizes already reported

std::uint32_t round_up8(double v) {
    const auto n = static_cast<std::uint32_t>(std::ceil(v));
    return (n + 7u) & ~7u;   // the engine's own alignment for text textures on Android
}

// TextRenderer2::FinishInitialize(this): makes the pixel buffers and the texture from the fields above.
HLE_NAMED(m72_text_finish_init, "m72::TextRenderer2::FinishInitialize") {
    const gaddr self = c.x(0);
    GuestMemory& m = c.mem;
    const std::uint32_t w = m.r32(self + kWidth), h = m.r32(self + kHeight);
    const std::uint64_t px = static_cast<std::uint64_t>(w) * h;
    if (w > 0 && h > 0 && w < 0x10000 && h < 0x10000 && px > kMaxPixels) {
        const double k = std::sqrt(static_cast<double>(kMaxPixels) / static_cast<double>(px));
        const std::uint32_t nw = round_up8(w * k), nh = round_up8(h * k);
        const auto fs = static_cast<std::int32_t>(m.r32(self + kFontSize));
        const std::int32_t nfs = std::max(1, static_cast<std::int32_t>(fs * k));
        m.w32(self + kWidth, nw);
        m.w32(self + kHeight, nh);
        m.w32(self + kFontSize, static_cast<std::uint32_t>(nfs));
        // floor for the line pitch (lines must still fit), nearest for the offsets and letter spacing
        const auto lp = static_cast<std::int32_t>(m.r32(self + kLinePitch));
        m.w32(self + kLinePitch, static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(lp * k))));
        for (const gaddr f : {kOffsetX, kOffsetY, kSpacing}) {
            const auto v = static_cast<std::int32_t>(m.r32(self + f));
            m.w32(self + f, static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(v * k))));
        }
        std::lock_guard lk(g_log_mu);
        if (g_logged.insert({w, h}).second)
            LOG_I("text box %ux%u (font %d) is drawn at %ux%u (font %d) to save memory", w, h, fs, nw, nh, nfs);
    }
    c.ret(guest_call(g_real_finish, {self}));
}
}  // namespace

bool install(Runtime& r) {
    GuestLib* gk = r.lib("libgk.so");
    g_real_finish = gk->export_addr("_ZN4MVGL4Draw13TextRenderer216FinishInitializeEv");
    const gaddr vtable = gk->export_addr("_ZTVN4MVGL4Draw13TextRenderer2E");
    if (!g_real_finish || !vtable) {
        LOG_W("text boxes: TextRenderer2 not found in libgk.so; big text boxes keep their full size");
        return false;
    }
    const gaddr hook = r.thunk("m72::TextRenderer2::FinishInitialize");
    int slots = 0;
    for (gaddr a = vtable; a < vtable + 64 * 8; a += 8) {   // the engine calls it through the vtable
        if (r.mem.r64(a) == g_real_finish) {
            r.mem.w64(a, hook);
            ++slots;
        }
    }
    slots += gk->redirect_plt(r.mem, "_ZN4MVGL4Draw13TextRenderer216FinishInitializeEv", hook);
    if (slots == 0) {
        LOG_W("text boxes: TextRenderer2::FinishInitialize not hooked; big text boxes keep their full size");
        return false;
    }
    LOG_I("text boxes: boxes over %llu megapixels are drawn smaller (%d call site(s) hooked)",
          static_cast<unsigned long long>(kMaxPixels >> 20), slots);
    return true;
}

}  // namespace m72::app::text_cap
