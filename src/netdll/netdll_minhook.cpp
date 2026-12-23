#include <MinHook.h>

#include "netdll_modules.h"

namespace LazyWorks::SF2Patch::netdll {
namespace {

class MinHookBackend final : public HookBackend {
public:
    bool initialize() override { return note(MH_Initialize()); }
    bool uninitialize() override { return note(MH_Uninitialize()); }
    bool create(void* target, void* detour, void** original) override { return note(MH_CreateHook(target, detour, original)); }
    bool enable(void* target) override { return note(MH_EnableHook(target)); }
    bool disable(void* target) override { return note(MH_DisableHook(target)); }
    bool remove(void* target) override { return note(MH_RemoveHook(target)); }
    /// <summary>Read under the table's lock, like every call here.</summary>
    const char* last_status() const override { return MH_StatusToString(last_); }

private:
    bool note(MH_STATUS s) {
        last_ = s;
        return s == MH_OK;
    }
    MH_STATUS last_ = MH_OK;
};

}  // namespace

HookBackend& minhook_backend() {
    static MinHookBackend b;
    return b;
}

}  // namespace LazyWorks::SF2Patch::netdll
