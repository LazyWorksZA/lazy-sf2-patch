// The Tacview exporter: a DLL the game loads itself through [MotionExporter] ExporterDLL in Options.ini.
// See lazy-sf2-recon: recon-notes 18.1, 18.2 (ISystem and EXP).
#include <windows.h>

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

int g_ticks = 0;
bool g_logged_start = false, g_logged_tick = false, g_logged_end = false;

void exporter_flight_start() {
    g_ticks = 0;
    if (!g_logged_start) {
        g_logged_start = true;
        LOG("tacview exporter: flight start (SetActive 1)");
    }
}

void exporter_flight_end() {
    if (!g_logged_end) {
        g_logged_end = true;
        LOG("tacview exporter: flight end (SetActive 0)");
    }
    LOG("tacview exporter: flight summary: %d ticks", g_ticks);
}

void exporter_tick(float) {
    ++g_ticks;
    if (!g_logged_tick) {
        g_logged_tick = true;
        LOG("tacview exporter: first tick");
    }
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
ISystem* g_system = nullptr;
bool g_registered = false;

}  // namespace
}  // namespace LazyWorks::SF2Patch::exporter

using namespace LazyWorks::SF2Patch;

extern "C" void __cdecl InitDLL(HMODULE self, void* system) {
    log::open(L"lazysf2-tacview.log");
    LOG("tacview exporter: loaded, build " __DATE__ " " __TIME__);
    hooks::is_expected_build(GetModuleHandleW(nullptr), exporter::kExeTimestamp, exporter::kExeImageSize,
                             "StrikeFighters2.exe");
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
    exporter::g_system = nullptr;
    LOG("tacview exporter: unloading");
    log::close();
}
