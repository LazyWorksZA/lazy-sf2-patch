#pragma once
#include <windows.h>

namespace LazyWorks::SF2Patch::enet_shim {

/// <summary>The system winmm.dll that ENet's three winmm calls forward to, or null. Each DLL that links
/// enet_winmm_shim.cpp provides it: winmm.dll gives the proxy's handle, the netcode DLL loads the system copy by full path.</summary>
HMODULE real_winmm();

/// <summary>Drops the function addresses the shim looked up, so the next ENet call looks them up again. For a DLL that lets go of
/// its real_winmm() handle (the netcode DLL, after its ENet threads are joined).</summary>
void forget_real_winmm();

/// <summary>Milliseconds from a performance counter reading, wrapping at 32 bits like timeGetTime. Used when there is no
/// real winmm. Splits seconds and remainder so a large count does not overflow. A zero frequency gives 0.</summary>
constexpr DWORD ms_from_qpc(long long freq, long long count) {
    if (freq <= 0) return 0;
    const long long whole = count / freq;
    const long long rest = count % freq;
    return static_cast<DWORD>(static_cast<unsigned long long>(whole * 1000 + rest * 1000 / freq) & 0xFFFFFFFFull);
}

}  // namespace LazyWorks::SF2Patch::enet_shim
