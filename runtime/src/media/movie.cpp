#include "media/movie.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/log.h"
#include "hle/apk.h"
#include "hle/audio.h"
#include "hle/android_ndk.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "hle/vfs.h"
#include "platform/platform.h"
#include "platform/window.h"

#if M72_HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#endif

namespace m72::media {

namespace {
namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

struct Request {
    std::string path;
    std::uint64_t offset = 0, length = 0;
    bool skippable = true;
    float volume = 1.0f;
} g_req;
std::mutex g_req_mu;
std::atomic<bool> g_active{false}, g_skip{false};
// Skip button (game coordinates), like the phone's button in the bottom-right corner.
// Skip button: bottom right of the game (design space; 720 wide, wider in widescreen).
constexpr float kSkipRight = 20, kSkipY = 1176, kSkipW = 190, kSkipH = 74;
float skip_x() { return static_cast<float>(ndk::design_width()) - kSkipRight - kSkipW; }

fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::vector<std::uint8_t> slice(std::vector<std::uint8_t> d, std::uint64_t off, std::uint64_t len) {
    if (off == 0 && len == 0) return d;
    if (off >= d.size()) return {};
    const std::uint64_t n = len ? std::min<std::uint64_t>(len, d.size() - off) : d.size() - off;
    return std::vector<std::uint8_t>(d.begin() + static_cast<std::ptrdiff_t>(off),
                                     d.begin() + static_cast<std::ptrdiff_t>(off + n));
}

// Same lookup as MediaPlayerActivity: the file if it exists, otherwise the APK asset of that name.
std::vector<std::uint8_t> load(const Request& r, std::string* from) {
    std::error_code ec;
    if (!r.path.empty() && r.path[0] == '/') {
        const std::string host = vfs::instance().resolve(r.path, false);
        if (!host.empty() && fs::is_regular_file(from_utf8(host), ec)) {
            std::ifstream in(from_utf8(host), std::ios::binary);
            std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            *from = host;
            return slice(std::move(d), r.offset, r.length);
        }
    }
    const std::string name = r.path.substr(r.path.find_last_of('/') + 1);
    *from = "APK asset " + name;
    return slice(apk::assets().read(name), r.offset, r.length);
}

void show_skip_button() {
    const int iw = static_cast<int>(kSkipW) * 2, ih = static_cast<int>(kSkipH) * 2;
    auto img = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(iw) * static_cast<std::size_t>(ih) * 4);
    for (std::size_t i = 0; i < img->size(); i += 4) {
        (*img)[i] = 24;
        (*img)[i + 1] = 24;
        (*img)[i + 2] = 32;
        (*img)[i + 3] = 255;
    }
    const auto label = java::utf8_decode("SKIP \xE2\x89\xAB");   // "SKIP >>"
    std::vector<std::uint8_t> scratch(4, 0);
    const int px = 52;
    const float w = java::draw_text(scratch, 1, 1, 0, 0, px, "", label, 0).back();
    java::draw_text(*img, iw, ih, (static_cast<float>(iw) - w) / 2, static_cast<float>(ih - px) / 2, px, "", label, 0xFFFFFF);
    gles::OverlayImage o;
    o.rgba = img;
    o.w = iw;
    o.h = ih;
    o.version = 1;
    o.x = skip_x();
    o.y = kSkipY;
    o.dw = kSkipW;
    o.dh = kSkipH;
    gles::set_overlay(gles::kLayerMovieSkip, o);
}

#if M72_HAVE_FFMPEG
struct MemIo {
    const std::uint8_t* p;
    std::int64_t n, pos;
};
int mem_read(void* o, std::uint8_t* buf, int size) {
    auto* m = static_cast<MemIo*>(o);
    const std::int64_t left = m->n - m->pos;
    if (left <= 0) return AVERROR_EOF;
    const int k = static_cast<int>(std::min<std::int64_t>(size, left));
    std::memcpy(buf, m->p + m->pos, static_cast<std::size_t>(k));
    m->pos += k;
    return k;
}
std::int64_t mem_seek(void* o, std::int64_t off, int whence) {
    auto* m = static_cast<MemIo*>(o);
    if (whence & AVSEEK_SIZE) return m->n;
    whence &= ~AVSEEK_FORCE;
    const std::int64_t np = whence == SEEK_SET ? off : whence == SEEK_CUR ? m->pos + off : whence == SEEK_END ? m->n + off : -1;
    if (np < 0 || np > m->n) return -1;
    m->pos = np;
    return np;
}

struct VideoFrame {
    std::shared_ptr<std::vector<std::uint8_t>> rgba;
    double pts;
};

AVCodecContext* open_decoder(AVFormatContext* fmt, int idx) {
    if (idx < 0) return nullptr;
    AVStream* st = fmt->streams[idx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return nullptr;
    AVCodecContext* d = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(d, st->codecpar);
    d->pkt_timebase = st->time_base;
    d->thread_count = 0;   // automatic
    if (avcodec_open2(d, codec, nullptr) < 0) avcodec_free_context(&d);
    return d;
}

// Decodes and shows the movie; returns how it ended.
const char* run(std::vector<std::uint8_t> data, const Request& req) {
    av_log_set_level(AV_LOG_ERROR);
    MemIo mem{data.data(), static_cast<std::int64_t>(data.size()), 0};
    AVFormatContext* fmt = avformat_alloc_context();
    auto* iobuf = static_cast<unsigned char*>(av_malloc(1 << 16));
    AVIOContext* io = avio_alloc_context(iobuf, 1 << 16, 0, &mem, mem_read, nullptr, mem_seek);
    fmt->pb = io;
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    const char* outcome = "finished";
    if (avformat_open_input(&fmt, nullptr, nullptr, nullptr) < 0) {   // frees fmt on failure
        av_freep(&io->buffer);
        avio_context_free(&io);
        return "unreadable";
    }
    avformat_find_stream_info(fmt, nullptr);
    const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    AVCodecContext* vdec = open_decoder(fmt, vi);
    AVCodecContext* adec = open_decoder(fmt, ai);
    if (!vdec) {
        avcodec_free_context(&adec);
        avformat_close_input(&fmt);
        av_freep(&io->buffer);
        avio_context_free(&io);
        return "no video decoder";
    }
    const int vw = vdec->width, vh = vdec->height;
    const double vtb = av_q2d(fmt->streams[vi]->time_base);
    LOG_I("movie: %dx%d %s, audio %s, %.1f s", vw, vh, avcodec_get_name(vdec->codec_id),
          adec ? avcodec_get_name(adec->codec_id) : "none", fmt->duration > 0 ? fmt->duration / 1e6 : 0.0);

    // Sound: SDL audio stream (float stereo at the movie's rate), paused until the first picture.
    SDL_AudioStream* as = nullptr;
    SwrContext* swr = nullptr;
    int rate = 0;
    if (adec) {
        rate = adec->sample_rate;
        AVChannelLayout stereo;
        av_channel_layout_default(&stereo, 2);
        if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_FLT, rate, &adec->ch_layout, adec->sample_fmt, rate, 0, nullptr) < 0 ||
            swr_init(swr) < 0)
            swr_free(&swr);
        if (swr && (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO))) {
            const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, rate};
            as = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            if (as) SDL_SetAudioStreamGain(as, req.volume * audio::master_volume());
            else LOG_W("movie: no audio output (%s)", SDL_GetError());
        }
    }
    const double bytes_per_sec = static_cast<double>(rate) * 8.0;

    std::mutex qmu;
    std::deque<VideoFrame> queue;
    std::atomic<bool> stop{false}, done{false};
    std::atomic<std::int64_t> pushed_samples{0};

    std::thread decoder([&] {
        AVPacket* pkt = av_packet_alloc();
        AVFrame* fr = av_frame_alloc();
        SwsContext* sws = nullptr;
        std::vector<float> abuf;
        auto drain_video = [&] {
            while (avcodec_receive_frame(vdec, fr) == 0) {
                if (!sws) {
                    sws = sws_getContext(fr->width, fr->height, static_cast<AVPixelFormat>(fr->format), vw, vh,
                                         AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
                    if (sws) {
                        const int cs = fr->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_ITU601;
                        sws_setColorspaceDetails(sws, sws_getCoefficients(cs), fr->color_range == AVCOL_RANGE_JPEG,
                                                 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
                    }
                }
                if (sws) {
                    auto px = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(vw) * static_cast<std::size_t>(vh) * 4);
                    std::uint8_t* dst[4] = {px->data(), nullptr, nullptr, nullptr};
                    const int dls[4] = {vw * 4, 0, 0, 0};
                    sws_scale(sws, fr->data, fr->linesize, 0, fr->height, dst, dls);
                    const std::int64_t ts = fr->best_effort_timestamp == AV_NOPTS_VALUE ? fr->pts : fr->best_effort_timestamp;
                    std::lock_guard lk(qmu);
                    queue.push_back({px, ts == AV_NOPTS_VALUE ? 0.0 : static_cast<double>(ts) * vtb});
                }
                av_frame_unref(fr);
            }
        };
        auto drain_audio = [&] {
            while (adec && avcodec_receive_frame(adec, fr) == 0) {
                if (as && swr) {
                    const int cap = swr_get_out_samples(swr, fr->nb_samples);
                    abuf.resize(static_cast<std::size_t>(std::max(cap, 0)) * 2);
                    auto* out = reinterpret_cast<std::uint8_t*>(abuf.data());
                    const int n = swr_convert(swr, &out, cap, const_cast<const std::uint8_t**>(fr->extended_data), fr->nb_samples);
                    if (n > 0) {
                        SDL_PutAudioStreamData(as, abuf.data(), n * 8);
                        pushed_samples += n;
                    }
                }
                av_frame_unref(fr);
            }
        };
        while (!stop) {
            std::size_t vq;
            {
                std::lock_guard lk(qmu);
                vq = queue.size();
            }
            const double aq = as ? SDL_GetAudioStreamQueued(as) / bytes_per_sec : 1e9;
            if (vq >= 60 || (vq >= 12 && aq > 0.5)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                continue;
            }
            if (av_read_frame(fmt, pkt) < 0) {   // end: flush the decoders
                avcodec_send_packet(vdec, nullptr);
                drain_video();
                if (adec) {
                    avcodec_send_packet(adec, nullptr);
                    drain_audio();
                }
                if (as) SDL_FlushAudioStream(as);
                break;
            }
            if (pkt->stream_index == vi) {
                avcodec_send_packet(vdec, pkt);
                drain_video();
            } else if (adec && pkt->stream_index == ai) {
                avcodec_send_packet(adec, pkt);
                drain_audio();
            }
            av_packet_unref(pkt);
        }
        sws_freeContext(sws);
        av_frame_free(&fr);
        av_packet_free(&pkt);
        done = true;
    });

    // Presentation: pick the frame due at the current clock (audio clock when there is sound).
    const bool on_gl = gles::on_gl_thread();
    gles::OverlayImage black;
    black.backdrop = true;
    gles::set_overlay(gles::kLayerMovie, black);
    if (req.skippable) show_skip_button();
    const float gw = static_cast<float>(ndk::design_width()), gh = static_cast<float>(ndk::design_height());
    const float s = std::min(gw / static_cast<float>(vw), gh / static_cast<float>(vh));
    gles::OverlayImage pic;
    pic.backdrop = true;
    pic.w = vw;
    pic.h = vh;
    pic.dw = static_cast<float>(vw) * s;
    pic.dh = static_cast<float>(vh) * s;
    pic.x = (gw - pic.dw) / 2;
    pic.y = (gh - pic.dh) / 2;
    bool started = false;
    steady::time_point t0;
    std::uint64_t shown = 0;
    while (true) {
        if (g_skip) {
            outcome = "skipped";
            break;
        }
        if (!started) {
            std::lock_guard lk(qmu);
            if (queue.size() >= 3 || done) {
                started = true;
                t0 = steady::now();
                if (as) SDL_ResumeAudioStreamDevice(as);
            }
        }
        double clock = 0;
        if (started) {
            clock = std::chrono::duration<double>(steady::now() - t0).count();
            if (as && pushed_samples > 0)
                clock = (static_cast<double>(pushed_samples.load()) - SDL_GetAudioStreamQueued(as) / 8.0) / rate;
        }
        std::shared_ptr<std::vector<std::uint8_t>> next;
        bool empty;
        {
            std::lock_guard lk(qmu);
            while (started && !queue.empty() && queue.front().pts <= clock) {
                next = queue.front().rgba;
                queue.pop_front();
            }
            empty = queue.empty();
        }
        if (next) {
            pic.rgba = next;
            pic.version = ++shown;
            gles::set_overlay(gles::kLayerMovie, pic);
        }
        if (done && empty && (!as || SDL_GetAudioStreamQueued(as) == 0)) break;
        if (on_gl) {
            gles::present_now();
            platform::sleep_ns(1000000000 / 120);   // vsync may be off (see frame_rate)
        }
        else std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    stop = true;
    decoder.join();
    LOG_I("movie: %llu frames shown", static_cast<unsigned long long>(shown));
    if (as) SDL_DestroyAudioStream(as);
    swr_free(&swr);
    avcodec_free_context(&vdec);
    avcodec_free_context(&adec);
    avformat_close_input(&fmt);
    av_freep(&io->buffer);
    avio_context_free(&io);
    return outcome;
}
#endif
}  // namespace

bool movie_support() {
#if M72_HAVE_FFMPEG
    return true;
#else
    return false;
#endif
}

void set_movie(const std::string& path, std::uint64_t offset, std::uint64_t length, bool skippable) {
    std::lock_guard lk(g_req_mu);
    g_req.path = path;
    g_req.offset = offset;
    g_req.length = length;
    g_req.skippable = skippable;
}

void set_volume(float v) {
    std::lock_guard lk(g_req_mu);
    g_req.volume = std::clamp(v, 0.0f, 1.0f);
}

void play() {
    Request req;
    {
        std::lock_guard lk(g_req_mu);
        req = g_req;
    }
    if (!window::available()) {
        LOG_I("movie %s: no window, skipped", req.path.c_str());
        return;
    }
#if M72_HAVE_FFMPEG
    std::string from;
    auto data = load(req, &from);
    if (data.empty()) {
        LOG_W("movie %s: file not found", req.path.c_str());
        return;
    }
    LOG_I("movie: playing %s (%zu bytes) on thread %s", from.c_str(), data.size(),
          gles::on_gl_thread() ? "with the GL context" : "without the GL context");
    g_skip = false;
    g_active = true;
    const char* how = run(std::move(data), req);
    g_active = false;
    gles::clear_overlay(gles::kLayerMovieSkip);
    gles::clear_overlay(gles::kLayerMovie);
    LOG_I("movie: %s", how);
#else
    LOG_W("movie %s: this build has no video support (FFmpeg); skipped", req.path.c_str());
#endif
}

bool movie_active() { return g_active; }

void movie_skip() {
    bool skippable;
    {
        std::lock_guard lk(g_req_mu);
        skippable = g_req.skippable;
    }
    if (g_active && skippable) g_skip = true;
}

void movie_touch(int action, float gx, float gy) {
    if (action == 1 && gx >= skip_x() && gx < skip_x() + kSkipW && gy >= kSkipY && gy < kSkipY + kSkipH) movie_skip();
}

}  // namespace m72::media
