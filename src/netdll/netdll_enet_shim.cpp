// The netcode DLL's real_winmm() for net/enet_winmm_shim.cpp: the genuine system winmm.dll, loaded from the system folder by full
// path, never the proxy that may sit in the game folder under the same name. The DLL imports no winmm; ENet's three calls reach the
// system one through the shim, or use the performance counter when this load fails.
#include <windows.h>

#include <mutex>

#include "log.h"
#include "net/enet_winmm_shim.h"
#include "netdll_internal.h"

namespace LazyWorks::SF2Patch {
namespace {
std::mutex g_mutex;
HMODULE g_real = nullptr;
bool g_tried = false;
}  // namespace

namespace enet_shim {
HMODULE real_winmm() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_tried) return g_real;
    g_tried = true;
    wchar_t path[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(path, MAX_PATH);  // a 32-bit process on 64-bit Windows: SysWOW64
    if (n == 0 || n + 12 >= MAX_PATH) {
        LOG("netdll: system folder not found; ENet's clock uses the performance counter");
        return nullptr;
    }
    wcscat_s(path, L"\\winmm.dll");
    g_real = LoadLibraryW(path);
    if (!g_real) LOG("netdll: the system winmm.dll did not load (error %lu); ENet's clock uses the performance counter", GetLastError());
    return g_real;
}
}  // namespace enet_shim

namespace netdll {
void release_enet_winmm() {
    std::lock_guard<std::mutex> lock(g_mutex);
    enet_shim::forget_real_winmm();
    if (g_real) FreeLibrary(g_real);
    g_real = nullptr;
    g_tried = false;
}
}  // namespace netdll
}  // namespace LazyWorks::SF2Patch
