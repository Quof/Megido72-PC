// Raw Linux/arm64 system calls (`svc #0`, number in x8). The protection code in libmobageemoji.so uses
// them directly (bypassing libc), mostly to probe for root/emulators and read /proc. Answers describe
// an unmodified phone; port of explorer/hle_syscall.py.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/vfs.h"
#include "platform/platform.h"

namespace m72 {

namespace {
constexpr std::int64_t kEPERM = 1, kENOENT = 2, kEBADF = 9, kENOSYS = 38;
const char* kPkg = "com.dena.a12021245";

bool is_probe_path(std::string_view p) {
    for (std::string_view pre : {"/proc/", "/sys/", "/system/", "/sbin/", "/su", "/data/local", "/dev/", "/vendor/",
                                 "/init", "/fstab", "/ueventd", "/data/system", "/data/.", "/data/mumu", "/data/property",
                                 "/product/", "/sdcard/Android/data/co", "/odm/", "/apex/"})
        if (p.rfind(pre, 0) == 0) return true;
    return false;
}

std::string proc_contents(const std::string& path, bool& found) {
    found = true;
    std::string p = path;
    for (const char* self : {"/proc/self/", "/proc/10123/"})
        if (p.rfind(self, 0) == 0) p = "/proc/PID/" + p.substr(std::strlen(self));
    char line[512];
    if (p == "/proc/PID/maps") {
        std::string out;
        for (auto& l : rt().libs) {
            std::snprintf(line, sizeof line, "%012llx-%012llx r-xp 00000000 fd:00 1234 /data/app/%s/lib/arm64/%s\n",
                          (unsigned long long)l->base, (unsigned long long)(l->base + l->size), kPkg, l->name.c_str());
            out += line;
        }
        out += "7ff0000000-7ff0021000 rw-p 00000000 00:00 0 [stack]\n";
        return out;
    }
    if (p == "/proc/PID/status") {
        std::snprintf(line, sizeof line,
                      "Name:\t%.15s\nState:\tS (sleeping)\nTgid:\t10123\nPid:\t10123\nPPid:\t1\nTracerPid:\t0\n"
                      "Uid:\t10123\t10123\t10123\t10123\nGid:\t10123\t10123\t10123\t10123\n", kPkg);
        return line;
    }
    if (p == "/proc/PID/cmdline") return std::string(kPkg) + '\0';
    if (p.rfind("/proc/PID/task/", 0) == 0 && p.size() > 7 && p.ends_with("/status"))
        return "Name:\tm72port\nState:\tS (sleeping)\nTracerPid:\t0\n";
    if (p == "/proc/PID/mounts" || p == "/proc/mounts") return "/dev/root / ext4 ro,seclabel,relatime 0 0\n";
    found = false;
    return {};
}

std::int64_t sys_openat(CallCtx& c) {
    const std::string path(c.str(1));
    if (path.rfind("/proc/", 0) == 0) {
        bool found;
        std::string data = proc_contents(path, found);
        if (found) {
            auto mf = std::make_shared<vfs::MemFile>();
            mf->data.assign(data.begin(), data.end());
            mf->guest_path = path;
            LOG_T("[syscall] openat(%s) -> synthesized", path.c_str());
            return vfs::fds().add(mf);
        }
    }
    if (is_probe_path(path)) {
        LOG_T("[syscall] openat(%s) -> ENOENT", path.c_str());
        return -kENOENT;
    }
    int err = 0;
    auto f = vfs::instance().open(path, "rb", &err);
    if (!f) return -kENOENT;
    return vfs::fds().add(f);
}
}  // namespace

void hle_linux_syscall(CallCtx& c) {
    const std::uint64_t nr = c.cpu.jit().GetRegister(8);
    std::int64_t r;
    switch (nr) {
    case 56: r = sys_openat(c); break;
    case 57: r = vfs::fds().close(c.i32(0)) ? 0 : -kEBADF; break;                     // close
    case 63: {                                                                          // read
        auto f = vfs::fds().get(c.i32(0));
        r = f ? f->read(c.mem.ptr(c.x(1)), c.x(2)) : -kEBADF;
        break;
    }
    case 62: {                                                                          // lseek
        auto f = vfs::fds().get(c.i32(0));
        r = f ? f->seek(static_cast<std::int64_t>(c.x(1)), c.i32(2)) : -kEBADF;
        break;
    }
    case 78: {                                                                          // readlinkat
        const std::string path(c.str(1));
        std::string target;
        if (path.rfind("/proc/self/fd/", 0) == 0) {
            auto f = vfs::fds().get(std::atoi(path.c_str() + 14));
            target = f ? (f->guest_path.empty() ? f->host_path : f->guest_path) : "";
        } else if (path == "/proc/self/exe") target = "/system/bin/app_process64";
        if (target.empty()) { r = -kENOENT; break; }
        const std::size_t n = std::min<std::size_t>(target.size(), c.x(3));
        c.mem.copy_in(c.x(2), target.data(), n);
        r = static_cast<std::int64_t>(n);
        break;
    }
    case 48: {                                                                          // faccessat
        const std::string path(c.str(1));
        r = is_probe_path(path) ? -kENOENT : (platform::stat_utf8(vfs::instance().resolve(path, false)).exists ? 0 : -kENOENT);
        break;
    }
    case 61: r = 0; break;                                                              // getdents64: empty
    case 117: r = -kEPERM; break;                                                       // ptrace: refuse
    case 172: case 174: case 175: case 176: case 177: r = 10123; break;                 // getpid/getuid/...
    case 173: r = 1; break;                                                             // getppid
    case 178: r = this_thread().tid; break;                                             // gettid
    case 124: std::this_thread::yield(); r = 0; break;                                  // sched_yield
    case 129: case 131: case 167: r = 0; break;                                         // kill/tgkill/prctl
    case 113: {                                                                         // clock_gettime
        using namespace std::chrono;
        const auto ns = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
        c.mem.w64(c.x(1), static_cast<std::uint64_t>(ns / 1000000000));
        c.mem.w64(c.x(1) + 8, static_cast<std::uint64_t>(ns % 1000000000));
        r = 0;
        break;
    }
    default:
        LOG_W("unimplemented raw syscall %llu at %s", (unsigned long long)nr, c.rt.sym(c.cpu.jit().GetPC()).c_str());
        r = -kENOSYS;
    }
    c.ret(static_cast<std::uint64_t>(r));
}

}  // namespace m72
