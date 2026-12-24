#include "hooks/session_probe.h"

#include <atomic>

namespace LazyWorks::SF2Patch::hooks {

namespace {
std::atomic<SessionProvider> g_provider{&default_session_provider};
}

bool session_live() { return g_provider.load(std::memory_order_acquire)(); }

SessionProvider set_session_provider(SessionProvider provider) {
    return g_provider.exchange(provider ? provider : &default_session_provider, std::memory_order_acq_rel);
}

}  // namespace LazyWorks::SF2Patch::hooks
