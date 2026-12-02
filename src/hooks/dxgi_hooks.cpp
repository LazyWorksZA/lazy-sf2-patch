// Display mode at the DXGI layer: in Borderless the game's exclusive-fullscreen calls become no-ops. Hooks the COM
// vtables of whatever dxgi.dll is loaded (system or DXVK). See lazy-sf2-recon: recon-notes §4.3.
#include <windows.h>

#include <d3d10.h>
#include <dxgi.h>

#include <MinHook.h>

#include <intrin.h>

#include <atomic>

#include "config.h"
#include "hooks/flip_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

// IDXGIFactory vtable slot
constexpr int kFactoryCreateSwapChain = 10;
// IDXGISwapChain vtable slots
constexpr int kSwapPresent = 8;
constexpr int kSwapGetBuffer = 9;
constexpr int kSwapSetFullscreenState = 10;
constexpr int kSwapResizeBuffers = 13;
constexpr int kSwapResizeTarget = 14;

using CreateDXGIFactory_t = HRESULT(WINAPI*)(REFIID, void**);
using CreateSwapChain_t = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*,
                                                     IDXGISwapChain**);
using SetFullscreenState_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, BOOL, IDXGIOutput*);
using ResizeTarget_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, const DXGI_MODE_DESC*);
using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffers_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using GetBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, REFIID, void**);

CreateDXGIFactory_t o_CreateDXGIFactory = nullptr;
CreateSwapChain_t o_CreateSwapChain = nullptr;
SetFullscreenState_t o_SetFullscreenState = nullptr;
ResizeTarget_t o_ResizeTarget = nullptr;
Present_t o_Present = nullptr;
ResizeBuffers_t o_ResizeBuffers = nullptr;
GetBuffer_t o_GetBuffer = nullptr;

std::atomic<bool> g_dxgi_hooked{false};
std::atomic<bool> g_factory_hooked{false};
std::atomic<bool> g_swapchain_hooked{false};
SRWLOCK g_install_lock = SRWLOCK_INIT;

// The game's swap chain and factory. Not reference-counted (holding a reference would move the game's final
// Release): the Release hooks clear these when the last reference goes. Load the atomic once into a local and
// null-check it.
std::atomic<IDXGISwapChain*> g_swapchain{nullptr};
std::atomic<IDXGIFactory*> g_factory{nullptr};
HWND g_output_window = nullptr;
DXGI_MODE_DESC g_target_mode = {};
bool g_have_target_mode = false;
std::atomic<bool> g_flip{false};  // the game's swap chain was created with the flip model (Borderless only)
bool g_game_wants_fullscreen = false;  // the game's own fullscreen flag, as seen through its calls
HWND g_flip_window = nullptr;          // a flip chain was created on this window: a later blt chain may show nothing

// Borderless with anti-aliasing: the flip chain has one sample, and the game gets this multisampled texture as its
// back buffer 0 (GetBuffer); Present resolves it into the real buffer. Belongs to g_swapchain; render thread only,
// except that the Release hook may drop it.
std::atomic<ID3D10Texture2D*> g_proxy{nullptr};
DXGI_SAMPLE_DESC g_proxy_samples = {1, 0};
UINT g_proxy_bind = 0;
bool g_proxy_resolved_logged = false;

ID3D10Texture2D* create_proxy(ID3D10Device* device, UINT w, UINT h, DXGI_FORMAT fmt) {
    D3D10_TEXTURE2D_DESC td = {};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc = g_proxy_samples;
    td.Usage = D3D10_USAGE_DEFAULT;
    td.BindFlags = g_proxy_bind;
    ID3D10Texture2D* tex = nullptr;
    HRESULT hr = device->CreateTexture2D(&td, nullptr, &tex);
    if (FAILED(hr) && (g_proxy_bind & D3D10_BIND_SHADER_RESOURCE)) {
        td.BindFlags = D3D10_BIND_RENDER_TARGET;  // a multisampled shader view needs D3D10.1
        hr = device->CreateTexture2D(&td, nullptr, &tex);
        if (SUCCEEDED(hr)) g_proxy_bind = D3D10_BIND_RENDER_TARGET;
    }
    if (FAILED(hr)) {
        LOG("dxgi: MSAA proxy %ux%u fmt=%d samples=%u/%u creation failed -> 0x%08lx", w, h, fmt, td.SampleDesc.Count,
            td.SampleDesc.Quality, hr);
        return nullptr;
    }
    return tex;
}

void drop_proxy() {
    if (ID3D10Texture2D* old = g_proxy.exchange(nullptr)) old->Release();
}

HRESULT STDMETHODCALLTYPE h_GetBuffer(IDXGISwapChain* self, UINT buffer, REFIID riid, void** surface) {
    ID3D10Texture2D* const proxy = g_proxy.load();
    if (proxy && buffer == 0 && self == g_swapchain.load()) {
        static bool logged = false;
        const HRESULT hr = proxy->QueryInterface(riid, surface);  // AddRefs like the real GetBuffer
        if (!logged) {
            logged = true;
            LOG("dxgi: GetBuffer(0) returns the MSAA proxy -> 0x%08lx (once)", hr);
        }
        return hr;
    }
    return o_GetBuffer(self, buffer, riid, surface);
}

/// <summary>Resolves the proxy into the flip chain's real back buffer 0, before Present.</summary>
void resolve_proxy(IDXGISwapChain* self, ID3D10Device* device) {
    ID3D10Texture2D* const proxy = g_proxy.load();
    if (!proxy || !device) return;
    ID3D10Texture2D* real = nullptr;
    const HRESULT hr = o_GetBuffer(self, 0, __uuidof(ID3D10Texture2D), reinterpret_cast<void**>(&real));
    if (FAILED(hr) || !real) {
        static bool failed_logged = false;
        if (!failed_logged) {
            failed_logged = true;
            LOG("dxgi: MSAA proxy resolve skipped: real GetBuffer(0) -> 0x%08lx (once)", hr);
        }
        return;
    }
    D3D10_TEXTURE2D_DESC td = {};
    proxy->GetDesc(&td);
    device->ResolveSubresource(real, 0, proxy, 0, td.Format);
    real->Release();
    if (!g_proxy_resolved_logged) {
        g_proxy_resolved_logged = true;
        LOG("dxgi: first MSAA proxy resolve (%ux%u fmt=%d samples=%u)", td.Width, td.Height, td.Format,
            td.SampleDesc.Count);
    }
}

void set_alt_enter_handling(bool borderless) {
    IDXGIFactory* factory = g_factory.load();
    if (!factory || !g_output_window) return;
    const UINT flags = borderless ? (DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES) : 0;  // 0 = stock
    HRESULT hr = factory->MakeWindowAssociation(g_output_window, flags);
    LOG("dxgi: MakeWindowAssociation(0x%x) -> 0x%08lx", flags, hr);
}

HRESULT STDMETHODCALLTYPE h_SetFullscreenState(IDXGISwapChain* self, BOOL fullscreen, IDXGIOutput* target) {
    char caller[96];
    describe_address(_ReturnAddress(), caller, sizeof(caller));
    if (self == g_swapchain.load()) g_game_wants_fullscreen = fullscreen != FALSE;
    if (fullscreen && config::borderless()) {
        LOG("dxgi: SetFullscreenState(TRUE) from %s suppressed (borderless)", caller);
        return S_OK;
    }
    if (fullscreen && self == g_swapchain.load() && g_flip.load()) {
        LOG("dxgi: SetFullscreenState(TRUE) from %s suppressed (flip chain stays windowed)", caller);
        return S_OK;
    }
    HRESULT hr = o_SetFullscreenState(self, fullscreen, target);
    BOOL now = FALSE;
    self->GetFullscreenState(&now, nullptr);
    LOG("dxgi: SetFullscreenState(%d) from %s -> 0x%08lx (exclusive now %d)", fullscreen, caller, hr, now);
    return hr;
}

HRESULT STDMETHODCALLTYPE h_ResizeTarget(IDXGISwapChain* self, const DXGI_MODE_DESC* mode) {
    IDXGISwapChain* const tracked = g_swapchain.load();
    if (mode && self == tracked && !g_have_target_mode) {
        g_target_mode = *mode;  // the mode the game wants for exclusive fullscreen
        g_have_target_mode = true;
    }
    if (!config::borderless() && !(self == tracked && g_flip.load())) {
        // Fullscreen on a chosen Screen whose size differs from the game's mode: switch that
        // monitor to its own size (DXGI scales the back buffer) instead of growing the window past it.
        RECT r;
        if (mode && self == tracked && window_chosen_screen(&r)) {
            const UINT w = static_cast<UINT>(r.right - r.left), h = static_cast<UINT>(r.bottom - r.top);
            if (mode->Width != w || mode->Height != h) {
                DXGI_MODE_DESC m = *mode;
                m.Width = w;
                m.Height = h;
                m.RefreshRate = {0, 0};
                LOG("dxgi: ResizeTarget %ux%u -> %ux%u (chosen Screen)", mode->Width, mode->Height, w, h);
                return o_ResizeTarget(self, &m);
            }
        }
        return o_ResizeTarget(self, mode);
    }
    if (mode) {
        LOG("dxgi: ResizeTarget(%ux%u @ %u/%u) suppressed (borderless)", mode->Width, mode->Height,
            mode->RefreshRate.Numerator, mode->RefreshRate.Denominator);
    }
    return S_OK;  // the window already covers the monitor; never resize it or change the mode
}

// Present runs every frame: log only when its result changes (S_OK -> OCCLUDED -> S_OK, removal, ...).
const char* present_result_name(HRESULT hr) {
    switch (hr) {
        case S_OK: return "S_OK";
        case DXGI_STATUS_OCCLUDED: return "DXGI_STATUS_OCCLUDED";
        case DXGI_ERROR_DEVICE_REMOVED: return "DXGI_ERROR_DEVICE_REMOVED";
        case DXGI_ERROR_DEVICE_RESET: return "DXGI_ERROR_DEVICE_RESET";
        case DXGI_ERROR_DEVICE_HUNG: return "DXGI_ERROR_DEVICE_HUNG";
        case DXGI_ERROR_INVALID_CALL: return "DXGI_ERROR_INVALID_CALL";
        default: return "?";
    }
}

HRESULT g_last_present = S_OK;
std::atomic<long> g_last_present_result{S_OK};  // copy of g_last_present for other features (any thread)
DWORD g_last_present_tick = 0;
unsigned g_frames_since_change = 0;

HRESULT STDMETHODCALLTYPE h_Present(IDXGISwapChain* self, UINT sync, UINT flags) {
    puppet_on_present();
    missile_spawn_on_present();
    handover_on_present();
    const bool watch = self == g_swapchain.load() && config::borderless();
    // Flip model unbinds the back buffer from the output merger at Present: rebind what the game had bound.
    ID3D10RenderTargetView* rtvs[D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D10DepthStencilView* dsv = nullptr;
    ID3D10Device* device = nullptr;
    const bool flip = self == g_swapchain.load() && g_flip.load(std::memory_order_relaxed);
    if (flip && SUCCEEDED(self->GetDevice(__uuidof(ID3D10Device), reinterpret_cast<void**>(&device))) && device) {
        device->OMGetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        resolve_proxy(self, device);
    }
    const DWORD t0 = watch ? GetTickCount() : 0;
    HRESULT hr = o_Present(self, sync, flags);
    if (device) {
        device->OMSetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        for (ID3D10RenderTargetView* rtv : rtvs) {
            if (rtv) rtv->Release();
        }
        if (dsv) dsv->Release();
        device->Release();
    }
    if (watch) {
        static bool slow_logged = false;
        const DWORD took = GetTickCount() - t0;
        if (took > 1000 && !slow_logged) {
            slow_logged = true;
            LOG("dxgi: Borderless Present took %lu ms (once)", took);
        }
    }
    ++g_frames_since_change;
    if (self == g_swapchain.load() && hr != g_last_present) {
        const DWORD now = GetTickCount();
        LOG("dxgi: Present -> 0x%08lx %s (was %s for %u frames, %lu ms)", hr, present_result_name(hr),
            present_result_name(g_last_present), g_frames_since_change, now - g_last_present_tick);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            ID3D10Device* dev = nullptr;
            if (SUCCEEDED(self->GetDevice(__uuidof(ID3D10Device), reinterpret_cast<void**>(&dev))) && dev) {
                LOG("dxgi: device removed reason 0x%08lx", dev->GetDeviceRemovedReason());
                dev->Release();
            }
        }
        g_last_present = hr;
        g_last_present_result = hr;
        g_last_present_tick = now;
        g_frames_since_change = 0;
    }
    return hr;
}

// The game renders at its own resolution, and its _DoFullScreen calls ResizeBuffers(0, 0, 0) ("window size").
// When the window covers a monitor of another size (Borderless, or the chosen Screen) that would resize the
// buffers away from the game's resolution, so 0 x 0 becomes the game's last explicit size and DXGI scales it.
UINT g_game_buffer_w = 0, g_game_buffer_h = 0;

HRESULT STDMETHODCALLTYPE h_ResizeBuffers(IDXGISwapChain* self, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    char caller[96];
    describe_address(_ReturnAddress(), caller, sizeof(caller));
    const UINT asked_w = w, asked_h = h;
    if (self == g_swapchain.load() && g_flip.load() && count < 2) count = 0;  // a flip chain keeps its buffer count
    if (self == g_swapchain.load()) {
        if (w && h) {
            g_game_buffer_w = w;
            g_game_buffer_h = h;
        } else if (g_game_buffer_w && g_game_buffer_h) {
            w = g_game_buffer_w;
            h = g_game_buffer_h;
        }
    }
    const bool proxied = self == g_swapchain.load() && g_proxy.load() != nullptr;
    if (proxied) drop_proxy();  // our reference; the game's own views keep the old texture alive until it frees them
    HRESULT hr = o_ResizeBuffers(self, count, w, h, fmt, flags);
    if (proxied) {
        // Recreate at the chain's size (0 = window size is resolved by the chain), also after a failed resize.
        DXGI_SWAP_CHAIN_DESC now = {};
        ID3D10Device* device = nullptr;
        ID3D10Texture2D* tex = nullptr;
        if (SUCCEEDED(self->GetDesc(&now)) &&
            SUCCEEDED(self->GetDevice(__uuidof(ID3D10Device), reinterpret_cast<void**>(&device))) && device) {
            tex = create_proxy(device, now.BufferDesc.Width, now.BufferDesc.Height, now.BufferDesc.Format);
            device->Release();
        }
        if (tex) {
            g_proxy = tex;
            LOG("dxgi: MSAA proxy recreated %ux%u fmt=%d", now.BufferDesc.Width, now.BufferDesc.Height,
                now.BufferDesc.Format);
        } else {
            LOG("dxgi: WARNING MSAA proxy not recreated after ResizeBuffers; the picture may freeze or be wrong");
        }
    }
    LOG("dxgi: ResizeBuffers(%u, %ux%u%s, fmt %d, flags 0x%x) from %s -> 0x%08lx", count, asked_w, asked_h,
        (w != asked_w || h != asked_h) ? " -> game resolution" : "", fmt, flags, caller, hr);
    return hr;
}

// Release is vtable slot 2: drop our pointer when the game's last reference goes. No locks or allocation (any thread,
// maybe the loader lock); `self` is only compared. The swap chain and factory may share one Release (DXVK).
constexpr int kReleaseSlot = 2;
using Release_t = ULONG(STDMETHODCALLTYPE*)(IUnknown*);
Release_t o_SwapRelease = nullptr;
Release_t o_FactoryRelease = nullptr;
void* g_factory_release_addr = nullptr;  // set before the swap chain is hooked

// The flip chain kept for reuse: we hold one extra reference (see h_CreateSwapChain). Parked = the game let go of it.
std::atomic<IDXGISwapChain*> g_kept{nullptr};
std::atomic<bool> g_kept_parked{false};
KeptFlipKey g_kept_key;  // written before g_kept is set, render thread only

bool forget_swapchain(IUnknown* self) {
    IDXGISwapChain* sc = static_cast<IDXGISwapChain*>(self);
    if (!g_swapchain.compare_exchange_strong(sc, nullptr)) return false;
    g_flip = false;
    drop_proxy();
    return true;
}

void forget_released(IUnknown* self) {
    if (forget_swapchain(self)) LOG("dxgi: game released the swap chain; forgetting it");
    IDXGIFactory* f = static_cast<IDXGIFactory*>(self);
    if (g_factory.compare_exchange_strong(f, nullptr)) LOG("dxgi: game released the factory; forgetting it");
}

ULONG STDMETHODCALLTYPE h_SwapRelease(IUnknown* self) {
    const ULONG refs = o_SwapRelease(self);
    if (refs == 0) {
        forget_released(self);
    } else if (refs == 1 && self == g_kept.load() && !g_kept_parked.exchange(true)) {
        forget_swapchain(self);  // only our reference is left
        LOG("dxgi: game released the flip chain; kept for reuse");
    }
    return refs;
}

ULONG STDMETHODCALLTYPE h_FactoryRelease(IUnknown* self) {
    const ULONG refs = o_FactoryRelease(self);
    if (refs == 0) forget_released(self);
    return refs;
}

void hook_swapchain(IDXGISwapChain* sc) {
    if (g_swapchain_hooked.exchange(true)) return;
    g_last_present_tick = GetTickCount();
    create_and_enable(vtable_slot(sc, kSwapPresent), reinterpret_cast<void*>(&h_Present),
                      reinterpret_cast<void**>(&o_Present), "IDXGISwapChain::Present");
    create_and_enable(vtable_slot(sc, kSwapGetBuffer), reinterpret_cast<void*>(&h_GetBuffer),
                      reinterpret_cast<void**>(&o_GetBuffer), "IDXGISwapChain::GetBuffer");
    create_and_enable(vtable_slot(sc, kSwapResizeBuffers), reinterpret_cast<void*>(&h_ResizeBuffers),
                      reinterpret_cast<void**>(&o_ResizeBuffers), "IDXGISwapChain::ResizeBuffers");
    create_and_enable(vtable_slot(sc, kSwapSetFullscreenState), reinterpret_cast<void*>(&h_SetFullscreenState),
                      reinterpret_cast<void**>(&o_SetFullscreenState), "IDXGISwapChain::SetFullscreenState");
    create_and_enable(vtable_slot(sc, kSwapResizeTarget), reinterpret_cast<void*>(&h_ResizeTarget),
                      reinterpret_cast<void**>(&o_ResizeTarget), "IDXGISwapChain::ResizeTarget");
    void* release = vtable_slot(sc, kReleaseSlot);
    if (release == g_factory_release_addr) {
        LOG("dxgi: swap chain and factory share one Release; hooked once");
    } else {
        create_and_enable(release, reinterpret_cast<void*>(&h_SwapRelease), reinterpret_cast<void**>(&o_SwapRelease),
                          "IDXGISwapChain::Release");
    }
}

/// <summary>True when the factory's CreateSwapChain lives in the system dxgi.dll (not DXVK or another replacement).</summary>
bool is_system_dxgi(IDXGIFactory* factory) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(vtable_slot(factory, kFactoryCreateSwapChain)), &mod) || !mod) {
        return false;
    }
    wchar_t path[MAX_PATH] = {}, sys[MAX_PATH] = {};
    if (!GetModuleFileNameW(mod, path, MAX_PATH) || !GetSystemDirectoryW(sys, MAX_PATH)) return false;
    const size_t n = wcslen(sys);
    return _wcsnicmp(path, sys, n) == 0 && path[n] == L'\\' && _wcsicmp(path + n + 1, L"dxgi.dll") == 0;
}

/// <summary>Identity of a request, for comparison with the kept chain.</summary>
KeptFlipKey make_key(IDXGIFactory* factory, IUnknown* device, const DXGI_SWAP_CHAIN_DESC& d) {
    KeptFlipKey k;
    k.window = reinterpret_cast<uintptr_t>(d.OutputWindow);
    k.factory = reinterpret_cast<uintptr_t>(factory);
    IUnknown* id = nullptr;
    if (device && SUCCEEDED(device->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&id))) && id) {
        k.device = reinterpret_cast<uintptr_t>(id);
        id->Release();  // identity only; the chain keeps the device alive
    }
    k.width = d.BufferDesc.Width;
    k.height = d.BufferDesc.Height;
    k.format = static_cast<uint32_t>(d.BufferDesc.Format);
    k.buffer_count = d.BufferCount;
    k.flags = d.Flags;
    k.sample_count = d.SampleDesc.Count;
    k.sample_quality = d.SampleDesc.Quality;
    k.buffer_usage = d.BufferUsage;
    return k;
}

/// <summary>Lets go of our reference on the kept chain when it is parked, or when the request is for its window.</summary>
void release_kept(const DXGI_SWAP_CHAIN_DESC* desc, const char* reason) {
    IDXGISwapChain* k = g_kept.load();
    if (!k) return;
    const bool parked = g_kept_parked.load();
    if (!parked && !(desc && reinterpret_cast<uintptr_t>(desc->OutputWindow) == g_kept_key.window)) return;
    if (!g_kept.compare_exchange_strong(k, nullptr)) return;
    g_kept_parked = false;
    LOG("dxgi: released the kept flip chain (%s)", reason);
    if (o_SwapRelease) o_SwapRelease(k); else k->Release();  // not through our hook: not the game's Release
}

HRESULT STDMETHODCALLTYPE h_CreateSwapChain(IDXGIFactory* self, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
                                            IDXGISwapChain** out) {
    if (desc) {
        LOG("dxgi: CreateSwapChain %ux%u fmt=%d refresh=%u/%u msaa=%u buffers=%u windowed=%d flags=0x%x hwnd=%p device=%p",
            desc->BufferDesc.Width, desc->BufferDesc.Height, desc->BufferDesc.Format,
            desc->BufferDesc.RefreshRate.Numerator, desc->BufferDesc.RefreshRate.Denominator, desc->SampleDesc.Count,
            desc->BufferCount, desc->Windowed, desc->Flags, static_cast<void*>(desc->OutputWindow),
            static_cast<void*>(device));
        if (!desc->Windowed && config::borderless()) {
            LOG("dxgi: forcing Windowed=TRUE");
            desc->Windowed = TRUE;
        }
        RECT rc{};
        if (desc->OutputWindow && GetClientRect(desc->OutputWindow, &rc) &&
            (static_cast<UINT>(rc.right - rc.left) != desc->BufferDesc.Width ||
             static_cast<UINT>(rc.bottom - rc.top) != desc->BufferDesc.Height)) {
            LOG("dxgi: WARNING window client %ldx%ld differs from the game resolution; the image will be scaled",
                rc.right - rc.left, rc.bottom - rc.top);
        }
    }

    bool flip = false, reused = false;
    ID3D10Texture2D* proxy = nullptr;
    HRESULT hr = E_FAIL;
    KeptFlipKey key;
    bool can_reuse = false;
    if (desc && desc->OutputWindow && out) {
        key = make_key(self, device, *desc);
        can_reuse = g_kept_parked.load() && g_kept.load() && kept_flip_matches(g_kept_key, key);
    }
    if (!can_reuse) release_kept(desc, "another request");
    if (desc && config::borderless() && desc->OutputWindow && is_system_dxgi(self)) {
        FlipCandidate c;
        c.format = static_cast<uint32_t>(desc->BufferDesc.Format);
        c.sample_count = desc->SampleDesc.Count;
        c.buffer_count = desc->BufferCount;
        c.flags = desc->Flags;
        c.swap_effect = static_cast<uint32_t>(desc->SwapEffect);
        FlipPlan plan = flip_plan(c);
        if (plan == FlipPlan::FlipMsaaProxy) {
            ID3D10Device* d3d10 = nullptr;
            if (desc->OutputWindow == game_window() && device &&
                SUCCEEDED(device->QueryInterface(__uuidof(ID3D10Device), reinterpret_cast<void**>(&d3d10))) && d3d10) {
                g_proxy_samples = desc->SampleDesc;
                g_proxy_bind = D3D10_BIND_RENDER_TARGET;
                if (desc->BufferUsage & DXGI_USAGE_SHADER_INPUT) g_proxy_bind |= D3D10_BIND_SHADER_RESOURCE;
                proxy = create_proxy(d3d10, desc->BufferDesc.Width, desc->BufferDesc.Height, desc->BufferDesc.Format);
                d3d10->Release();
            } else {
                LOG("dxgi: MSAA proxy needs the game's window and a D3D10 device");
            }
            if (!proxy) plan = FlipPlan::None;
        }
        if (plan != FlipPlan::None) {
            const DXGI_SWAP_CHAIN_DESC original = *desc;
            if (can_reuse) {
                IDXGISwapChain* k = g_kept.load();
                k->AddRef();
                g_kept_parked = false;
                *out = k;
                hr = S_OK;
                flip = reused = true;
                LOG("dxgi: CreateSwapChain reuses the kept flip chain");
            } else {
                release_kept(desc, "request differs");
                for (const DXGI_SWAP_EFFECT effect : {DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL}) {
                    *desc = original;
                    desc->SwapEffect = effect;
                    if (proxy) desc->SampleDesc = {1, 0};
                    hr = o_CreateSwapChain(self, device, desc, out);
                    LOG("dxgi: Borderless flip model %s -> 0x%08lx",
                        effect == DXGI_SWAP_EFFECT_FLIP_DISCARD ? "FLIP_DISCARD" : "FLIP_SEQUENTIAL", hr);
                    if (SUCCEEDED(hr)) {
                        flip = true;
                        break;
                    }
                }
            }
            if (!flip) {
                *desc = original;
                if (proxy) proxy->Release();
                proxy = nullptr;
            } else {
                g_flip_window = desc->OutputWindow;
                if (proxy) desc->SampleDesc = original.SampleDesc;
            }
        } else {
            LOG("dxgi: Borderless keeps the blt model (fmt=%d msaa=%u buffers=%u flags=0x%x effect=%d)",
                desc->BufferDesc.Format, desc->SampleDesc.Count, desc->BufferCount, desc->Flags, desc->SwapEffect);
        }
    }
    if (!flip) {
        release_kept(desc, "no flip chain for this request");
        if (desc && config::borderless() && desc->OutputWindow && desc->OutputWindow == g_flip_window) {
            LOG("dxgi: WARNING a blt swap chain on a window that had a flip chain: the picture may freeze. "
                "Likely cause: another program hooked into the game (OBS Game Capture, an overlay) holds the old "
                "swap chain; OBS Window Capture or Fullscreen avoids it");
        }
        hr = o_CreateSwapChain(self, device, desc, out);
    }
    LOG("dxgi: CreateSwapChain -> 0x%08lx%s%s", hr, flip ? " (flip model)" : "", proxy ? " with an MSAA proxy" : "");
    if (SUCCEEDED(hr) && out && *out && desc && desc->OutputWindow == game_window()) {
        drop_proxy();
        g_proxy = proxy;
        proxy = nullptr;
        g_proxy_resolved_logged = false;
        g_flip = flip;
        g_swapchain = *out;
        g_game_buffer_w = desc->BufferDesc.Width;  // the game's resolution
        g_game_buffer_h = desc->BufferDesc.Height;
        g_factory = self;  // the game keeps its factory alive with the swap chain
        g_output_window = desc->OutputWindow;
        g_have_target_mode = false;
        if (flip && !reused && !g_kept.load()) {
            (*out)->AddRef();  // our reference: the chain outlives the game's last Release, see h_SwapRelease
            g_kept_key = key;
            g_kept_parked = false;
            g_kept = *out;
        }
        hook_swapchain(*out);
        if (config::borderless()) set_alt_enter_handling(true);
    }
    if (proxy) proxy->Release();  // chain not tracked
    return hr;
}

void hook_factory(IUnknown* obj) {
    if (g_factory_hooked.load()) return;
    IDXGIFactory* factory = nullptr;
    if (FAILED(obj->QueryInterface(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory)))) return;
    if (!g_factory_hooked.exchange(true)) {
        create_and_enable(vtable_slot(factory, kFactoryCreateSwapChain), reinterpret_cast<void*>(&h_CreateSwapChain),
                          reinterpret_cast<void**>(&o_CreateSwapChain), "IDXGIFactory::CreateSwapChain");
        void* release = vtable_slot(factory, kReleaseSlot);
        if (create_and_enable(release, reinterpret_cast<void*>(&h_FactoryRelease),
                              reinterpret_cast<void**>(&o_FactoryRelease), "IDXGIFactory::Release")) {
            g_factory_release_addr = release;
        }
    }
    factory->Release();
}

HRESULT WINAPI h_CreateDXGIFactory(REFIID riid, void** out) {
    HRESULT hr = o_CreateDXGIFactory(riid, out);
    LOG("dxgi: CreateDXGIFactory -> 0x%08lx", hr);
    if (SUCCEEDED(hr) && out && *out) hook_factory(static_cast<IUnknown*>(*out));
    return hr;
}

}  // namespace

bool dxgi_is_exclusive() {
    BOOL exclusive = FALSE;
    if (IDXGISwapChain* sc = g_swapchain.load()) sc->GetFullscreenState(&exclusive, nullptr);
    return exclusive != FALSE;
}

void dxgi_apply_display_mode() {
    const bool borderless = config::borderless();
    input_apply_settings();  // Windows key follows the display mode; mouse follows its setting
    IDXGISwapChain* sc = g_swapchain.load();
    if (!sc || !o_SetFullscreenState || !o_ResizeTarget) {
        LOG("dxgi: live switch skipped: no swap chain yet");
        return;
    }
    BOOL exclusive = FALSE;
    sc->GetFullscreenState(&exclusive, nullptr);
    RECT target{};
    const bool move = window_needs_move(&target);
    LOG("dxgi: live switch to %s%s (exclusive now: %d, game fullscreen flag: %d)", borderless ? "Borderless" : "Fullscreen",
        move ? " on another Screen" : "", exclusive, g_game_wants_fullscreen);

    HWND hwnd = g_output_window;
    // Exclusive mode is tied to a monitor: leave it before moving, or when going borderless.
    if (exclusive && (borderless || move)) {
        LOG("dxgi: SetFullscreenState(FALSE) -> 0x%08lx", o_SetFullscreenState(sc, FALSE, nullptr));
        exclusive = FALSE;
    }
    if (move) {
        // Our SetWindowPos hook only rewrites the exe's own calls, so this one goes through as is.
        SetWindowPos(hwnd, borderless ? HWND_NOTOPMOST : HWND_TOPMOST, target.left, target.top,
                     target.right - target.left, target.bottom - target.top, SWP_NOACTIVATE | SWP_FRAMECHANGED);
        LOG("dxgi: moved the game window to (%ld,%ld)-(%ld,%ld)", target.left, target.top, target.right, target.bottom);
    }
    static bool blt_noted = false, flip_noted = false;
    if (borderless && !g_flip.load() && !blt_noted) {
        blt_noted = true;
        LOG("dxgi: Borderless applies its flip model when the game next creates its swap chain (blt chain kept)");
    }
    if (!borderless && g_flip.load() && !flip_noted) {
        flip_noted = true;
        LOG("dxgi: Fullscreen applies when the game next creates its swap chain (flip chain kept windowed)");
    }
    if (borderless) {
        set_alt_enter_handling(true);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }

    // Fullscreen: only enter exclusive mode if the game itself runs fullscreen (its stock state).
    set_alt_enter_handling(g_flip.load());  // DXGI's own Alt+Enter would take a flip chain exclusive
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    if (!g_game_wants_fullscreen || exclusive || g_flip.load()) return;
    // Same sequence as the game's _DoFullScreen. ResizeBuffers is left out: the game still holds its
    // back-buffer view, and the buffers already match the mode.
    DXGI_MODE_DESC mode = g_target_mode;
    if (move) {
        // On another Screen the game's own mode may not exist (e.g. 2560x1440 on a 1080p monitor):
        // use that monitor's size; DXGI scales the back buffer to it.
        mode.Width = static_cast<UINT>(target.right - target.left);
        mode.Height = static_cast<UINT>(target.bottom - target.top);
        mode.RefreshRate = {0, 0};
    }
    if (g_have_target_mode) o_ResizeTarget(sc, &mode);
    HRESULT hr = o_SetFullscreenState(sc, TRUE, nullptr);
    LOG("dxgi: SetFullscreenState(TRUE) -> 0x%08lx", hr);
    if (SUCCEEDED(hr) && g_have_target_mode) {
        mode.RefreshRate.Numerator = 0;
        mode.RefreshRate.Denominator = 0;
        o_ResizeTarget(sc, &mode);
    }
}

void dxgi_on_modules_loaded() {
    if (g_dxgi_hooked.load()) return;
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi) return;

    AcquireSRWLockExclusive(&g_install_lock);
    if (!g_dxgi_hooked.load()) {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(dxgi, path, MAX_PATH);
        LOG("dxgi: dxgi.dll loaded from %ls", path);
        void* target = reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory"));
        if (target) {
            create_and_enable(target, reinterpret_cast<void*>(&h_CreateDXGIFactory),
                              reinterpret_cast<void**>(&o_CreateDXGIFactory), "CreateDXGIFactory");
        }
        g_dxgi_hooked = true;
    }
    ReleaseSRWLockExclusive(&g_install_lock);
}

long dxgi_last_present_result() { return g_last_present_result.load(std::memory_order_relaxed); }

}  // namespace LazyWorks::SF2Patch::hooks
