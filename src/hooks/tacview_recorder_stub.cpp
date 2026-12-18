// The Tacview recorder runs in the exporter DLL (src/exporter/recorder.cpp). These stubs keep winmm's callers linking
// until the Tacview client is removed from the trackers and hooks.
#include "hooks/hooks.h"

namespace LazyWorks::SF2Patch::hooks {

void tacview_recorder_on_modules_loaded() {}
void tacview_recorder_table_empty() {}
void tacview_recorder_menu_moment() {}
void tacview_destroy_nearest_request() {}
void tacview_recorder_shutdown(bool) {}

}  // namespace LazyWorks::SF2Patch::hooks
