// The netcode DLL's body, apart from its exports (netdll_main.cpp): the module-load notification with its handlers, the lobby archive,
// the lifecycle steps and, behind enable_multiplayer(), the multiplayer group. The exports call core_init and core_exit; the test DLL
// (tests/netdll_mp_test_dll.cpp) calls the same ones, so the tests run the DLL's real init and exit.
// Every export and every detour holds a HookGuard; core_init holds none while the unloader's init runs.
// See lazy-sf2-recon: issues/netcode-dll/05-split.md (sections 4 and 12), kb/file-lookup.md.
#include <windows.h>

#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/mp_lifecycle.h"
#include "log.h"
#include "net/module_thread.h"
#include "netdll_core.h"
#include "netdll_internal.h"
#include "netdll_logic.h"
#include "netdll_menucode.h"
#include "netdll_modules.h"
#include "netdll_trial.h"
#include "netdll_unload.h"

namespace nd = LazyWorks::SF2Patch::netdll;

namespace {
constexpr int kCatPriority = 2;  // 2 puts the archive in front of the game's own (kb/file-lookup.md)
constexpr int kFmgAddCatSlot = 2, kFmgRemoveCatSlot = 3;

/// <summary>The game's service registry (thiscall virtuals in the exe's slot order); only Get is used here.</summary>
struct ISystem {
    virtual int Register(const wchar_t* tag, void* obj, HMODULE owner) = 0;
    virtual int Unregister(const wchar_t* tag) = 0;
    virtual int Get(const wchar_t* tag, void** out) = 0;
    virtual int Release(const wchar_t* tag, void** pp) = 0;
};

using AddCat_t = int(__fastcall*)(void* fmg, void* edx, const wchar_t* path, int prio);
using RemoveCat_t = void(__fastcall*)(void* fmg, void* edx, const wchar_t* path);

// ntdll's module-load notification (not in windows.h). The callback runs on the loading thread under the loader lock.
struct NtUnicodeString {
    USHORT Length, MaximumLength;
    PWSTR Buffer;
};
struct LoadedNotification {
    ULONG Flags;
    const NtUnicodeString* FullDllName;
    const NtUnicodeString* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};
constexpr ULONG kReasonLoaded = 1;
using NotifyFn = VOID(CALLBACK*)(ULONG, const LoadedNotification*, PVOID);
using LdrRegister_t = LONG(NTAPI*)(ULONG, NotifyFn, PVOID, PVOID*);
using LdrUnregister_t = LONG(NTAPI*)(PVOID);

ISystem* g_system = nullptr;
std::wstring g_cat;
bool g_cat_mounted = false;
bool g_multiplayer = false;  // enable_multiplayer() ran in this visit

nd::ModuleHandlers g_handlers;
std::mutex g_handler_mutex;  // handlers run one at a time: the notification thread and the scan on the game thread
void* g_cookie = nullptr;

void* fmg_method(void* fmg, int slot) { return (*static_cast<void***>(fmg))[slot]; }

/// <summary>The file manager call, alone in a function so the exception handler holds no C++ objects.</summary>
bool call_cat(void* fmg, int slot, const wchar_t* path) {
    __try {
        if (slot == kFmgAddCatSlot) reinterpret_cast<AddCat_t>(fmg_method(fmg, slot))(fmg, nullptr, path, kCatPriority);
        else reinterpret_cast<RemoveCat_t>(fmg_method(fmg, slot))(fmg, nullptr, path);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* file_manager() {
    void* fmg = nullptr;
    if (g_system) g_system->Get(L"FMG", &fmg);
    return fmg;
}

void mount_lobby_cat() {
    using namespace LazyWorks::SF2Patch;
    wchar_t exe[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) >= MAX_PATH) return;
    g_cat = netdll::lobby_cat_path_for_exe(exe);
    if (g_cat.empty()) return;
    if (GetFileAttributesW(g_cat.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG("%s", netdll::cat_line(netdll::CatEvent::Missing, g_cat).c_str());
        return;
    }
    void* fmg = file_manager();
    g_cat_mounted = fmg && call_cat(fmg, kFmgAddCatSlot, g_cat.c_str());
    LOG("%s", netdll::cat_line(g_cat_mounted ? netdll::CatEvent::Mounted : netdll::CatEvent::Failed, g_cat).c_str());
}

void unmount_lobby_cat() {
    using namespace LazyWorks::SF2Patch;
    if (!g_cat_mounted) return;
    g_cat_mounted = false;
    void* fmg = file_manager();
    if (fmg && call_cat(fmg, kFmgRemoveCatSlot, g_cat.c_str())) LOG("%s", netdll::cat_line(netdll::CatEvent::Removed, g_cat).c_str());
}

/// <summary>The handler of every listed game module: one log line per load.</summary>
void add_log_handlers() {
    using namespace LazyWorks::SF2Patch;
    for (const wchar_t* name : nd::kGameModules) {
        const std::wstring n = name;
        g_handlers.add(n, [n](HMODULE base) { LOG("%s", nd::module_loaded_line(n, base).c_str()); });
    }
    nd::trial::register_trial(g_handlers, nd::hook_table(), nd::g_counter);
}

bool handled_name(const std::wstring& name) {
    return nd::is_game_module(name);
}

void CALLBACK on_notification(ULONG reason, const LoadedNotification* data, PVOID) {
    nd::HookGuard guard(nd::g_counter);
    if (guard.closing() || reason != kReasonLoaded || !data || !data->BaseDllName || !data->BaseDllName->Buffer) return;
    try {
        const std::wstring name(data->BaseDllName->Buffer, data->BaseDllName->Length / sizeof(wchar_t));
        if (!handled_name(name)) return;  // most loads are not ours: leave before taking the lock
        std::lock_guard<std::mutex> lock(g_handler_mutex);
        g_handlers.on_loaded(name, static_cast<HMODULE>(data->DllBase));
    } catch (...) {
    }
}

/// <summary>Registers the notification once per visit; without ntdll's function the DLL goes on without it.</summary>
void register_notification() {
    using namespace LazyWorks::SF2Patch;
    if (g_cookie || nd::g_counter.closing()) return;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto reg = ntdll ? reinterpret_cast<LdrRegister_t>(GetProcAddress(ntdll, "LdrRegisterDllNotification")) : nullptr;
    if (!reg) {
        LOG("netdll: LdrRegisterDllNotification is missing; modules loaded later are not seen");
        return;
    }
    PVOID cookie = nullptr;
    const LONG status = reg(0, &on_notification, nullptr, &cookie);
    if (status < 0) {
        LOG("netdll: LdrRegisterDllNotification failed (status 0x%08lx); modules loaded later are not seen", static_cast<unsigned long>(status));
        return;
    }
    g_cookie = cookie;
    LOG("netdll: module notification registered");
}

void unregister_notification() {
    using namespace LazyWorks::SF2Patch;
    if (!g_cookie) return;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto unreg = ntdll ? reinterpret_cast<LdrUnregister_t>(GetProcAddress(ntdll, "LdrUnregisterDllNotification")) : nullptr;
    if (unreg) unreg(g_cookie);
    g_cookie = nullptr;
    LOG("netdll: module notification removed");
}

/// <summary>The modules that are loaded already (MenuSystem and the like): the same handlers, once. Looked up before the lock is taken.</summary>
void scan_loaded_modules() {
    std::vector<std::pair<std::wstring, const void*>> loaded;
    for (const wchar_t* name : nd::kGameModules)
        if (const void* b = GetModuleHandleW(name)) loaded.emplace_back(nd::module_file_lower(name), b);
    std::lock_guard<std::mutex> lock(g_handler_mutex);
    g_handlers.scan([&](const std::wstring& n) -> const void* {
        for (const auto& l : loaded)
            if (l.first == n) return l.second;
        return nullptr;
    });
}

nd::UnloadSteps make_steps() {
    nd::UnloadSteps s;
    s.close_session = [] {
        LazyWorks::SF2Patch::hooks::mp_end();  // the one function that ends multiplayer: session, screens, callbacks, objects
        nd::release_enet_winmm();              // the system winmm.dll of ENet's clock; no ENet thread is left
    };
    s.wait_workers = [] { LazyWorks::SF2Patch::module_thread::wait_idle(3000); };
    s.unregister_notification = [] { unregister_notification(); };
    s.unmount_cat = [] {
        unmount_lobby_cat();
        g_system = nullptr;
    };
    return s;
}
}  // namespace

namespace LazyWorks::SF2Patch::netdll {

/// <summary>Everything multiplayer needs in this DLL, behind one call: its module handlers, the world switches, the lobby's menu code and popups.</summary>
void enable_multiplayer() {
    for (const wchar_t* name : kGameModules) g_handlers.add(name, [](HMODULE) { hooks::mp_on_modules_loaded(); });
    hooks::mp_begin();
    LobbyMenuCode lobby;
    lobby.init = &hooks::lobby_init_menu_code;
    lobby.exit = &hooks::lobby_exit_menu_code;
    lobby.install_popups = &hooks::install_lobby_popups;
    set_lobby_menu_code(lobby);
    g_multiplayer = true;
    LOG("netdll: multiplayer is on");
}

bool multiplayer_enabled() { return g_multiplayer; }

bool core_init(void* system, bool multiplayer) {
    unloader().set_steps(make_steps());
    return run_init_export(unloader(), g_counter, [&] {
        g_system = static_cast<ISystem*>(system);
        g_handlers.clear();
        add_log_handlers();
        if (multiplayer) enable_multiplayer();
        register_notification();
        scan_loaded_modules();
        mount_lobby_cat();
        install_menu_popups();  // the lobby's popups, when multiplayer is on
    });
}

void core_exit() {
    run_guarded_export(g_counter, [] {
        LOG("%s", event_line(Event::ExitDLL));
        unloader().exit_dll(g_multiplayer);  // multiplayer on: its end runs first (make_steps), whether or not a session is open
        g_multiplayer = false;
    });
}

int core_session_live() {
    int live = 0;
    run_guarded_export(g_counter, [&] { live = hooks::net_session_active() ? 1 : 0; });
    return live;
}

}  // namespace LazyWorks::SF2Patch::netdll
