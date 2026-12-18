// The Tacview exporter: a DLL the game loads itself through [MotionExporter] ExporterDLL in Options.ini.
// See lazy-sf2-recon: recon-notes 18.1, 18.2 (ISystem and EXP).
#include <windows.h>

#include "exporter/recorder.h"
#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::exporter {
namespace {

constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;

/// <summary>The game's service registry. Thiscall virtuals, in the exe's slot order.</summary>
struct ISystem {
    virtual int Register(const wchar_t* tag, void* obj, HMODULE owner) = 0;  // 0 if the tag exists
    virtual int Unregister(const wchar_t* tag) = 0;
    virtual int Get(const wchar_t* tag, void** out) = 0;
    virtual int Release(const wchar_t* tag, void** pp) = 0;
    virtual int FlagUnloading(HMODULE m) = 0;
};

constexpr uint32_t kNoPlayer = 0xffffffff, kDefaultInFlightMask = 0x80000;

int g_ticks = 0;
bool g_logged_start = false, g_logged_tick = false, g_logged_end = false;
bool g_build_ok = false;
bool g_active = false;         // a flight is running and MSN is held
bool g_recording_on = false;   // Tacview Recording was on at flight start: only then are MSN's slots called
void* g_msn = nullptr;         // the mission object (clock, player id); held from flight start to end
void* g_obj = nullptr;         // the object manager (flag masks); same lifetime
double g_last_clock = 0;
bool g_probe_hotkey = false;   // LAZYSF2_PROBE_DIR was set at InitDLL
bool g_destroy_was_down = false;

// Virtual calls into the game. thiscall, vtable in the first word; no C++ objects (SEH). See lazy-sf2-recon: recon-notes 18.
bool read_mission_clock(void* msn, double* out) {
    __try {
        void** vt = *static_cast<void***>(msn);
        *out = static_cast<double>(reinterpret_cast<float(__thiscall*)(void*)>(vt[18])(msn));  // +0x48, game seconds
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t read_player_id(void* msn) {
    __try {
        void** vt = *static_cast<void***>(msn);
        return static_cast<uint32_t>(reinterpret_cast<int(__thiscall*)(void*)>(vt[37])(msn));  // +0x94
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return kNoPlayer;
    }
}

uint32_t read_flag_mask(void* obj, const wchar_t* name) {
    __try {
        void** vt = *static_cast<void***>(obj);
        return reinterpret_cast<uint32_t(__thiscall*)(void*, const wchar_t*)>(vt[11])(obj, name);  // +0x2c, mask by name
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void release_services(ISystem* sys) {
    if (g_msn) sys->Release(L"MSN", &g_msn);
    if (g_obj) sys->Release(L"OBJ", &g_obj);
    g_msn = g_obj = nullptr;
}

ISystem* g_system = nullptr;
bool g_registered = false;

void end_active_flight() {
    double t = g_last_clock;
    if (g_recording_on) read_mission_clock(g_msn, &t);
    recorder_flight_end(t);
    g_active = false;
    g_recording_on = false;
    release_services(g_system);
}

void exporter_flight_start() {
    if (g_active) {
        LOG("tacview exporter: flight start while a flight is active; closing the first");
        end_active_flight();
    }
    g_ticks = 0;
    if (!g_logged_start) {
        g_logged_start = true;
        LOG("tacview exporter: flight start (SetActive 1)");
    }
    if (!g_build_ok || !g_system) return;
    g_system->Get(L"MSN", &g_msn);
    g_system->Get(L"OBJ", &g_obj);
    if (!g_msn || !g_obj) {
        LOG("tacview exporter: no MSN or OBJ service (MSN %p, OBJ %p); no recording this flight", g_msn, g_obj);
        release_services(g_system);
        return;
    }
    uint32_t mask = read_flag_mask(g_obj, L"WEAPON_IN_FLIGHT");
    if (mask == 0 || (mask & (mask - 1)) != 0) {
        LOG("tacview exporter: WEAPON_IN_FLIGHT mask read as %#x; using the stock %#x", mask, kDefaultInFlightMask);
        mask = kDefaultInFlightMask;
    }
    g_active = true;
    g_last_clock = 0;
    g_recording_on = recorder_flight_start(mask);
}

void exporter_flight_end() {
    if (!g_logged_end) {
        g_logged_end = true;
        LOG("tacview exporter: flight end (SetActive 0)");
    }
    LOG("tacview exporter: flight summary: %d ticks", g_ticks);
    if (!g_active) return;
    end_active_flight();
}

bool game_in_front() {
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
}

/// <summary>Developer destroy test: Ctrl+Shift+X while the game is in front, edge-triggered, when LAZYSF2_PROBE_DIR is set.</summary>
void poll_destroy_hotkey() {
    if (!g_probe_hotkey) return;
    const bool down = game_in_front() && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                      (GetAsyncKeyState('X') & 0x8000);
    if (down && !g_destroy_was_down) recorder_request_destroy_test();
    g_destroy_was_down = down;
}

void exporter_tick(float) {
    ++g_ticks;
    poll_destroy_hotkey();
    if (!g_logged_tick) {
        g_logged_tick = true;
        LOG("tacview exporter: first tick");
    }
    if (!g_active || !g_recording_on) return;
    double t = 0;
    if (!read_mission_clock(g_msn, &t)) return;
    g_last_clock = t;
    recorder_tick(t, read_player_id(g_msn));
}

/// <summary>The EXP object FlightEngine, aircraft and missile objects call. Slot order is fixed by the exe.</summary>
class ExpSink {
public:
    virtual void s0() {}
    virtual void s1() {}
    virtual void s2() {}
    virtual void s3() {}
    virtual void SetActive(int on) {
        if (on) exporter_flight_start();
        else exporter_flight_end();
    }
    virtual void Tick(float dt) { exporter_tick(dt); }
    virtual void s6() {}
    virtual void s7() {}
    virtual void Event(int, void*) {}
};

ExpSink g_exp;

}  // namespace
}  // namespace LazyWorks::SF2Patch::exporter

using namespace LazyWorks::SF2Patch;

extern "C" void __cdecl InitDLL(HMODULE self, void* system) {
    log::open(L"lazysf2-tacview.log");
    // The game calls FreeLibrary right after ExitDLL, while writer, zip and terrain threads may still run. Pinning keeps
    // the image mapped until the process exits.
    HMODULE pinned = nullptr;
    const bool pin_ok = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                           reinterpret_cast<LPCWSTR>(&InitDLL), &pinned) != 0;
    LOG("tacview exporter: pin module: %s", pin_ok ? "ok" : "failed");
    LOG("tacview exporter: loaded, build " __DATE__ " " __TIME__);
    exporter::g_probe_hotkey = GetEnvironmentVariableW(L"LAZYSF2_PROBE_DIR", nullptr, 0) > 0;
    if (exporter::g_probe_hotkey) LOG("tacview exporter: probe hotkey Ctrl+Shift+X (destroy test) on");
    exporter::g_build_ok = hooks::is_expected_build(GetModuleHandleW(nullptr), exporter::kExeTimestamp,
                                                    exporter::kExeImageSize, "StrikeFighters2.exe");
    if (!exporter::g_build_ok) {
        LOG("tacview exporter: not the expected game build; EXP not registered, no recording");
        return;
    }
    exporter::g_system = static_cast<exporter::ISystem*>(system);
    if (!exporter::g_system) {
        LOG("tacview exporter: no system object passed; EXP not registered");
        return;
    }
    exporter::g_registered = exporter::g_system->Register(L"EXP", &exporter::g_exp, self) != 0;
    LOG("tacview exporter: register EXP: %s", exporter::g_registered ? "ok" : "failed (tag exists)");
}

extern "C" void __cdecl ExitDLL() {
    if (exporter::g_registered && exporter::g_system) {
        const int r = exporter::g_system->Unregister(L"EXP");
        LOG("tacview exporter: unregister EXP: %d", r);
    }
    exporter::g_registered = false;
    if (exporter::g_active) {
        exporter::g_active = false;
        exporter::g_recording_on = false;
        exporter::recorder_flight_end(exporter::g_last_clock);
    }
    if (exporter::g_system) exporter::release_services(exporter::g_system);
    exporter::recorder_shutdown();
    exporter::g_system = nullptr;
    LOG("tacview exporter: unloading");
    // The log stays open: a writer, zip or terrain thread that outlived its wait may still call LOG, and the pinned
    // module stays mapped until the process exits.
}
