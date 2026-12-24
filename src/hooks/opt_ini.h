#pragma once
// The game's shared Options.ini (the OPT service) from the mod's side: one place for the exe's RVAs.
// See lazy-sf2-recon: recon-notes §28 (OPT service, exe ini helpers).
#include <windows.h>

namespace LazyWorks::SF2Patch::hooks::opt {

inline constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
inline constexpr DWORD kOptObjectRva = 0x3ce28;  // the OPT service object (shared Options.ini)
inline constexpr DWORD kOptVtableRva = 0x31c1c;
inline constexpr DWORD kOptSaveRva = 0x7270;     // OPT slot 4: Release and write the file, thiscall(ini** p), callee pops 4

/// <summary>GetString on an ini object the game handed out: the value as text ("" when the key is missing).</summary>
void ini_get(void* ini, const wchar_t* section, const wchar_t* key, wchar_t* out, size_t n);

/// <summary>SetString on an ini object the game handed out (text only: a number the game reads as one needs ini_set_int).</summary>
bool ini_set(void* ini, const wchar_t* section, const wchar_t* key, const wchar_t* value);

/// <summary>GetInt on an ini object the game handed out: the value as a number (def when the key is missing). An entry's text and number are
/// separate, and the last kind of access decides which one the game saves: use one kind per key. See lazy-sf2-recon: recon-notes §47.6.</summary>
int ini_get_int(void* ini, const wchar_t* section, const wchar_t* key, int def);

/// <summary>SetInt on an ini object the game handed out; the key is added when it is missing.</summary>
bool ini_set_int(void* ini, const wchar_t* section, const wchar_t* key, int value);

/// <summary>One acquired reference to the Options.ini tree. The destructor releases it without writing the file (OPT slot 3);
/// save_on_close() makes it use the saving release (slot 4) instead. Menu thread only.</summary>
class Tree {
public:
    Tree();
    ~Tree();
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;
    /// <summary>False when the OPT service is not usable (other exe build, object not as analysed, nothing loaded).</summary>
    bool ok() const { return ini_ != nullptr; }
    /// <summary>The acquired ini object, valid while this lives.</summary>
    void* ini() const { return ini_; }
    /// <summary>The value as text ("" when the key is missing).</summary>
    void get(const wchar_t* section, const wchar_t* key, wchar_t* out, size_t n);
    bool set(const wchar_t* section, const wchar_t* key, const wchar_t* value);
    void save_on_close() { save_ = true; }

private:
    void* opt_ = nullptr;
    void* ini_ = nullptr;
    bool save_ = false;
};

}  // namespace LazyWorks::SF2Patch::hooks::opt
