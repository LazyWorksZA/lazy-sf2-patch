#pragma once
// The game's shared Options.ini (the OPT service) from the mod's side: one place for the exe's RVAs.
// See lazy-sf2-recon: recon-notes §28 (OPT service, exe ini helpers).
#include <windows.h>

namespace LazyWorks::SF2Patch::hooks::opt {

inline constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;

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
