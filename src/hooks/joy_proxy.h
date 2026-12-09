// A DirectInput joystick stand-in: the game's device object for one slot, backed by a real device or by a neutral one.
#pragma once

#include <windows.h>

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <atomic>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "hooks/device_slots.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// The IDirectInputDevice8W the game holds for one joystick slot. It records the game's setup calls so a real device can
/// be attached (or detached) at any time; without one it reads neutral. Game-facing calls never fail. The game calls take
/// a shared lock, attach and detach an exclusive one.
/// </summary>
class JoyProxy final : public IDirectInputDevice8W {
public:
    /// <summary>Makes a proxy with reference count 1. slot is 0-based for the slot GUID.</summary>
    static JoyProxy* create(int slot, const std::wstring& product, const std::wstring& name, const GUID& product_guid,
                            DWORD dev_type, devslots::Shape shape);

    /// <summary>Takes a reference to real, replays the recorded setup onto it outside the lock, then swaps it in.</summary>
    void attach(IDirectInputDevice8W* real);
    /// <summary>Releases the real device; the proxy reads neutral again.</summary>
    void detach();
    bool attached() const;

    STDMETHOD(QueryInterface)(REFIID riid, LPVOID* out) override;
    STDMETHOD_(ULONG, AddRef)() override;
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD(GetCapabilities)(LPDIDEVCAPS caps) override;
    STDMETHOD(EnumObjects)(LPDIENUMDEVICEOBJECTSCALLBACKW cb, LPVOID ref, DWORD flags) override;
    STDMETHOD(GetProperty)(REFGUID prop, LPDIPROPHEADER hdr) override;
    STDMETHOD(SetProperty)(REFGUID prop, LPCDIPROPHEADER hdr) override;
    STDMETHOD(Acquire)() override;
    STDMETHOD(Unacquire)() override;
    STDMETHOD(GetDeviceState)(DWORD cb, LPVOID data) override;
    STDMETHOD(GetDeviceData)(DWORD cb, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) override;
    STDMETHOD(SetDataFormat)(LPCDIDATAFORMAT fmt) override;
    STDMETHOD(SetEventNotification)(HANDLE ev) override;
    STDMETHOD(SetCooperativeLevel)(HWND hwnd, DWORD flags) override;
    STDMETHOD(GetObjectInfo)(LPDIDEVICEOBJECTINSTANCEW obj, DWORD where, DWORD how) override;
    STDMETHOD(GetDeviceInfo)(LPDIDEVICEINSTANCEW info) override;
    STDMETHOD(RunControlPanel)(HWND owner, DWORD flags) override;
    STDMETHOD(Initialize)(HINSTANCE inst, DWORD version, REFGUID guid) override;
    STDMETHOD(CreateEffect)(REFGUID guid, LPCDIEFFECT eff, LPDIRECTINPUTEFFECT* out, LPUNKNOWN outer) override;
    STDMETHOD(EnumEffects)(LPDIENUMEFFECTSCALLBACKW cb, LPVOID ref, DWORD type) override;
    STDMETHOD(GetEffectInfo)(LPDIEFFECTINFOW info, REFGUID guid) override;
    STDMETHOD(GetForceFeedbackState)(LPDWORD state) override;
    STDMETHOD(SendForceFeedbackCommand)(DWORD cmd) override;
    STDMETHOD(EnumCreatedEffectObjects)(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb, LPVOID ref, DWORD flags) override;
    STDMETHOD(Escape)(LPDIEFFESCAPE esc) override;
    STDMETHOD(Poll)() override;
    STDMETHOD(SendDeviceData)(DWORD cb, LPCDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) override;
    STDMETHOD(EnumEffectsInFile)(LPCWSTR file, LPDIENUMEFFECTSINFILECALLBACK cb, LPVOID ref, DWORD flags) override;
    STDMETHOD(WriteEffectToFile)(LPCWSTR file, DWORD count, LPDIFILEEFFECT effects, DWORD flags) override;
    STDMETHOD(BuildActionMap)(LPDIACTIONFORMATW fmt, LPCWSTR user, DWORD flags) override;
    STDMETHOD(SetActionMap)(LPDIACTIONFORMATW fmt, LPCWSTR user, DWORD flags) override;
    STDMETHOD(GetImageInfo)(LPDIDEVICEIMAGEINFOHEADERW hdr) override;

private:
    JoyProxy() = default;
    ~JoyProxy() = default;

    struct Prop {
        uintptr_t guid = 0;  // the DIPROP_* value: the "GUID" is a small integer cast to a reference
        DWORD obj = 0;
        DWORD how = 0;
        std::vector<BYTE> bytes;
    };

    void fill_neutral(DIJOYSTATE* s) const;
    LONG range_centre() const;
    template <class F>
    HRESULT with_real(F f);

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::atomic<ULONG> refs_{1};
    IDirectInputDevice8W* real_ = nullptr;
    GUID instance_guid_{};
    GUID product_guid_{};
    DWORD dev_type_ = 0;
    devslots::Shape shape_;
    std::wstring product_;
    std::wstring name_;
    DWORD joystick_id_ = 0;

    LPCDIDATAFORMAT format_ = nullptr;
    DWORD format_size_ = 0;  // the recorded format's dwDataSize
    bool coop_set_ = false;
    HWND coop_hwnd_ = nullptr;
    DWORD coop_flags_ = 0;
    std::vector<Prop> props_;
    bool acquired_ = false;
    uint32_t setup_gen_ = 0;  // bumped by every recorded setup change; attach replays again when it moved
};

}  // namespace LazyWorks::SF2Patch::hooks
