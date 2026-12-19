// Throwaway spike: registers the game's NET service and logs every call into it. Not shipped.
// See lazy-sf2-recon: kb/network-layer.md (slots and arguments), kb/addon-dlls.md (InitDLL, services).
#include <windows.h>

#include <intrin.h>
#include <share.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
constexpr int kSlots = 64;
constexpr long kFullLogCalls = 20;

/// <summary>The game's service registry, thiscall virtuals in the exe's slot order.</summary>
struct ISystem {
    virtual int Register(const wchar_t* tag, void* obj, HMODULE owner) = 0;
    virtual int Unregister(const wchar_t* tag) = 0;
    virtual int Get(const wchar_t* tag, void** out) = 0;
    virtual int Release(const wchar_t* tag, void** pp) = 0;
};

CRITICAL_SECTION g_lock;
bool g_lock_ready = false;
FILE* g_log = nullptr;
volatile long g_counts[kSlots];
ULONGLONG g_t0 = 0;
HANDLE g_stop = nullptr, g_thread = nullptr;
ISystem* g_system = nullptr;
bool g_registered = false;
void logf(const char* fmt, ...);
void probe_names(void* fmg);
wchar_t g_cat[MAX_PATH] = L"";
bool g_cat_mounted = false;
constexpr int kCatPriority = 2;  // 2 goes to the front of the archive list (recon: kb/file-lookup.md)

using AddCat_t = int(__fastcall*)(void* fmg, void* edx, const wchar_t* path, int prio);
using RemoveCat_t = void(__fastcall*)(void* fmg, void* edx, const wchar_t* path);

/// <summary>Calls file manager vtable slot `slot` (+0x08 AddCat, +0x0c RemoveCat; recon-notes: the file manager's vtable).</summary>
void* fmg_method(void* fmg, int slot) { return (*static_cast<void***>(fmg))[slot]; }

/// <summary>Cat spike: mounts Menu\LazySF2PatchLobby.cat next to the exe through the game's file manager.</summary>
void mount_cat(const wchar_t* exe_path) {
    wcscpy_s(g_cat, exe_path);
    wchar_t* slash = wcsrchr(g_cat, L'\\');
    if (!slash) return;
    wcscpy_s(slash + 1, static_cast<size_t>(g_cat + MAX_PATH - (slash + 1)), L"Menu\\LazySF2PatchLobby.cat");
    void* fmg = nullptr;
    const int got = g_system->Get(L"FMG", &fmg);
    logf("netprobe: get FMG: %d, object %p", got, fmg);
    if (!fmg) return;
    __try {
        const int r = reinterpret_cast<AddCat_t>(fmg_method(fmg, 2))(fmg, nullptr, g_cat, kCatPriority);
        g_cat_mounted = true;
        logf("netprobe: AddCat(vtable slot 2, prio %d) returned %d", kCatPriority, r);
        probe_names(fmg);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("netprobe: AddCat raised an exception");
    }
}

using Open_t = int(__fastcall*)(void* fmg, void* edx, const wchar_t* name, int mode);
using Close_t = void(__fastcall*)(void* fmg, void* edx, int h);
using Read_t = int(__fastcall*)(void* fmg, void* edx, int h, void* buf, unsigned n);
using Size_t = int(__fastcall*)(void* fmg, void* edx, const wchar_t* name, int mode);

/// <summary>Opens `name` through the file manager (slot 4 Open, 6 Read, 5 Close, 12 Size) as MenuSystem does, and logs found or not,
/// the size and the first 32 bytes. Mode 0 = loose then cats, 2 = cats only.</summary>
void probe_open(void* fmg, const wchar_t* name, int mode) {
    char n8[96];
    WideCharToMultiByte(CP_ACP, 0, name, -1, n8, sizeof n8, nullptr, nullptr);
    __try {
        const int size = reinterpret_cast<Size_t>(fmg_method(fmg, 12))(fmg, nullptr, name, mode);
        const int h = reinterpret_cast<Open_t>(fmg_method(fmg, 4))(fmg, nullptr, name, mode);
        if (h == -1) {
            logf("netprobe: open \"%s\" mode %d: not found (Size %d)", n8, mode, size);
            return;
        }
        unsigned char buf[32] = {};
        const int got = reinterpret_cast<Read_t>(fmg_method(fmg, 6))(fmg, nullptr, h, buf, sizeof buf);
        reinterpret_cast<Close_t>(fmg_method(fmg, 5))(fmg, nullptr, h);
        char hex[32 * 2 + 1] = {};
        for (int i = 0; i < got && i < 32; ++i) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", buf[i]);
        logf("netprobe: open \"%s\" mode %d: found, handle %d, Size %d, read %d, first bytes %s", n8, mode, h, size, got, hex);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("netprobe: open \"%s\" mode %d raised an exception", n8, mode);
    }
}

void probe_names(void* fmg) {
    static const wchar_t* const kNames[] = {L"NetworkConnectScreen.INI", L"Menu\\NetworkConnectScreen.INI",
                                            L".\\NetworkConnectScreen.INI", L"MainScreen.INI"};
    for (const wchar_t* n : kNames) {
        probe_open(fmg, n, 0);
        probe_open(fmg, n, 2);
    }
}

void unmount_cat() {
    if (!g_cat_mounted || !g_system) return;
    void* fmg = nullptr;
    g_system->Get(L"FMG", &fmg);
    if (!fmg) {
        logf("netprobe: FMG gone at exit; cat left mounted");
        return;
    }
    __try {
        reinterpret_cast<RemoveCat_t>(fmg_method(fmg, 3))(fmg, nullptr, g_cat);
        logf("netprobe: RemoveCat called (vtable slot 3)");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("netprobe: RemoveCat raised an exception");
    }
    g_cat_mounted = false;
}

void logf(const char* fmt, ...) {
    if (!g_lock_ready) return;
    EnterCriticalSection(&g_lock);
    if (g_log) {
        va_list ap;
        va_start(ap, fmt);
        fprintf(g_log, "[%8llu ms] ", GetTickCount64() - g_t0);
        vfprintf(g_log, fmt, ap);
        fputc('\n', g_log);
        fflush(g_log);
        va_end(ap);
    }
    LeaveCriticalSection(&g_lock);
}

/// <summary>"Module.dll+0xRVA" for a code address.</summary>
void describe(const void* addr, char* out, size_t n) {
    HMODULE m = nullptr;
    wchar_t path[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(addr), &m) && m) {
        GetModuleFileNameW(m, path, MAX_PATH);
    }
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    char name[MAX_PATH];
    WideCharToMultiByte(CP_ACP, 0, base, -1, name, sizeof name, nullptr, nullptr);
    _snprintf_s(out, n, _TRUNCATE, "%s+0x%lx", name, static_cast<unsigned long>(reinterpret_cast<const BYTE*>(addr) - reinterpret_cast<const BYTE*>(m)));
}

void summary(const char* why) {
    char line[1024];
    int pos = 0;
    line[0] = 0;
    for (int i = 0; i < kSlots; ++i) {
        const long c = g_counts[i];
        if (!c) continue;
        pos += _snprintf_s(line + pos, sizeof line - static_cast<size_t>(pos), _TRUNCATE, " %d:%ld", i, c);
    }
    logf("summary (%s), calls per slot:%s", why, pos ? line : " none");
}

DWORD WINAPI summary_thread(void*) {
    while (WaitForSingleObject(g_stop, 10000) == WAIT_TIMEOUT) summary("10 s");
    return 0;
}

void record(int slot, void* self, void* ret, int nargs, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    const long n = InterlockedIncrement(&g_counts[slot]);
    if (n > kFullLogCalls) return;
    char who[MAX_PATH + 32];
    describe(ret, who, sizeof who);
    const uint32_t a[4] = {a0, a1, a2, a3};
    char args[96];
    int pos = 0;
    args[0] = 0;
    for (int i = 0; i < nargs; ++i)
        pos += _snprintf_s(args + pos, sizeof args - static_cast<size_t>(pos), _TRUNCATE, "%s%08x", i ? " " : "", a[i]);
    logf("slot %d call %ld from %s this=%p args(%d)=[%s]", slot, n, who, self, nargs, args);
}

void unknown(int slot, void* ret) {
    if (InterlockedIncrement(&g_counts[slot]) != 1) return;
    char who[MAX_PATH + 32];
    describe(ret, who, sizeof who);
    logf("unknown slot %d called from %s (no args assumed; the stack may be corrupt if it had any)", slot, who);
}

/// <summary>The NET object. __thiscall virtuals, so the callee pops the arguments; counts come from the recon map.</summary>
class NetProbe {
public:
#include "net_slots.inc"
};

NetProbe g_net;

}  // namespace

extern "C" __declspec(dllexport) void __cdecl InitDLL(HMODULE self, void* system) {
    InitializeCriticalSection(&g_lock);
    g_lock_ready = true;
    g_t0 = GetTickCount64();
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash) wcscpy_s(slash + 1, static_cast<size_t>(exe + MAX_PATH - (slash + 1)), L"lazysf2-netprobe.log");
    g_log = _wfsopen(exe, L"a", _SH_DENYNO);
    logf("netprobe: loaded, build " __DATE__ " " __TIME__ ", module %p, system %p", static_cast<void*>(self), system);

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(reinterpret_cast<BYTE*>(dos) + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != kExeTimestamp || nt->OptionalHeader.SizeOfImage != kExeImageSize) {
        logf("netprobe: not the expected game build (stamp 0x%08lx, size 0x%lx); NET not registered",
             nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
        return;
    }
    g_system = static_cast<ISystem*>(system);
    if (!g_system) {
        logf("netprobe: no system object; NET not registered");
        return;
    }
    g_registered = g_system->Register(L"NET", &g_net, self) != 0;
    logf("netprobe: register NET: %s", g_registered ? "ok" : "failed (tag exists)");
    wchar_t exe_path[MAX_PATH];
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    mount_cat(exe_path);
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_stop) g_thread = CreateThread(nullptr, 0, summary_thread, nullptr, 0, nullptr);
}

extern "C" __declspec(dllexport) void __cdecl ExitDLL() {
    if (g_registered && g_system) {
        const int r = g_system->Unregister(L"NET");
        logf("netprobe: unregister NET: %d", r);
    }
    g_registered = false;
    unmount_cat();
    if (g_stop) SetEvent(g_stop);
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
    }
    if (g_stop) CloseHandle(g_stop);
    g_thread = g_stop = nullptr;
    summary("unload");
    logf("netprobe: unloading");
    // The log stays open until exit: a late stray call from the game would still be recorded.
}
