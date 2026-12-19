// Throwaway spike (not shipped): a mission DLL that wraps SingleMission.dll. It registers our own MSN object in front of the real one
// (forwarding every slot, logging each call, answering slot 20 "network mission" with 1) and the logging NET service, so the game
// flies a normal Single Mission with its network path on. See lazy-sf2-recon: kb/network-layer.md, kb/addon-dlls.md.
#include <windows.h>

#include <intrin.h>
#include <share.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../netprobe/net_stub.h"
#include "slot_summary.h"

namespace {

constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
constexpr int kMsnSlots = 191;
constexpr long kMsnFullLog = 10;
constexpr int kNetworkMissionSlot = 20;

volatile long g_msn_counts[kMsnSlots];
void* g_real = nullptr;  // the real MSN object (ecx for every forwarded call)

HANDLE g_stop = nullptr, g_thread = nullptr;
ISystem* g_system = nullptr;
bool g_net_registered = false;
HMODULE g_sm = nullptr;

void msn_summary(const char* why) {
    long copy[kMsnSlots];
    for (int i = 0; i < kMsnSlots; ++i) copy[i] = g_msn_counts[i];
    const std::string line = netmsn::format_slot_summary(why, copy, kMsnSlots);
    logf("msn: %s", line.c_str());
}

/// <summary>Called from every stub (cdecl): counts the call and logs the first few per slot with the caller's module and RVA.</summary>
void __cdecl msn_log(int slot, void* ret) {
    const long n = InterlockedIncrement(&g_msn_counts[slot]);
    if (n > kMsnFullLog && slot != kNetworkMissionSlot) return;
    char who[MAX_PATH + 32];
    describe(ret, who, sizeof who);
    if (slot == kNetworkMissionSlot) logf("msn: slot 20 (network mission) call %ld from %s: answering 1", n, who);
    else logf("msn: slot %d call %ld from %s", slot, n, who);
}

// Each stub keeps registers and flags, logs, then forwards with ecx = the real object and the original stack untouched. The real
// function pops its own arguments, so no per-slot argument count is needed.
#define MSN_STUB(n)                                                                  \
    __declspec(naked) void stub##n() {                                               \
        __asm { pushfd }                                                             \
        __asm { pushad }                                                             \
        __asm { push dword ptr [esp + 36] }                                          \
        __asm { push n }                                                             \
        __asm { call msn_log }                                                       \
        __asm { add esp, 8 }                                                         \
        __asm { popad }                                                              \
        __asm { popfd }                                                              \
        __asm { mov ecx, g_real }                                                    \
        __asm { mov eax, [ecx] }                                                     \
        __asm { jmp dword ptr [eax + n * 4] }                                        \
    }

#include "msn_stubs.inc"

/// <summary>Slot 20: no arguments, returns int. The stock answer is 0; 1 turns the flight's network path on.</summary>
__declspec(naked) void stub20() {
    __asm { pushfd }
    __asm { pushad }
    __asm { push dword ptr [esp + 36] }
    __asm { push 20 }
    __asm { call msn_log }
    __asm { add esp, 8 }
    __asm { popad }
    __asm { popfd }
    __asm { mov eax, 1 }
    __asm { ret }
}

void* g_table[kMsnSlots] = {MSN_TABLE_ALL};
struct WrapperMsn {
    void** vtable;
} g_wrapper = {g_table};

/// <summary>What the real mission DLL sees as the system: every call forwards, except that its MSN object is replaced by the wrapper.</summary>
class FakeSystem final : public ISystem {
public:
    int Register(const wchar_t* tag, void* obj, HMODULE owner) override {
        const bool msn = tag && wcscmp(tag, L"MSN") == 0;
        logf("sys: Register %ls obj %p owner %p%s", tag ? tag : L"(null)", obj, static_cast<void*>(owner),
             msn ? " (replaced by the wrapper)" : "");
        if (!msn) return g_system->Register(tag, obj, owner);
        g_real = obj;
        logf("sys: MSN real object %p, wrapper object %p (real vtable %p)", obj, static_cast<void*>(&g_wrapper),
             obj ? *static_cast<void**>(obj) : nullptr);
        return g_system->Register(tag, &g_wrapper, owner);
    }
    int Unregister(const wchar_t* tag) override {
        logf("sys: Unregister %ls", tag ? tag : L"(null)");
        return g_system->Unregister(tag);
    }
    int Get(const wchar_t* tag, void** out) override {
        const int r = g_system->Get(tag, out);
        logf("sys: Get %ls -> %d, object %p", tag ? tag : L"(null)", r, out ? *out : nullptr);
        return r;
    }
    int Release(const wchar_t* tag, void** pp) override {
        logf("sys: Release %ls", tag ? tag : L"(null)");
        return g_system->Release(tag, pp);
    }
};

FakeSystem g_fake;

DWORD WINAPI summary_thread(void*) {
    while (WaitForSingleObject(g_stop, 10000) == WAIT_TIMEOUT) msn_summary("10 s");
    return 0;
}

using DllInit_t = void(__cdecl*)(HMODULE, void*);
using DllExit_t = void(__cdecl*)();

}  // namespace

extern "C" __declspec(dllexport) void __cdecl InitDLL(HMODULE self, void* system) {
    InitializeCriticalSection(&g_lock);
    g_lock_ready = true;
    g_t0 = GetTickCount64();
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash) wcscpy_s(slash + 1, static_cast<size_t>(exe + MAX_PATH - (slash + 1)), L"lazysf2-netmsn.log");
    g_log = _wfsopen(exe, L"a", _SH_DENYNO);
    logf("netmsn: loaded, build " __DATE__ " " __TIME__ ", module %p, system %p", static_cast<void*>(self), system);

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(reinterpret_cast<BYTE*>(dos) + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != kExeTimestamp || nt->OptionalHeader.SizeOfImage != kExeImageSize) {
        logf("netmsn: not the expected game build (stamp 0x%08lx, size 0x%lx); nothing done", nt->FileHeader.TimeDateStamp,
             nt->OptionalHeader.SizeOfImage);
        return;
    }
    g_system = static_cast<ISystem*>(system);
    if (!g_system) {
        logf("netmsn: no system object; nothing done");
        return;
    }
    g_net_registered = g_system->Register(L"NET", &g_net, self) != 0;
    logf("netmsn: register NET: %s", g_net_registered ? "ok" : "failed (tag exists)");

    wchar_t sm[MAX_PATH];
    wcscpy_s(sm, exe);
    slash = wcsrchr(sm, L'\\');
    if (slash) wcscpy_s(slash + 1, static_cast<size_t>(sm + MAX_PATH - (slash + 1)), L"Flight\\SingleMission.dll");
    g_sm = LoadLibraryW(sm);
    if (!g_sm) {
        logf("netmsn: LoadLibrary SingleMission.dll failed, error %lu", GetLastError());
        return;
    }
    const auto init = reinterpret_cast<DllInit_t>(GetProcAddress(g_sm, "InitDLL"));
    logf("netmsn: SingleMission.dll at %p, InitDLL %p", static_cast<void*>(g_sm), reinterpret_cast<void*>(init));
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_stop) g_thread = CreateThread(nullptr, 0, summary_thread, nullptr, 0, nullptr);
    if (init) init(g_sm, &g_fake);
    logf("netmsn: SingleMission InitDLL returned");
}

extern "C" __declspec(dllexport) void __cdecl ExitDLL() {
    if (g_sm) {
        if (const auto fin = reinterpret_cast<DllExit_t>(GetProcAddress(g_sm, "ExitDLL"))) fin();
        logf("netmsn: SingleMission ExitDLL returned");
        FreeLibrary(g_sm);
        g_sm = nullptr;
    }
    if (g_net_registered && g_system) {
        const int r = g_system->Unregister(L"NET");
        logf("netmsn: unregister NET: %d", r);
    }
    g_net_registered = false;
    if (g_stop) SetEvent(g_stop);
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
    }
    if (g_stop) CloseHandle(g_stop);
    g_thread = g_stop = nullptr;
    msn_summary("unload");
    logf("netmsn: unloading");
}
