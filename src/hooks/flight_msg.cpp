// A line of text in the flight's message window. See lazy-sf2-recon: recon-notes §43.2.
#include "hooks/flight_msg.h"

#include <windows.h>

#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kFeStamp = 0x51d22073, kFeSize = 0x34000;
constexpr size_t kRvaMsgService = 0x2d578;  // FlightEngine global: the MSG service, null outside a flight
constexpr size_t kMsgShowColour = 0x2c;     // vtable offset: cdecl (this, const float rgba[4], fmt, ...)
using ShowColour_t = void(__cdecl*)(void* self, const float* rgba, const wchar_t* fmt, ...);

bool g_failed = false;

void* msg_service(HMODULE fe) {
    void* svc = nullptr;
    __try {
        svc = *reinterpret_cast<void**>(reinterpret_cast<BYTE*>(fe) + kRvaMsgService);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        svc = nullptr;
    }
    return svc;
}

bool show(void* svc, const wchar_t* text) {
    static const float amber[4] = {1.0f, 0.75f, 0.2f, 1.0f};
    __try {
        void** vt = *reinterpret_cast<void***>(svc);
        reinterpret_cast<ShowColour_t>(vt[kMsgShowColour / sizeof(void*)])(svc, amber, L"%s", text);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void flight_message(const wchar_t* text) {
    if (g_failed || !text) return;
    HMODULE fe = GetModuleHandleW(L"FlightEngine.dll");
    if (!fe) return;
    static bool checked = false, ok = false;
    if (!checked) {
        checked = true;
        ok = is_expected_build(fe, kFeStamp, kFeSize, "FlightEngine.dll");
    }
    if (!ok) {
        g_failed = true;
        return;
    }
    void* svc = msg_service(fe);
    if (!svc) return;  // not in a flight
    if (!show(svc, text)) {
        g_failed = true;
        LOG("flight message: the MSG call faulted; no more on-screen lines this session");
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
