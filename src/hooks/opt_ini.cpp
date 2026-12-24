#include "hooks/opt_ini.h"

#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks::opt {
namespace {

constexpr DWORD kIniGetStringRva = 0x11d20;  // ini GetString(section, key, default, out, size, mode)
constexpr DWORD kIniSetStringRva = 0x117d0;  // ini SetString(section, key, value)
constexpr DWORD kIniGetIntRva = 0x11c20;     // ini GetInt(section, key, default)
constexpr DWORD kIniSetIntRva = 0x11570;     // ini SetInt(section, key, value)
constexpr int kOptAcquire = 0x08 / 4;        // bool Acquire(ini** out)
constexpr int kOptRelease = 0x0c / 4;        // void Release(ini** p)
constexpr int kOptReleaseSave = 0x10 / 4;    // int Release(ini** p), writing Options.ini first

using Acquire_t = int(__fastcall*)(void* opt, void* edx, void** out);
using Release_t = void(__fastcall*)(void* opt, void* edx, void** p);
using IniGetString_t = void(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key,
                                         const wchar_t* def, wchar_t* out, size_t n, int mode);
using IniSetString_t = int(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key,
                                        const wchar_t* value);

using IniGetInt_t = int(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key, int def);
using IniSetInt_t = int(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key, int value);

/// <summary>The OPT service object if the exe is the expected build and the object is as analysed, else nullptr.</summary>
void* opt_object() {
    static int state = 0;  // 0 = unchecked, 1 = ok, -1 = not usable
    HMODULE exe = GetModuleHandleW(nullptr);
    if (state == 0) {
        state = is_expected_build(exe, kExeTimestamp, kExeImageSize, "StrikeFighters2.exe") ? 1 : -1;
        if (state == 1 && *static_cast<void**>(at_rva(exe, kOptObjectRva)) != at_rva(exe, kOptVtableRva)) {
            LOG("lobby: Options.ini service not as expected; lobby options and host difficulty are off");
            state = -1;
        }
    }
    return state == 1 ? at_rva(exe, kOptObjectRva) : nullptr;
}

}  // namespace

Tree::Tree() {
    opt_ = opt_object();
    if (!opt_) return;
    void* ini = nullptr;
    if (reinterpret_cast<Acquire_t>(vtable_slot(opt_, kOptAcquire))(opt_, nullptr, &ini) && ini) ini_ = ini;
}

Tree::~Tree() {
    if (!ini_) return;
    const int slot = save_ ? kOptReleaseSave : kOptRelease;
    reinterpret_cast<Release_t>(vtable_slot(opt_, slot))(opt_, nullptr, &ini_);
}

void ini_get(void* ini, const wchar_t* section, const wchar_t* key, wchar_t* out, size_t n) {
    out[0] = L'\0';
    if (!ini) return;
    reinterpret_cast<IniGetString_t>(at_rva(GetModuleHandleW(nullptr), kIniGetStringRva))(ini, nullptr, section, key, L"", out, n, 0);
}

void Tree::get(const wchar_t* section, const wchar_t* key, wchar_t* out, size_t n) { ini_get(ini_, section, key, out, n); }

bool ini_set(void* ini, const wchar_t* section, const wchar_t* key, const wchar_t* value) {
    if (!ini) return false;
    return reinterpret_cast<IniSetString_t>(at_rva(GetModuleHandleW(nullptr), kIniSetStringRva))(ini, nullptr, section, key, value) != 0;
}

int ini_get_int(void* ini, const wchar_t* section, const wchar_t* key, int def) {
    if (!ini) return def;
    return reinterpret_cast<IniGetInt_t>(at_rva(GetModuleHandleW(nullptr), kIniGetIntRva))(ini, nullptr, section, key, def);
}

bool ini_set_int(void* ini, const wchar_t* section, const wchar_t* key, int value) {
    if (!ini) return false;
    return reinterpret_cast<IniSetInt_t>(at_rva(GetModuleHandleW(nullptr), kIniSetIntRva))(ini, nullptr, section, key, value) != 0;
}

bool Tree::set(const wchar_t* section, const wchar_t* key, const wchar_t* value) {
    return ini_set(ini_, section, key, value);
}

}  // namespace LazyWorks::SF2Patch::hooks::opt
