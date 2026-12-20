// Netcode DLL (ticket 01 spike): loaded through [System] NetworkLayerDLL. Registers no service and hooks nothing; it logs its
// lifecycle and mounts the lobby archive (Menu\LazySF2PatchLobby.cat) through the game's file manager.
// See lazy-sf2-recon: issues/netcode-dll/spec.md (our own archive), kb/file-lookup.md.
#include <windows.h>

#include <string>

#include "hooks/hook_util.h"
#include "netdll_logic.h"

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

ISystem* g_system = nullptr;
std::wstring g_cat;
bool g_cat_mounted = false;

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
}  // namespace

extern "C" __declspec(dllexport) void __cdecl InitDLL(HMODULE, void* system) {
    using namespace LazyWorks::SF2Patch;
    LOG("%s", netdll::event_line(netdll::Event::InitDLL));
    if (!hooks::is_expected_build(GetModuleHandleW(nullptr), kExeTimestamp, kExeImageSize, "netdll")) return;
    g_system = static_cast<ISystem*>(system);
    mount_lobby_cat();
}

extern "C" __declspec(dllexport) void __cdecl ExitDLL() {
    using namespace LazyWorks::SF2Patch;
    LOG("%s", netdll::event_line(netdll::Event::ExitDLL));
    unmount_lobby_cat();
    g_system = nullptr;
}

BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH) {
        LOG("%s", LazyWorks::SF2Patch::netdll::event_line(LazyWorks::SF2Patch::netdll::Event::Unload));
    }
    return TRUE;
}
