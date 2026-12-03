// EGL + GLES2 HLE. Real mode (window present): every call is forwarded to the host GLES context with
// guest pointers translated; the game's default framebuffer is a virtual FBO at the game resolution that
// eglSwapBuffers scales into the window. Headless mode: counting stubs (CI / tests).
#include "hle/egl_gles.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <regex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/perf.h"
#include "core/runtime.h"
#include "hle/android_ndk.h"
#include "platform/window.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "platform/platform.h"

using namespace m72;

namespace {
using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLsizei = int;
using GLfloat = float;
using GLboolean = unsigned char;
using GLbitfield = unsigned;
using GLsizeiptr = std::intptr_t;
using GLchar = char;
using GLubyte = unsigned char;

#define GL_LIST(X)                                                                                          \
    X(void, ActiveTexture, (GLenum))                                                                       \
    X(void, AttachShader, (GLuint, GLuint))                                                                \
    X(void, BindBuffer, (GLenum, GLuint))                                                                  \
    X(void, BindFramebuffer, (GLenum, GLuint))                                                             \
    X(void, BindRenderbuffer, (GLenum, GLuint))                                                            \
    X(void, BindTexture, (GLenum, GLuint))                                                                 \
    X(void, BlendEquationSeparate, (GLenum, GLenum))                                                       \
    X(void, BlendFunc, (GLenum, GLenum))                                                                   \
    X(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum))                                         \
    X(void, Clear, (GLbitfield))                                                                           \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                              \
    X(void, ClearDepthf, (GLfloat))                                                                        \
    X(void, ClearStencil, (GLint))                                                                         \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))                                       \
    X(void, CompileShader, (GLuint))                                                                       \
    X(void, CompressedTexImage2D, (GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*))  \
    X(GLuint, CreateProgram, ())                                                                           \
    X(GLuint, CreateShader, (GLenum))                                                                      \
    X(void, CullFace, (GLenum))                                                                            \
    X(void, DeleteBuffers, (GLsizei, const GLuint*))                                                       \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint*))                                                  \
    X(void, DeleteProgram, (GLuint))                                                                       \
    X(void, DeleteRenderbuffers, (GLsizei, const GLuint*))                                                 \
    X(void, DeleteShader, (GLuint))                                                                        \
    X(void, DeleteTextures, (GLsizei, const GLuint*))                                                      \
    X(void, DepthFunc, (GLenum))                                                                           \
    X(void, DepthMask, (GLboolean))                                                                        \
    X(void, Disable, (GLenum))                                                                             \
    X(void, DisableVertexAttribArray, (GLuint))                                                            \
    X(void, DrawArrays, (GLenum, GLint, GLsizei))                                                          \
    X(void, DrawElements, (GLenum, GLsizei, GLenum, const void*))                                          \
    X(void, Enable, (GLenum))                                                                              \
    X(void, EnableVertexAttribArray, (GLuint))                                                             \
    X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))                                     \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                                 \
    X(void, GenBuffers, (GLsizei, GLuint*))                                                                \
    X(void, GenFramebuffers, (GLsizei, GLuint*))                                                           \
    X(void, GenRenderbuffers, (GLsizei, GLuint*))                                                          \
    X(void, GenTextures, (GLsizei, GLuint*))                                                               \
    X(GLint, GetAttribLocation, (GLuint, const GLchar*))                                                   \
    X(GLenum, GetError, ())                                                                                \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*))                                                        \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*))                                                         \
    X(const GLubyte*, GetString, (GLenum))                                                                 \
    X(GLint, GetUniformLocation, (GLuint, const GLchar*))                                                  \
    X(void, LinkProgram, (GLuint))                                                                         \
    X(void, PixelStorei, (GLenum, GLint))                                                                  \
    X(void, PolygonOffset, (GLfloat, GLfloat))                                                             \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))                           \
    X(void, RenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei))                                       \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei))                                                     \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*))                           \
    X(void, StencilFunc, (GLenum, GLint, GLuint))                                                          \
    X(void, StencilMask, (GLuint))                                                                         \
    X(void, StencilOp, (GLenum, GLenum, GLenum))                                                           \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))     \
    X(void, TexParameteri, (GLenum, GLenum, GLint))                                                        \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*))   \
    X(void, Uniform1fv, (GLint, GLsizei, const GLfloat*))                                                  \
    X(void, Uniform1i, (GLint, GLint))                                                                     \
    X(void, Uniform2fv, (GLint, GLsizei, const GLfloat*))                                                  \
    X(void, Uniform3fv, (GLint, GLsizei, const GLfloat*))                                                  \
    X(void, Uniform4fv, (GLint, GLsizei, const GLfloat*))                                                  \
    X(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*))                                 \
    X(void, UseProgram, (GLuint))                                                                          \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))                 \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))                                                    \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                        \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                       \
    X(void, GetIntegerv, (GLenum, GLint*))                                                                 \
    X(void, GetFloatv, (GLenum, GLfloat*))                                                                 \
    X(void, GetBooleanv, (GLenum, GLboolean*))                                                             \
    X(GLboolean, IsEnabled, (GLenum))                                                                      \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(GLenum, CheckFramebufferStatus, (GLenum))                                                            \
    X(void, GenVertexArrays, (GLsizei, GLuint*))                                                           \
    X(void, BindVertexArray, (GLuint))                                                                     \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint*))                                                  \
    X(GLboolean, IsVertexArray, (GLuint))                                                                  \
    X(void, GetFramebufferAttachmentParameteriv, (GLenum, GLenum, GLenum, GLint*))                         \
    X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei))

struct GlTable {
#define GL_DECL(ret, name, args) ret(*name) args = nullptr;
    GL_LIST(GL_DECL)
#undef GL_DECL
} gl;

// GL constants used here
constexpr GLenum kFramebuffer = 0x8D40, kReadFramebuffer = 0x8CA8, kDrawFramebuffer = 0x8CA9;
constexpr GLenum kReadFbBinding = 0x8CAA, kDrawFbBinding = 0x8CA6, kRenderbuffer = 0x8D41;
constexpr GLenum kArrayBuffer = 0x8892, kElementArrayBuffer = 0x8893;
constexpr GLenum kScissorTest = 0x0C11, kScissorBox = 0x0C10, kColorClearValue = 0x0C22, kColorWritemask = 0x0C23;
constexpr GLenum kTexture2D = 0x0DE1, kRGBA = 0x1908, kUByte = 0x1401, kLinear = 0x2601;
constexpr GLenum kColorBufferBit = 0x4000, kEtc1 = 0x8D64, kEtc2Rgb8 = 0x9274;

std::atomic<std::uint64_t> g_frames{0}, g_draws{0}, g_draws_last{0};
void (*g_pacer)() = nullptr;
int g_w = 720, g_h = 1280;     // render resolution (what the game draws at)
int g_vw = 720, g_vh = 1280;   // virtual (design) resolution: overlays and the cursor use it
std::atomic<int> g_msaa_req{0};   // requested MSAA samples (see "anti-aliasing" below)
int g_max_samples = 0;
bool g_real = false;                     // real GL backend active
thread_local bool t_current = false;     // this thread holds the GL context
GLuint g_vfbo = 0, g_vcolor = 0, g_vdepth = 0;
GLuint g_array_buffer = 0, g_element_buffer = 0;
GLuint g_vao = 0;                                        // element-array binding is per VAO
std::unordered_map<GLuint, GLuint> g_vao_element;
std::mutex g_shot_mu;
std::vector<std::pair<std::uint64_t, std::string>> g_shots;

// headless-mode state
std::atomic<std::uint32_t> g_next_id{100};
std::mutex g_mu;
std::unordered_map<std::uint32_t, std::string> g_shader_src;
std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> g_prog_shaders;
std::unordered_map<std::uint64_t, std::unordered_map<std::string, int>> g_loc_tables;
gaddr g_cur_display = 0, g_cur_surface = 0, g_cur_context = 0;

bool real() {
    if (g_real && t_current) return true;
    if (g_real) {
        static std::atomic<int> warned{0};
        if (warned++ < 12) {
            // which call: the game code it returns to (the import stub's return address)
            ThreadCtx& t = this_thread();
            std::string from = "?";
            if (t.depth >= 0 && static_cast<std::size_t>(t.depth) < t.cpus.size())
                from = rt().sym(t.cpus[static_cast<std::size_t>(t.depth)]->jit().GetRegister(30));
            LOG_W("GL call on thread %s without the GL context (from %s): ignored, as on Android", t.name.c_str(), from.c_str());
        }
    }
    return false;
}
// A windowed run, and the calling thread does not hold the GL context: the call does nothing (as
// Android's GLES does) - in particular it must not touch the bindings tracked for the render thread.
bool off_thread() {
    if (!g_real || t_current) return false;
    real();   // (the warning)
    return true;
}
const void* hp(CallCtx& c, gaddr g) { return g ? c.mem.ptr(g) : nullptr; }
GLboolean b8(std::uint64_t v) { return static_cast<GLboolean>(v & 0xFF); }

bool load_gl() {
    bool ok = true;
#define GL_LOAD(ret, name, args)                                                     \
    gl.name = reinterpret_cast<ret(*) args>(window::gl_proc("gl" #name));            \
    if (!gl.name) { LOG_E("GL function gl%s missing", #name); ok = false; }
    GL_LIST(GL_LOAD)
#undef GL_LOAD
    return ok;
}

void create_virtual_framebuffer() {
    gl.GenFramebuffers(1, &g_vfbo);
    gl.GenTextures(1, &g_vcolor);
    gl.GenRenderbuffers(1, &g_vdepth);
    gl.BindTexture(kTexture2D, g_vcolor);
    gl.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRGBA), g_w, g_h, 0, kRGBA, kUByte, nullptr);
    gl.TexParameteri(kTexture2D, 0x2801, static_cast<GLint>(kLinear));   // MIN_FILTER
    gl.TexParameteri(kTexture2D, 0x2800, static_cast<GLint>(kLinear));   // MAG_FILTER
    gl.BindTexture(kTexture2D, 0);
    gl.BindRenderbuffer(kRenderbuffer, g_vdepth);
    gl.RenderbufferStorage(kRenderbuffer, 0x88F0, g_w, g_h);              // DEPTH24_STENCIL8
    gl.BindRenderbuffer(kRenderbuffer, 0);
    gl.BindFramebuffer(kFramebuffer, g_vfbo);
    gl.FramebufferTexture2D(kFramebuffer, 0x8CE0, kTexture2D, g_vcolor, 0);   // COLOR_ATTACHMENT0
    gl.FramebufferRenderbuffer(kFramebuffer, 0x8D00, kRenderbuffer, g_vdepth); // DEPTH_ATTACHMENT
    gl.FramebufferRenderbuffer(kFramebuffer, 0x8D20, kRenderbuffer, g_vdepth); // STENCIL_ATTACHMENT
    const GLenum st = gl.CheckFramebufferStatus(kFramebuffer);
    LOG_I("virtual default framebuffer %dx%d: %s", g_w, g_h, st == 0x8CD5 ? "complete" : "INCOMPLETE");
    // Never let the driver apply linear->sRGB conversion when writing to the window.
    GLint enc = 0;
    gl.BindFramebuffer(kDrawFramebuffer, 0);
    gl.GetFramebufferAttachmentParameteriv(kDrawFramebuffer, 0x0405 /*BACK*/, 0x8210 /*COLOR_ENCODING*/, &enc);
    gl.BindFramebuffer(kFramebuffer, g_vfbo);
    LOG_I("window framebuffer color encoding: %s", enc == 0x8C40 ? "sRGB" : enc == 0x2601 ? "linear" : "unknown");
    const char* ext = reinterpret_cast<const char*>(gl.GetString(0x1F03));
    if (ext && (std::strstr(ext, "sRGB_write_control") || std::strstr(ext, "framebuffer_sRGB"))) {
        gl.Disable(0x8DB9);   // GL_FRAMEBUFFER_SRGB(_EXT)
        LOG_I("sRGB write conversion disabled");
    }
    gl.GetIntegerv(0x8D57 /*MAX_SAMPLES*/, &g_max_samples);
    LOG_I("MSAA: up to %dx", g_max_samples);
    while (gl.GetError() != 0) {}   // don't leak setup errors into the game's glGetError()
}

// ---- anti-aliasing: multisampled twins of the game's render targets ------------------------------
// The game renders its 3D scenes into its own framebuffer (colour texture + depth renderbuffer) and
// composites that onto the screen. Like EXT_multisampled_render_to_texture: while the game has such a
// framebuffer bound, it really draws into a multisampled twin, which is resolved into the game's
// texture when the game switches away (and the screen's twin before each present).
GLenum g_active_unit = 0x84C0;
std::unordered_map<GLenum, GLuint> g_unit_tex;          // TEXTURE_2D binding per texture unit
struct TexInfo { int w = 0, h = 0; GLint ifmt = 0; GLenum fmt = 0, type = 0; };
std::unordered_map<GLuint, TexInfo> g_tex;
GLuint g_bound_rb = 0;
struct GameFbo {
    GLuint color_tex = 0;
    bool has_depth = false;
    GLuint ms_fbo = 0, ms_color = 0, ms_depth = 0;
    int samples = 0, w = 0, h = 0;
    bool dirty = false;
    int bad_samples = 0, bad_w = 0, bad_h = 0;   // the twin that could not be made (not tried again)
    GLenum bad_fmt = 0;
};
std::unordered_map<GLuint, GameFbo> g_fbos;             // key: the game's framebuffer id (0 = screen)
GLuint g_game_fbo = 0;                                   // the game's current framebuffer binding

GLuint real_fbo(GLuint fb) { return fb == 0 ? g_vfbo : fb; }

GLenum ms_color_format(const TexInfo& t) {
    switch (t.ifmt) {
    case 0x8058: case 0x8051: case 0x8D62: case 0x8056: case 0x8057: return static_cast<GLenum>(t.ifmt);   // sized
    default: break;
    }
    if (t.type == kUByte) return t.fmt == 0x1907 /*RGB*/ ? 0x8051 /*RGB8*/ : t.fmt == kRGBA ? 0x8058 /*RGBA8*/ : 0;
    if (t.type == 0x8363) return 0x8D62;   // RGB565
    if (t.type == 0x8033) return 0x8056;   // RGBA4
    if (t.type == 0x8034) return 0x8057;   // RGB5_A1
    return 0;
}

void drop_twin(GameFbo& f) {
    if (f.ms_fbo) gl.DeleteFramebuffers(1, &f.ms_fbo);
    if (f.ms_color) gl.DeleteRenderbuffers(1, &f.ms_color);
    if (f.ms_depth) gl.DeleteRenderbuffers(1, &f.ms_depth);
    f.ms_fbo = f.ms_color = f.ms_depth = 0;
    f.samples = 0;
    f.dirty = false;
}

// The multisampled twin for the game's framebuffer `fb`, or 0 (MSAA off / not a 3D target).
GLuint twin_for(GLuint fb) {
    const int want = std::min(g_msaa_req.load(), g_max_samples);
    auto it = g_fbos.find(fb);
    if (fb == 0 && it == g_fbos.end()) {
        GameFbo f;
        f.has_depth = true;
        it = g_fbos.emplace(0, f).first;
    }
    if (it == g_fbos.end()) return 0;
    GameFbo& f = it->second;
    int w, h;
    GLenum cfmt;
    if (fb == 0) {
        w = g_w;
        h = g_h;
        cfmt = 0x8058;
    } else {
        auto t = g_tex.find(f.color_tex);
        if (!f.has_depth || t == g_tex.end() || t->second.w <= 0) return 0;   // 2D/post passes: leave alone
        w = t->second.w;
        h = t->second.h;
        cfmt = ms_color_format(t->second);
        if (!cfmt) return 0;
    }
    if (want < 2) {
        if (f.ms_fbo) drop_twin(f);
        return 0;
    }
    if (f.ms_fbo && f.samples == want && f.w == w && f.h == h) return f.ms_fbo;
    if (f.bad_samples == want && f.bad_w == w && f.bad_h == h && f.bad_fmt == cfmt) return 0;   // failed before
    drop_twin(f);
    GLint prev_rb = 0;
    gl.GetIntegerv(0x8CA7 /*RENDERBUFFER_BINDING*/, &prev_rb);
    gl.GenRenderbuffers(1, &f.ms_color);
    gl.BindRenderbuffer(kRenderbuffer, f.ms_color);
    gl.RenderbufferStorageMultisample(kRenderbuffer, want, cfmt, w, h);
    gl.GenRenderbuffers(1, &f.ms_depth);
    gl.BindRenderbuffer(kRenderbuffer, f.ms_depth);
    gl.RenderbufferStorageMultisample(kRenderbuffer, want, 0x88F0 /*DEPTH24_STENCIL8*/, w, h);
    gl.BindRenderbuffer(kRenderbuffer, static_cast<GLuint>(prev_rb));
    gl.GenFramebuffers(1, &f.ms_fbo);
    gl.BindFramebuffer(kFramebuffer, f.ms_fbo);
    gl.FramebufferRenderbuffer(kFramebuffer, 0x8CE0, kRenderbuffer, f.ms_color);
    gl.FramebufferRenderbuffer(kFramebuffer, 0x8D00, kRenderbuffer, f.ms_depth);
    gl.FramebufferRenderbuffer(kFramebuffer, 0x8D20, kRenderbuffer, f.ms_depth);
    const GLenum st = gl.CheckFramebufferStatus(kFramebuffer);
    if (st != 0x8CD5) {
        LOG_W("MSAA %dx for framebuffer %u (%dx%d) not possible (status %#x); drawing without", want, fb, w, h, st);
        drop_twin(f);
        f.bad_samples = want;
        f.bad_w = w;
        f.bad_h = h;
        f.bad_fmt = cfmt;
        while (gl.GetError() != 0) {}
        return 0;
    }
    f.samples = want;
    f.w = w;
    f.h = h;
    LOG_I("MSAA %dx on %s (%dx%d, color %#x)", want, fb == 0 ? "the screen" : "a 3D render target", w, h, cfmt);
    return f.ms_fbo;
}

// Multisampled twin -> the game's texture (or the screen texture).
void resolve(GLuint fb) {
    auto it = g_fbos.find(fb);
    if (it == g_fbos.end() || !it->second.dirty || !it->second.ms_fbo) return;
    GameFbo& f = it->second;
    gl.BindFramebuffer(kReadFramebuffer, f.ms_fbo);
    gl.BindFramebuffer(kDrawFramebuffer, real_fbo(fb));
    gl.BlitFramebuffer(0, 0, f.w, f.h, 0, 0, f.w, f.h, kColorBufferBit, 0x2600);
    f.dirty = false;
}

// Bind the game's framebuffer `fb` for drawing (its twin when it has one).
void bind_game_fbo(GLuint fb) {
    const GLuint twin = twin_for(fb);
    if (twin) {
        gl.BindFramebuffer(kFramebuffer, twin);
        g_fbos[fb].dirty = true;
    } else {
        gl.BindFramebuffer(kFramebuffer, real_fbo(fb));
    }
}

// The game's current framebuffer, as its real (single-sample) object - for attach/read calls.
void use_real_target() {
    resolve(g_game_fbo);
    gl.BindFramebuffer(kFramebuffer, real_fbo(g_game_fbo));
}

// ---- final downscale: area filter (16 bilinear taps over each window pixel's footprint) ----------
GLuint g_ds_prog = 0, g_ds_vao = 0;
GLint g_ds_tex = -1, g_ds_step = -1;
bool g_ds_failed = false;

bool downscale_program() {
    if (g_ds_prog || g_ds_failed) return g_ds_prog != 0;
    static const char* vs = "#version 300 es\n"
                            "out vec2 v_uv;\n"
                            "void main() {\n"
                            "  vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
                            "  v_uv = p;\n"
                            "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
                            "}\n";
    static const char* fs = "#version 300 es\n"
                            "precision highp float;\n"
                            "in vec2 v_uv;\n"
                            "out vec4 o;\n"
                            "uniform sampler2D u_tex;\n"
                            "uniform vec2 u_step;\n"   // one window pixel, in texture coordinates
                            "void main() {\n"
                            "  vec4 s = vec4(0.0);\n"
                            "  for (int y = 0; y < 4; ++y)\n"
                            "    for (int x = 0; x < 4; ++x)\n"
                            "      s += texture(u_tex, v_uv + ((vec2(x, y) + 0.5) / 4.0 - 0.5) * u_step);\n"
                            "  o = vec4(s.rgb / 16.0, 1.0);\n"
                            "}\n";
    auto compile = [](GLenum type, const char* src) -> GLuint {
        const GLuint sh = gl.CreateShader(type);
        gl.ShaderSource(sh, 1, &src, nullptr);
        gl.CompileShader(sh);
        GLint ok = 0;
        gl.GetShaderiv(sh, 0x8B81, &ok);
        if (!ok) {
            char log[512] = {};
            gl.GetShaderInfoLog(sh, sizeof log, nullptr, log);
            LOG_W("downscale shader: %s", log);
            gl.DeleteShader(sh);
            return 0;
        }
        return sh;
    };
    const GLuint v = compile(0x8B31, vs), f = compile(0x8B30, fs);
    GLuint prog = 0;
    if (v && f) {
        prog = gl.CreateProgram();
        gl.AttachShader(prog, v);
        gl.AttachShader(prog, f);
        gl.LinkProgram(prog);
        GLint ok = 0;
        gl.GetProgramiv(prog, 0x8B82, &ok);
        if (!ok) {
            gl.DeleteProgram(prog);
            prog = 0;
        }
    }
    if (v) gl.DeleteShader(v);
    if (f) gl.DeleteShader(f);
    while (gl.GetError() != 0) {}
    if (!prog) {
        g_ds_failed = true;
        LOG_W("downscale shader unavailable; using blits");
        return false;
    }
    g_ds_prog = prog;
    g_ds_tex = gl.GetUniformLocation(prog, "u_tex");
    g_ds_step = gl.GetUniformLocation(prog, "u_step");
    gl.GenVertexArrays(1, &g_ds_vao);
    return true;
}

// Draws texture `tex` (sw x sh) into the window rectangle with the area filter. Restores GL state.
bool draw_downscaled(GLuint tex, int sw, int sh, GLint x0, GLint y0, GLint x1, GLint y1) {
    if (!downscale_program()) return false;
    GLint prog = 0, vao = 0, unit = 0, tex0 = 0, vp[4];
    gl.GetIntegerv(0x8B8D, &prog);   // CURRENT_PROGRAM
    gl.GetIntegerv(0x85B5, &vao);    // VERTEX_ARRAY_BINDING
    gl.GetIntegerv(0x84E0, &unit);   // ACTIVE_TEXTURE
    gl.GetIntegerv(0x0BA2, vp);      // VIEWPORT
    const GLenum caps[] = {0x0BE2 /*BLEND*/, 0x0B71 /*DEPTH_TEST*/, 0x0B44 /*CULL_FACE*/, 0x0B90 /*STENCIL_TEST*/};
    GLboolean was[4];
    for (int i = 0; i < 4; ++i) {
        was[i] = gl.IsEnabled(caps[i]);
        gl.Disable(caps[i]);
    }
    gl.ActiveTexture(0x84C0);
    gl.GetIntegerv(0x8069, &tex0);
    gl.BindFramebuffer(kDrawFramebuffer, 0);
    gl.Viewport(x0, y0, x1 - x0, y1 - y0);
    gl.UseProgram(g_ds_prog);
    gl.BindVertexArray(g_ds_vao);
    gl.BindTexture(kTexture2D, tex);
    gl.Uniform1i(g_ds_tex, 0);
    const GLfloat step[2] = {static_cast<GLfloat>(sw) / static_cast<GLfloat>(x1 - x0) / static_cast<GLfloat>(sw),
                             static_cast<GLfloat>(sh) / static_cast<GLfloat>(y1 - y0) / static_cast<GLfloat>(sh)};
    gl.Uniform2fv(g_ds_step, 1, step);
    gl.DrawArrays(0x0005 /*TRIANGLE_STRIP*/, 0, 4);
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex0));
    gl.ActiveTexture(static_cast<GLenum>(unit));
    gl.BindVertexArray(static_cast<GLuint>(vao));
    gl.UseProgram(static_cast<GLuint>(prog));
    gl.Viewport(vp[0], vp[1], vp[2], vp[3]);
    for (int i = 0; i < 4; ++i)
        if (was[i]) gl.Enable(caps[i]);
    return true;
}

// ---- widescreen: a backdrop for what the 3D scene leaves empty -----------------------------------
// The game draws its 3D scene into its own render target (cleared to black) and copies it under the
// UI afterwards. With a landscape screen its maps end inside the view (they were made for a portrait
// screen). On the scenes the game patch asks for (the quest maps), right after the game clears that
// target it gets a backdrop made from the previous frame's scene, and the game draws over it: the
// scenery covers it, see-through layers (clouds) blend with it, and where nothing is drawn it shows.
// Beside the 3:4 column the game lays out for (where its maps are complete) the backdrop is the
// scenery just inside the column's edge, mirrored outwards and stretched evenly (at the same height,
// so horizon, hills and ground carry on); only a band near the edge is used, so the player's figure
// in the middle is not repeated. Inside the column (empty spots there) it is a blur
// that spreads the scenery's colours, within a few frames as each backdrop comes from one that had one.
bool g_fill_allowed = false;         // widescreen
std::atomic<bool> g_fill_scene{false};   // the game patch: this scene wants it
GLuint g_scene_fb = 0;               // this frame's 3D scene target: the first full-size game target
bool g_scene_done = false;           // cleared with colour + depth; its pass is over once it is left
std::uint64_t g_scene_draws = 0;
bool g_fill_ready = false;           // a blurred scene is waiting for the next clear
int g_fill_w = 0, g_fill_h = 0;
GLuint g_fill_prog = 0, g_fill_vao = 0;
GLint g_fill_a = -1, g_fill_b = -1, g_fill_c = -1, g_fill_s = -1, g_fill_col = -1;
std::atomic<bool> g_fill_reset{false};   // a new scene: forget the last one's backdrop
bool g_fill_failed = false;
struct FillScratch { GLuint fbo = 0, tex = 0; int w = 0, h = 0; };
FillScratch g_fill_scr[8];
int g_fill_fine = -1, g_fill_mid = -1, g_fill_coarse = -1;   // the levels the backdrop mixes (about 240,
                                                             // 60 and 15 wide: the coarse ones spread colour fast)

bool fill_active() { return g_fill_allowed && g_fill_scene.load(); }

bool fill_program() {
    if (g_fill_prog || g_fill_failed) return g_fill_prog != 0;
    static const char* vs = "#version 300 es\n"
                            "out vec2 v_uv;\n"
                            "void main() {\n"
                            "  vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
                            "  v_uv = p;\n"
                            "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
                            "}\n";
    static const char* fs = "#version 300 es\n"
                            "precision mediump float;\n"
                            "in vec2 v_uv;\n"
                            "out vec4 o;\n"
                            "uniform sampler2D u_a;\n"
                            "uniform sampler2D u_b;\n"
                            "uniform sampler2D u_c;\n"
                            "uniform sampler2D u_s;\n"   // the scene at half size (sharp)
                            "uniform vec2 u_col;\n"      // the column's edges (texture x)
                            "void main() {\n"
                            "  vec3 blur = texture(u_a, v_uv).rgb * 0.3 + texture(u_b, v_uv).rgb * 0.3 + texture(u_c, v_uv).rgb * 0.4;\n"
                            "  float d = max(u_col.x - v_uv.x, v_uv.x - u_col.y);\n"   // distance outside the column
                            "  if (d <= 0.0) { o = vec4(blur, 1.0); return; }\n"
                            // the band: a third of the column from its edge (the figure in the middle and its
                            // circle stay out); the whole side maps onto it evenly (2x at 16:9)
                            "  float band = (u_col.y - u_col.x) * 0.33;\n"
                            "  float r = d * min(1.0, band / max(u_col.x, 0.001));\n"
                            "  float sx = v_uv.x < u_col.x ? u_col.x + r : u_col.y - r;\n"
                            "  vec3 m = texture(u_s, vec2(sx, v_uv.y)).rgb;\n"
                            "  o = vec4(mix(blur, m, smoothstep(0.0, 0.015, d)), 1.0);\n"
                            "}\n";
    auto compile = [](GLenum type, const char* src) -> GLuint {
        const GLuint sh = gl.CreateShader(type);
        gl.ShaderSource(sh, 1, &src, nullptr);
        gl.CompileShader(sh);
        GLint ok = 0;
        gl.GetShaderiv(sh, 0x8B81, &ok);
        if (!ok) {
            char log[512] = {};
            gl.GetShaderInfoLog(sh, sizeof log, nullptr, log);
            LOG_W("widescreen backdrop shader: %s", log);
            gl.DeleteShader(sh);
            return 0;
        }
        return sh;
    };
    const GLuint v = compile(0x8B31, vs), f = compile(0x8B30, fs);
    GLuint prog = 0;
    if (v && f) {
        prog = gl.CreateProgram();
        gl.AttachShader(prog, v);
        gl.AttachShader(prog, f);
        gl.LinkProgram(prog);
        GLint ok = 0;
        gl.GetProgramiv(prog, 0x8B82, &ok);
        if (!ok) {
            gl.DeleteProgram(prog);
            prog = 0;
        }
    }
    if (v) gl.DeleteShader(v);
    if (f) gl.DeleteShader(f);
    while (gl.GetError() != 0) {}
    if (!prog) {
        g_fill_failed = true;
        LOG_W("widescreen backdrop unavailable");
        return false;
    }
    g_fill_prog = prog;
    g_fill_a = gl.GetUniformLocation(prog, "u_a");
    g_fill_b = gl.GetUniformLocation(prog, "u_b");
    g_fill_c = gl.GetUniformLocation(prog, "u_c");
    g_fill_s = gl.GetUniformLocation(prog, "u_s");
    g_fill_col = gl.GetUniformLocation(prog, "u_col");
    gl.GenVertexArrays(1, &g_fill_vao);
    return true;
}

// The scene target `fb` was just left (its pass is over): keep a blurred copy for the next frame.
void fill_capture(GLuint fb) {
    auto it = g_fbos.find(fb);
    if (it == g_fbos.end()) return;
    GameFbo& f = it->second;
    const auto t = g_tex.find(f.color_tex);
    if (t == g_tex.end() || t->second.w <= 0) return;
    GLint rfb = 0, dfb = 0, tex0 = 0, unit = 0;
    gl.GetIntegerv(kReadFbBinding, &rfb);
    gl.GetIntegerv(kDrawFbBinding, &dfb);
    gl.GetIntegerv(0x84E0, &unit);
    gl.ActiveTexture(0x84C0);
    gl.GetIntegerv(0x8069, &tex0);
    const GLboolean scissor = gl.IsEnabled(kScissorTest);
    gl.Disable(kScissorTest);
    resolve(fb);   // the multisampled twin -> the game's texture
    GLuint src = real_fbo(fb);
    int sw = t->second.w, sh = t->second.h;
    g_fill_fine = g_fill_mid = g_fill_coarse = -1;
    for (int i = 0; i < 8 && sw > 15; ++i) {   // halve: each 2:1 linear blit averages 2x2 pixels
        FillScratch& sc = g_fill_scr[i];
        const int nw = std::max(1, sw / 2), nh = std::max(1, sh / 2);
        if (sc.w != nw || sc.h != nh) {
            if (!sc.fbo) gl.GenFramebuffers(1, &sc.fbo);
            if (!sc.tex) gl.GenTextures(1, &sc.tex);
            gl.BindTexture(kTexture2D, sc.tex);
            gl.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRGBA), nw, nh, 0, kRGBA, kUByte, nullptr);
            gl.TexParameteri(kTexture2D, 0x2801, static_cast<GLint>(kLinear));
            gl.TexParameteri(kTexture2D, 0x2800, static_cast<GLint>(kLinear));
            gl.TexParameteri(kTexture2D, 0x2802, 0x812F);   // WRAP_S: CLAMP_TO_EDGE
            gl.TexParameteri(kTexture2D, 0x2803, 0x812F);   // WRAP_T
            gl.BindFramebuffer(kDrawFramebuffer, sc.fbo);
            gl.FramebufferTexture2D(kDrawFramebuffer, 0x8CE0, kTexture2D, sc.tex, 0);
            sc.w = nw;
            sc.h = nh;
        }
        gl.BindFramebuffer(kReadFramebuffer, src);
        gl.BindFramebuffer(kDrawFramebuffer, sc.fbo);
        gl.BlitFramebuffer(0, 0, sw, sh, 0, 0, nw, nh, kColorBufferBit, kLinear);
        src = sc.fbo;
        sw = nw;
        sh = nh;
        if (g_fill_fine < 0 && nw <= 240) g_fill_fine = i;
        if (g_fill_mid < 0 && nw <= 60) g_fill_mid = i;
        g_fill_coarse = i;
    }
    g_fill_ready = g_fill_fine >= 0 && g_fill_mid >= 0;
    g_fill_w = t->second.w;
    g_fill_h = t->second.h;
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex0));
    gl.ActiveTexture(static_cast<GLenum>(unit));
    if (scissor) gl.Enable(kScissorTest);
    gl.BindFramebuffer(kReadFramebuffer, static_cast<GLuint>(rfb));
    gl.BindFramebuffer(kDrawFramebuffer, static_cast<GLuint>(dfb));
}

// The game just cleared its scene target (bound for drawing): put the backdrop in it.
void fill_backdrop(int w, int h) {
    if (g_fill_reset.exchange(false)) g_fill_ready = false;
    if (!g_fill_ready || g_fill_w != w || g_fill_h != h || !fill_program()) return;
    GLint prog = 0, vao = 0, unit = 0, tex0 = 0, tex1 = 0, tex2 = 0, tex3 = 0, vp[4];
    GLboolean dmask = 0, cm[4];
    gl.GetIntegerv(0x8B8D, &prog);
    gl.GetIntegerv(0x85B5, &vao);
    gl.GetIntegerv(0x84E0, &unit);
    gl.GetIntegerv(0x0BA2, vp);
    gl.GetBooleanv(0x0B72, &dmask);
    gl.GetBooleanv(kColorWritemask, cm);
    const GLenum caps[] = {0x0BE2 /*BLEND*/, 0x0B71 /*DEPTH_TEST*/, 0x0B44 /*CULL_FACE*/, 0x0B90 /*STENCIL_TEST*/,
                           kScissorTest};
    GLboolean was[5];
    for (int i = 0; i < 5; ++i) {
        was[i] = gl.IsEnabled(caps[i]);
        gl.Disable(caps[i]);
    }
    gl.Viewport(0, 0, w, h);
    gl.DepthMask(0);
    gl.ColorMask(1, 1, 1, 1);
    gl.UseProgram(g_fill_prog);
    gl.BindVertexArray(g_fill_vao);
    gl.ActiveTexture(0x84C3);
    gl.GetIntegerv(0x8069, &tex3);
    gl.BindTexture(kTexture2D, g_fill_scr[0].tex);   // half size
    gl.ActiveTexture(0x84C2);
    gl.GetIntegerv(0x8069, &tex2);
    gl.BindTexture(kTexture2D, g_fill_scr[g_fill_coarse].tex);
    gl.ActiveTexture(0x84C1);
    gl.GetIntegerv(0x8069, &tex1);
    gl.BindTexture(kTexture2D, g_fill_scr[g_fill_mid].tex);
    gl.ActiveTexture(0x84C0);
    gl.GetIntegerv(0x8069, &tex0);
    gl.BindTexture(kTexture2D, g_fill_scr[g_fill_fine].tex);
    gl.Uniform1i(g_fill_a, 0);
    gl.Uniform1i(g_fill_b, 1);
    gl.Uniform1i(g_fill_c, 2);
    gl.Uniform1i(g_fill_s, 3);
    const float half = std::clamp(static_cast<float>(g_vh) * 0.75f / static_cast<float>(g_vw), 0.2f, 1.0f) / 2;
    const GLfloat col[2] = {0.5f - half, 0.5f + half};
    gl.Uniform2fv(g_fill_col, 1, col);
    gl.DrawArrays(0x0005 /*TRIANGLE_STRIP*/, 0, 4);
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex0));
    gl.ActiveTexture(0x84C1);
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex1));
    gl.ActiveTexture(0x84C2);
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex2));
    gl.ActiveTexture(0x84C3);
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex3));
    gl.ActiveTexture(static_cast<GLenum>(unit));
    gl.BindVertexArray(static_cast<GLuint>(vao));
    gl.UseProgram(static_cast<GLuint>(prog));
    gl.Viewport(vp[0], vp[1], vp[2], vp[3]);
    gl.DepthMask(dmask);
    gl.ColorMask(cm[0], cm[1], cm[2], cm[3]);
    for (int i = 0; i < 5; ++i)
        if (was[i]) gl.Enable(caps[i]);
}

// ---- widescreen: the bottom bands carried on past the column -----------------------------------------
// The footer and the quest maps' area panel end just outside the 3:4 column with a straight side. When
// the game patch reports them (m72://widescreen-bands/...), after the game has drawn its UI (into its
// own target, just before that is copied to the screen) each side gets a shoulder: a curve that starts
// on the band's top edge at |x| = xs with the band's slope there, crests and comes down onto the bottom
// of the screen. Its pixels take the band's own colours from the same frame: the column at xs, at the
// same depth below the band's edge, so rim, gradient, dimming and fades all match. The band's own end
// beyond xs (it curls up, with an end trim and a straight side) is covered above the curve with what
// is just inside xs, mirrored about it (seamless there).
struct Bands {
    bool on = false;
    float unit = 0;              // design pixels per UI unit (the game's calcScreenScale)
    float xs = 2.0f, slope = 0.43f, land = 4.3f;   // UI units: sample column, edge slope there, landing x
    bool foot = false, panel = false;
    float foot_y = 0, panel_y = 0;                 // the bands' top edges at |x| = xs
    float foot_a = 1, panel_a = 1;                 // their fade
    float foot_ex = 0, foot_ey = 0, panel_ex = 0, panel_ey = 0;   // their own ends (they curl up): x, top y
};
std::mutex g_bands_mu;
Bands g_bands;
bool g_bands_done = false;           // this frame
bool g_cur_full = false;             // the game's current target is full-size (not the screen)
GLuint g_ui_fb = 0;                  // this frame's last full-size game target drawn into (the UI's)
GLuint g_band_prog = 0, g_band_vao = 0;
GLint g_bu_ui = -1, g_bu_size = -1, g_bu_ppu = -1, g_bu_geo = -1, g_bu_foot = -1, g_bu_panel = -1;
bool g_band_failed = false;
FillScratch g_band_copy;             // a copy of the UI target (the shoulders read it while drawing into it)

bool band_program() {
    if (g_band_prog || g_band_failed) return g_band_prog != 0;
    static const char* vs = "#version 300 es\n"
                            "out vec2 v_uv;\n"
                            "void main() {\n"
                            "  vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
                            "  v_uv = p;\n"
                            "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
                            "}\n";
    static const char* fs = "#version 300 es\n"
                            "precision highp float;\n"
                            "in vec2 v_uv;\n"
                            "out vec4 o;\n"
                            "uniform sampler2D u_ui;\n"   // a copy of the UI so far
                            "uniform vec2 u_size;\n"   // target size, pixels
                            "uniform float u_ppu;\n"   // pixels per UI unit
                            "uniform vec3 u_geo;\n"   // xs, slope, landing x (UI units)
                            "uniform vec4 u_foot;\n"   // edge y at xs, alpha, the band's end x, its top y there
                            "uniform vec4 u_panel;\n"
                            "float curve(vec4 b, float u, float len, float ybot) {\n"   // from the edge with its slope, a crest, down
                            "  float a = u_geo.y * len;\n"
                            "  float k = b.x + a - ybot;\n"
                            "  return b.x + a * u - k * u * u;\n"
                            "}\n"
                            "vec4 over(vec4 top, vec4 under) {\n"
                            "  float A = top.a + under.a * (1.0 - top.a);\n"
                            "  if (A <= 0.0) return vec4(0.0);\n"
                            "  return vec4((top.rgb * top.a + under.rgb * under.a * (1.0 - top.a)) / A, A);\n"
                            "}\n"
                            "void main() {\n"
                            "  vec2 p = (v_uv - 0.5) * u_size / u_ppu;\n"   // UI units, centre origin, y up
                            "  float ax = abs(p.x);\n"
                            "  if (ax <= u_geo.x) discard;\n"
                            "  float len = max(u_geo.z - u_geo.x, 0.1);\n"
                            "  float u = (ax - u_geo.x) / len;\n"
                            "  float ybot = -0.5 * u_size.y / u_ppu - 0.12;\n"   // lands just below the screen
                            "  float sx = sign(p.x);\n"
                            "  float col = (sx * u_geo.x * u_ppu - sx * 0.5) / u_size.x + 0.5;\n"   // the bands' column at xs
                            // mirrored about xs, squeezed: it reads at most 0.15 units inside (clear of the footer's buttons)
                            "  vec2 mir = vec2(sx * (u_geo.x - 0.35 * (ax - u_geo.x)), p.y) * u_ppu / u_size + 0.5;\n"
                            "  vec4 acc = vec4(texture(u_ui, mir).rgb, 0.0);\n"
                            "  vec4 lay[2];\n"
                            "  lay[0] = u_panel;\n"
                            "  lay[1] = u_foot;\n"
                            "  float dd[2];\n"
                            "  for (int i = 0; i < 2; ++i) {\n"   // the band's own curled-up end, above the curve: what is inside xs, mirrored
                            "    vec4 b = lay[i];\n"
                            "    dd[i] = (curve(b, u, len, ybot) - p.y) * u_ppu;\n"   // pixels below the curve
                            "    if (b.y <= 0.0) continue;\n"
                            "    float ex = 1.0 - smoothstep(b.z + 0.01, b.z + 0.09, ax);\n"
                            "    float ey = 1.0 - smoothstep(b.w + 0.01, b.w + 0.09, p.y);\n"
                            "    ey *= step(curve(b, u, len, ybot) - 0.05, p.y);\n"   // only just above the curve
                            "    acc.a = max(acc.a, ex * ey * b.y);\n"
                            "  }\n"
                            "  for (int i = 0; i < 2; ++i) {\n"   // the shoulders: panel, then the footer over it
                            "    vec4 b = lay[i];\n"
                            "    if (b.y <= 0.0) continue;\n"
                            "    float cov = clamp(dd[i] + 0.5, 0.0, 1.0) * b.y;\n"
                            "    if (cov <= 0.0) continue;\n"
                            "    float sy = b.x * u_ppu + 0.5 * u_size.y - max(dd[i], 0.5);\n"   // the same depth below the edge
                            "    acc = over(vec4(texture(u_ui, vec2(col, sy / u_size.y)).rgb, cov), acc);\n"
                            "  }\n"
                            "  if (acc.a <= 0.0) discard;\n"
                            "  o = acc;\n"
                            "}\n";
    auto compile = [](GLenum type, const char* src) -> GLuint {
        const GLuint sh = gl.CreateShader(type);
        gl.ShaderSource(sh, 1, &src, nullptr);
        gl.CompileShader(sh);
        GLint ok = 0;
        gl.GetShaderiv(sh, 0x8B81, &ok);
        if (!ok) {
            char log[512] = {};
            gl.GetShaderInfoLog(sh, sizeof log, nullptr, log);
            LOG_W("widescreen band shader: %s", log);
            gl.DeleteShader(sh);
            return 0;
        }
        return sh;
    };
    const GLuint v = compile(0x8B31, vs), f = compile(0x8B30, fs);
    GLuint prog = 0;
    if (v && f) {
        prog = gl.CreateProgram();
        gl.AttachShader(prog, v);
        gl.AttachShader(prog, f);
        gl.LinkProgram(prog);
        GLint ok = 0;
        gl.GetProgramiv(prog, 0x8B82, &ok);
        if (!ok) {
            gl.DeleteProgram(prog);
            prog = 0;
        }
    }
    if (v) gl.DeleteShader(v);
    if (f) gl.DeleteShader(f);
    while (gl.GetError() != 0) {}
    if (!prog) {
        g_band_failed = true;
        LOG_W("widescreen bands unavailable");
        return false;
    }
    g_band_prog = prog;
    g_bu_ui = gl.GetUniformLocation(prog, "u_ui");
    g_bu_size = gl.GetUniformLocation(prog, "u_size");
    g_bu_ppu = gl.GetUniformLocation(prog, "u_ppu");
    g_bu_geo = gl.GetUniformLocation(prog, "u_geo");
    g_bu_foot = gl.GetUniformLocation(prog, "u_foot");
    g_bu_panel = gl.GetUniformLocation(prog, "u_panel");
    gl.GenVertexArrays(1, &g_band_vao);
    return true;
}

// The game is about to copy its UI target `fb` to the screen: draw the shoulders into it first.
void draw_bands(GLuint fb) {
    Bands b;
    {
        std::lock_guard lk(g_bands_mu);
        b = g_bands;
    }
    if (!b.on || b.unit <= 0 || (!b.foot && !b.panel)) return;
    auto it = g_fbos.find(fb);
    if (it == g_fbos.end()) return;
    GameFbo& f = it->second;
    const auto t = g_tex.find(f.color_tex);
    if (t == g_tex.end() || t->second.w != g_w || t->second.h != g_h || !band_program()) return;
    const int w = g_w, h = g_h;
    const float ppu = b.unit * static_cast<float>(h) / static_cast<float>(g_vh);
    GLint rfb = 0, dfb = 0, prog = 0, vao = 0, unit = 0, tex0 = 0, vp[4], bsrc = 0, bdst = 0, beq = 0, beqa = 0;
    GLboolean dmask = 0, cm[4];
    gl.GetIntegerv(kReadFbBinding, &rfb);
    gl.GetIntegerv(kDrawFbBinding, &dfb);
    gl.GetIntegerv(0x8B8D, &prog);
    gl.GetIntegerv(0x85B5, &vao);
    gl.GetIntegerv(0x84E0, &unit);
    gl.GetIntegerv(0x0BA2, vp);
    gl.GetIntegerv(0x80C9, &bsrc);    // BLEND_SRC_RGB
    gl.GetIntegerv(0x80C8, &bdst);    // BLEND_DST_RGB
    gl.GetIntegerv(0x8009, &beq);     // BLEND_EQUATION_RGB
    gl.GetIntegerv(0x883D, &beqa);    // BLEND_EQUATION_ALPHA
    gl.GetBooleanv(0x0B72, &dmask);
    gl.GetBooleanv(kColorWritemask, cm);
    const GLenum caps[] = {0x0BE2 /*BLEND*/, 0x0B71 /*DEPTH_TEST*/, 0x0B44 /*CULL_FACE*/, 0x0B90 /*STENCIL_TEST*/,
                           kScissorTest};
    GLboolean was[5];
    for (int i = 0; i < 5; ++i) {
        was[i] = gl.IsEnabled(caps[i]);
        gl.Disable(caps[i]);
    }
    gl.ActiveTexture(0x84C0);
    gl.GetIntegerv(0x8069, &tex0);
    // a copy of the UI so far (resolved)
    const bool twin = f.ms_fbo && f.samples >= 2;
    if (twin) {
        f.dirty = true;
        resolve(fb);
    }
    FillScratch& sc = g_band_copy;
    if (sc.w != w || sc.h != h) {
        if (!sc.fbo) gl.GenFramebuffers(1, &sc.fbo);
        if (!sc.tex) gl.GenTextures(1, &sc.tex);
        gl.BindTexture(kTexture2D, sc.tex);
        gl.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRGBA), w, h, 0, kRGBA, kUByte, nullptr);
        gl.TexParameteri(kTexture2D, 0x2801, static_cast<GLint>(kLinear));
        gl.TexParameteri(kTexture2D, 0x2800, static_cast<GLint>(kLinear));
        gl.TexParameteri(kTexture2D, 0x2802, 0x812F);
        gl.TexParameteri(kTexture2D, 0x2803, 0x812F);
        gl.BindFramebuffer(kDrawFramebuffer, sc.fbo);
        gl.FramebufferTexture2D(kDrawFramebuffer, 0x8CE0, kTexture2D, sc.tex, 0);
        sc.w = w;
        sc.h = h;
    }
    gl.BindFramebuffer(kReadFramebuffer, real_fbo(fb));
    gl.BindFramebuffer(kDrawFramebuffer, sc.fbo);
    gl.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, kColorBufferBit, 0x2600);
    // the shoulders, into the target the UI was drawn in
    gl.BindFramebuffer(kFramebuffer, twin ? f.ms_fbo : real_fbo(fb));
    gl.Viewport(0, 0, w, h);
    gl.Enable(0x0BE2);
    gl.BlendEquationSeparate(0x8006, 0x8006);   // FUNC_ADD
    gl.BlendFunc(0x0302 /*SRC_ALPHA*/, 0x0303 /*ONE_MINUS_SRC_ALPHA*/);
    gl.DepthMask(0);
    gl.ColorMask(1, 1, 1, 1);
    gl.UseProgram(g_band_prog);
    gl.BindVertexArray(g_band_vao);
    gl.BindTexture(kTexture2D, sc.tex);
    gl.Uniform1i(g_bu_ui, 0);
    const GLfloat size[2] = {static_cast<GLfloat>(w), static_cast<GLfloat>(h)};
    gl.Uniform2fv(g_bu_size, 1, size);
    gl.Uniform1fv(g_bu_ppu, 1, &ppu);
    const GLfloat geo[3] = {b.xs, b.slope, b.land};
    gl.Uniform3fv(g_bu_geo, 1, geo);
    const GLfloat foot[4] = {b.foot_y, b.foot ? b.foot_a : 0.0f, b.foot_ex, b.foot_ey};
    const GLfloat panel[4] = {b.panel_y, b.panel ? b.panel_a : 0.0f, b.panel_ex, b.panel_ey};
    gl.Uniform4fv(g_bu_foot, 1, foot);
    gl.Uniform4fv(g_bu_panel, 1, panel);
    gl.DrawArrays(0x0005 /*TRIANGLE_STRIP*/, 0, 4);
    if (twin) {
        f.dirty = true;
        resolve(fb);
    }
    gl.BindTexture(kTexture2D, static_cast<GLuint>(tex0));
    gl.ActiveTexture(static_cast<GLenum>(unit));
    gl.BindVertexArray(static_cast<GLuint>(vao));
    gl.UseProgram(static_cast<GLuint>(prog));
    gl.Viewport(vp[0], vp[1], vp[2], vp[3]);
    gl.BlendFunc(static_cast<GLenum>(bsrc), static_cast<GLenum>(bdst));
    gl.BlendEquationSeparate(static_cast<GLenum>(beq), static_cast<GLenum>(beqa));
    gl.DepthMask(dmask);
    gl.ColorMask(cm[0], cm[1], cm[2], cm[3]);
    for (int i = 0; i < 5; ++i)
        if (was[i]) gl.Enable(caps[i]);
    gl.BindFramebuffer(kReadFramebuffer, static_cast<GLuint>(rfb));
    gl.BindFramebuffer(kDrawFramebuffer, static_cast<GLuint>(dfb));
}

// Before each game draw: note the UI's target; on the first draw into the screen, the shoulders.
void before_draw() {
    if (g_game_fbo != 0) {
        if (g_cur_full) g_ui_fb = g_game_fbo;
    } else if (!g_bands_done && g_ui_fb) {
        g_bands_done = true;
        draw_bands(g_ui_fb);
    }
}

// What actually reaches the window (back buffer after present), for verifying color handling.
void save_window_capture(const std::string& path) {
    int pw = 0, ph = 0;
    window::drawable_size(&pw, &ph);
    if (pw <= 0 || ph <= 0) return;
    std::vector<std::uint8_t> px(static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph) * 4);
    gl.BindFramebuffer(kReadFramebuffer, 0);
    gl.ReadPixels(0, 0, pw, ph, kRGBA, kUByte, px.data());
    const std::size_t row = static_cast<std::size_t>(pw) * 4;
    std::vector<std::uint8_t> flipped(px.size());
    for (int y = 0; y < ph; ++y)
        std::memcpy(&flipped[static_cast<std::size_t>(y) * row], &px[static_cast<std::size_t>(ph - 1 - y) * row], row);
    for (std::size_t i = 3; i < flipped.size(); i += 4) flipped[i] = 255;
    if (stbi_write_png(path.c_str(), pw, ph, 4, flipped.data(), static_cast<int>(row)))
        LOG_I("window capture saved: %s", path.c_str());
}
std::vector<std::string> g_window_shots;   // filled by eglSwapBuffers, consumed inside present()

void save_screenshot(const std::string& path) {
    std::vector<std::uint8_t> px(static_cast<std::size_t>(g_w) * static_cast<std::size_t>(g_h) * 4);
    GLint prev = 0;
    gl.GetIntegerv(kReadFbBinding, &prev);
    gl.BindFramebuffer(kReadFramebuffer, g_vfbo);
    gl.ReadPixels(0, 0, g_w, g_h, kRGBA, kUByte, px.data());
    gl.BindFramebuffer(kReadFramebuffer, static_cast<GLuint>(prev));
    const std::size_t row = static_cast<std::size_t>(g_w) * 4;
    std::vector<std::uint8_t> flipped(px.size());
    for (int y = 0; y < g_h; ++y)
        std::memcpy(&flipped[static_cast<std::size_t>(y) * row], &px[static_cast<std::size_t>(g_h - 1 - y) * row], row);
    for (std::size_t i = 3; i < flipped.size(); i += 4) flipped[i] = 255;   // opaque
    if (stbi_write_png(path.c_str(), g_w, g_h, 4, flipped.data(), static_cast<int>(row)))
        LOG_I("screenshot saved: %s", path.c_str());
    else LOG_W("screenshot failed: %s", path.c_str());
}

// ---- overlays (host-drawn images over the game) ----
struct Overlay {
    m72::gles::OverlayImage img;
    bool active = false;
    GLuint tex = 0;
    int tex_w = 0, tex_h = 0;
    std::uint64_t uploaded = ~0ull;
};
std::mutex g_ov_mu;
Overlay g_ov[m72::gles::kOverlayLayers];
GLuint g_ov_fbo = 0;

// ---- window background ----
struct Background {
    std::shared_ptr<const std::vector<std::uint8_t>> rgba;   // pending upload (set_background / _image)
    int w = 0, h = 0;
    std::uint64_t version = 0;
} g_bg;
std::mutex g_bg_mu;
GLuint g_bg_tex = 0;
int g_bg_tw = 0, g_bg_th = 0;
std::uint64_t g_bg_uploaded = 0;

// Fills the window with the background image (scaled to cover, centred), or black.
void draw_background(int pw, int ph) {
    {
        std::lock_guard lk(g_bg_mu);
        if (g_bg.version != g_bg_uploaded) {
            g_bg_uploaded = g_bg.version;
            if (g_bg.rgba) {
                GLint prev_tex = 0, prev_unpack = 4;
                gl.GetIntegerv(0x8069, &prev_tex);
                gl.GetIntegerv(0x0CF5, &prev_unpack);
                if (!g_bg_tex) gl.GenTextures(1, &g_bg_tex);
                gl.BindTexture(kTexture2D, g_bg_tex);
                gl.PixelStorei(0x0CF5, 4);
                gl.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRGBA), g_bg.w, g_bg.h, 0, kRGBA, kUByte, g_bg.rgba->data());
                gl.TexParameteri(kTexture2D, 0x2801, static_cast<GLint>(kLinear));
                gl.TexParameteri(kTexture2D, 0x2800, static_cast<GLint>(kLinear));
                gl.BindTexture(kTexture2D, static_cast<GLuint>(prev_tex));
                gl.PixelStorei(0x0CF5, prev_unpack);
                g_bg_tw = g_bg.w;
                g_bg_th = g_bg.h;
                g_bg.rgba.reset();   // on the GPU now
            } else {
                g_bg_tw = g_bg_th = 0;
            }
        }
    }
    if (g_bg_tw <= 0 || g_bg_th <= 0) return;
    // Cover: crop the image to the window's aspect ratio.
    const float k = std::max(static_cast<float>(pw) / static_cast<float>(g_bg_tw), static_cast<float>(ph) / static_cast<float>(g_bg_th));
    const float cw = static_cast<float>(pw) / k, ch = static_cast<float>(ph) / k;
    const GLint sx0 = static_cast<GLint>((static_cast<float>(g_bg_tw) - cw) / 2), sx1 = static_cast<GLint>((static_cast<float>(g_bg_tw) + cw) / 2);
    const GLint sy0 = static_cast<GLint>((static_cast<float>(g_bg_th) - ch) / 2), sy1 = static_cast<GLint>((static_cast<float>(g_bg_th) + ch) / 2);
    if (!g_ov_fbo) gl.GenFramebuffers(1, &g_ov_fbo);
    gl.BindFramebuffer(kReadFramebuffer, g_ov_fbo);
    gl.FramebufferTexture2D(kReadFramebuffer, 0x8CE0, kTexture2D, g_bg_tex, 0);
    gl.BlitFramebuffer(sx0, sy0, sx1, sy1, 0, ph, pw, 0, kColorBufferBit, kLinear);   // rows top-down
}

// A thin gold frame around the game picture (scissored clears).
void draw_frame(const window::Rect& r, int pw, int ph) {
    if (r.w >= static_cast<float>(pw) - 1) return;   // no room beside the game
    const GLint x0 = static_cast<GLint>(r.x), x1 = static_cast<GLint>(r.x + r.w);
    const GLint y0 = static_cast<GLint>(static_cast<float>(ph) - (r.y + r.h)), y1 = static_cast<GLint>(static_cast<float>(ph) - r.y);
    const int t = std::max(2, static_cast<int>(r.w / 360.0f));
    gl.Enable(kScissorTest);
    auto box = [&](GLint x, GLint y, GLsizei w, GLsizei h, float rr, float gg, float bb) {
        gl.Scissor(x, y, w, h);
        gl.ClearColor(rr, gg, bb, 1);
        gl.Clear(kColorBufferBit);
    };
    const float dr = 0.04f, dg = 0.02f, db = 0.07f, gr = 0.69f, gg = 0.55f, gb = 0.34f;
    // dark outline, then gold
    box(x0 - 3 * t, y0 - 3 * t, x1 - x0 + 6 * t, 3 * t, dr, dg, db);
    box(x0 - 3 * t, y1, x1 - x0 + 6 * t, 3 * t, dr, dg, db);
    box(x0 - 3 * t, y0, 3 * t, y1 - y0, dr, dg, db);
    box(x1, y0, 3 * t, y1 - y0, dr, dg, db);
    box(x0 - 2 * t, y0 - 2 * t, x1 - x0 + 4 * t, t, gr, gg, gb);
    box(x0 - 2 * t, y1 + t, x1 - x0 + 4 * t, t, gr, gg, gb);
    box(x0 - 2 * t, y0 - t, t, y1 - y0 + 2 * t, gr, gg, gb);
    box(x1 + t, y0 - t, t, y1 - y0 + 2 * t, gr, gg, gb);
    gl.Disable(kScissorTest);
}

// Blits each active overlay's texture into the window (texture+FBO blits: no shaders, no draw state).
void draw_overlays(const window::Rect& r, int ph) {
    std::lock_guard lk(g_ov_mu);
    bool any = false;
    for (auto& o : g_ov) any |= o.active;
    if (!any) return;
    GLint prev_tex = 0, prev_unpack = 4;
    gl.GetIntegerv(0x8069, &prev_tex);        // TEXTURE_BINDING_2D (active unit)
    gl.GetIntegerv(0x0CF5, &prev_unpack);     // UNPACK_ALIGNMENT
    const float s = r.w / static_cast<float>(g_vw);
    for (auto& o : g_ov) {
        if (!o.active) continue;
        const auto& im = o.img;
        if (im.backdrop) {
            gl.Enable(kScissorTest);
            gl.Scissor(static_cast<GLint>(r.x), static_cast<GLint>(static_cast<float>(ph) - (r.y + r.h)),
                       static_cast<GLsizei>(r.w + 1), static_cast<GLsizei>(r.h + 1));
            gl.ClearColor(0, 0, 0, 1);
            gl.Clear(kColorBufferBit);
            gl.Disable(kScissorTest);
        }
        if (!im.rgba || im.w <= 0 || im.h <= 0) continue;
        if (!o.tex) gl.GenTextures(1, &o.tex);
        gl.BindTexture(kTexture2D, o.tex);
        if (o.uploaded != im.version) {
            gl.PixelStorei(0x0CF5, 4);
            if (o.tex_w == im.w && o.tex_h == im.h) {
                gl.TexSubImage2D(kTexture2D, 0, 0, 0, im.w, im.h, kRGBA, kUByte, im.rgba->data());
            } else {
                gl.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRGBA), im.w, im.h, 0, kRGBA, kUByte, im.rgba->data());
                gl.TexParameteri(kTexture2D, 0x2801, static_cast<GLint>(kLinear));
                gl.TexParameteri(kTexture2D, 0x2800, static_cast<GLint>(kLinear));
                o.tex_w = im.w;
                o.tex_h = im.h;
            }
            o.uploaded = im.version;
        }
        if (!g_ov_fbo) gl.GenFramebuffers(1, &g_ov_fbo);
        gl.BindFramebuffer(kReadFramebuffer, g_ov_fbo);
        gl.FramebufferTexture2D(kReadFramebuffer, 0x8CE0, kTexture2D, o.tex, 0);
        // game space -> window pixels (or already window pixels)
        const float ox = im.screen ? 0.0f : r.x, oy = im.screen ? 0.0f : r.y, k = im.screen ? 1.0f : s;
        const GLint x0 = static_cast<GLint>(ox + im.x * k), x1 = static_cast<GLint>(ox + (im.x + im.dw) * k);
        const GLint top = static_cast<GLint>(static_cast<float>(ph) - (oy + im.y * k));
        const GLint bottom = static_cast<GLint>(static_cast<float>(ph) - (oy + (im.y + im.dh) * k));
        // Image rows are top-down; GL's are bottom-up: blit to (top -> bottom) to flip.
        gl.BlitFramebuffer(0, 0, im.w, im.h, x0, top, x1, bottom, kColorBufferBit, kLinear);
    }
    gl.BindTexture(kTexture2D, static_cast<GLuint>(prev_tex));
    gl.PixelStorei(0x0CF5, prev_unpack);
}

// ---- game picture: render resolution -> window, with a 2:1 box-filter chain for big reductions
struct Scratch { GLuint fbo = 0, tex = 0; int w = 0, h = 0; };
Scratch g_scratch[6];

void blit_game(GLint x0, GLint y0, GLint x1, GLint y1) {
    const int dw = x1 - x0, dh = y1 - y0;
    // Shrinking: area filter in one pass (keeps a supersampled frame's detail; text stays crisp).
    if ((dw < g_w || dh < g_h) && draw_downscaled(g_vcolor, g_w, g_h, x0, y0, x1, y1)) return;
    GLuint src = g_vfbo;
    int sw = g_w, sh = g_h;
    // Supersampled frames: halve (each 2:1 linear blit averages exactly 2x2 pixels) until the last
    // step shrinks by less than 2, so detail is filtered instead of skipped.
    for (int i = 0; i < 6 && sh > 2 * dh && sw > 2 * dw; ++i) {
        Scratch& sc = g_scratch[i];
        const int nw = sw / 2, nh = sh / 2;
        if (sc.w != nw || sc.h != nh) {
            GLint prev_tex = 0;
            gl.GetIntegerv(0x8069, &prev_tex);
            if (!sc.fbo) gl.GenFramebuffers(1, &sc.fbo);
            if (!sc.tex) gl.GenTextures(1, &sc.tex);
            gl.BindTexture(kTexture2D, sc.tex);
            gl.TexImage2D(kTexture2D, 0, static_cast<GLint>(kRGBA), nw, nh, 0, kRGBA, kUByte, nullptr);
            gl.TexParameteri(kTexture2D, 0x2801, static_cast<GLint>(kLinear));
            gl.TexParameteri(kTexture2D, 0x2800, static_cast<GLint>(kLinear));
            gl.BindTexture(kTexture2D, static_cast<GLuint>(prev_tex));
            gl.BindFramebuffer(kDrawFramebuffer, sc.fbo);
            gl.FramebufferTexture2D(kDrawFramebuffer, 0x8CE0, kTexture2D, sc.tex, 0);
            sc.w = nw;
            sc.h = nh;
        }
        gl.BindFramebuffer(kReadFramebuffer, src);
        gl.BindFramebuffer(kDrawFramebuffer, sc.fbo);
        gl.BlitFramebuffer(0, 0, sw, sh, 0, 0, nw, nh, kColorBufferBit, kLinear);
        src = sc.fbo;
        sw = nw;
        sh = nh;
    }
    gl.BindFramebuffer(kReadFramebuffer, src);
    gl.BindFramebuffer(kDrawFramebuffer, 0);
    // 1:1 when the picture is shown at exactly the size it has (sharp), smooth scaling otherwise
    const bool one_to_one = dw == sw && dh == sh;
    gl.BlitFramebuffer(0, 0, sw, sh, x0, y0, x1, y1, kColorBufferBit, one_to_one ? 0x2600 /*NEAREST*/ : kLinear);
}

void draw_cursor(const window::Rect& r, int ph);

// Scale the virtual framebuffer into the window (letterboxed), draw overlays + controller cursor, swap.
void present() {
    GLint rfb = 0, dfb = 0, sbox[4];
    GLfloat cc[4];
    GLboolean cm[4];
    gl.GetIntegerv(kReadFbBinding, &rfb);
    gl.GetIntegerv(kDrawFbBinding, &dfb);
    gl.GetIntegerv(kScissorBox, sbox);
    gl.GetFloatv(kColorClearValue, cc);
    gl.GetBooleanv(kColorWritemask, cm);
    const GLboolean scissor = gl.IsEnabled(kScissorTest);

    int pw = 0, ph = 0;
    window::drawable_size(&pw, &ph);
    const window::Rect r = window::letterbox_pixels();
    gl.Disable(kScissorTest);
    gl.ColorMask(1, 1, 1, 1);
    gl.BindFramebuffer(kDrawFramebuffer, 0);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(kColorBufferBit);
    draw_background(pw, ph);
    const GLint x0 = static_cast<GLint>(r.x), x1 = static_cast<GLint>(r.x + r.w);
    const GLint y0 = static_cast<GLint>(static_cast<float>(ph) - (r.y + r.h)), y1 = static_cast<GLint>(static_cast<float>(ph) - r.y);
    blit_game(x0, y0, x1, y1);
    draw_frame(r, pw, ph);
    draw_overlays(r, ph);
    draw_cursor(r, ph);
    for (auto& p : g_window_shots) save_window_capture(p);
    g_window_shots.clear();
    window::swap();

    gl.BindFramebuffer(kReadFramebuffer, static_cast<GLuint>(rfb));
    gl.BindFramebuffer(kDrawFramebuffer, static_cast<GLuint>(dfb));
    gl.Scissor(sbox[0], sbox[1], sbox[2], sbox[3]);
    gl.ClearColor(cc[0], cc[1], cc[2], cc[3]);
    gl.ColorMask(cm[0], cm[1], cm[2], cm[3]);
    if (scissor) gl.Enable(kScissorTest);
}

// The controller's virtual cursor (a crosshair of scissored clears: no shaders, no extra GL state).
void draw_cursor(const window::Rect& r, int ph) {
    float cx, cy;
    bool pressed;
    if (window::controller_cursor(&cx, &cy, &pressed)) {
        // Crosshair from scissored clears (no shaders, no extra GL state).
        const float s = r.w / static_cast<float>(g_vw);
        const int px = static_cast<int>(r.x + cx * s), py = ph - static_cast<int>(r.y + cy * s);
        const int arm = std::max(8, static_cast<int>(18 * s)), th = std::max(2, static_cast<int>(3 * s));
        gl.Enable(kScissorTest);
        auto box = [&](int x, int y, int w, int h, float rr, float gg, float bb) {
            gl.Scissor(x, y, w, h);
            gl.ClearColor(rr, gg, bb, 1);
            gl.Clear(kColorBufferBit);
        };
        box(px - arm - 1, py - th / 2 - 1, 2 * arm + 2, th + 2, 0, 0, 0);
        box(px - th / 2 - 1, py - arm - 1, th + 2, 2 * arm + 2, 0, 0, 0);
        const float g = pressed ? 0.6f : 1.0f;
        box(px - arm, py - th / 2, 2 * arm, th, 1, g, pressed ? 0.2f : 1.0f);
        box(px - th / 2, py - arm, th, 2 * arm, 1, g, pressed ? 0.2f : 1.0f);
        gl.Disable(kScissorTest);
    }
}
}  // namespace

namespace m72::gles {
void set_void_fill(bool on) { g_fill_allowed = on; }
void set_bands(const std::string& args) {
    Bands b;
    float v[12] = {};
    if (args != "off" && std::sscanf(args.c_str(), "%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3],
                                     &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]) == 12) {
        b.on = true;
        b.unit = v[0];
        b.xs = v[1];
        b.slope = v[2];
        b.land = v[3];
        b.foot = v[5] > 0;
        b.foot_y = v[4];
        b.foot_a = v[5];
        b.foot_ex = v[6];
        b.foot_ey = v[7];
        b.panel = v[9] > 0;
        b.panel_y = v[8];
        b.panel_a = v[9];
        b.panel_ex = v[10];
        b.panel_ey = v[11];
    }
    std::lock_guard lk(g_bands_mu);
    g_bands = b;
}
void set_scene_fill(bool on) {
    if (g_fill_scene.exchange(on) != on) LOG_I("widescreen: backdrop under the 3D scene %s", on ? "on" : "off");
    g_fill_reset = true;   // each scene starts without the last one's backdrop
}
void set_game_resolution(int w, int h, int vw, int vh) {
    g_w = w;
    g_h = h;
    g_vw = vw;
    g_vh = vh;
}
std::uint64_t frames_swapped() { return g_frames.load(); }
std::uint64_t draws_last_frame() { return g_draws_last.load(); }
std::uint64_t shader_count() {
    std::lock_guard lk(g_mu);
    return g_shader_src.size();
}
void request_screenshot(std::uint64_t frame, const std::string& path) {
    std::lock_guard lk(g_shot_mu);
    g_shots.emplace_back(frame, path);
}
void set_overlay(int layer, const OverlayImage& img) {
    if (layer < 0 || layer >= kOverlayLayers) return;
    std::lock_guard lk(g_ov_mu);
    g_ov[layer].img = img;
    g_ov[layer].active = true;
}
void clear_overlay(int layer) {
    if (layer < 0 || layer >= kOverlayLayers) return;
    std::lock_guard lk(g_ov_mu);
    g_ov[layer].active = false;
    g_ov[layer].img.rgba.reset();
}
bool set_background_image(int w, int h, std::shared_ptr<const std::vector<std::uint8_t>> rgba) {
    if (w <= 0 || h <= 0 || !rgba || rgba->size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) {
        rgba.reset();
        w = h = 0;
    }
    std::lock_guard lk(g_bg_mu);
    g_bg.rgba = std::move(rgba);
    g_bg.w = w;
    g_bg.h = h;
    ++g_bg.version;
    return g_bg.rgba != nullptr;
}
bool set_background(const std::string& path) {
    std::shared_ptr<std::vector<std::uint8_t>> px;
    int w = 0, h = 0;
    if (!path.empty() && path != "black") {
        std::vector<std::uint8_t> file;
        if (std::FILE* f = platform::fopen_utf8(path, "rb")) {
            std::uint8_t buf[65536];
            for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) file.insert(file.end(), buf, buf + n);
            std::fclose(f);
        }
        int comp = 0;
        if (stbi_uc* d = file.empty() ? nullptr : stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &w, &h, &comp, 4)) {
            px = std::make_shared<std::vector<std::uint8_t>>(d, d + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
            stbi_image_free(d);
            LOG_I("background: %s (%dx%d)", path.c_str(), w, h);
        } else {
            LOG_W("background: cannot load %s", path.c_str());
        }
    }
    const bool ok = px != nullptr || path.empty() || path == "black";
    set_background_image(w, h, std::move(px));
    return ok;
}
bool on_gl_thread() { return g_real && t_current; }
void set_frame_pacer(void (*fn)()) { g_pacer = fn; }
void set_msaa(int samples) { g_msaa_req = samples; }
void present_host(const std::string& capture_png) {
    if (!window::available() || g_real) return;   // once the game runs, its render thread owns the context
    if (!window::make_current(true)) return;
    static bool loaded = false;
    if (!loaded) {
        loaded = load_gl();
        // as for the game: no linear->sRGB conversion when writing to the window
        const char* ext = loaded ? reinterpret_cast<const char*>(gl.GetString(0x1F03)) : nullptr;
        if (ext && (std::strstr(ext, "sRGB_write_control") || std::strstr(ext, "framebuffer_sRGB"))) gl.Disable(0x8DB9);
    }
    if (loaded) {
        int pw = 0, ph = 0;
        window::drawable_size(&pw, &ph);
        const window::Rect r = window::letterbox_pixels();
        gl.BindFramebuffer(kFramebuffer, 0);
        gl.Disable(kScissorTest);
        gl.ColorMask(1, 1, 1, 1);
        gl.ClearColor(0, 0, 0, 1);
        gl.Clear(kColorBufferBit);
        draw_background(pw, ph);
        draw_frame(r, pw, ph);
        draw_overlays(r, ph);
        draw_cursor(r, ph);
        if (!capture_png.empty()) save_window_capture(capture_png);
        window::swap();
    }
    window::make_current(false);
}
void present_now() {
    if (!on_gl_thread()) return;
    const std::uint64_t f = ++g_frames;   // keeps scripted input/screenshots moving while the game is held
    {
        std::lock_guard lk(g_shot_mu);
        for (auto it = g_shots.begin(); it != g_shots.end();)
            if (it->first <= f) {
                g_window_shots.push_back(it->second);   // only the window shows what is on screen now
                it = g_shots.erase(it);
            } else ++it;
    }
    present();
}
}  // namespace m72::gles

// ================================================================================ EGL
HLE_FN(eglGetDisplay) { c.ret(1); }
HLE_FN(eglInitialize) {
    if (c.x(1)) c.mem.w32(c.x(1), 1);
    if (c.x(2)) c.mem.w32(c.x(2), 4);
    c.ret(1);
}
HLE_FN(eglGetConfigs) {
    if (c.x(1) && c.i32(2) > 0) c.mem.w64(c.x(1), 1);
    if (c.x(3)) c.mem.w32(c.x(3), 1);
    c.ret(1);
}
HLE_FN(eglGetConfigAttrib) {
    static const std::unordered_map<std::uint32_t, std::uint32_t> attrs = {
        {0x3020, 32}, {0x3021, 8}, {0x3022, 8}, {0x3023, 8}, {0x3024, 8}, {0x3025, 24}, {0x3026, 8},
        {0x3028, 1}, {0x3040, 4}, {0x3033, 4}, {0x3031, 0}, {0x3032, 0}, {0x302E, 1}, {0x3027, 0x3038}};
    auto it = attrs.find(static_cast<std::uint32_t>(c.x(2)));
    c.mem.w32(c.x(3), it == attrs.end() ? 0 : it->second);
    c.ret(1);
}
HLE_FN(eglCreateWindowSurface) { c.ret(2); }
HLE_FN(eglCreateContext) { c.ret(3); }
HLE_FN(eglMakeCurrent) {
    g_cur_display = c.x(0);
    g_cur_surface = c.x(1);
    g_cur_context = c.x(3);
    if (window::available()) {
        const bool on = c.x(3) != 0;
        if (!window::make_current(on)) LOG_E("eglMakeCurrent: could not bind the GL context to this thread");
        t_current = on;
        if (on && !g_real) {
            if (load_gl()) {
                create_virtual_framebuffer();
                g_real = true;
                LOG_I("real OpenGL ES rendering active on thread %s", this_thread().name.c_str());
            }
        } else if (on) gl.BindFramebuffer(kFramebuffer, g_vfbo);
    }
    c.ret(1);
}
HLE_FN(eglGetCurrentContext) { c.ret(g_cur_context); }
HLE_FN(eglGetCurrentDisplay) { c.ret(g_cur_display); }
HLE_FN(eglGetCurrentSurface) { c.ret(g_cur_surface); }
HLE_FN(eglQuerySurface) {
    const std::uint32_t attr = static_cast<std::uint32_t>(c.x(2));
    c.mem.w32(c.x(3), attr == 0x3057 ? static_cast<std::uint32_t>(g_w) : attr == 0x3056 ? static_cast<std::uint32_t>(g_h) : 0);
    c.ret(1);
}
// A frame that took much longer than usual: logged with the host work done meanwhile.
void report_hitch(Runtime& rt, std::uint64_t frame) {
    static std::vector<std::uint64_t> calls;
    std::uint64_t ncalls = 0;
    const std::string top = rt.calls_since(calls, &ncalls);
    static std::int64_t last = 0;
    static std::int64_t base_ns[perf::kKinds] = {}, base_n[perf::kKinds] = {}, base_bytes = 0;
    auto& pc = perf::counters();
    const std::int64_t now = perf::now_ns();
    const std::int64_t gap = last ? now - last : 0;
    last = now;
    std::int64_t ns[perf::kKinds], n[perf::kKinds];
    for (int k = 0; k < perf::kKinds; ++k) {
        ns[k] = pc.ns[k].load() - base_ns[k];
        n[k] = pc.count[k].load() - base_n[k];
        base_ns[k] += ns[k];
        base_n[k] += n[k];
    }
    const std::int64_t bytes = pc.bytes.load() - base_bytes;
    base_bytes += bytes;
    if (gap < 120'000'000) return;
    auto ms = [](std::int64_t v) { return static_cast<int>(v / 1'000'000); };
    LOG_I("hitch: %d ms before frame %llu - textures %d ms (%lld), shaders %d ms (%lld), file reads %d ms (%.1f MB), "
          "opens %d ms (%lld), script thread asleep %d ms (%lld); %llu host calls: %s", ms(gap), static_cast<unsigned long long>(frame), ms(ns[perf::kTexture]),
          static_cast<long long>(n[perf::kTexture]), ms(ns[perf::kShader]), static_cast<long long>(n[perf::kShader]),
          ms(ns[perf::kFileRead]), static_cast<double>(bytes) / 1e6, ms(ns[perf::kFileOpen]),
          static_cast<long long>(n[perf::kFileOpen]), ms(ns[perf::kSleep]), static_cast<long long>(n[perf::kSleep]),
          static_cast<unsigned long long>(ncalls), top.c_str());
}

HLE_FN(eglSwapBuffers) {
    const std::uint64_t f = ++g_frames;
    g_scene_fb = 0;   // widescreen backdrop: the scene target is found again each frame
    g_scene_done = false;
    g_ui_fb = 0;      // widescreen bands: the UI's target too
    g_bands_done = false;
    report_hitch(c.rt, f);
    g_draws_last = g_draws.exchange(0);
    if (real()) {
        for (auto& [fb, info] : g_fbos)   // multisampled twins -> their textures / the screen texture
            if (info.dirty) resolve(fb);
        bind_game_fbo(g_game_fbo);        // keep the game's binding (its twin is drawn into again)
        std::vector<std::string> shots;
        {
            std::lock_guard lk(g_shot_mu);
            for (auto it = g_shots.begin(); it != g_shots.end();)
                if (it->first <= f) { shots.push_back(it->second); it = g_shots.erase(it); }
                else ++it;
        }
        for (auto& s : shots) {
            save_screenshot(s);
            g_window_shots.push_back(s.substr(0, s.size() - 4) + "_window.png");
        }
        if (g_pacer) g_pacer();
        present();
    }
    c.ret(1);
}
HLE_FN(eglDestroySurface) { c.ret(1); }
HLE_FN(eglDestroyContext) { c.ret(1); }
HLE_FN(eglTerminate) { c.ret(1); }

// ================================================================================ GLES2
// Simple forwarders: integer args straight through.
#define FWD1(n) HLE_FN(gl##n) { if (real()) gl.n(static_cast<GLenum>(c.x(0))); }
FWD1(CullFace) FWD1(DeleteProgram) FWD1(DeleteShader)
FWD1(DepthFunc) FWD1(Disable) FWD1(DisableVertexAttribArray) FWD1(Enable) FWD1(EnableVertexAttribArray)
FWD1(UseProgram) FWD1(StencilMask)
#undef FWD1
HLE_FN(glCompileShader) {
    perf::Scope timing(perf::kShader);
    if (real()) gl.CompileShader(static_cast<GLuint>(c.x(0)));
}
HLE_FN(glLinkProgram) {
    perf::Scope timing(perf::kShader);
    if (real()) gl.LinkProgram(static_cast<GLuint>(c.x(0)));
}
#define FWD2(n) HLE_FN(gl##n) { if (real()) gl.n(static_cast<GLenum>(c.x(0)), static_cast<GLenum>(c.x(1))); }
FWD2(BlendEquationSeparate) FWD2(BlendFunc)
#undef FWD2
HLE_FN(glPixelStorei) { if (real()) gl.PixelStorei(static_cast<GLenum>(c.x(0)), c.i32(1)); }
HLE_FN(glUniform1i) { if (real()) gl.Uniform1i(c.i32(0), c.i32(1)); }
HLE_FN(glClearStencil) { if (real()) gl.ClearStencil(c.i32(0)); }
HLE_FN(glDepthMask) { if (real()) gl.DepthMask(b8(c.x(0))); }
HLE_FN(glColorMask) { if (real()) gl.ColorMask(b8(c.x(0)), b8(c.x(1)), b8(c.x(2)), b8(c.x(3))); }
HLE_FN(glClearColor) { if (real()) gl.ClearColor(c.f(0), c.f(1), c.f(2), c.f(3)); }
HLE_FN(glClearDepthf) { if (real()) gl.ClearDepthf(c.f(0)); }
HLE_FN(glPolygonOffset) { if (real()) gl.PolygonOffset(c.f(0), c.f(1)); }
HLE_FN(glStencilFunc) { if (real()) gl.StencilFunc(static_cast<GLenum>(c.x(0)), c.i32(1), static_cast<GLuint>(c.x(2))); }
HLE_FN(glStencilOp) { if (real()) gl.StencilOp(static_cast<GLenum>(c.x(0)), static_cast<GLenum>(c.x(1)), static_cast<GLenum>(c.x(2))); }
HLE_FN(glTexParameteri) { if (real()) gl.TexParameteri(static_cast<GLenum>(c.x(0)), static_cast<GLenum>(c.x(1)), c.i32(2)); }
HLE_FN(glViewport) { if (real()) gl.Viewport(c.i32(0), c.i32(1), c.i32(2), c.i32(3)); }
HLE_FN(glScissor) { if (real()) gl.Scissor(c.i32(0), c.i32(1), c.i32(2), c.i32(3)); }
HLE_FN(glClear) {
    if (off_thread()) return;
    const auto mask = static_cast<GLbitfield>(c.x(0));
    // widescreen: the first full-size game target cleared with colour + depth is the 3D scene
    bool scene = false;
    if (!g_scene_fb && g_game_fbo != 0 && (mask & kColorBufferBit) && (mask & 0x0100) && fill_active()) {
        const auto f = g_fbos.find(g_game_fbo);
        const auto t = f != g_fbos.end() ? g_tex.find(f->second.color_tex) : g_tex.end();
        if (t != g_tex.end() && t->second.w == g_w && t->second.h == g_h) {
            g_scene_fb = g_game_fbo;
            g_scene_draws = 0;
            scene = true;
        }
    }
    if (!real()) return;
    gl.Clear(mask);
    if (scene) fill_backdrop(g_w, g_h);
}
HLE_FN(glDrawArrays) {
    ++g_draws;
    if (real()) before_draw();
    if (g_scene_fb && g_game_fbo == g_scene_fb) ++g_scene_draws;
    if (real()) gl.DrawArrays(static_cast<GLenum>(c.x(0)), c.i32(1), c.i32(2));
}
HLE_FN(glDrawElements) {
    ++g_draws;
    if (real()) before_draw();
    if (g_scene_fb && g_game_fbo == g_scene_fb) ++g_scene_draws;
    if (!real()) return;
    const void* idx = g_element_buffer ? reinterpret_cast<const void*>(c.x(3)) : hp(c, c.x(3));
    gl.DrawElements(static_cast<GLenum>(c.x(0)), c.i32(1), static_cast<GLenum>(c.x(2)), idx);
}
HLE_FN(glVertexAttribPointer) {
    if (!real()) return;
    // With no buffer bound the pointer is client memory (guest address); otherwise it is an offset.
    const void* p = g_array_buffer ? reinterpret_cast<const void*>(c.x(5)) : hp(c, c.x(5));
    gl.VertexAttribPointer(static_cast<GLuint>(c.x(0)), c.i32(1), static_cast<GLenum>(c.x(2)), b8(c.x(3)), c.i32(4), p);
}
HLE_FN(glBindBuffer) {
    if (off_thread()) return;
    const auto target = static_cast<GLenum>(c.x(0));
    const auto buf = static_cast<GLuint>(c.x(1));
    if (target == kArrayBuffer) g_array_buffer = buf;
    if (target == kElementArrayBuffer) g_element_buffer = g_vao_element[g_vao] = buf;
    if (real()) gl.BindBuffer(target, buf);
}
// OES_vertex_array_object (reached through dlsym on libGLESv2) -> ES 3.0 core vertex arrays.
HLE_FN(glGenVertexArraysOES) {
    if (off_thread()) return;
    if (real()) return gl.GenVertexArrays(c.i32(0), c.mem.ptr<GLuint>(c.x(1)));
    for (int i = 0; i < c.i32(0); ++i) c.mem.w32(c.x(1) + 4ull * static_cast<unsigned>(i), g_next_id++);
}
HLE_FN(glBindVertexArrayOES) {
    if (off_thread()) return;
    g_vao = static_cast<GLuint>(c.x(0));
    g_element_buffer = g_vao_element[g_vao];
    if (real()) gl.BindVertexArray(g_vao);
}
HLE_FN(glDeleteVertexArraysOES) {
    if (off_thread()) return;
    for (int i = 0; i < c.i32(0); ++i) g_vao_element.erase(c.mem.r32(c.x(1) + 4ull * static_cast<unsigned>(i)));
    if (real()) gl.DeleteVertexArrays(c.i32(0), c.mem.ptr<GLuint>(c.x(1)));
}
HLE_FN(glIsVertexArrayOES) { c.ret(real() ? gl.IsVertexArray(static_cast<GLuint>(c.x(0))) : 1); }
HLE_FN(glActiveTexture) {
    if (off_thread()) return;
    g_active_unit = static_cast<GLenum>(c.x(0));
    if (real()) gl.ActiveTexture(g_active_unit);
}
HLE_FN(glBindTexture) {
    if (off_thread()) return;
    if (static_cast<GLenum>(c.x(0)) == kTexture2D) g_unit_tex[g_active_unit] = static_cast<GLuint>(c.x(1));
    if (real()) gl.BindTexture(static_cast<GLenum>(c.x(0)), static_cast<GLuint>(c.x(1)));
}
HLE_FN(glBindRenderbuffer) {
    if (off_thread()) return;
    g_bound_rb = static_cast<GLuint>(c.x(1));
    if (real()) gl.BindRenderbuffer(static_cast<GLenum>(c.x(0)), g_bound_rb);
}
HLE_FN(glBindFramebuffer) {
    if (!real()) return;
    const auto fb = static_cast<GLuint>(c.x(1));
    if (g_scene_fb && !g_scene_done && g_game_fbo == g_scene_fb && fb != g_scene_fb) {   // the 3D pass is done
        g_scene_done = true;
        if (g_scene_draws > 0) fill_capture(g_scene_fb);
    }
    if (fb != g_game_fbo) resolve(g_game_fbo);   // leaving a multisampled target: into its texture
    g_game_fbo = fb;
    {   // widescreen bands: is this a full-size game target (the UI's is one)?
        const auto f = g_fbos.find(fb);
        const auto t = fb != 0 && f != g_fbos.end() ? g_tex.find(f->second.color_tex) : g_tex.end();
        g_cur_full = t != g_tex.end() && t->second.w == g_w && t->second.h == g_h;
    }
    bind_game_fbo(fb);                           // 0 = the screen (virtual FBO), or a twin with MSAA
}
HLE_FN(glBufferData) {
    if (real()) gl.BufferData(static_cast<GLenum>(c.x(0)), static_cast<GLsizeiptr>(c.x(1)), hp(c, c.x(2)), static_cast<GLenum>(c.x(3)));
}
HLE_FN(glFramebufferRenderbuffer) {
    if (!real()) return;
    use_real_target();   // attachments go to the game's own framebuffer, never the twin
    gl.FramebufferRenderbuffer(static_cast<GLenum>(c.x(0)), static_cast<GLenum>(c.x(1)), static_cast<GLenum>(c.x(2)), static_cast<GLuint>(c.x(3)));
    const auto att = static_cast<GLenum>(c.x(1));
    if (g_game_fbo && (att == 0x8D00 || att == 0x8D20 || att == 0x821A)) {
        auto& f = g_fbos[g_game_fbo];
        f.has_depth = c.x(3) != 0;
        drop_twin(f);
    }
}
// The game draws its 3D scenes into 16-bit RGB565 textures (a phone-era choice): dark scenes show 5/6-bit
// colour steps that crawl as the camera moves. A texture attached as a colour render target is given 8
// bits per channel instead (same size; what it held before is drawn over anyway).
void upgrade_565_target(GLuint tex) {
    auto it = g_tex.find(tex);
    if (tex == 0 || it == g_tex.end() || it->second.type != 0x8363 || it->second.fmt != 0x1907) return;
    TexInfo& t = it->second;
    GLint prev = 0;
    gl.GetIntegerv(0x8069 /*TEXTURE_BINDING_2D*/, &prev);
    gl.BindTexture(kTexture2D, tex);
    gl.TexImage2D(kTexture2D, 0, 0x8051 /*RGB8*/, t.w, t.h, 0, 0x1907, kUByte, nullptr);
    gl.BindTexture(kTexture2D, static_cast<GLuint>(prev));
    t.ifmt = 0x8051;
    t.type = kUByte;
    LOG_I("render target %dx%d: 8 bits per channel instead of RGB565", t.w, t.h);
}

HLE_FN(glFramebufferTexture2D) {
    if (!real()) return;
    use_real_target();
    if (static_cast<GLenum>(c.x(1)) == 0x8CE0 /*COLOR_ATTACHMENT0*/ && static_cast<GLenum>(c.x(2)) == kTexture2D)
        upgrade_565_target(static_cast<GLuint>(c.x(3)));
    gl.FramebufferTexture2D(static_cast<GLenum>(c.x(0)), static_cast<GLenum>(c.x(1)), static_cast<GLenum>(c.x(2)), static_cast<GLuint>(c.x(3)), c.i32(4));
    if (g_game_fbo && static_cast<GLenum>(c.x(1)) == 0x8CE0) {
        auto& f = g_fbos[g_game_fbo];
        f.color_tex = static_cast<GLuint>(c.x(3));
        drop_twin(f);
    }
}
HLE_FN(glRenderbufferStorage) {
    if (real()) gl.RenderbufferStorage(static_cast<GLenum>(c.x(0)), static_cast<GLenum>(c.x(1)), c.i32(2), c.i32(3));
}
HLE_FN(glTexImage2D) {
    if (off_thread()) return;
    if (static_cast<GLenum>(c.x(0)) == kTexture2D && c.i32(1) == 0) {
        TexInfo& t = g_tex[g_unit_tex[g_active_unit]];
        t.w = c.i32(3);
        t.h = c.i32(4);
        t.ifmt = c.i32(2);
        t.fmt = static_cast<GLenum>(c.x(6));
        t.type = static_cast<GLenum>(c.x(7));
    }
    perf::Scope timing(perf::kTexture);
    if (real()) gl.TexImage2D(static_cast<GLenum>(c.x(0)), c.i32(1), c.i32(2), c.i32(3), c.i32(4), c.i32(5),
                              static_cast<GLenum>(c.x(6)), static_cast<GLenum>(c.x(7)), hp(c, c.x(8)));
}
HLE_FN(glTexSubImage2D) {
    perf::Scope timing(perf::kTexture);
    if (real()) gl.TexSubImage2D(static_cast<GLenum>(c.x(0)), c.i32(1), c.i32(2), c.i32(3), c.i32(4), c.i32(5),
                                 static_cast<GLenum>(c.x(6)), static_cast<GLenum>(c.x(7)), hp(c, c.x(8)));
}
HLE_FN(glCompressedTexImage2D) {
    if (!real()) return;
    GLenum fmt = static_cast<GLenum>(c.x(2));
    if (fmt == kEtc1) fmt = kEtc2Rgb8;   // ETC1 data is valid ETC2 RGB8 (ES 3.0 core)
    perf::Scope timing(perf::kTexture);
    gl.CompressedTexImage2D(static_cast<GLenum>(c.x(0)), c.i32(1), fmt, c.i32(3), c.i32(4), c.i32(5), c.i32(6), hp(c, c.x(7)));
}
HLE_FN(glReadPixels) {
    if (real()) {
        use_real_target();   // a multisampled twin cannot be read directly
        gl.ReadPixels(c.i32(0), c.i32(1), c.i32(2), c.i32(3), static_cast<GLenum>(c.x(4)), static_cast<GLenum>(c.x(5)),
                      const_cast<void*>(hp(c, c.x(6))));
        bind_game_fbo(g_game_fbo);
    }
    else std::memset(c.mem.ptr(c.x(6)), 0, 4ull * static_cast<unsigned>(c.i32(2)) * static_cast<unsigned>(c.i32(3)));
}
#define UNIFORM_V(n) HLE_FN(gl##n) { if (real()) gl.n(c.i32(0), c.i32(1), static_cast<const GLfloat*>(hp(c, c.x(2)))); }
UNIFORM_V(Uniform1fv) UNIFORM_V(Uniform2fv) UNIFORM_V(Uniform3fv) UNIFORM_V(Uniform4fv)
#undef UNIFORM_V
HLE_FN(glUniformMatrix4fv) {
    if (real()) gl.UniformMatrix4fv(c.i32(0), c.i32(1), b8(c.x(2)), static_cast<const GLfloat*>(hp(c, c.x(3))));
}
static void gen_names(CallCtx& c, void (*real_fn)(GLsizei, GLuint*)) {
    if (off_thread()) return;   // (made-up names would collide with the real ones)
    if (real()) return real_fn(c.i32(0), c.mem.ptr<GLuint>(c.x(1)));
    for (int i = 0; i < c.i32(0); ++i) c.mem.w32(c.x(1) + 4ull * static_cast<unsigned>(i), g_next_id++);
}
HLE_FN(glGenTextures) { gen_names(c, gl.GenTextures); }
HLE_FN(glGenBuffers) { gen_names(c, gl.GenBuffers); }
HLE_FN(glGenFramebuffers) { gen_names(c, gl.GenFramebuffers); }
HLE_FN(glGenRenderbuffers) { gen_names(c, gl.GenRenderbuffers); }
HLE_FN(glDeleteBuffers) {
    if (off_thread()) return;
    for (int i = 0; i < c.i32(0); ++i) {
        const GLuint b = c.mem.r32(c.x(1) + 4ull * static_cast<unsigned>(i));
        if (b == g_array_buffer) g_array_buffer = 0;
        if (b == g_element_buffer) g_element_buffer = 0;
    }
    if (real()) gl.DeleteBuffers(c.i32(0), c.mem.ptr<GLuint>(c.x(1)));
}
HLE_FN(glDeleteTextures) {
    if (off_thread()) return;
    for (int i = 0; i < c.i32(0); ++i) g_tex.erase(c.mem.r32(c.x(1) + 4ull * static_cast<unsigned>(i)));
    if (real()) gl.DeleteTextures(c.i32(0), c.mem.ptr<GLuint>(c.x(1)));
}
HLE_FN(glDeleteFramebuffers) {
    if (!real()) return;
    for (int i = 0; i < c.i32(0); ++i) {
        const GLuint fb = c.mem.r32(c.x(1) + 4ull * static_cast<unsigned>(i));
        auto it = g_fbos.find(fb);
        if (it != g_fbos.end() && fb != 0) {
            drop_twin(it->second);
            g_fbos.erase(it);
        }
        if (fb == g_game_fbo && fb != 0) {
            g_game_fbo = 0;
            bind_game_fbo(0);
        }
    }
    gl.DeleteFramebuffers(c.i32(0), c.mem.ptr<GLuint>(c.x(1)));
}
HLE_FN(glDeleteRenderbuffers) { if (real()) gl.DeleteRenderbuffers(c.i32(0), c.mem.ptr<GLuint>(c.x(1))); }
HLE_FN(glCreateShader) { c.ret(off_thread() ? 0 : real() ? gl.CreateShader(static_cast<GLenum>(c.x(0))) : g_next_id++); }
HLE_FN(glCreateProgram) { c.ret(off_thread() ? 0 : real() ? gl.CreateProgram() : g_next_id++); }
HLE_FN(glShaderSource) {
    const int n = c.i32(1);
    std::vector<const GLchar*> strs(static_cast<std::size_t>(n));
    std::string joined;
    for (int i = 0; i < n; ++i) {
        const gaddr p = c.mem.r64(c.x(2) + 8ull * static_cast<unsigned>(i));
        strs[static_cast<std::size_t>(i)] = c.mem.ptr<GLchar>(p);
        const std::int32_t len = c.x(3) ? static_cast<std::int32_t>(c.mem.r32(c.x(3) + 4ull * static_cast<unsigned>(i))) : -1;
        joined += len >= 0 ? std::string(c.mem.ptr<char>(p), static_cast<std::size_t>(len)) : std::string(c.mem.cstr(p));
    }
    {
        std::lock_guard lk(g_mu);
        g_shader_src[static_cast<std::uint32_t>(c.x(0))] = joined;
    }
    if (real()) gl.ShaderSource(static_cast<GLuint>(c.x(0)), n, strs.data(), c.x(3) ? c.mem.ptr<GLint>(c.x(3)) : nullptr);
}
HLE_FN(glAttachShader) {
    {
        std::lock_guard lk(g_mu);
        g_prog_shaders[static_cast<std::uint32_t>(c.x(0))].push_back(static_cast<std::uint32_t>(c.x(1)));
    }
    if (real()) gl.AttachShader(static_cast<GLuint>(c.x(0)), static_cast<GLuint>(c.x(1)));
}
HLE_FN(glGetShaderiv) {
    if (!real()) return c.mem.w32(c.x(2), c.x(1) == 0x8B81 ? 1 : 0);
    gl.GetShaderiv(static_cast<GLuint>(c.x(0)), static_cast<GLenum>(c.x(1)), c.mem.ptr<GLint>(c.x(2)));
    if (c.x(1) == 0x8B81 && c.mem.r32(c.x(2)) == 0) {   // COMPILE_STATUS false: log why
        char log[2048] = {};
        gl.GetShaderInfoLog(static_cast<GLuint>(c.x(0)), sizeof log, nullptr, log);
        LOG_W("shader %u failed to compile: %s", static_cast<unsigned>(c.x(0)), log);
    }
}
HLE_FN(glGetProgramiv) {
    if (!real()) return c.mem.w32(c.x(2), c.x(1) == 0x8B82 ? 1 : 0);
    gl.GetProgramiv(static_cast<GLuint>(c.x(0)), static_cast<GLenum>(c.x(1)), c.mem.ptr<GLint>(c.x(2)));
    if (c.x(1) == 0x8B82 && c.mem.r32(c.x(2)) == 0) {
        char log[2048] = {};
        gl.GetProgramInfoLog(static_cast<GLuint>(c.x(0)), sizeof log, nullptr, log);
        LOG_W("program %u failed to link: %s", static_cast<unsigned>(c.x(0)), log);
    }
}
static int stub_location(CallCtx& c, std::uint32_t kind, std::uint32_t prog, const std::string& name_in) {
    // Headless: like real GL, -1 for names the program's shaders do not declare.
    static const std::regex uni(R"(\buniform\s+(?:(?:lowp|mediump|highp)\s+)?\w+\s+(\w+))");
    static const std::regex att(R"(\battribute\s+(?:(?:lowp|mediump|highp)\s+)?\w+\s+(\w+))");
    static const std::regex comments(R"(//[^\n]*|/\*[\s\S]*?\*/)");
    std::lock_guard lk(g_mu);
    auto& table = g_loc_tables[(static_cast<std::uint64_t>(kind) << 32) | prog];
    if (table.empty()) {
        int next = 0;
        for (auto sh : g_prog_shaders[prog]) {
            const std::string src = std::regex_replace(g_shader_src[sh], comments, "");
            for (std::sregex_iterator it(src.begin(), src.end(), kind ? att : uni), end; it != end; ++it)
                if (!table.count((*it)[1])) table[(*it)[1]] = next++;
        }
        table["\x01"] = -2;
    }
    auto it = table.find(name_in.substr(0, name_in.find('[')));
    return it == table.end() ? -1 : it->second;
}
HLE_FN(glGetUniformLocation) {
    const int loc = real() ? gl.GetUniformLocation(static_cast<GLuint>(c.x(0)), c.mem.ptr<GLchar>(c.x(1)))
                           : stub_location(c, 0, static_cast<std::uint32_t>(c.x(0)), std::string(c.str(1)));
    c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(loc)));
}
HLE_FN(glGetAttribLocation) {
    const int loc = real() ? gl.GetAttribLocation(static_cast<GLuint>(c.x(0)), c.mem.ptr<GLchar>(c.x(1)))
                           : stub_location(c, 1, static_cast<std::uint32_t>(c.x(0)), std::string(c.str(1)));
    c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(loc)));
}
HLE_FN(glGetError) { c.ret(real() ? gl.GetError() : 0); }
HLE_FN(glGetString) {
    static std::mutex mu;
    static std::unordered_map<std::uint32_t, gaddr> cache;
    std::lock_guard lk(mu);
    const auto name = static_cast<std::uint32_t>(c.x(0));
    auto& p = cache[name];
    if (!p) {
        const char* s = nullptr;
        if (real()) s = reinterpret_cast<const char*>(gl.GetString(name));
        if (!s) {
            switch (name) {
            case 0x1F00: s = "m72port"; break;
            case 0x1F01: s = "m72port (headless)"; break;
            case 0x1F02: s = "OpenGL ES 2.0 m72port"; break;
            case 0x1F03: s = "GL_OES_compressed_ETC1_RGB8_texture GL_OES_depth24 GL_OES_packed_depth_stencil GL_OES_rgb8_rgba8"; break;
            case 0x8B8C: s = "OpenGL ES GLSL ES 1.00"; break;
            default: s = "";
            }
        }
        std::string str = s;
        if (name == 0x1F03 && str.find("GL_OES_compressed_ETC1_RGB8_texture") == std::string::npos)
            str += " GL_OES_compressed_ETC1_RGB8_texture";   // we translate ETC1 -> ETC2
        p = c.mem.new_cstr(str);
        LOG_I("glGetString(%#x) -> %.200s", name, str.c_str());
    }
    c.ret(p);
}
