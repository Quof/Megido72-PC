#include "platform/platform.h"

#include <windows.h>
#include <io.h>
#include <shellapi.h>
#include <sys/stat.h>

#include <string>

namespace m72::platform {

void* reserve(std::size_t size) {
    return VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
}

bool commit(void* p, std::size_t size) {
    return VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

bool decommit(void* p, std::size_t size) {
    return VirtualFree(p, size, MEM_DECOMMIT) != 0;
}

std::size_t page_size() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize;
}

std::string executable_dir() {
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring w(buf, n);
    w = w.substr(0, w.find_last_of(L"\\/"));
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

void attach_parent_console() {
    // Output already redirected (a file or pipe from the parent): keep it.
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;   // double-clicked: no console, no output
    std::FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
}

std::string user_data_dir() {
    const wchar_t* app = _wgetenv(L"APPDATA");
    if (!app || !*app) return executable_dir();
    const std::wstring w = std::wstring(app) + L"\\Megido72";
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::int64_t now_ns() {
    static const std::int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<std::int64_t>(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<std::int64_t>(c.QuadPart / freq * 1000000000 + c.QuadPart % freq * 1000000000 / freq);
}

// Windows' Sleep() rounds up to the scheduler tick (often 15.6 ms). A high-resolution waitable timer
// gets within ~0.5 ms; the last stretch is spun.
void sleep_ns(std::int64_t ns) {
    if (ns <= 0) return;
    const std::int64_t end = now_ns() + ns;
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    const std::int64_t coarse = ns - 600000;   // leave ~0.6 ms to spin
    if (coarse > 0) {
        if (timer) {
            LARGE_INTEGER due;
            due.QuadPart = -(coarse / 100);   // 100 ns units, relative
            if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
        } else {
            Sleep(static_cast<DWORD>(coarse / 1000000));
        }
    }
    while (now_ns() < end) YieldProcessor();
}

std::vector<std::string> utf8_args(int argc, char** argv) {
    std::vector<std::string> out;
    int n = 0;
    if (LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 0; i < n; ++i) {
            const int len = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr);
            std::string a(static_cast<std::size_t>(len > 0 ? len - 1 : 0), '\0');
            if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w[i], -1, a.data(), len, nullptr, nullptr);
            out.push_back(std::move(a));
        }
        LocalFree(w);
        return out;
    }
    for (int i = 0; i < argc; ++i) out.emplace_back(argv[i]);
    return out;
}

static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::FILE* fopen_utf8(const std::string& path, const char* mode) {
    return _wfopen(widen(path).c_str(), widen(mode).c_str());
}

void set_background_priority() { SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); }

std::int64_t read_at(std::FILE* f, void* buf, std::size_t n, std::int64_t offset) {
    const auto h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) return -1;
    std::int64_t total = 0;
    auto* p = static_cast<unsigned char*>(buf);
    while (n > 0) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset);
        ov.OffsetHigh = static_cast<DWORD>(static_cast<std::uint64_t>(offset) >> 32);
        const DWORD want = static_cast<DWORD>(n > 0x40000000u ? 0x40000000u : n);
        DWORD got = 0;
        if (!ReadFile(h, p, want, &got, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return total ? total : -1;
        }
        if (got == 0) break;
        total += got;
        p += got;
        offset += got;
        n -= got;
    }
    return total;
}

StatInfo stat_utf8(const std::string& path) {
    StatInfo si;
    struct _stat64 st;
    if (_wstat64(widen(path).c_str(), &st) != 0) return si;
    si.exists = true;
    si.is_dir = (st.st_mode & _S_IFDIR) != 0;
    si.size = static_cast<std::uint64_t>(st.st_size);
    si.mtime = st.st_mtime;
    return si;
}

bool move_to_trash(const std::string& path) {
    std::wstring w = widen(path);
    for (auto& ch : w)
        if (ch == L'/') ch = L'\\';
    w.push_back(L'\0');   // the list ends with an extra NUL
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = w.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

void set_thread_name(const char* name) {
    using SetThreadDescription_t = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static auto fn = reinterpret_cast<SetThreadDescription_t>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
    if (!fn) return;
    wchar_t w[64];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 64);
    fn(GetCurrentThread(), w);
}

}  // namespace m72::platform
