// Throwaway spike (not shipped): a mission DLL that wraps SingleMission.dll. It registers our own MSN object in front of the real one
// (forwarding every slot, logging each call, answering slot 20 "network mission" with 1, or 0 with LAZYSF2_MSN_NETFLAG=0) and the logging NET service, so the game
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
constexpr int kCreateObjectSlot = 34;

// Spike switches, read once at InitDLL. LAZYSF2_MSN_NETFLAG=0 answers slot 20 with the stock 0; LAZYSF2_MSN_MARK=0 skips NETOBJECT.
int g_net_answer = 1;
bool g_mark = true;

volatile long g_msn_counts[kMsnSlots];
void* g_real = nullptr;  // the real MSN object (ecx for every forwarded call)

HANDLE g_stop = nullptr, g_thread = nullptr;
ISystem* g_system = nullptr;
bool g_net_registered = false;
HMODULE g_sm = nullptr;

constexpr int kTypes = 32;  // object event types; a larger one counts in the last bucket
volatile long g_type_counts[kTypes];
constexpr long kEventFullLog = 30;
constexpr DWORD kOmStamp = 0x51d21fa8, kOmSize = 0x28000, kAoStamp = 0x51d220bd, kAoSize = 0xc2000;
constexpr DWORD kRvaManager = 0x234d0, kRvaManagerVtable = 0x1d55c, kRvaNetMask = 0xb7b24, kRvaAoNet = 0xb7b84;
constexpr size_t kMgrGroupCount = 0x14, kMgrGroups = 0x18, kGroupStride = 0x54, kGrpCount = 0x30, kGrpSlots = 0x3c, kObjFlags = 0x0c;
constexpr int kPlayerIdSlot = 37, kFrameSlot = 18;

bool module_is(const wchar_t* name, DWORD stamp, DWORD size, BYTE** base) {
    HMODULE m = GetModuleHandleW(name);
    if (!m) return false;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(m);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(reinterpret_cast<BYTE*>(m) + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != stamp || nt->OptionalHeader.SizeOfImage != size) return false;
    *base = reinterpret_cast<BYTE*>(m);
    return true;
}

/// <summary>The object an id names, through the object manager's group arrays (group = id >> 24, slot = id &amp; 0xffffff). SEH only.</summary>
BYTE* object_by_id(BYTE* om, uint32_t id) {
    __try {
        const uintptr_t mgr = reinterpret_cast<uintptr_t>(om + kRvaManager);
        if (*reinterpret_cast<const uintptr_t*>(mgr) != reinterpret_cast<uintptr_t>(om + kRvaManagerVtable)) return nullptr;
        const uint32_t ngroups = *reinterpret_cast<const uint32_t*>(mgr + kMgrGroupCount);
        const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(mgr + kMgrGroups);
        const uint32_t gi = id >> 24, slot = id & 0xffffff;
        if (id == 0xffffffffu || !arr || gi >= ngroups || gi >= 64) return nullptr;
        const uintptr_t grp = arr + gi * kGroupStride;
        const uint32_t count = *reinterpret_cast<const uint32_t*>(grp + kGrpCount);
        const uintptr_t* slots = *reinterpret_cast<const uintptr_t* const*>(grp + kGrpSlots);
        if (!slots || slot >= count || slot >= 65536) return nullptr;
        return reinterpret_cast<BYTE*>(slots[slot]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

using PlayerId_t = uint32_t(__fastcall*)(void* self, void* edx);

/// <summary>Reads the player's id from the real MSN object (vtable slot 37, called directly, never through the stubs).</summary>
bool real_player_id(uint32_t* id) {
    __try {
        auto fn = reinterpret_cast<PlayerId_t>((*static_cast<void***>(g_real))[kPlayerIdSlot]);
        *id = fn(g_real, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>Sets NETOBJECT on the player's aircraft (flag word at +0x0c, mask from AircraftObject, by name from OBJ) so the object DLLs
/// send events through NET. Game thread, at most once a second; logs when it changes something and the first failures.</summary>
void mark_player_net() {
    static ULONGLONG next = 0;
    static bool done_logged = false, refused_logged = false;
    const ULONGLONG now = GetTickCount64();
    if (now < next) return;
    next = now + 1000;
    BYTE *om = nullptr, *ao = nullptr;
    if (!g_real || !module_is(L"ObjectManager.dll", kOmStamp, kOmSize, &om) || !module_is(L"AircraftObject.dll", kAoStamp, kAoSize, &ao)) return;
    uint32_t mask = 0, id = 0, flags = 0;
    __try {
        mask = *reinterpret_cast<const uint32_t*>(ao + kRvaNetMask);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    // Spike check: the NET pointer AircraftObject took at its init (global +0xb7b84); logged whenever it changes.
    static uintptr_t last_net = 1;
    uintptr_t ao_net = 0;
    __try {
        ao_net = *reinterpret_cast<const uintptr_t*>(ao + kRvaAoNet);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (ao_net != last_net) logf("netmsn: AircraftObject's NET pointer (+0xb7b84) is %p", reinterpret_cast<void*>(ao_net));
    last_net = ao_net;
    if (!mask) {
        if (!refused_logged) logf("netmsn: NETOBJECT mask not available yet");
        refused_logged = true;
        return;
    }
    if (!real_player_id(&id)) return;
    BYTE* obj = object_by_id(om, id);
    if (!obj) return;
    __try {
        flags = *reinterpret_cast<const uint32_t*>(obj + kObjFlags);
        if (flags & mask) return;
        *reinterpret_cast<uint32_t*>(obj + kObjFlags) = flags | mask;
        logf("netmsn: NETOBJECT set on the player's object %p (id 0x%08lx): mask 0x%08lx, flags 0x%08lx -> 0x%08lx", static_cast<void*>(obj),
             static_cast<unsigned long>(id), static_cast<unsigned long>(mask), static_cast<unsigned long>(flags),
             static_cast<unsigned long>(flags | mask));
        done_logged = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (!done_logged) logf("netmsn: reading or writing the player's object flags faulted");
        done_logged = true;
    }
}

void msn_summary(const char* why) {
    long copy[kMsnSlots];
    for (int i = 0; i < kMsnSlots; ++i) copy[i] = g_msn_counts[i];
    const std::string line = netmsn::format_slot_summary(why, copy, kMsnSlots);
    logf("msn: %s", line.c_str());
    long types[kTypes];
    for (int i = 0; i < kTypes; ++i) types[i] = g_type_counts[i];
    logf("%s", netmsn::format_type_summary(why, types, kTypes).c_str());
}

/// <summary>Logs a NET object event: type, size and the first 64 payload bytes, for the first 30 per type.</summary>
void log_net_event(uint32_t object, uint32_t type, uint32_t size, uint32_t payload, void* ret) {
    const int bucket = type < kTypes - 1 ? static_cast<int>(type) : kTypes - 1;
    const long n = InterlockedIncrement(&g_type_counts[bucket]);
    if (n > kEventFullLog) return;
    char hex[64 * 2 + 1] = {};
    unsigned shown = 0;
    __try {
        if (payload && size && size < 0x10000) {
            shown = size < 64 ? size : 64;
            for (unsigned i = 0; i < shown; ++i) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", reinterpret_cast<const BYTE*>(static_cast<uintptr_t>(payload))[i]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hex[0] = 0;
        shown = 0;
    }
    char who[MAX_PATH + 32];
    describe(ret, who, sizeof who);
    logf("net: event type %lu (0x%lx) call %ld from %s: object 0x%08lx size %lu payload %08lx bytes(%u)=%s", static_cast<unsigned long>(type),
         static_cast<unsigned long>(type), n, who, static_cast<unsigned long>(object), static_cast<unsigned long>(size),
         static_cast<unsigned long>(payload), shown, hex);
}

/// <summary>The logging NET object, with slot 50 (send object event) logged per event type; slot 51 stays logged by the base and returns 0.</summary>
class NetMsn : public NetProbe {
public:
    uint32_t s50(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) override {
        log_net_event(a0, a1, a2, a3, _ReturnAddress());
        return NetProbe::s50(a0, a1, a2, a3);
    }
};

/// <summary>Called from every stub (cdecl): counts the call and logs the first few per slot with the caller's module and RVA.</summary>
void __cdecl msn_log(int slot, void* ret) {
    const long n = InterlockedIncrement(&g_msn_counts[slot]);
    if (slot == kFrameSlot && g_mark) mark_player_net();
    if (n > kMsnFullLog && slot != kNetworkMissionSlot && slot != kCreateObjectSlot) return;
    char who[MAX_PATH + 32];
    describe(ret, who, sizeof who);
    // Spike: slot 34 (create object) is logged past the cap when AircraftObject calls it, to catch the fire path's NET-record missile.
    if (n > kMsnFullLog && slot == kCreateObjectSlot && _strnicmp(who, "AircraftObject", 14) != 0) return;
    if (slot == kNetworkMissionSlot) logf("msn: slot 20 (network mission) call %ld from %s: answering %d", n, who, g_net_answer);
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
    __asm { mov eax, g_net_answer }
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
    char sw[8] = {};
    if (GetEnvironmentVariableA("LAZYSF2_MSN_NETFLAG", sw, sizeof sw) && sw[0] == '0') g_net_answer = 0;
    if (GetEnvironmentVariableA("LAZYSF2_MSN_MARK", sw, sizeof sw) && sw[0] == '0') g_mark = false;
    logf("netmsn: switches: slot 20 answers %d, NETOBJECT marking %s", g_net_answer, g_mark ? "on" : "off");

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
    static NetMsn net;
    g_net_registered = g_system->Register(L"NET", &net, self) != 0;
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
