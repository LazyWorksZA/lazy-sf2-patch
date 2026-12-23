#include <MinHook.h>

#include "netdll_modules.h"

namespace LazyWorks::SF2Patch::netdll {
namespace {

class MinHookBackend final : public HookBackend {
public:
    bool initialize() override { return MH_Initialize() == MH_OK; }
    bool uninitialize() override { return MH_Uninitialize() == MH_OK; }
    bool create(void* target, void* detour, void** original) override {
        return MH_CreateHook(target, detour, original) == MH_OK;
    }
    bool enable(void* target) override { return MH_EnableHook(target) == MH_OK; }
    bool disable(void* target) override { return MH_DisableHook(target) == MH_OK; }
    bool remove(void* target) override { return MH_RemoveHook(target) == MH_OK; }
};

}  // namespace

HookBackend& minhook_backend() {
    static MinHookBackend b;
    return b;
}

}  // namespace LazyWorks::SF2Patch::netdll
