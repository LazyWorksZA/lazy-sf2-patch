#include "hooks/joy_proxy.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr GUID kIidUnknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
constexpr GUID kIidDevice8W = {0x54D41081, 0xDC15, 0x4833, {0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79}};

constexpr GUID kAxisGuids[] = {
    {0xA36D02E0, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // X
    {0xA36D02E1, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Y
    {0xA36D02E2, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Z
    {0xA36D02F4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Rx
    {0xA36D02F5, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Ry
    {0xA36D02E3, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Rz
    {0xA36D02E4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Slider
    {0xA36D02E4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}},  // Slider
};
constexpr uint32_t kAxisBits[] = {0x1, 0x2, 0x4, 0x10, 0x20, 0x40, 0x100, 0x200};

constexpr GUID kPovGuid = {0xA36D02F2, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kButtonGuid = {0xA36D02F0, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr DWORD kAxisOffsets[] = {0, 4, 8, 12, 16, 20, 24, 28};
constexpr const wchar_t* kAxisNames[] = {L"X Axis",     L"Y Axis",     L"Z Axis", L"X Rotation",
                                         L"Y Rotation", L"Z Rotation", L"Slider", L"Slider"};

/// <summary>The controls a stand-in describes, in DIJOYSTATE offset order: axes, then POVs, then buttons.</summary>
std::vector<DIDEVICEOBJECTINSTANCEW> describe_shape(const devslots::Shape& shape) {
    std::vector<DIDEVICEOBJECTINSTANCEW> out;
    DWORD instance = 0;
    for (size_t i = 0; i < std::size(kAxisBits); ++i) {
        if (!(shape.axes & kAxisBits[i])) continue;
        DIDEVICEOBJECTINSTANCEW o{};
        o.dwSize = sizeof o;
        o.guidType = kAxisGuids[i];
        o.dwOfs = kAxisOffsets[i];
        o.dwType = DIDFT_ABSAXIS | DIDFT_MAKEINSTANCE(instance++);
        wcscpy_s(o.tszName, kAxisNames[i]);
        out.push_back(o);
    }
    for (int n = 0; n < (std::min)(shape.povs, 4); ++n) {
        DIDEVICEOBJECTINSTANCEW o{};
        o.dwSize = sizeof o;
        o.guidType = kPovGuid;
        o.dwOfs = 32 + 4 * static_cast<DWORD>(n);
        o.dwType = DIDFT_POV | DIDFT_MAKEINSTANCE(static_cast<DWORD>(n));
        wcscpy_s(o.tszName, L"Hat Switch");
        out.push_back(o);
    }
    for (int n = 0; n < (std::min)(shape.buttons, 32); ++n) {
        DIDEVICEOBJECTINSTANCEW o{};
        o.dwSize = sizeof o;
        o.guidType = kButtonGuid;
        o.dwOfs = 48 + static_cast<DWORD>(n);
        o.dwType = DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(static_cast<DWORD>(n));
        swprintf_s(o.tszName, L"Button %d", n + 1);
        out.push_back(o);
    }
    return out;
}

uintptr_t prop_id(REFGUID g) { return reinterpret_cast<uintptr_t>(&g); }

/// The n of a trailing " [n]" minus 1; 0 when absent.
DWORD id_from_name(const std::wstring& name) {
    if (name.size() < 4 || name.back() != L']') return 0;
    size_t i = name.size() - 1;
    unsigned long n = 0, mul = 1;
    size_t digits = 0;
    while (i > 0 && name[i - 1] >= L'0' && name[i - 1] <= L'9' && digits < 6) {
        n += static_cast<unsigned long>(name[i - 1] - L'0') * mul;
        mul *= 10;
        --i;
        ++digits;
    }
    if (digits == 0 || i < 2 || name[i - 1] != L'[' || name[i - 2] != L' ' || n == 0) return 0;
    return static_cast<DWORD>(n - 1);
}

}  // namespace

JoyProxy* JoyProxy::create(int slot, const std::wstring& product, const std::wstring& name, const GUID& product_guid,
                           DWORD dev_type, devslots::Shape shape) {
    auto* p = new JoyProxy();
    p->instance_guid_ = {0x4C415A59, 0x5346, 0x4442, {0x80, 0, 0, 0, 0, 0, 0, static_cast<BYTE>(slot)}};
    p->product_guid_ = product_guid;
    p->dev_type_ = dev_type;
    p->shape_ = shape;
    p->product_ = product;
    p->name_ = name;
    p->joystick_id_ = id_from_name(name);
    return p;
}

LONG JoyProxy::range_centre() const {
    for (const Prop& p : props_) {
        if (p.guid == reinterpret_cast<uintptr_t>(&DIPROP_RANGE) && p.obj == 0 && p.how == DIPH_DEVICE &&
            p.bytes.size() >= sizeof(DIPROPRANGE)) {
            DIPROPRANGE r;
            std::memcpy(&r, p.bytes.data(), sizeof r);
            return static_cast<LONG>((static_cast<long long>(r.lMin) + r.lMax) / 2);
        }
    }
    return 0x7FFF;
}

void JoyProxy::fill_neutral(DIJOYSTATE* s) const {
    std::memset(s, 0, sizeof *s);
    const LONG c = range_centre();
    s->lX = s->lY = s->lZ = s->lRx = s->lRy = s->lRz = c;
    s->rglSlider[0] = s->rglSlider[1] = c;
    for (DWORD& pov : s->rgdwPOV) pov = 0xFFFFFFFF;
}

template <class F>
HRESULT JoyProxy::with_real(F f) {
    AcquireSRWLockShared(&lock_);
    const HRESULT hr = real_ ? f(real_) : DIERR_UNSUPPORTED;
    ReleaseSRWLockShared(&lock_);
    return hr;
}

void JoyProxy::attach(IDirectInputDevice8W* real) {
    if (!real) return;
    real->AddRef();
    DIDEVICEINSTANCEW info{};
    info.dwSize = sizeof info;
    const bool have_info = SUCCEEDED(real->GetDeviceInfo(&info));
    // The replay calls into dinput8, which can wait on other threads that wait on the game thread (blocked in a read on
    // this lock): do it on a copy of the recorded setup, outside the lock, and take the lock only to swap the pointer.
    // A setup call that lands during the replay bumps setup_gen_ and the replay runs again.
    for (int attempt = 0;; ++attempt) {
        AcquireSRWLockShared(&lock_);
        const uint32_t gen = setup_gen_;
        LPCDIDATAFORMAT format = format_;
        const bool coop_set = coop_set_;
        HWND hwnd = coop_hwnd_;
        const DWORD flags = coop_flags_;
        const std::vector<Prop> props = props_;
        const bool acquired = acquired_;
        ReleaseSRWLockShared(&lock_);

        if (format) real->SetDataFormat(format);
        if (coop_set) real->SetCooperativeLevel(hwnd, flags);
        for (const Prop& p : props)
            real->SetProperty(*reinterpret_cast<const GUID*>(p.guid), reinterpret_cast<const DIPROPHEADER*>(p.bytes.data()));
        if (acquired) real->Acquire();

        AcquireSRWLockExclusive(&lock_);
        if (setup_gen_ != gen && attempt < 3) {
            ReleaseSRWLockExclusive(&lock_);
            continue;
        }
        IDirectInputDevice8W* old = real_;
        real_ = real;
        if (have_info) {  // a slot that began as a stand-in learns its product and type
            product_guid_ = info.guidProduct;
            dev_type_ = info.dwDevType;
        }
        ReleaseSRWLockExclusive(&lock_);
        if (old) old->Release();
        return;
    }
}

void JoyProxy::detach() {
    AcquireSRWLockExclusive(&lock_);
    IDirectInputDevice8W* old = real_;
    real_ = nullptr;
    ReleaseSRWLockExclusive(&lock_);
    if (old) old->Release();
}

bool JoyProxy::attached() const {
    AcquireSRWLockShared(&lock_);
    const bool a = real_ != nullptr;
    ReleaseSRWLockShared(&lock_);
    return a;
}

HRESULT JoyProxy::QueryInterface(REFIID riid, LPVOID* out) {
    if (!out) return E_POINTER;
    if (IsEqualGUID(riid, kIidUnknown) || IsEqualGUID(riid, kIidDevice8W)) {
        *out = static_cast<IDirectInputDevice8W*>(this);
        AddRef();
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

ULONG JoyProxy::AddRef() { return ++refs_; }

ULONG JoyProxy::Release() {
    const ULONG n = --refs_;
    if (n == 0) {
        detach();
        delete this;
    }
    return n;
}

HRESULT JoyProxy::GetCapabilities(LPDIDEVCAPS caps) {
    if (!caps || caps->dwSize < sizeof(DIDEVCAPS)) return DIERR_INVALIDPARAM;
    AcquireSRWLockShared(&lock_);
    HRESULT hr = DIERR_UNSUPPORTED;
    if (real_) hr = real_->GetCapabilities(caps);
    if (FAILED(hr)) {
        const DWORD size = caps->dwSize;
        std::memset(caps, 0, size);
        caps->dwSize = size;
        caps->dwFlags = DIDC_ATTACHED;
        caps->dwDevType = dev_type_;
        caps->dwAxes = static_cast<DWORD>(std::popcount(shape_.axes));
        caps->dwButtons = static_cast<DWORD>(shape_.buttons);
        caps->dwPOVs = static_cast<DWORD>(shape_.povs);
    }
    ReleaseSRWLockShared(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKW cb, LPVOID ref, DWORD flags) {
    if (!cb) return DIERR_INVALIDPARAM;
    // The callback is the game's code: call it without holding the lock.
    AcquireSRWLockShared(&lock_);
    IDirectInputDevice8W* real = real_;
    if (real) real->AddRef();
    const devslots::Shape shape = shape_;
    ReleaseSRWLockShared(&lock_);
    if (real) {
        const HRESULT hr = real->EnumObjects(cb, ref, flags);
        real->Release();
        return SUCCEEDED(hr) ? hr : DI_OK;
    }
    for (const auto& o : describe_shape(shape)) {
        if (flags != DIDFT_ALL && !(flags & o.dwType & 0xFFu)) continue;
        DIDEVICEOBJECTINSTANCEW copy = o;
        if (cb(&copy, ref) == DIENUM_STOP) break;
    }
    return DI_OK;
}

HRESULT JoyProxy::GetProperty(REFGUID prop, LPDIPROPHEADER hdr) {
    if (!hdr) return DIERR_INVALIDPARAM;
    if (prop_id(prop) == reinterpret_cast<uintptr_t>(&DIPROP_JOYSTICKID)) {
        if (hdr->dwSize < sizeof(DIPROPDWORD)) return DIERR_INVALIDPARAM;
        reinterpret_cast<DIPROPDWORD*>(hdr)->dwData = joystick_id_;
        return DI_OK;
    }
    return with_real([&](IDirectInputDevice8W* r) { return r->GetProperty(prop, hdr); });
}

HRESULT JoyProxy::SetProperty(REFGUID prop, LPCDIPROPHEADER hdr) {
    if (!hdr || hdr->dwSize < sizeof(DIPROPHEADER) || hdr->dwSize > 64) return DIERR_INVALIDPARAM;
    AcquireSRWLockExclusive(&lock_);
    Prop rec;
    rec.guid = prop_id(prop);
    rec.obj = hdr->dwObj;
    rec.how = hdr->dwHow;
    rec.bytes.assign(reinterpret_cast<const BYTE*>(hdr), reinterpret_cast<const BYTE*>(hdr) + hdr->dwSize);
    auto it = std::find_if(props_.begin(), props_.end(), [&](const Prop& p) {
        return p.guid == rec.guid && p.obj == rec.obj && p.how == rec.how;
    });
    if (it != props_.end())
        *it = std::move(rec);
    else
        props_.push_back(std::move(rec));
    ++setup_gen_;
    if (real_) real_->SetProperty(prop, hdr);
    ReleaseSRWLockExclusive(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::Acquire() {
    AcquireSRWLockExclusive(&lock_);
    acquired_ = true;
    ++setup_gen_;
    if (real_) real_->Acquire();
    ReleaseSRWLockExclusive(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::Unacquire() {
    AcquireSRWLockExclusive(&lock_);
    acquired_ = false;
    ++setup_gen_;
    if (real_) real_->Unacquire();
    ReleaseSRWLockExclusive(&lock_);
    return DI_OK;
}

namespace {
bool lost(HRESULT hr) { return hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED || hr == DIERR_OTHERAPPHASPRIO; }
}  // namespace

HRESULT JoyProxy::Poll() {
    AcquireSRWLockShared(&lock_);
    if (real_) {
        HRESULT hr = real_->Poll();
        if (lost(hr) && acquired_ && SUCCEEDED(real_->Acquire())) real_->Poll();
    }
    ReleaseSRWLockShared(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::GetDeviceState(DWORD cb, LPVOID data) {
    if (!data) return DIERR_INVALIDPARAM;
    AcquireSRWLockShared(&lock_);
    HRESULT hr = real_ ? real_->GetDeviceState(cb, data) : DIERR_NOTACQUIRED;
    if (lost(hr) && real_ && acquired_ && SUCCEEDED(real_->Acquire())) hr = real_->GetDeviceState(cb, data);
    if (FAILED(hr)) {
        std::memset(data, 0, cb);
        if (cb == sizeof(DIJOYSTATE) && format_size_ == sizeof(DIJOYSTATE)) fill_neutral(static_cast<DIJOYSTATE*>(data));
    }
    ReleaseSRWLockShared(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::GetDeviceData(DWORD cb, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) {
    const HRESULT hr = with_real([&](IDirectInputDevice8W* r) { return r->GetDeviceData(cb, data, count, flags); });
    if (FAILED(hr) && count) *count = 0;
    return DI_OK;
}

HRESULT JoyProxy::SetDataFormat(LPCDIDATAFORMAT fmt) {
    AcquireSRWLockExclusive(&lock_);
    format_ = fmt;
    format_size_ = fmt ? fmt->dwDataSize : 0;
    ++setup_gen_;
    if (real_) real_->SetDataFormat(fmt);
    ReleaseSRWLockExclusive(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::SetCooperativeLevel(HWND hwnd, DWORD flags) {
    AcquireSRWLockExclusive(&lock_);
    coop_set_ = true;
    coop_hwnd_ = hwnd;
    coop_flags_ = flags;
    ++setup_gen_;
    if (real_) real_->SetCooperativeLevel(hwnd, flags);
    ReleaseSRWLockExclusive(&lock_);
    return DI_OK;
}

HRESULT JoyProxy::GetDeviceInfo(LPDIDEVICEINSTANCEW info) {
    if (!info || info->dwSize < sizeof(DIDEVICEINSTANCEW)) return DIERR_INVALIDPARAM;
    const DWORD size = info->dwSize;
    std::memset(info, 0, size);
    info->dwSize = size;
    info->guidInstance = instance_guid_;
    AcquireSRWLockShared(&lock_);  // attach may change the product GUID and type
    info->guidProduct = product_guid_;
    info->dwDevType = dev_type_;
    ReleaseSRWLockShared(&lock_);
    wcsncpy_s(info->tszInstanceName, name_.c_str(), _TRUNCATE);
    wcsncpy_s(info->tszProductName, product_.c_str(), _TRUNCATE);
    return DI_OK;
}

HRESULT JoyProxy::SetEventNotification(HANDLE ev) {
    return with_real([&](IDirectInputDevice8W* r) { return r->SetEventNotification(ev); });
}
HRESULT JoyProxy::GetObjectInfo(LPDIDEVICEOBJECTINSTANCEW obj, DWORD where, DWORD how) {
    AcquireSRWLockShared(&lock_);
    const bool attached = real_ != nullptr;
    const devslots::Shape shape = shape_;
    ReleaseSRWLockShared(&lock_);
    if (!attached) {
        if (!obj || (obj->dwSize != sizeof(DIDEVICEOBJECTINSTANCEW) && obj->dwSize != sizeof(DIDEVICEOBJECTINSTANCE_DX3W)))
            return DIERR_INVALIDPARAM;
        if (how != DIPH_BYOFFSET) return DIERR_OBJECTNOTFOUND;
        for (const auto& o : describe_shape(shape)) {
            if (o.dwOfs != where) continue;
            const DWORD size = obj->dwSize;
            std::memcpy(obj, &o, std::min<size_t>(size, sizeof o));
            obj->dwSize = size;
            return DI_OK;
        }
        return DIERR_OBJECTNOTFOUND;
    }
    return with_real([&](IDirectInputDevice8W* r) { return r->GetObjectInfo(obj, where, how); });
}
HRESULT JoyProxy::RunControlPanel(HWND owner, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->RunControlPanel(owner, flags); });
}
HRESULT JoyProxy::Initialize(HINSTANCE inst, DWORD version, REFGUID guid) {
    return with_real([&](IDirectInputDevice8W* r) { return r->Initialize(inst, version, guid); });
}
HRESULT JoyProxy::CreateEffect(REFGUID guid, LPCDIEFFECT eff, LPDIRECTINPUTEFFECT* out, LPUNKNOWN outer) {
    return with_real([&](IDirectInputDevice8W* r) { return r->CreateEffect(guid, eff, out, outer); });
}
HRESULT JoyProxy::EnumEffects(LPDIENUMEFFECTSCALLBACKW cb, LPVOID ref, DWORD type) {
    return with_real([&](IDirectInputDevice8W* r) { return r->EnumEffects(cb, ref, type); });
}
HRESULT JoyProxy::GetEffectInfo(LPDIEFFECTINFOW info, REFGUID guid) {
    return with_real([&](IDirectInputDevice8W* r) { return r->GetEffectInfo(info, guid); });
}
HRESULT JoyProxy::GetForceFeedbackState(LPDWORD state) {
    return with_real([&](IDirectInputDevice8W* r) { return r->GetForceFeedbackState(state); });
}
HRESULT JoyProxy::SendForceFeedbackCommand(DWORD cmd) {
    return with_real([&](IDirectInputDevice8W* r) { return r->SendForceFeedbackCommand(cmd); });
}
HRESULT JoyProxy::EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb, LPVOID ref, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->EnumCreatedEffectObjects(cb, ref, flags); });
}
HRESULT JoyProxy::Escape(LPDIEFFESCAPE esc) {
    return with_real([&](IDirectInputDevice8W* r) { return r->Escape(esc); });
}
HRESULT JoyProxy::SendDeviceData(DWORD cb, LPCDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->SendDeviceData(cb, data, count, flags); });
}
HRESULT JoyProxy::EnumEffectsInFile(LPCWSTR file, LPDIENUMEFFECTSINFILECALLBACK cb, LPVOID ref, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->EnumEffectsInFile(file, cb, ref, flags); });
}
HRESULT JoyProxy::WriteEffectToFile(LPCWSTR file, DWORD count, LPDIFILEEFFECT effects, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->WriteEffectToFile(file, count, effects, flags); });
}
HRESULT JoyProxy::BuildActionMap(LPDIACTIONFORMATW fmt, LPCWSTR user, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->BuildActionMap(fmt, user, flags); });
}
HRESULT JoyProxy::SetActionMap(LPDIACTIONFORMATW fmt, LPCWSTR user, DWORD flags) {
    return with_real([&](IDirectInputDevice8W* r) { return r->SetActionMap(fmt, user, flags); });
}
HRESULT JoyProxy::GetImageInfo(LPDIDEVICEIMAGEINFOHEADERW hdr) {
    return with_real([&](IDirectInputDevice8W* r) { return r->GetImageInfo(hdr); });
}

}  // namespace LazyWorks::SF2Patch::hooks
