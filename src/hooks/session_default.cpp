// The default session provider. Step 15 of the split replaces only this file's body.
#include "hooks/hooks.h"
#include "hooks/session_probe.h"

namespace LazyWorks::SF2Patch::hooks {

bool default_session_provider() { return net_session_active(); }

}  // namespace LazyWorks::SF2Patch::hooks
