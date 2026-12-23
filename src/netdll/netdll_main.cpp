// Netcode DLL, loaded through [System] NetworkLayerDLL when the player presses Multiplayer, unloaded when the main menu is set up.
// It holds no multiplayer code yet: the lifecycle (netdll_unload.h), the module-load notification with log-only handlers, one
// trial hook (netdll_trial.h) and the lobby archive (Menu\LazySF2PatchLobby.cat), mounted through the game's file manager.
// Every export and every detour holds a HookGuard; InitDLL holds none while init_dll() runs.
// See lazy-sf2-recon: issues/netcode-dll/05-split.md (sections 4 and 12), kb/file-lookup.md.
#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "hooks/hook_util.h"
#include "log.h"
#include "netdll_logic.h"
#include "netdll_modules.h"
#include "netdll_trial.h"
#include "netdll_unload.h"

namespace nd = LazyWorks::SF2Patch::netdll;

namespace {
constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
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

nd::HookCounter g_counter;
nd::HookTable g_hooks(nd::minhook_backend(), [](const std::wstring& m) { return nd::loaded_base_of(m); });
void anchor() {}
nd::Unloader g_unloader(g_hooks, g_counter, reinterpret_cast<const void*>(&anchor));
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
bool disabled_by_env() {
    wchar_t v[8] = {};
    return GetEnvironmentVariableW(L"LAZYSF2_DISABLE", v, 8) > 0 && v[0] == L'1';
}

/// <summary>The handler of every listed game module: one log line per load.</summary>
void add_log_handlers() {
    using namespace LazyWorks::SF2Patch;
    for (const wchar_t* name : nd::kGameModules) {
        const std::wstring n = name;
        g_handlers.add(n, [n](HMODULE base) { LOG("%s", nd::module_loaded_line(n, base).c_str()); });
    }
    nd::trial::register_trial(g_handlers, g_hooks, g_counter);
}

bool handled_name(const std::wstring& name) {
    return nd::is_game_module(name) || nd::module_file_lower(name) == nd::module_file_lower(nd::trial::kModule);
}

void CALLBACK on_notification(ULONG reason, const LoadedNotification* data, PVOID) {
    nd::HookGuard guard(g_counter);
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
    if (g_cookie || g_counter.closing()) return;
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
    if (const void* b = GetModuleHandleW(nd::trial::kModule)) loaded.emplace_back(nd::module_file_lower(nd::trial::kModule), b);
    std::lock_guard<std::mutex> lock(g_handler_mutex);
    g_handlers.scan([&](const std::wstring& n) -> const void* {
        for (const auto& l : loaded)
            if (l.first == n) return l.second;
        return nullptr;
    });
}

/// <summary>One stack trace per process, as module+offset lines, to confirm which game frames ExitDLL runs under.</summary>
void log_exit_stack_once() {
    using namespace LazyWorks::SF2Patch;
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    void* frames[40] = {};
    const USHORT n = CaptureStackBackTrace(0, 40, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE m = nullptr;
        std::string name;
        unsigned rva = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(frames[i]));
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(frames[i]), &m) && m) {
            wchar_t path[MAX_PATH] = {};
            if (GetModuleFileNameW(m, path, MAX_PATH) > 0) name = nd::ascii_only(nd::module_file_lower(path));
            rva = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(frames[i]) - reinterpret_cast<std::uintptr_t>(m));
        }
        LOG("%s", nd::stack_frame_line(i, name, rva).c_str());
    }
}

nd::UnloadSteps make_steps() {
    nd::UnloadSteps s;
    s.unregister_notification = [] { unregister_notification(); };
    s.unmount_cat = [] {
        unmount_lobby_cat();
        g_system = nullptr;
    };
    return s;
}
}  // namespace

extern "C" __declspec(dllexport) void __cdecl InitDLL(HMODULE, void* system) {
    using namespace LazyWorks::SF2Patch;
    LOG("%s", netdll::event_line(netdll::Event::InitDLL));
    if (disabled_by_env()) {
        LOG("netdll: LAZYSF2_DISABLE=1: nothing is hooked, nothing is mounted");
        return;
    }
    if (!hooks::is_expected_build(GetModuleHandleW(nullptr), kExeTimestamp, kExeImageSize, "netdll")) return;
    g_unloader.set_steps(make_steps());
    netdll::run_init_export(g_unloader, g_counter, [&] {
        g_system = static_cast<ISystem*>(system);
        g_handlers.clear();
        add_log_handlers();
        register_notification();
        scan_loaded_modules();
        mount_lobby_cat();
    });
}

extern "C" __declspec(dllexport) void __cdecl ExitDLL() {
    using namespace LazyWorks::SF2Patch;
    netdll::run_guarded_export(g_counter, [] {
        LOG("%s", netdll::event_line(netdll::Event::ExitDLL));
        if (g_unloader.phase() == netdll::Phase::Running) log_exit_stack_once();
        g_unloader.exit_dll(false);  // no session exists in this DLL yet
    });
}

/// <summary>Asked by winmm.dll's focus code (step 15): is a multiplayer session live? Not yet: the DLL has none.</summary>
extern "C" __declspec(dllexport) int __cdecl LazySF2NetSessionLive() {
    int live = 0;
    LazyWorks::SF2Patch::netdll::run_guarded_export(g_counter, [&] { live = 0; });
    return live;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    namespace log = LazyWorks::SF2Patch::log;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        log::open();  // the shared lazysf2.log: appends to winmm's, or makes it when winmm is not there
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved) {
            g_unloader.note_process_exit();  // the process is ending: no log line, no wait, no game call
        } else {
            LOG("%s", LazyWorks::SF2Patch::netdll::event_line(LazyWorks::SF2Patch::netdll::Event::Unload));
            log::close();
        }
    }
    return TRUE;
}
