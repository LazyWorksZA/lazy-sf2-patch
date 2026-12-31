#include "win7_imports.h"

#include <atomic>

namespace LazyWorks::SF2Patch::win7 {
namespace {

// Runs before the C++ library is set up and on any thread, so it uses nothing from that library's start-up.
template <typename Fn>
Fn kernel32_fn(std::atomic<Fn>& cached, std::atomic<bool>& looked_up, const char* name) {
    if (!looked_up.load(std::memory_order_acquire)) {
        cached.store(reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name)), std::memory_order_relaxed);
        looked_up.store(true, std::memory_order_release);
    }
    return cached.load(std::memory_order_relaxed);
}

constinit std::atomic<PreciseTimeFn> g_precise_time{nullptr};
constinit std::atomic<bool> g_precise_time_looked_up{false};
constinit std::atomic<CreateFile2Fn> g_create_file2{nullptr};
constinit std::atomic<bool> g_create_file2_looked_up{false};

}  // namespace

void precise_time(PreciseTimeFn real, FILETIME* out) {
    if (real) {
        real(out);
    } else {
        GetSystemTimeAsFileTime(out);
    }
}

HANDLE create_file2(CreateFile2Fn real, LPCWSTR name, DWORD access, DWORD share, DWORD disposition,
                    const CREATEFILE2_EXTENDED_PARAMETERS* extra) {
    if (real) return real(name, access, share, disposition, const_cast<LPCREATEFILE2_EXTENDED_PARAMETERS>(extra));
    if (!extra) return CreateFileW(name, access, share, nullptr, disposition, 0, nullptr);
    return CreateFileW(name, access, share, extra->lpSecurityAttributes, disposition,
                       extra->dwFileAttributes | extra->dwFileFlags | extra->dwSecurityQosFlags, extra->hTemplateFile);
}

}  // namespace LazyWorks::SF2Patch::win7

// The targets of the import slots in win7_import_slots.asm.
extern "C" void WINAPI lazysf2_precise_time(LPFILETIME out) {
    using namespace LazyWorks::SF2Patch::win7;
    precise_time(kernel32_fn(g_precise_time, g_precise_time_looked_up, "GetSystemTimePreciseAsFileTime"), out);
}

extern "C" HANDLE WINAPI lazysf2_create_file2(LPCWSTR name, DWORD access, DWORD share, DWORD disposition,
                                              LPCREATEFILE2_EXTENDED_PARAMETERS extra) {
    using namespace LazyWorks::SF2Patch::win7;
    return create_file2(kernel32_fn(g_create_file2, g_create_file2_looked_up, "CreateFile2"), name, access, share, disposition, extra);
}
