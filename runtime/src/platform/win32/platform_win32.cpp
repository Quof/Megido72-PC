#include "platform/platform.h"

#include <windows.h>
#include <io.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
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

std::string ui_language() {
    // the display language (Settings > Time & language > Windows display language)
    const LANGID id = GetUserDefaultUILanguage();
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    if (LCIDToLocaleName(MAKELCID(id, SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0) <= 0)
        return PRIMARYLANGID(id) == LANG_JAPANESE ? "ja" : "";
    std::string out;
    for (const wchar_t* p = name; *p; ++p) out += static_cast<char>(*p < 0x80 ? *p : '?');   // ASCII ("ja-JP")
    return out;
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

// One command-line argument, quoted the way CommandLineToArgvW reads it back.
static std::wstring quote_arg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t ch : a) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        if (ch == L'"') out.append(slashes * 2 + 1, L'\\');   // backslashes before a quote are doubled
        else out.append(slashes, L'\\');
        out += ch;
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

bool relaunch(const std::vector<std::string>& args) {
    std::wstring exe(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (n == 0 || n >= exe.size()) return false;
    exe.resize(n);
    std::wstring cmd = quote_arg(exe);
    for (const std::string& a : args) cmd += L" " + quote_arg(widen(a));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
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

namespace {
// Watches a shell delete and stops it unless the item really goes to the Recycle Bin. Without this the
// shell deletes for good - silently, since its own question is switched off - on drives that have no
// Recycle Bin (USB sticks, network shares), when the bin is turned off, or when the item is too big.
class RecycleOnly final : public IFileOperationProgressSink {
public:
    bool refused = false;
    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IFileOperationProgressSink)) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }    // lives on the caller's stack
    IFACEMETHODIMP_(ULONG) Release() override { return 1; }
    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreDeleteItem(DWORD flags, IShellItem*) override {
        if (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) return S_OK;
        refused = true;
        return E_ABORT;
    }
    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }
};
}  // namespace

bool move_to_trash(const std::string& path) {
    // An absolute path with backslashes (the shell ignores "undo" for relative ones).
    wchar_t full[32768];
    std::wstring w = widen(path);
    for (auto& ch : w)
        if (ch == L'/') ch = L'\\';
    const DWORD n = GetFullPathNameW(w.c_str(), 32768, full, nullptr);
    if (n == 0 || n >= 32768) return false;
    if (GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) return false;

    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool moved = false;
    IFileOperation* op = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op) {
        IShellItem* item = nullptr;
        RecycleOnly sink;
        DWORD cookie = 0;
        if (SUCCEEDED(op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI)) &&
            SUCCEEDED(SHCreateItemFromParsingName(full, nullptr, IID_PPV_ARGS(&item))) && item &&
            SUCCEEDED(op->Advise(&sink, &cookie))) {
            BOOL aborted = FALSE;
            if (SUCCEEDED(op->DeleteItem(item, nullptr)) && SUCCEEDED(op->PerformOperations()) &&
                SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted && !sink.refused)
                moved = GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES;   // really gone from its place
            op->Unadvise(cookie);
        }
        if (item) item->Release();
        op->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return moved;
}

int raise_open_file_limit() {
    // The C runtime allows 512 open streams unless asked for more (8192 is its ceiling).
    for (const int n : {8192, 4096, 2048, 1024})
        if (_setmaxstdio(n) == n) return n;
    return _getmaxstdio();
}

bool write_file_atomic(const std::string& path, const std::string& data) {
    const std::string part = path + ".new";
    std::FILE* f = fopen_utf8(part, "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = std::fflush(f) == 0 && ok;
    ok = _commit(_fileno(f)) == 0 && ok;
    ok = std::fclose(f) == 0 && ok;
    const std::wstring from = widen(part), to = widen(path);
    if (ok) {
        ok = false;
        for (int attempt = 0; attempt < 5 && !ok; ++attempt) {   // a scanner may hold the old file for a moment
            if (attempt) Sleep(20);
            ok = MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        }
    }
    if (!ok) DeleteFileW(from.c_str());
    return ok;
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
