// HUD Clip (Options > Gameplay, default On): finds the cockpit's HUD glass and the D3D10 draw of its mesh, repeats that
// draw into a mask render target (the visible glass), and brackets the HUD draw: the bound target is copied before it and the copy is drawn back
// wherever the mask has no glass.
// Hooks (all at fixed RVAs, stamp-checked): AircraftObject SelectCockpit, the HUD draw; GraphicsEngineDX10 cockpit
// model draw and the mesh draw funnel; then ID3D10Device::DrawIndexed/Draw through the function pointers found in
// the game device's vtable. See lazy-sf2-recon: recon-notes §44.
#include <windows.h>

#include <d3d10.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "config.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/hud_clip_logic.h"
#include "hooks/wic_jpeg.h"
#include "log.h"
#include "hud_clip_ps_mask.h"
#include "hud_clip_ps_restore.h"
#include "hud_clip_vs_full.h"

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
bool g_glass_seen = false;  // the glass mesh was drawn at least once in this cockpit
bool g_logged_unseen = false;
std::atomic<bool> g_glass_pending{false};  // set exactly around the glass mesh's draw
HudClipFrame g_frame{};                    // per-frame decision inputs, for the mask and clip stages
bool g_logged_glass_draw = false, g_logged_bracket = false, g_logged_no_draw = false;  // once per cockpit
bool g_logged_no_mask = false, g_logged_skip = false, g_clipped_cockpit = false;  // once per cockpit
unsigned g_frame_draws = 0, g_frame_indices = 0, g_frame_meshes = 0;
void* g_frame_mesh_list[8] = {};

struct GlassRead {
    void* model;
    void* material;       // material of the game's own node, if its index is valid
    wchar_t ini_name[64];  // NodeName of the first HUD instrument
    bool has_instrument;
    int node_count;
    int status;  // 0 read, 2 unreadable
};

constexpr int kMaxNodes = 4096;

// No C++ objects in the SEH functions below (MSVC: __try cannot unwind them).
void read_glass(const void* aircraft, GlassRead* out) {
    out->model = nullptr;
    out->material = nullptr;
    out->ini_name[0] = L'\0';
    out->has_instrument = false;
    out->node_count = 0;
    out->status = 0;
    __try {
        const BYTE* a = static_cast<const BYTE*>(aircraft);
        const BYTE* model = *reinterpret_cast<const BYTE* const*>(a + kAcCockpitModel);
        const BYTE* entry = *reinterpret_cast<const BYTE* const*>(a + kAcCockpitEntry);
        out->model = const_cast<BYTE*>(model);
        if (!model) return;
        const int nodes = *reinterpret_cast<const int*>(model + kModelNodeCount);
        const BYTE* const* list = *reinterpret_cast<const BYTE* const* const*>(model + kModelNodeList);
        out->node_count = list && nodes > 0 && nodes <= kMaxNodes ? nodes : 0;
        if (!entry) return;
        const int count = *reinterpret_cast<const int*>(entry + kEntryInstrCount);
        const BYTE* array = *reinterpret_cast<const BYTE* const*>(entry + kEntryInstrArray);
        if (!array || count <= 0 || count > 256) return;
        for (int i = 0; i < count; ++i) {
            const BYTE* ins = array + static_cast<size_t>(i) * kInstrStride;
            if (*reinterpret_cast<const int*>(ins + kInstrType) != kInstrTypeHud) continue;
            const wchar_t* w = reinterpret_cast<const wchar_t*>(ins + kInstrName);
            int k = 0;
            for (; k < 63 && w[k]; ++k) out->ini_name[k] = w[k];
            out->ini_name[k] = L'\0';
            out->has_instrument = true;
            const int idx = *reinterpret_cast<const int*>(ins + kInstrNode);
            if (out->node_count > 0 && idx >= 0 && idx < nodes && list[idx])
                out->material = *reinterpret_cast<void* const*>(list[idx] + kNodeMaterial);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out->material = nullptr;
        out->status = 2;
    }
}

// Copies each node's name (at most 63 wchar plus NUL; empty when unset) into buf (64 per node).
bool read_node_names(const void* model, int count, wchar_t* buf) {
    __try {
        const BYTE* const* list = *reinterpret_cast<const BYTE* const* const*>(static_cast<const BYTE*>(model) + kModelNodeList);
        for (int i = 0; i < count; ++i) {
            wchar_t* dst = buf + static_cast<size_t>(i) * 64;
            dst[0] = L'\0';
            if (!list[i]) continue;
            const wchar_t* w = *reinterpret_cast<const wchar_t* const*>(list[i]);
            if (!w) continue;
            int k = 0;
            for (; k < 63 && w[k]; ++k) dst[k] = w[k];
            dst[k] = L'\0';
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The material of node idx; null if unreadable.
void* read_node_material(const void* model, int idx) {
    __try {
        const BYTE* const* list = *reinterpret_cast<const BYTE* const* const*>(static_cast<const BYTE*>(model) + kModelNodeList);
        return list[idx] ? *reinterpret_cast<void* const*>(list[idx] + kNodeMaterial) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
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

// Per-frame state only.
void reset_frame_state() {
    g_glass_pending = false;
    g_frame = {};
    g_frame_draws = g_frame_indices = g_frame_meshes = 0;
}

void reset_cockpit_state() {
    g_glass_material = nullptr;
    g_cockpit_model = nullptr;
    g_logged_glass_draw = g_logged_bracket = g_logged_no_draw = g_logged_no_mask = g_logged_skip = g_clipped_cockpit = false;
    g_glass_seen = g_logged_unseen = false;
    reset_frame_state();
}

// --- Glass mask (render thread only: every D3D object is created and released inside the detours) ---

ID3D10Device* g_dev = nullptr;  // the device the objects below belong to; not reference-counted
ID3D10Texture2D* g_mask_tex = nullptr;     // R8_UNORM (or RGBA8), the game's depth buffer size and sample count
ID3D10RenderTargetView* g_mask_rtv = nullptr;
ID3D10Texture2D* g_resolve_tex = nullptr;  // single-sample copy of the mask
ID3D10ShaderResourceView* g_resolve_srv = nullptr;
ID3D10PixelShader* g_mask_ps = nullptr;
ID3D10DepthStencilState* g_mask_ds = nullptr;
TargetDesc g_mask_desc{};
DXGI_FORMAT g_mask_format = DXGI_FORMAT_UNKNOWN;
UINT g_mask_quality = 0;
TargetDesc g_fail_desc{};  // a size that failed to create: not retried until the size changes
ID3D10Device* g_fail_dev = nullptr;
std::atomic<bool> g_probe_request{false};

template <class T>
void release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

void release_mask_targets() {
    release(g_mask_rtv);
    release(g_mask_tex);
    release(g_resolve_srv);
    release(g_resolve_tex);
    g_mask_desc = {};
}

// --- Restore pass objects (HUD copy, shaders and states of the restore draw) ---

ID3D10Texture2D* g_copy_tex = nullptr;  // single-sample copy of the bound render target taken at the HUD bracket entry
ID3D10ShaderResourceView* g_copy_srv = nullptr;
ID3D10VertexShader* g_vs_full_obj = nullptr;
ID3D10PixelShader* g_ps_restore_obj = nullptr;
ID3D10RasterizerState* g_restore_rs = nullptr;
ID3D10DepthStencilState* g_restore_ds = nullptr;
struct CopyKey {
    UINT width, height, tex_format, view_format;
    bool operator==(const CopyKey& o) const {
        return width == o.width && height == o.height && tex_format == o.tex_format && view_format == o.view_format;
    }
};
CopyKey g_copy_key{};
CopyKey g_copy_fail_key{};
bool g_copy_failed = false;
bool g_restore_failed = false;           // the shaders or states could not be created for g_dev
TargetDesc g_logged_clip[8] = {};        // targets already logged as clipping / incompatible (each logs once per process)
TargetDesc g_logged_incompat[8] = {};
unsigned g_logged_clip_n = 0, g_logged_incompat_n = 0;
bool g_logged_not_simple = false;
int g_hud_depth = 0;

// True the first time this width/height/samples is seen in the list (and records it); false when the list is full.
bool first_time(TargetDesc* list, unsigned& n, const TargetDesc& d) {
    for (unsigned i = 0; i < n; ++i)
        if (list[i].width == d.width && list[i].height == d.height && list[i].samples == d.samples) return false;
    if (n >= 8) return false;
    list[n++] = d;
    return true;
}
bool g_clip_active = false;              // this bracket copied the target: the exit restores
ID3D10RenderTargetView* g_clip_rtv = nullptr;  // the bound target at entry (reference held until the exit)

void release_copy() {
    release(g_copy_srv);
    release(g_copy_tex);
    g_copy_key = {};
    g_copy_failed = false;
}

void release_mask_all() {
    release_mask_targets();
    release(g_mask_ps);
    release(g_mask_ds);
    release_copy();
    release(g_vs_full_obj);
    release(g_ps_restore_obj);
    release(g_restore_rs);
    release(g_restore_ds);
    g_restore_failed = false;
    release(g_clip_rtv);
    g_clip_active = false;
    g_dev = nullptr;
}

void clear_mask() {
    if (!g_dev || !g_mask_rtv) return;
    const FLOAT zero[4] = {0, 0, 0, 0};
    g_dev->ClearRenderTargetView(g_mask_rtv, zero);
}

// The mask objects for dev and the bound depth buffer's size; creates or re-creates them as needed.
bool ensure_mask(ID3D10Device* dev, ID3D10DepthStencilView* dsv) {
    if (g_dev && g_dev != dev) release_mask_all();
    if (!g_dev) {
        g_dev = dev;
        ID3D10Device* const swap_dev = dxgi_game_device();
        if (swap_dev && swap_dev != dev) LOG("hud clip: the draw device %p is not the swap chain device %p", static_cast<void*>(dev), static_cast<void*>(swap_dev));
    }
    ID3D10Resource* res = nullptr;
    dsv->GetResource(&res);
    ID3D10Texture2D* depth = nullptr;
    if (res) res->QueryInterface(__uuidof(ID3D10Texture2D), reinterpret_cast<void**>(&depth));
    release(res);
    if (!depth) return false;
    D3D10_TEXTURE2D_DESC dd = {};
    depth->GetDesc(&dd);
    release(depth);
    const TargetDesc want{dd.Width, dd.Height, dd.SampleDesc.Count, 0};
    if (g_mask_tex && g_mask_desc.width == want.width && g_mask_desc.height == want.height &&
        g_mask_desc.samples == want.samples && g_mask_quality == dd.SampleDesc.Quality)
        return true;
    if (g_fail_dev == dev && g_fail_desc.width == want.width && g_fail_desc.height == want.height &&
        g_fail_desc.samples == want.samples)
        return false;

    release_mask_targets();
    DXGI_FORMAT fmt = DXGI_FORMAT_R8_UNORM;
    UINT levels = 0;
    if (FAILED(dev->CheckMultisampleQualityLevels(fmt, want.samples, &levels)) || levels == 0 ||
        levels <= dd.SampleDesc.Quality) {
        fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        levels = 0;
        if (FAILED(dev->CheckMultisampleQualityLevels(fmt, want.samples, &levels))) levels = 0;
    }
    if (fmt == DXGI_FORMAT_R8_UNORM && want.samples > 1) {
        UINT support = 0;
        if (FAILED(dev->CheckFormatSupport(fmt, &support)) || !(support & D3D10_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE)) {
            fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
            levels = 0;
            if (FAILED(dev->CheckMultisampleQualityLevels(fmt, want.samples, &levels))) levels = 0;
        }
    }
    bool ok = levels > dd.SampleDesc.Quality;
    D3D10_TEXTURE2D_DESC td = {};
    td.Width = dd.Width;
    td.Height = dd.Height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc = dd.SampleDesc;
    td.Usage = D3D10_USAGE_DEFAULT;
    td.BindFlags = D3D10_BIND_RENDER_TARGET;
    ok = ok && SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &g_mask_tex)) &&
         SUCCEEDED(dev->CreateRenderTargetView(g_mask_tex, nullptr, &g_mask_rtv));
    td.SampleDesc = {1, 0};
    td.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    ok = ok && SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &g_resolve_tex)) &&
         SUCCEEDED(dev->CreateShaderResourceView(g_resolve_tex, nullptr, &g_resolve_srv));
    if (ok && !g_mask_ps) ok = SUCCEEDED(dev->CreatePixelShader(g_ps_mask, sizeof(g_ps_mask), &g_mask_ps));
    if (ok && !g_mask_ds) {
        D3D10_DEPTH_STENCIL_DESC ds = {};
        ds.DepthEnable = TRUE;
        ds.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ZERO;
        ds.DepthFunc = D3D10_COMPARISON_LESS_EQUAL;
        ds.StencilEnable = FALSE;
        ok = SUCCEEDED(dev->CreateDepthStencilState(&ds, &g_mask_ds));
    }
    if (!ok) {
        release_mask_targets();
        g_fail_dev = dev;
        g_fail_desc = want;
        LOG("hud clip: could not create the glass mask for %ux%u, %u samples; clip off", want.width, want.height, want.samples);
        return false;
    }
    g_mask_desc = want;
    g_mask_desc.format = static_cast<int>(fmt);
    g_mask_format = fmt;
    g_mask_quality = dd.SampleDesc.Quality;
    clear_mask();
    LOG("hud clip: glass mask %ux%u, %u samples, %s created", want.width, want.height, want.samples,
        fmt == DXGI_FORMAT_R8_UNORM ? "R8_UNORM" : "R8G8B8A8_UNORM (R8 not multisampled here)");
    return true;
}

// Repeats the glass draw (redraw) into the mask, with the game's vertex stage, buffers and depth buffer, and puts back
// every state it changed.
template <class Redraw>
void draw_mask(void* devp, Redraw redraw) {
    ID3D10Device* const dev = static_cast<ID3D10Device*>(devp);
    ID3D10RenderTargetView* rtvs[D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D10DepthStencilView* dsv = nullptr;
    dev->OMGetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    if (dsv && ensure_mask(dev, dsv)) {
        ID3D10PixelShader* ps = nullptr;
        ID3D10DepthStencilState* ds = nullptr;
        ID3D10BlendState* bs = nullptr;
        UINT stencil_ref = 0, sample_mask = 0;
        FLOAT factor[4] = {};
        dev->PSGetShader(&ps);
        dev->OMGetDepthStencilState(&ds, &stencil_ref);
        dev->OMGetBlendState(&bs, factor, &sample_mask);
        const FLOAT none[4] = {};
        dev->OMSetRenderTargets(1, &g_mask_rtv, dsv);
        dev->PSSetShader(g_mask_ps);
        dev->OMSetDepthStencilState(g_mask_ds, 0);
        dev->OMSetBlendState(nullptr, none, 0xffffffffu);
        redraw();
        dev->OMSetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        dev->PSSetShader(ps);
        dev->OMSetDepthStencilState(ds, stencil_ref);
        dev->OMSetBlendState(bs, factor, sample_mask);
        release(ps);
        release(ds);
        release(bs);
        g_frame.mask_drawn = true;
    }
    for (ID3D10RenderTargetView* rtv : rtvs) {
        if (rtv) rtv->Release();
    }
    release(dsv);
}

void resolve_mask() {
    if (!g_dev || !g_mask_tex || !g_resolve_tex) return;
    if (g_mask_desc.samples > 1) g_dev->ResolveSubresource(g_resolve_tex, 0, g_mask_tex, 0, g_mask_format);
    else g_dev->CopyResource(g_resolve_tex, g_mask_tex);
}

// Probe: the resolved mask as a grey JPEG in the probe folder.
void write_probe_mask() {
    const wchar_t* dir = probe_output_dir();
    if (!dir || !g_dev || !g_resolve_tex) {
        LOG("hud clip probe: no mask to write yet (no glass draw seen)");
        return;
    }
    D3D10_TEXTURE2D_DESC d = {};
    g_resolve_tex->GetDesc(&d);
    d.Usage = D3D10_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ID3D10Texture2D* staging = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &staging))) {
        LOG("hud clip probe: could not create the staging texture");
        return;
    }
    g_dev->CopyResource(staging, g_resolve_tex);
    D3D10_MAPPED_TEXTURE2D m = {};
    acmi::RGBImage img;
    unsigned long long lit = 0;
    if (SUCCEEDED(staging->Map(0, D3D10_MAP_READ, 0, &m))) {
        img.w = static_cast<int>(d.Width);
        img.h = static_cast<int>(d.Height);
        const size_t bpp = d.Format == DXGI_FORMAT_R8_UNORM ? 1 : 4;
        img.px.resize(static_cast<size_t>(d.Width) * d.Height * 3);
        for (UINT y = 0; y < d.Height; ++y) {
            const BYTE* row = static_cast<const BYTE*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
            uint8_t* out = img.px.data() + static_cast<size_t>(y) * d.Width * 3;
            for (UINT x = 0; x < d.Width; ++x) {
                const uint8_t v = row[x * bpp];
                out[x * 3] = out[x * 3 + 1] = out[x * 3 + 2] = v;
                if (v >= 128) ++lit;
            }
        }
        staging->Unmap(0);
    }
    release(staging);
    if (img.px.empty()) {
        LOG("hud clip probe: could not read the mask back");
        return;
    }
    std::wstring path;
    for (unsigned n = 1; n < 10000; ++n) {
        path = std::wstring(dir) + L"\\hudmask-" + std::to_wstring(n) + L".jpg";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) break;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ok = write_jpeg_wic(img, path, 0.9f);
    if (SUCCEEDED(com)) CoUninitialize();
    const unsigned pct = static_cast<unsigned>(lit * 100 / (static_cast<unsigned long long>(img.w) * img.h));
    if (ok) LOG("hud clip probe: mask written %ls (%dx%d, %u%% glass)", path.c_str(), img.w, img.h, pct);
    else LOG("hud clip probe: could not write %ls", path.c_str());
}

bool ensure_restore_objects(ID3D10Device* dev) {
    if (g_vs_full_obj && g_ps_restore_obj && g_restore_rs && g_restore_ds) return true;
    if (g_restore_failed) return false;
    bool ok = true;
    if (!g_vs_full_obj) ok = SUCCEEDED(dev->CreateVertexShader(g_vs_full, sizeof(g_vs_full), &g_vs_full_obj));
    if (ok && !g_ps_restore_obj) ok = SUCCEEDED(dev->CreatePixelShader(g_ps_restore, sizeof(g_ps_restore), &g_ps_restore_obj));
    if (ok && !g_restore_rs) {
        D3D10_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D10_FILL_SOLID;
        rd.CullMode = D3D10_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        ok = SUCCEEDED(dev->CreateRasterizerState(&rd, &g_restore_rs));
    }
    if (ok && !g_restore_ds) {
        D3D10_DEPTH_STENCIL_DESC ds = {};
        ds.DepthEnable = FALSE;
        ds.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ZERO;
        ds.DepthFunc = D3D10_COMPARISON_ALWAYS;
        ok = SUCCEEDED(dev->CreateDepthStencilState(&ds, &g_restore_ds));
    }
    if (!ok) {
        g_restore_failed = true;
        LOG("hud clip: could not create the restore pass objects; not clipping");
    }
    return ok;
}

// The single-sample copy texture for a render target of this description; re-created only when it changes.
bool ensure_copy(ID3D10Device* dev, const D3D10_TEXTURE2D_DESC& rt, DXGI_FORMAT view_format) {
    const CopyKey key{rt.Width, rt.Height, static_cast<UINT>(rt.Format), static_cast<UINT>(view_format)};
    if (g_copy_tex && g_copy_key == key) return true;
    if (g_copy_failed && g_copy_fail_key == key) return false;
    release(g_copy_srv);
    release(g_copy_tex);
    D3D10_TEXTURE2D_DESC td = {};
    td.Width = rt.Width;
    td.Height = rt.Height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = rt.Format;
    td.SampleDesc = {1, 0};
    td.Usage = D3D10_USAGE_DEFAULT;
    td.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    D3D10_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = view_format;
    sd.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &g_copy_tex)) &&
        SUCCEEDED(dev->CreateShaderResourceView(g_copy_tex, &sd, &g_copy_srv))) {
        g_copy_key = key;
        g_copy_failed = false;
        return true;
    }
    release(g_copy_srv);
    release(g_copy_tex);
    g_copy_key = {};
    g_copy_failed = true;
    g_copy_fail_key = key;
    LOG("hud clip: could not create the HUD copy for %ux%u (format %u); not clipping", rt.Width, rt.Height, rt.Format);
    return false;
}

// The first skipped bracket of a cockpit that has not clipped yet: one line with the guard values (-1 = not evaluated).
void log_skip(int rtv, int tex, const void* dsv) {
    if (g_logged_skip || g_clipped_cockpit) return;
    g_logged_skip = true;
    LOG("hud clip: not clipping: should_apply=%d (setting %d d3d10 %d glass %d pass %d shown %d) dev %d mask %d resolve_srv %d mask_w %u rtv %d tex %d dsv %d",
        hud_clip_should_apply(g_frame) ? 1 : 0, g_frame.setting_on, g_frame.d3d10, g_frame.glass_known, g_frame.cockpit_pass_ran,
        g_frame.cockpit_shown, g_dev != nullptr, g_mask_tex != nullptr, g_resolve_srv != nullptr, g_mask_desc.width, rtv, tex,
        dsv ? 1 : 0);
}

// HUD bracket entry: when the frame is clipped and the bound target fits the mask, copies the target. Sets g_clip_active.
void clip_begin() {
    g_clip_active = false;
    release(g_clip_rtv);
    if (!hud_clip_should_apply(g_frame) || !g_dev || !g_mask_tex || !g_resolve_srv || g_mask_desc.width == 0) {
        log_skip(-1, -1, nullptr);
        return;
    }
    if (g_frame_meshes > 0 && !g_frame.mask_drawn) {
        if (!g_logged_no_mask) {
            g_logged_no_mask = true;
            LOG("hud clip: glass matched but mask not drawn this frame; not clipping");
        }
        return;
    }
    ID3D10RenderTargetView* rtv = nullptr;
    ID3D10DepthStencilView* dsv = nullptr;
    g_dev->OMGetRenderTargets(1, &rtv, &dsv);
    if (!rtv) {
        log_skip(0, -1, dsv);
        release(dsv);
        return;
    }
    release(dsv);
    D3D10_RENDER_TARGET_VIEW_DESC vd = {};
    rtv->GetDesc(&vd);
    ID3D10Resource* res = nullptr;
    rtv->GetResource(&res);
    ID3D10Texture2D* tex = nullptr;
    if (res) res->QueryInterface(__uuidof(ID3D10Texture2D), reinterpret_cast<void**>(&tex));
    release(res);
    bool copied = false;
    if (tex) {
        D3D10_TEXTURE2D_DESC td = {};
        tex->GetDesc(&td);
        const bool simple = td.MipLevels == 1 && td.ArraySize == 1 &&
                            (vd.ViewDimension == D3D10_RTV_DIMENSION_TEXTURE2D || vd.ViewDimension == D3D10_RTV_DIMENSION_TEXTURE2DMS);
        const TargetDesc rt{td.Width, td.Height, td.SampleDesc.Count, static_cast<int>(td.Format)};
        if (!simple) {
            if (!g_logged_not_simple) {
                g_logged_not_simple = true;
                LOG("hud clip: render target view is not a simple 2D target; not clipping");
            }
        } else if (!hud_clip_targets_compatible(rt, g_mask_desc)) {
            if (first_time(g_logged_incompat, g_logged_incompat_n, rt)) {
                LOG("hud clip: render target %ux%u/%u does not match mask %ux%u; not clipping", rt.width, rt.height,
                    rt.samples, g_mask_desc.width, g_mask_desc.height);
            }
        } else if (ensure_restore_objects(g_dev) && ensure_copy(g_dev, td, vd.Format)) {
            if (td.SampleDesc.Count > 1) g_dev->ResolveSubresource(g_copy_tex, 0, tex, 0, vd.Format);
            else g_dev->CopyResource(g_copy_tex, tex);
            copied = true;
            if (first_time(g_logged_clip, g_logged_clip_n, rt)) {
                LOG("hud clip: clipping HUD on %ux%u target (%u samples)", rt.width, rt.height, rt.samples);
            }
        }
    }
    if (!tex) log_skip(1, 0, nullptr);
    release(tex);
    if (copied) {
        g_clipped_cockpit = true;
        g_clip_rtv = rtv;
        g_clip_active = true;
    } else {
        rtv->Release();
    }
}

// HUD bracket exit: draws the copy back where the glass mask is not set, then puts every state back.
void clip_end() {
    if (!g_clip_active) return;
    g_clip_active = false;
    ID3D10Device* const dev = g_dev;
    ID3D10RenderTargetView* const rtv = g_clip_rtv;
    g_clip_rtv = nullptr;
    if (!dev || !rtv || !g_copy_srv || !g_resolve_srv || !g_vs_full_obj || !g_ps_restore_obj) {
        if (rtv) rtv->Release();
        return;
    }
    ID3D10RenderTargetView* rtvs[D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D10DepthStencilView* dsv = nullptr;
    dev->OMGetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    ID3D10DepthStencilState* ds = nullptr;
    ID3D10BlendState* bs = nullptr;
    ID3D10RasterizerState* rs = nullptr;
    UINT stencil_ref = 0, sample_mask = 0;
    FLOAT factor[4] = {};
    dev->OMGetDepthStencilState(&ds, &stencil_ref);
    dev->OMGetBlendState(&bs, factor, &sample_mask);
    dev->RSGetState(&rs);
    UINT nvp = D3D10_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D10_VIEWPORT vps[D3D10_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    dev->RSGetViewports(&nvp, vps);
    ID3D10InputLayout* layout = nullptr;
    D3D10_PRIMITIVE_TOPOLOGY topology = D3D10_PRIMITIVE_TOPOLOGY_UNDEFINED;
    dev->IAGetInputLayout(&layout);
    dev->IAGetPrimitiveTopology(&topology);
    ID3D10VertexShader* vs = nullptr;
    ID3D10GeometryShader* gs = nullptr;
    ID3D10PixelShader* ps = nullptr;
    dev->VSGetShader(&vs);
    dev->GSGetShader(&gs);
    dev->PSGetShader(&ps);
    ID3D10ShaderResourceView* old_srv[2] = {};
    dev->PSGetShaderResources(0, 2, old_srv);

    const D3D10_VIEWPORT vp{0, 0, g_mask_desc.width, g_mask_desc.height, 0.0f, 1.0f};
    ID3D10ShaderResourceView* srv[2] = {g_copy_srv, g_resolve_srv};
    const FLOAT none[4] = {};
    dev->OMSetRenderTargets(1, &rtv, nullptr);
    dev->RSSetViewports(1, &vp);
    dev->RSSetState(g_restore_rs);
    dev->OMSetDepthStencilState(g_restore_ds, 0);
    dev->OMSetBlendState(nullptr, none, 0xffffffffu);
    dev->IASetInputLayout(nullptr);
    dev->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    dev->VSSetShader(g_vs_full_obj);
    dev->GSSetShader(nullptr);
    dev->PSSetShader(g_ps_restore_obj);
    dev->PSSetShaderResources(0, 2, srv);
    dev->Draw(3, 0);

    dev->PSSetShaderResources(0, 2, old_srv);
    dev->PSSetShader(ps);
    dev->GSSetShader(gs);
    dev->VSSetShader(vs);
    dev->IASetPrimitiveTopology(topology);
    dev->IASetInputLayout(layout);
    dev->RSSetViewports(nvp, vps);
    dev->RSSetState(rs);
    dev->OMSetBlendState(bs, factor, sample_mask);
    dev->OMSetDepthStencilState(ds, stencil_ref);
    dev->OMSetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
    for (ID3D10ShaderResourceView* v : old_srv) {
        if (v) v->Release();
    }
    release(ps);
    release(gs);
    release(vs);
    release(layout);
    release(rs);
    release(bs);
    release(ds);
    release(dsv);
    for (ID3D10RenderTargetView* r : rtvs) {
        if (r) r->Release();
    }
    rtv->Release();
}

void ensure_device_hooks();

// Wide name list of the cockpit model's nodes, in node order.
std::vector<std::wstring> node_names(const void* model, int count) {
    std::vector<std::wstring> names;
    std::vector<wchar_t> buf(static_cast<size_t>(count) * 64);
    if (!read_node_names(model, count, buf.data())) return names;
    names.reserve(count);
    for (int i = 0; i < count; ++i) names.emplace_back(buf.data() + static_cast<size_t>(i) * 64);
    return names;
}

void __fastcall h_Select(void* self, void* edx, int arg) {
    o_Select(self, edx, arg);
    GlassRead r;
    read_glass(self, &r);
    reset_cockpit_state();
    g_cockpit_model = r.model;
    const std::wstring ini = r.ini_name;
    if (r.material) {
        g_glass_material = r.material;
        LOG("hud clip: cockpit glass \"%ls\" found by ini name (ini NodeName \"%ls\")", r.ini_name, r.ini_name);
    } else if (r.status == 0 && r.model && r.node_count > 0) {
        const std::vector<std::wstring> names = node_names(r.model, r.node_count);
        const GlassPick pick = hud_glass_pick(names, ini);
        void* material = pick.index >= 0 ? read_node_material(r.model, pick.index) : nullptr;
        if (material) {
            g_glass_material = material;
            LOG("hud clip: cockpit glass \"%ls\" found by %s (ini NodeName \"%ls\")", names[pick.index].c_str(),
                pick.rule == GlassRule::IniExact ? "ini name" : pick.rule == GlassRule::IniLoose ? "loose ini name" : "name search",
                r.ini_name);
        } else {
            std::wstring like;
            unsigned n = 0;
            for (const std::wstring& nm : names) {
                const std::wstring k = hud_name_key(nm);
                if (k.find(L"hud") == std::wstring::npos && k.find(L"glass") == std::wstring::npos) continue;
                if (n++ >= 6) break;
                like += (like.empty() ? L"" : L", ") + nm;
            }
            const std::wstring parts = like.empty() ? L"" : L"; hud-like parts: " + like;
            LOG("hud clip: cockpit has no HUD glass (ini NodeName \"%ls\"%ls); clip off for this cockpit", r.ini_name, parts.c_str());
        }
    } else {
        LOG("hud clip: cockpit has no HUD glass (ini NodeName \"%ls\"); clip off for this cockpit%s", r.ini_name,
            r.status == 2 ? " (data unreadable)" : "");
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
    g_glass_seen = true;
    note_mesh(mesh);
    const bool before = g_glass_pending.exchange(true, std::memory_order_relaxed);
    o_Funnel(renderer, edx, pos, rot);
    g_glass_pending.store(before, std::memory_order_relaxed);
}

void __stdcall h_DrawIndexed(void* dev, UINT index_count, UINT start_index, INT base_vertex) {
    o_DrawIndexed(dev, index_count, start_index, base_vertex);
    if (g_glass_pending.load(std::memory_order_relaxed)) {
        ++g_frame_draws;
        g_frame_indices += index_count;
        draw_mask(dev, [&] { o_DrawIndexed(dev, index_count, start_index, base_vertex); });
    }
}

void __stdcall h_Draw(void* dev, UINT vertex_count, UINT start_vertex) {
    o_Draw(dev, vertex_count, start_vertex);
    if (g_glass_pending.load(std::memory_order_relaxed)) {
        ++g_frame_draws;
        draw_mask(dev, [&] { o_Draw(dev, vertex_count, start_vertex); });
    }
}

void __fastcall h_HudDraw(void* self, void* edx, float* rot, float f, int i) {
    if (g_hud_depth > 0) {  // nested call: neither copies nor restores
        o_HudDraw(self, edx, rot, f, i);
        return;
    }
    ++g_hud_depth;
    const int shown = g_flight ? read_cockpit_shown(g_flight) : -1;
    g_frame.setting_on = g_enabled.load(std::memory_order_relaxed);
    g_frame.d3d10 = g_dev_di != nullptr;
    g_frame.glass_known = g_glass_material.load(std::memory_order_relaxed) != nullptr;
    if (g_frame.glass_known && !g_glass_seen) {
        g_frame.glass_known = false;
        if (!g_logged_unseen) {
            g_logged_unseen = true;
            LOG("hud clip: waiting for the first glass draw; not clipping yet");
        }
    }
    g_frame.cockpit_shown = shown > 0;
    if (!g_logged_bracket) {
        g_logged_bracket = true;
        LOG("hud clip: HUD draw bracket reached (cockpit shown %d, cockpit pass %d)", shown, g_frame.cockpit_pass_ran ? 1 : 0);
    }
    const bool probe = g_probe_request.exchange(false);
    if (probe || hud_clip_should_apply(g_frame)) resolve_mask();
    if (probe) write_probe_mask();
    clip_begin();
    o_HudDraw(self, edx, rot, f, i);
    clip_end();
    if (g_frame.mask_drawn) clear_mask();
    if (g_frame_meshes > 0) {
        if (g_frame_draws > 0 && !g_logged_glass_draw) {
            g_logged_glass_draw = true;
            LOG("hud clip: glass draw seen (%u draw calls, %u distinct meshes this frame, DrawIndexed %u indices)", g_frame_draws,
                g_frame_meshes, g_frame_indices);
        } else if (g_frame_draws == 0 && !g_logged_no_draw) {
            g_logged_no_draw = true;
            LOG("hud clip: glass mesh matched but no D3D draw");
        }
    }
    g_frame.cockpit_pass_ran = false;
    g_frame.mask_drawn = false;
    g_frame_draws = g_frame_indices = g_frame_meshes = 0;
    --g_hud_depth;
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
    if (!on) {
        reset_frame_state();
        g_glass_material = nullptr;
        g_cockpit_model = nullptr;
        g_glass_seen = g_logged_unseen = false;
    }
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
                if (g_dev_di) {  // the device functions live outside the reloaded images: always unhook them
                    MH_RemoveHook(g_dev_di);
                    MH_RemoveHook(g_dev_draw);
                }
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
    const bool on = config::hud_clip();
    set_enabled_locked(on);
    ReleaseSRWLockExclusive(&g_lock);
    if (!on) release_mask_all();  // game (render) thread: the detours are off, nothing else touches the mask objects
}

void hud_clip_device_gone() {
    if (g_dev) LOG("hud clip: the game released its swap chain; mask objects released");
    release_mask_all();
    g_fail_dev = nullptr;
}

void hud_clip_probe_request() {
    g_probe_request = true;
    LOG("hud clip probe: mask dump requested");
}

}  // namespace LazyWorks::SF2Patch::hooks
