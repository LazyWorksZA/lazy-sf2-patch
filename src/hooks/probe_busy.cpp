#include "hooks/probe_busy.h"

#include <atomic>

namespace LazyWorks::SF2Patch::hooks {

namespace {
constexpr int kMaxBusy = 4;
std::atomic<BusyCheck> g_busy[kMaxBusy];  // constant-initialised, so tool registrars may run at any static-init time
}

bool register_probe_busy(BusyCheck check) {
    for (auto& slot : g_busy) {
        BusyCheck empty = nullptr;
        if (slot.compare_exchange_strong(empty, check, std::memory_order_acq_rel)) return true;
    }
    return false;
}

bool probe_tool_busy() {
    for (auto& slot : g_busy) {
        const BusyCheck c = slot.load(std::memory_order_acquire);
        if (c && c()) return true;
    }
    return false;
}

}  // namespace LazyWorks::SF2Patch::hooks
