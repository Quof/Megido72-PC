// stdio: guest FILE* objects (152-byte blobs in guest memory) mapped onto the shared fd table,
// plus the scanf family.
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/vfs.h"

using namespace m72;
using namespace m72::vfs;

namespace {
constexpr std::uint64_t kFileSize = 152;
constexpr std::uint64_t kEOF = ~0ull;   // -1

struct Stream {
    int fd = -1;
    bool eof = false;
    int pushback = -1;
};
std::mutex g_mu;
std::unordered_map<gaddr, Stream> g_streams;

int std_stream_index(gaddr fp) {
    const gaddr sf = rt().sF();
    if (sf && fp >= sf && fp < sf + 3 * kFileSize) return static_cast<int>((fp - sf) / kFileSize);
    return -1;
}

std::shared_ptr<FileObj> file_of(gaddr fp, Stream** s_out = nullptr) {
    std::lock_guard lk(g_mu);
    auto it = g_streams.find(fp);
    if (it == g_streams.end()) return nullptr;
    if (s_out) *s_out = &it->second;
    return fds().get(it->second.fd);
}

void log_std(int idx, const std::string& s) {
    std::string t = s;
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
    if (!t.empty()) LOG_I("[guest std%s] %s", idx == 1 ? "out" : "err", t.c_str());
}

gaddr new_stream(CallCtx& c, std::shared_ptr<FileObj> f) {
    const int fd = fds().add(std::move(f));
    const gaddr fp = c.mem.heap().alloc(kFileSize);
    std::lock_guard lk(g_mu);
    g_streams[fp] = Stream{fd};
    return fp;
}

std::uint64_t stream_write(CallCtx& c, gaddr fp, const void* data, std::size_t n) {
    const int si = std_stream_index(fp);
    if (si >= 0) {
        log_std(si, std::string(static_cast<const char*>(data), n));
        return n;
    }
    auto f = file_of(fp);
    if (!f) return 0;
    return static_cast<std::uint64_t>(f->write(data, n));
}
}  // namespace

HLE_FN(fopen) {
    int err = 0;
    auto f = vfs::instance().open(std::string(c.str(0)), std::string(c.str(1)), &err);
    if (!f) {   // FILE* functions report failure with NULL (+ errno), not -1
        c.ret_err(err);
        return c.ret(0);
    }
    c.ret(new_stream(c, f));
}
HLE_FN(fdopen) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret(0);
    const gaddr fp = c.mem.heap().alloc(kFileSize);
    std::lock_guard lk(g_mu);
    g_streams[fp] = Stream{c.i32(0)};
    c.ret(fp);
}
HLE_FN(fclose) {
    int fd = -1;
    {
        std::lock_guard lk(g_mu);
        auto it = g_streams.find(c.x(0));
        if (it == g_streams.end()) return c.ret(0);
        fd = it->second.fd;
        g_streams.erase(it);
    }
    bool ok = true;   // like fclose: EOF when what was written did not reach the disk
    if (auto f = fds().get(fd)) ok = f->flush();
    fds().close(fd);
    c.mem.heap().free(c.x(0));
    c.ret(ok ? 0 : kEOF);
}
HLE_FN(fread) {
    Stream* s = nullptr;
    auto f = file_of(c.x(3), &s);
    const std::uint64_t size = c.x(1), count = c.x(2);
    if (!f || !size || !count) return c.ret(0);
    auto* dst = c.mem.ptr<std::uint8_t>(c.x(0));
    std::int64_t got = 0;
    if (s->pushback >= 0) {
        dst[0] = static_cast<std::uint8_t>(s->pushback);
        s->pushback = -1;
        got = 1;
    }
    const std::int64_t r = f->read(dst + got, size * count - static_cast<std::uint64_t>(got));
    got += r > 0 ? r : 0;
    if (got < static_cast<std::int64_t>(size * count)) s->eof = true;
    c.ret(static_cast<std::uint64_t>(got) / size);
}
HLE_FN(fwrite) {
    const std::uint64_t size = c.x(1), count = c.x(2);
    if (!size) return c.ret(0);
    c.ret(stream_write(c, c.x(3), c.mem.ptr(c.x(0)), size * count) / size);
}
HLE_FN(fputs) {
    const std::string_view s = c.str(0);
    stream_write(c, c.x(1), s.data(), s.size());
    c.ret(1);
}
HLE_FN(fputc) {
    const char ch = static_cast<char>(c.x(0));
    stream_write(c, c.x(1), &ch, 1);
    c.ret(c.x(0) & 0xFF);
}
HLE_FN(putc) {
    const char ch = static_cast<char>(c.x(0));
    stream_write(c, c.x(1), &ch, 1);
    c.ret(c.x(0) & 0xFF);
}
HLE_FN(fprintf) {
    VarArgs va(c, 2, 0);
    const std::string s = format_printf(c.mem, c.str(1), va);
    stream_write(c, c.x(0), s.data(), s.size());
    c.ret(s.size());
}
HLE_FN(vfprintf) {
    VaList va(c.mem, c.x(2));
    const std::string s = format_printf(c.mem, c.str(1), va);
    stream_write(c, c.x(0), s.data(), s.size());
    c.ret(s.size());
}
static void do_seek(CallCtx& c) {
    Stream* s = nullptr;
    auto f = file_of(c.x(0), &s);
    if (!f) return c.ret(kEOF);
    s->eof = false;
    s->pushback = -1;
    c.ret(f->seek(static_cast<std::int64_t>(c.x(1)), c.i32(2)) < 0 ? kEOF : 0);
}
HLE_FN(fseek) { do_seek(c); }
HLE_FN(fseeko) { do_seek(c); }
static void do_tell(CallCtx& c) {
    Stream* s = nullptr;
    auto f = file_of(c.x(0), &s);
    if (!f) return c.ret(kEOF);
    c.ret(static_cast<std::uint64_t>(f->tell() - (s->pushback >= 0 ? 1 : 0)));
}
HLE_FN(ftell) { do_tell(c); }
HLE_FN(ftello) { do_tell(c); }
HLE_FN(rewind) {
    Stream* s = nullptr;
    if (auto f = file_of(c.x(0), &s)) {
        f->seek(0, 0);
        s->eof = false;
        s->pushback = -1;
    }
}
HLE_FN(fflush) {
    bool ok = true;
    if (auto f = file_of(c.x(0))) ok = f->flush();
    c.ret(ok ? 0 : kEOF);
}
HLE_FN(feof) {
    Stream* s = nullptr;
    if (!file_of(c.x(0), &s)) return c.ret(1);
    if (!s->eof && s->pushback < 0) {
        // Peek one byte so feof() is accurate even before a short read.
        auto f = file_of(c.x(0));
        char ch;
        if (f->read(&ch, 1) == 1) s->pushback = static_cast<unsigned char>(ch);
        else s->eof = true;
    }
    c.ret(s->eof && s->pushback < 0 ? 1 : 0);
}
HLE_FN(ferror) {
    auto f = file_of(c.x(0));
    c.ret(f && f->error() ? 1 : 0);
}
HLE_FN(clearerr) {
    Stream* s = nullptr;
    if (file_of(c.x(0), &s)) s->eof = false;
}
HLE_FN(fileno) {
    const int si = std_stream_index(c.x(0));
    if (si >= 0) return c.ret(static_cast<std::uint64_t>(si));
    std::lock_guard lk(g_mu);
    auto it = g_streams.find(c.x(0));
    c.ret(it == g_streams.end() ? kEOF : static_cast<std::uint64_t>(it->second.fd));
}
static int stream_getc(gaddr fp) {
    Stream* s = nullptr;
    auto f = file_of(fp, &s);
    if (!f) return -1;
    if (s->pushback >= 0) {
        const int ch = s->pushback;
        s->pushback = -1;
        return ch;
    }
    unsigned char ch;
    if (f->read(&ch, 1) != 1) {
        s->eof = true;
        return -1;
    }
    return ch;
}
HLE_FN(fgetc) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(stream_getc(c.x(0))))); }
HLE_FN(getc) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(stream_getc(c.x(0))))); }
HLE_FN(getc_unlocked) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(stream_getc(c.x(0))))); }
HLE_FN(ungetc) {
    Stream* s = nullptr;
    if (file_of(c.x(1), &s)) {
        s->pushback = static_cast<int>(c.x(0) & 0xFF);
        s->eof = false;
    }
    c.ret(c.x(0));
}
HLE_FN(fgets) {
    const gaddr buf = c.x(0);
    const int n = c.i32(1);
    int i = 0;
    while (i < n - 1) {
        const int ch = stream_getc(c.x(2));
        if (ch < 0) break;
        c.mem.ptr<char>(buf)[i++] = static_cast<char>(ch);
        if (ch == '\n') break;
    }
    if (i == 0) return c.ret(0);
    c.mem.ptr<char>(buf)[i] = 0;
    c.ret(buf);
}
HLE_FN(flockfile) {}
HLE_FN(funlockfile) {}
HLE_FN(setvbuf) { c.ret(0); }
HLE_FN(perror) { LOG_W("[guest perror] %s", std::string(c.str(0)).c_str()); }
HLE_FN(popen) { c.ret(0); }
HLE_FN(pclose) { c.ret(kEOF); }

// ================================================================================ scanf
namespace {
// Returns {assigned count or -1 at input end before any conversion, bytes consumed}.
std::pair<int, std::size_t> scan_format(GuestMemory& mem, const std::uint8_t* data, std::size_t n,
                                        std::string_view fmt, ArgSource& args) {
    std::size_t i = 0, k = 0;
    int count = 0;
    auto is_ws = [](int ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f'; };
    auto skip_ws = [&] { while (i < n && is_ws(data[i])) ++i; };
    while (k < fmt.size()) {
        const char ch = fmt[k];
        if (is_ws(ch)) { skip_ws(); ++k; continue; }
        if (ch != '%') {
            if (i >= n) return {count ? count : -1, i};
            if (data[i] != static_cast<std::uint8_t>(ch)) return {count, i};
            ++i;
            ++k;
            continue;
        }
        ++k;
        if (fmt[k] == '%') {
            skip_ws();
            if (i < n && data[i] == '%') { ++i; ++k; continue; }
            return {count, i};
        }
        const bool suppress = fmt[k] == '*';
        if (suppress) ++k;
        std::size_t width = 0;
        while (k < fmt.size() && fmt[k] >= '0' && fmt[k] <= '9') width = width * 10 + static_cast<std::size_t>(fmt[k++] - '0');
        std::string len;
        while (k < fmt.size() && std::strchr("hlLqjzt", fmt[k])) len += fmt[k++];
        const char conv = fmt[k++];
        if (conv == 'n') {
            if (!suppress) mem.w32(args.next_int(), static_cast<std::uint32_t>(i));
            continue;
        }
        if (conv != 'c' && conv != '[') skip_ws();
        if (i >= n) return {count ? count : -1, i};
        const std::size_t lim = width ? std::min(n, i + width) : n;
        if (std::strchr("diuxXop", conv)) {
            int base = conv == 'x' || conv == 'X' || conv == 'p' ? 16 : conv == 'o' ? 8 : conv == 'i' ? 0 : 10;
            std::size_t j = i;
            bool neg = false;
            if (j < lim && (data[j] == '+' || data[j] == '-')) neg = data[j++] == '-';
            if ((base == 0 || base == 16) && j + 1 < lim && data[j] == '0' && (data[j + 1] | 0x20) == 'x') { j += 2; base = 16; }
            else if (base == 0) base = (j < lim && data[j] == '0') ? 8 : 10;
            std::uint64_t v = 0;
            const std::size_t d0 = j;
            for (; j < lim; ++j) {
                int dv = data[j] >= '0' && data[j] <= '9' ? data[j] - '0'
                       : (data[j] | 0x20) >= 'a' && (data[j] | 0x20) <= 'f' ? (data[j] | 0x20) - 'a' + 10 : 99;
                if (dv >= base) break;
                v = v * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(dv);
            }
            if (j == d0) return {count, i};
            i = j;
            if (neg) v = static_cast<std::uint64_t>(-static_cast<std::int64_t>(v));
            if (!suppress) {
                const gaddr dst = args.next_int();
                const int size = len == "hh" ? 1 : len == "h" ? 2 : (len.empty() && conv != 'p') ? 4 : 8;
                mem.copy_in(dst, &v, static_cast<std::size_t>(size));
                ++count;
            }
        } else if (std::strchr("feEgGaA", conv)) {
            std::string tok;
            std::size_t j = i;
            while (j < lim && (std::isdigit(data[j]) || std::strchr("+-.eExXabcdefABCDEFinftyINFTYN", data[j]))) tok += static_cast<char>(data[j++]);
            char* end = nullptr;
            const double v = std::strtod(tok.c_str(), &end);
            if (end == tok.c_str()) return {count, i};
            i += static_cast<std::size_t>(end - tok.c_str());
            if (!suppress) {
                const gaddr dst = args.next_int();
                if (len == "l" || len == "L") mem.write<double>(dst, v);
                else mem.write<float>(dst, static_cast<float>(v));
                ++count;
            }
        } else if (conv == 's') {
            std::size_t j = i;
            while (j < lim && !is_ws(data[j])) ++j;
            if (!suppress) {
                const gaddr dst = args.next_int();
                mem.copy_in(dst, data + i, j - i);
                mem.ptr<char>(dst)[j - i] = 0;
                ++count;
            }
            i = j;
        } else if (conv == 'c') {
            const std::size_t w = width ? width : 1;
            if (i + w > n) return {count ? count : -1, i};
            if (!suppress) {
                mem.copy_in(args.next_int(), data + i, w);
                ++count;
            }
            i += w;
        } else if (conv == '[') {
            bool neg = fmt[k] == '^';
            if (neg) ++k;
            const std::size_t end = fmt.find(']', k + 1);
            const std::string_view set = fmt.substr(k, end - k);
            k = end + 1;
            auto in_set = [&](std::uint8_t b) {
                for (std::size_t m = 0; m < set.size(); ++m) {
                    if (m + 2 < set.size() && set[m + 1] == '-') {
                        if (b >= static_cast<std::uint8_t>(set[m]) && b <= static_cast<std::uint8_t>(set[m + 2])) return true;
                        m += 2;
                    } else if (b == static_cast<std::uint8_t>(set[m])) return true;
                }
                return false;
            };
            std::size_t j = i;
            while (j < lim && in_set(data[j]) != neg) ++j;
            if (j == i) return {count, i};
            if (!suppress) {
                const gaddr dst = args.next_int();
                mem.copy_in(dst, data + i, j - i);
                mem.ptr<char>(dst)[j - i] = 0;
                ++count;
            }
            i = j;
        } else {
            return {count, i};
        }
    }
    return {count, i};
}
}  // namespace

HLE_FN(sscanf) {
    VarArgs va(c, 2, 0);
    const std::string_view s = c.str(0);
    c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(
        scan_format(c.mem, reinterpret_cast<const std::uint8_t*>(s.data()), s.size(), c.str(1), va).first)));
}
HLE_FN(vsscanf) {
    VaList va(c.mem, c.x(2));
    const std::string_view s = c.str(0);
    c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(
        scan_format(c.mem, reinterpret_cast<const std::uint8_t*>(s.data()), s.size(), c.str(1), va).first)));
}
HLE_FN(fscanf) {
    Stream* s = nullptr;
    auto f = file_of(c.x(0), &s);
    if (!f) return c.ret(kEOF);
    std::vector<std::uint8_t> buf;
    if (s->pushback >= 0) {
        buf.push_back(static_cast<std::uint8_t>(s->pushback));
        s->pushback = -1;
    }
    const std::int64_t start = f->tell() - static_cast<std::int64_t>(buf.size());
    std::uint8_t tmp[4096];
    const std::int64_t got = f->read(tmp, sizeof tmp);
    if (got > 0) buf.insert(buf.end(), tmp, tmp + got);
    VarArgs va(c, 2, 0);
    auto [r, used] = scan_format(c.mem, buf.data(), buf.size(), c.str(1), va);
    f->seek(start + static_cast<std::int64_t>(used), 0);
    if (used >= buf.size() && got < static_cast<std::int64_t>(sizeof tmp)) s->eof = true;
    c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(r)));
}
