// HUD Clip (Options > Gameplay, default On): finds the cockpit's HUD glass and the D3D10 draw of its mesh, and brackets
// the HUD draw. This stage only observes and logs; the mask and the clip are added later in this file.
// Hooks (all at fixed RVAs, stamp-checked): AircraftObject SelectCockpit, the HUD draw; GraphicsEngineDX10 cockpit
// model draw and the mesh draw funnel; then ID3D10Device::DrawIndexed/Draw through the function pointers found in
// the game device's vtable. See lazy-sf2-recon: recon-notes §44.
#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>

#include "config.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/hud_clip_logic.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kAircraftStamp = 0x51d220bd, kAircraftSize = 0xc2000;
constexpr DWORD kGfxStamp = 0x51d9dbb5, kGfxSize = 0x8c000;
constexpr DWORD kFlightStamp = 0x51d22073, kFlightSize = 0x34000;

// AircraftObject.dll RVAs.
constexpr DWORD kSelectCockpitRva = 0x6c780;  // thiscall(int), RET 4
constexpr DWORD kHudDrawRva = 0x54870;        // thiscall(float* rot3x3, float, int), RET 0xC
// GraphicsEngineDX10.dll RVAs.
constexpr DWORD kModelDrawRva = 0x1ce60;  // thiscall(), this = model, plain RET
constexpr DWORD kFunnelRva = 0x16860;     // thiscall(float* pos, float* rot), RET 8; mesh = *(this+0x74)
constexpr DWORD kShadowFlagRva = 0x789d0;  // int global: nonzero during the shadow-volume flush
constexpr DWORD kRasterizerRva = 0x78a30;  // pointer global; the D3D10 device is *(rasterizer+8)
// FlightEngine.dll.
constexpr DWORD kFlightSingletonRva = 0x2d548;  // pointer global; cockpit shown int at +0x568
constexpr int kCockpitShownOffset = 0x568;

// ID3D10Device vtable slots.
constexpr int kSlotDrawIndexed = 8, kSlotDraw = 9;

// Aircraft / cockpit data offsets.
constexpr int kAcCockpitModel = 0xfc, kAcCockpitEntry = 0x108;
constexpr int kEntryInstrCount = 0x188, kEntryInstrArray = 0x18c;
constexpr int kInstrStride = 0x23c, kInstrType = 0, kInstrName = 0xc, kInstrNode = 0x10c;
constexpr int kInstrTypeHud = 0x55;
constexpr int kModelNodeCount = 0xb8, kModelNodeList = 0xc4, kNodeMaterial = 0xa4;
constexpr int kRendererMesh = 0x74, kMeshMaterial = 0x2c;

using SelectCockpit_t = void(__fastcall*)(void* self, void* edx, int arg);
using HudDraw_t = void(__fastcall*)(void* self, void* edx, float* rot, float f, int i);
using ModelDraw_t = void(__fastcall*)(void* model, void* edx);
using Funnel_t = void(__fastcall*)(void* renderer, void* edx, float* pos, float* rot);
using DrawIndexed_t = void(__stdcall*)(void* dev, UINT index_count, UINT start_index, INT base_vertex);
using Draw_t = void(__stdcall*)(void* dev, UINT vertex_count, UINT start_vertex);
SelectCockpit_t o_Select = nullptr;
HudDraw_t o_HudDraw = nullptr;
ModelDraw_t o_ModelDraw = nullptr;
Funnel_t o_Funnel = nullptr;
DrawIndexed_t o_DrawIndexed = nullptr;
Draw_t o_Draw = nullptr;

// Install state, under g_lock. The atomics are also read by the detours.
SRWLOCK g_lock = SRWLOCK_INIT;
HMODULE g_air = nullptr, g_gfx = nullptr, g_flight = nullptr;  // images our created hooks belong to
HMODULE g_bad_air = nullptr, g_bad_gfx = nullptr, g_bad_flight = nullptr;  // images found unusable (checked once)
bool g_created = false;               // the four module hooks exist
void* g_dev_di = nullptr;             // device vtable targets our device hooks were created on
void* g_dev_draw = nullptr;
std::atomic<bool> g_enabled{false};   // hooks enabled (the setting is on)

// Game-thread state (the detours all run on the render/game thread); atomics only where the setting thread reads.
std::atomic<void*> g_glass_material{nullptr};  // M, or null: no HUD glass known for the current cockpit
void* g_cockpit_model = nullptr;
std::atomic<bool> g_glass_pending{false};  // set exactly around the glass mesh's draw
HudClipFrame g_frame{};                    // per-frame decision inputs, for the mask and clip stages
bool g_logged_glass_draw = false, g_logged_bracket = false;  // once per cockpit
unsigned g_frame_draws = 0, g_frame_indices = 0, g_frame_meshes = 0;
void* g_frame_mesh_list[8] = {};

struct GlassRead {
    void* model;
    void* material;
    wchar_t name[64];
    int status;  // 0 glass found, 1 no HUD glass node, 2 unreadable
};

// No C++ objects in the SEH functions below (MSVC: __try cannot unwind them).
void read_glass(const void* aircraft, GlassRead* out) {
    out->model = nullptr;
    out->material = nullptr;
    out->name[0] = L'\0';
    out->status = 1;
    __try {
        const BYTE* a = static_cast<const BYTE*>(aircraft);
        const BYTE* model = *reinterpret_cast<const BYTE* const*>(a + kAcCockpitModel);
        const BYTE* entry = *reinterpret_cast<const BYTE* const*>(a + kAcCockpitEntry);
        out->model = const_cast<BYTE*>(model);
        if (!model || !entry) return;
        const int count = *reinterpret_cast<const int*>(entry + kEntryInstrCount);
        const BYTE* array = *reinterpret_cast<const BYTE* const*>(entry + kEntryInstrArray);
        const int nodes = *reinterpret_cast<const int*>(model + kModelNodeCount);
        const BYTE* const* list = *reinterpret_cast<const BYTE* const* const*>(model + kModelNodeList);
        if (!array || !list || count <= 0 || count > 256) return;
        for (int i = 0; i < count; ++i) {
            const BYTE* ins = array + static_cast<size_t>(i) * kInstrStride;
            if (*reinterpret_cast<const int*>(ins + kInstrType) != kInstrTypeHud) continue;
            const int idx = *reinterpret_cast<const int*>(ins + kInstrNode);
            if (idx < 0 || idx >= nodes || !list[idx]) continue;
            void* material = *reinterpret_cast<void* const*>(list[idx] + kNodeMaterial);
            if (!material) continue;
            const wchar_t* w = reinterpret_cast<const wchar_t*>(ins + kInstrName);
            int k = 0;
            for (; k < 63 && w[k]; ++k) out->name[k] = w[k];
            out->name[k] = L'\0';
            out->material = material;
            out->status = 0;
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out->material = nullptr;
        out->status = 2;
    }
}

// The funnel's mesh and its material, and the shadow flag. False if unreadable.
bool read_funnel(const void* renderer, const void* gfx, void** mesh, void** material, int* shadow) {
    __try {
        *mesh = *reinterpret_cast<void* const*>(static_cast<const BYTE*>(renderer) + kRendererMesh);
        *material = *mesh ? *reinterpret_cast<void* const*>(static_cast<const BYTE*>(*mesh) + kMeshMaterial) : nullptr;
        *shadow = *reinterpret_cast<const int*>(static_cast<const BYTE*>(gfx) + kShadowFlagRva);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The cockpit-shown flag of the flight engine's singleton; -1 if unreadable.
int read_cockpit_shown(const void* flight) {
    __try {
        const BYTE* fe = *reinterpret_cast<const BYTE* const*>(static_cast<const BYTE*>(flight) + kFlightSingletonRva);
        return fe ? *reinterpret_cast<const int*>(fe + kCockpitShownOffset) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// The device's DrawIndexed and Draw function pointers, from the game device's vtable. False if unreadable.
bool read_device_functions(const void* gfx, void** draw_indexed, void** draw) {
    __try {
        const BYTE* rast = *reinterpret_cast<const BYTE* const*>(static_cast<const BYTE*>(gfx) + kRasterizerRva);
        if (!rast) return false;
        void** dev = *reinterpret_cast<void** const*>(rast + 8);
        if (!dev) return false;
        void** vtable = *reinterpret_cast<void***>(dev);
        *draw_indexed = vtable[kSlotDrawIndexed];
        *draw = vtable[kSlotDraw];
        return *draw_indexed && *draw;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void note_mesh(void* mesh) {
    for (unsigned i = 0; i < g_frame_meshes && i < 8; ++i)
        if (g_frame_mesh_list[i] == mesh) return;
    if (g_frame_meshes < 8) g_frame_mesh_list[g_frame_meshes] = mesh;
    ++g_frame_meshes;
}

void reset_cockpit_state() {
    g_glass_material = nullptr;
    g_cockpit_model = nullptr;
    g_glass_pending = false;
    g_frame = {};
    g_logged_glass_draw = g_logged_bracket = false;
    g_frame_draws = g_frame_indices = g_frame_meshes = 0;
}

void ensure_device_hooks();

void __fastcall h_Select(void* self, void* edx, int arg) {
    o_Select(self, edx, arg);
    GlassRead r;
    read_glass(self, &r);
    reset_cockpit_state();
    g_cockpit_model = r.model;
    if (r.status == 0) {
        g_glass_material = r.material;
        LOG("hud clip: cockpit glass node \"%ls\" material 0x%p", r.name, r.material);
    } else {
        LOG("hud clip: cockpit has no HUD glass node; clip off for this cockpit%s", r.status == 2 ? " (data unreadable)" : "");
    }
    ensure_device_hooks();
}

void __fastcall h_ModelDraw(void* model, void* edx) {
    if (model && model == g_cockpit_model) g_frame.cockpit_pass_ran = true;
    o_ModelDraw(model, edx);
}

void __fastcall h_Funnel(void* renderer, void* edx, float* pos, float* rot) {
    void* const glass = g_glass_material.load(std::memory_order_relaxed);
    if (!glass) {
        o_Funnel(renderer, edx, pos, rot);
        return;
    }
    void* mesh = nullptr;
    void* material = nullptr;
    int shadow = 1;
    const bool match = read_funnel(renderer, g_gfx, &mesh, &material, &shadow) && material == glass && shadow == 0;
    if (!match) {
        o_Funnel(renderer, edx, pos, rot);
        return;
    }
    g_frame.cockpit_pass_ran = true;
    note_mesh(mesh);
    const bool before = g_glass_pending.exchange(true, std::memory_order_relaxed);
    o_Funnel(renderer, edx, pos, rot);
    g_glass_pending.store(before, std::memory_order_relaxed);
}

void __stdcall h_DrawIndexed(void* dev, UINT index_count, UINT start_index, INT base_vertex) {
    if (g_glass_pending.load(std::memory_order_relaxed)) {
        ++g_frame_draws;
        g_frame_indices += index_count;
    }
    o_DrawIndexed(dev, index_count, start_index, base_vertex);
}

void __stdcall h_Draw(void* dev, UINT vertex_count, UINT start_vertex) {
    if (g_glass_pending.load(std::memory_order_relaxed)) ++g_frame_draws;
    o_Draw(dev, vertex_count, start_vertex);
}

void __fastcall h_HudDraw(void* self, void* edx, float* rot, float f, int i) {
    const int shown = g_flight ? read_cockpit_shown(g_flight) : -1;
    g_frame.setting_on = g_enabled.load(std::memory_order_relaxed);
    g_frame.d3d10 = g_dev_di != nullptr;
    g_frame.glass_known = g_glass_material.load(std::memory_order_relaxed) != nullptr;
    g_frame.cockpit_shown = shown > 0;
    if (!g_logged_bracket) {
        g_logged_bracket = true;
        LOG("hud clip: HUD draw bracket reached (cockpit shown %d, cockpit pass %d)", shown, g_frame.cockpit_pass_ran ? 1 : 0);
    }
    // Task 5: clip begins here when hud_clip_should_apply(g_frame).
    o_HudDraw(self, edx, rot, f, i);
    // Task 5: clip ends here.
    if (!g_logged_glass_draw && g_frame_meshes > 0) {
        g_logged_glass_draw = true;
        LOG("hud clip: glass draw seen (%u draw calls, %u distinct meshes this frame, DrawIndexed %u indices)", g_frame_draws,
            g_frame_meshes, g_frame_indices);
    }
    g_frame.cockpit_pass_ran = false;
    g_frame.mask_drawn = false;
    g_frame_draws = g_frame_indices = g_frame_meshes = 0;
}

// --- Install ---

void remove_module_hooks() {
    if (g_air) {
        MH_RemoveHook(at_rva(g_air, kSelectCockpitRva));
        MH_RemoveHook(at_rva(g_air, kHudDrawRva));
    }
    if (g_gfx) {
        MH_RemoveHook(at_rva(g_gfx, kModelDrawRva));
        MH_RemoveHook(at_rva(g_gfx, kFunnelRva));
    }
    if (g_dev_di) {
        MH_RemoveHook(g_dev_di);
        MH_RemoveHook(g_dev_draw);
    }
    g_dev_di = g_dev_draw = nullptr;
    g_created = false;
    g_enabled = false;
}

bool still_loaded(const wchar_t* name, HMODULE base) { return base && GetModuleHandleW(name) == base; }

bool create_module_hooks(HMODULE air, HMODULE gfx) {
    MH_STATUS s = MH_CreateHook(at_rva(air, kSelectCockpitRva), reinterpret_cast<void*>(&h_Select), reinterpret_cast<void**>(&o_Select));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(air, kHudDrawRva), reinterpret_cast<void*>(&h_HudDraw), reinterpret_cast<void**>(&o_HudDraw));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kModelDrawRva), reinterpret_cast<void*>(&h_ModelDraw), reinterpret_cast<void**>(&o_ModelDraw));
    if (s == MH_OK)
        s = MH_CreateHook(at_rva(gfx, kFunnelRva), reinterpret_cast<void*>(&h_Funnel), reinterpret_cast<void**>(&o_Funnel));
    LOG("hud clip: hooks AircraftObject.dll+0x%x/+0x%x, GraphicsEngineDX10.dll+0x%x/+0x%x created (disabled): %s",
        kSelectCockpitRva, kHudDrawRva, kModelDrawRva, kFunnelRva, MH_StatusToString(s));
    if (s != MH_OK) {
        MH_RemoveHook(at_rva(air, kSelectCockpitRva));
        MH_RemoveHook(at_rva(air, kHudDrawRva));
        MH_RemoveHook(at_rva(gfx, kModelDrawRva));
        MH_RemoveHook(at_rva(gfx, kFunnelRva));
    }
    return s == MH_OK;
}

// Enables or disables every created hook together. Caller holds g_lock.
void set_enabled_locked(bool on) {
    if (!g_created || on == g_enabled.load()) return;
    if (!still_loaded(L"AircraftObject.dll", g_air) || !still_loaded(L"GraphicsEngineDX10.dll", g_gfx)) {
        LOG("hud clip: module image gone; its hooks are dropped");
        remove_module_hooks();
        return;
    }
    void* targets[6] = {at_rva(g_air, kSelectCockpitRva), at_rva(g_air, kHudDrawRva), at_rva(g_gfx, kModelDrawRva),
                        at_rva(g_gfx, kFunnelRva), g_dev_di, g_dev_draw};
    for (void* t : targets) {
        if (!t) continue;
        if (on) MH_QueueEnableHook(t);
        else MH_QueueDisableHook(t);
    }
    const MH_STATUS s = MH_ApplyQueued();
    if (s == MH_OK) g_enabled = on;
    if (!on) reset_cockpit_state();
    LOG("hud clip: hooks %s: %s", on ? "enabled" : "disabled", MH_StatusToString(s));
}

// Game thread, after a cockpit is selected: hooks the game device's DrawIndexed and Draw once (again if the device
// changed). Only the function pointers are hooked; the vtable is not touched.
void ensure_device_hooks() {
    AcquireSRWLockExclusive(&g_lock);
    do {
        if (!g_created || !g_gfx) break;
        void *di = nullptr, *dr = nullptr;
        if (!read_device_functions(g_gfx, &di, &dr)) {
            if (!g_dev_di) LOG("hud clip: no D3D10 device found; the glass draw cannot be followed");
            break;
        }
        if (di == g_dev_di && dr == g_dev_draw) break;
        if (g_dev_di) {
            MH_RemoveHook(g_dev_di);
            MH_RemoveHook(g_dev_draw);
            g_dev_di = g_dev_draw = nullptr;
        }
        MH_STATUS s = MH_CreateHook(di, reinterpret_cast<void*>(&h_DrawIndexed), reinterpret_cast<void**>(&o_DrawIndexed));
        if (s == MH_OK) s = MH_CreateHook(dr, reinterpret_cast<void*>(&h_Draw), reinterpret_cast<void**>(&o_Draw));
        LOG("hud clip: ID3D10Device::DrawIndexed %p / Draw %p hooked: %s", di, dr, MH_StatusToString(s));
        if (s != MH_OK) {
            MH_RemoveHook(di);
            MH_RemoveHook(dr);
            break;
        }
        g_dev_di = di;
        g_dev_draw = dr;
        if (g_enabled.load()) {
            MH_QueueEnableHook(di);
            MH_QueueEnableHook(dr);
            MH_ApplyQueued();
        }
    } while (false);
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace

// Module watch (maybe under the loader lock): reads only the setting already loaded (peek).
void hud_clip_on_modules_loaded() {
    HMODULE air = GetModuleHandleW(L"AircraftObject.dll");
    HMODULE gfx = GetModuleHandleW(L"GraphicsEngineDX10.dll");
    HMODULE flight = GetModuleHandleW(L"FlightEngine.dll");
    if (!air || !gfx || !flight) return;
    const bool want = config::hud_clip_peek() == 1;
    const auto* entry = static_cast<const BYTE*>(at_rva(air, kHudDrawRva));
    if (air == g_air && gfx == g_gfx && flight == g_flight && (!g_enabled.load() || *entry == 0xE9) &&
        want == g_enabled.load())
        return;

    AcquireSRWLockExclusive(&g_lock);
    do {
        if (air == g_bad_air || gfx == g_bad_gfx || flight == g_bad_flight) break;
        const bool reloaded_here = g_created && air == g_air && g_enabled.load() && *entry != 0xE9;
        if (air != g_air || gfx != g_gfx || flight != g_flight || reloaded_here) {
            if (g_created) {
                // MinHook restores the original bytes on removal: only while both old images are still loaded.
                if (still_loaded(L"AircraftObject.dll", g_air) && still_loaded(L"GraphicsEngineDX10.dll", g_gfx))
                    remove_module_hooks();
                g_created = false;
                g_enabled = false;
                g_dev_di = g_dev_draw = nullptr;
            }
            reset_cockpit_state();
            const bool ok = is_expected_build(air, kAircraftStamp, kAircraftSize, "AircraftObject.dll") &&
                            is_expected_build(gfx, kGfxStamp, kGfxSize, "GraphicsEngineDX10.dll") &&
                            is_expected_build(flight, kFlightStamp, kFlightSize, "FlightEngine.dll");
            if (!ok || !create_module_hooks(air, gfx)) {
                g_bad_air = air;
                g_bad_gfx = gfx;
                g_bad_flight = flight;
                LOG("hud clip: unavailable (%s)", ok ? "hooks not created" : "module build not recognised");
                break;
            }
            g_air = air;
            g_gfx = gfx;
            g_flight = flight;
            g_created = true;
        }
        set_enabled_locked(want);
    } while (false);
    ReleaseSRWLockExclusive(&g_lock);
}

// Game thread, never under the loader lock: at game window creation and whenever an Options page is left. Idempotent.
void hud_clip_apply_setting() {
    AcquireSRWLockExclusive(&g_lock);
    set_enabled_locked(config::hud_clip());
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::hooks
