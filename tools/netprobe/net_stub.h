// Shared by the throwaway spikes lazysf2-netprobe and lazysf2-netmsn (not shipped): the logging NET service object and its helpers.
// Each translation unit gets its own copy (anonymous namespace); include after <windows.h>, <intrin.h> and the C headers.
#pragma once
/// <summary>The game's service registry, thiscall virtuals in the exe's slot order.</summary>
struct ISystem {
    virtual int Register(const wchar_t* tag, void* obj, HMODULE owner) = 0;
    virtual int Unregister(const wchar_t* tag) = 0;
    virtual int Get(const wchar_t* tag, void** out) = 0;
    virtual int Release(const wchar_t* tag, void** pp) = 0;
};

namespace {

constexpr int kSlots = 64;
constexpr long kFullLogCalls = 20;

CRITICAL_SECTION g_lock;
bool g_lock_ready = false;
FILE* g_log = nullptr;
volatile long g_counts[kSlots];
ULONGLONG g_t0 = 0;

void logf(const char* fmt, ...);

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
