// Device-aware control bindings: the game sees one fixed joystick slot per remembered device, backed by a JoyProxy.
// See lazy-sf2-recon: device-bindings recon notes.
#include <windows.h>

#include <knownfolders.h>
#include <shlobj.h>

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <MinHook.h>

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "acmi/ini.h"
#include "config.h"
#include "hooks/device_slots.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/joy_proxy.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr int kDiEnumDevices = 4;
constexpr DWORD kGameCtrlClass = 4;  // DI8DEVCLASS_GAMECTRL
constexpr DWORD kStandInType = 0x214;  // DI8DEVTYPE_JOYSTICK with the standard subtype

// Defined here to avoid linking dxguid.lib.
constexpr GUID kIidDirectInput8W = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
constexpr GUID kAxisX = {0xA36D02E0, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kAxisY = {0xA36D02E1, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kAxisZ = {0xA36D02E2, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kAxisRx = {0xA36D02F4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kAxisRy = {0xA36D02F5, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kAxisRz = {0xA36D02E3, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr GUID kAxisSlider = {0xA36D02E4, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

using EnumDevices_t = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, DWORD, LPDIENUMDEVICESCALLBACKW, LPVOID, DWORD);
EnumDevices_t o_EnumDevices = nullptr;

std::atomic<bool> g_hooked{false};
thread_local bool t_own_call = false;  // the mod's own enumeration passes straight through

std::mutex g_mutex;  // serialises building and changing the slots
std::array<std::atomic<JoyProxy*>, devslots::kMaxSlots> g_proxies{};  // each holds the mod's own reference
std::array<std::atomic<bool>, devslots::kMaxSlots> g_stand_in{};
std::vector<devslots::Record> g_records;  // the slot records, in slot order
bool g_have_records = false;
bool g_save_failed_logged = false;

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string guid_text(const GUID& g) {
    char b[48];
    _snprintf_s(b, _TRUNCATE, "{%08lX-%04hX-%04hX-%02X%02X-%02X%02X%02X%02X%02X%02X}", g.Data1, g.Data2, g.Data3,
                g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return b;
}

GUID slot_guid(int slot) {
    return {0x4C415A59, 0x5346, 0x4442, {0x80, 0, 0, 0, 0, 0, 0, static_cast<BYTE>(slot)}};
}

/// <summary>The slot a slot GUID names, or -1.</summary>
int slot_of_guid(REFGUID g) {
    if (g.Data1 != 0x4C415A59 || g.Data2 != 0x5346 || g.Data3 != 0x4442 || g.Data4[0] != 0x80) return -1;
    for (int i = 1; i < 7; ++i)
        if (g.Data4[i] != 0) return -1;
    return g.Data4[7] < devslots::kMaxSlots ? g.Data4[7] : -1;
}

std::wstring state_path() {
    PWSTR p = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) return {};
    std::wstring dir = p;
    CoTaskMemFree(p);
    return dir + L"\\LazySF2Patch";
}

bool read_file(const std::wstring& path, std::vector<uint8_t>* out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart < (4 << 20);
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out->empty() || (ReadFile(h, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) && got == out->size());
    }
    CloseHandle(h);
    return ok;
}

bool write_file(const std::wstring& dir, const std::wstring& path, const std::string& text) {
    CreateDirectoryW(dir.c_str(), nullptr);  // exists is fine; a real failure shows on the open below
    const std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &put, nullptr) && put == text.size();
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

/// <summary>The remembered devices of the player's active control map ([DeviceName] JOYSTICKnn=name).</summary>
std::vector<devslots::Record> records_from_active_map() {
    const std::wstring data = config::game_data_dir();
    if (data.empty()) return {};
    std::vector<uint8_t> bytes;
    if (!read_file(data + L"\\Options.ini", &bytes)) return {};
    const acmi::Ini options = acmi::parse_ini(bytes.data(), bytes.size());
    const std::string* map = options.get("controloptions", "controlmap");
    if (!map || map->empty() || map->find_first_of("\\/:") != std::string::npos) return {};
    std::wstring file = data + L"\\Controls\\" + widen(*map);
    bytes.clear();
    if (!read_file(file, &bytes) && !read_file(file + L".ini", &bytes)) return {};
    return devslots::records_from_map(acmi::parse_ini(bytes.data(), bytes.size()));
}

/// <summary>A connected device the mod has opened; dev holds one reference until the struct is released.</summary>
struct Connected {
    devslots::Seen seen;
    GUID instance{};
    GUID product_guid{};
    DWORD dev_type = 0;
    IDirectInputDevice8W* dev = nullptr;
};

struct EnumFound {
    GUID instance;
    GUID product_guid;
    DWORD dev_type;
    std::wstring product;
};

BOOL CALLBACK collect_cb(const DIDEVICEINSTANCEW* inst, LPVOID ref) {
    auto* list = static_cast<std::vector<EnumFound>*>(ref);
    if (list->size() < 64) list->push_back({inst->guidInstance, inst->guidProduct, inst->dwDevType, inst->tszProductName});
    return DIENUM_CONTINUE;
}

struct AxisScan {
    uint32_t mask = 0;
    int sliders = 0;
};

BOOL CALLBACK axis_cb(const DIDEVICEOBJECTINSTANCEW* obj, LPVOID ref) {
    auto* scan = static_cast<AxisScan*>(ref);
    const GUID& t = obj->guidType;
    if (IsEqualGUID(t, kAxisX)) scan->mask |= 0x1;
    else if (IsEqualGUID(t, kAxisY)) scan->mask |= 0x2;
    else if (IsEqualGUID(t, kAxisZ)) scan->mask |= 0x4;
    else if (IsEqualGUID(t, kAxisRx)) scan->mask |= 0x10;
    else if (IsEqualGUID(t, kAxisRy)) scan->mask |= 0x20;
    else if (IsEqualGUID(t, kAxisRz)) scan->mask |= 0x40;
    else if (IsEqualGUID(t, kAxisSlider)) scan->mask |= (scan->sliders++ == 0 ? 0x100u : 0x200u);
    return DIENUM_CONTINUE;
}

void release_all(std::vector<Connected>& list) {
    for (auto& c : list) {
        if (c.dev) c.dev->Release();
        c.dev = nullptr;
    }
    list.clear();
}

/// <summary>
/// Lists the attached game controllers, opened and read (full name, shape). A device that cannot be opened is left out.
/// The caller releases the devices. Runs the real EnumDevices; safe to call from any thread with its own DirectInput object.
/// </summary>
std::vector<Connected> enumerate_connected(IDirectInput8W* di) {
    std::vector<EnumFound> found;
    t_own_call = true;
    const HRESULT hr = o_EnumDevices(di, kGameCtrlClass, &collect_cb, &found, DIEDFL_ATTACHEDONLY);
    t_own_call = false;
    std::vector<Connected> out;
    if (FAILED(hr)) {
        LOG("devices: enumerating the game controllers failed (0x%08lx)", hr);
        return out;
    }
    for (const EnumFound& f : found) {
        IDirectInputDevice8W* dev = nullptr;
        if (FAILED(di->CreateDevice(f.instance, &dev, nullptr)) || !dev) {
            LOG("devices: %s cannot be opened; treated as not connected", narrow(f.product).c_str());
            continue;
        }
        Connected c;
        c.dev = dev;
        c.instance = f.instance;
        c.product_guid = f.product_guid;
        c.dev_type = f.dev_type;
        c.seen.product = narrow(f.product);
        c.seen.guid = guid_text(f.instance);
        DIPROPDWORD id{};
        id.diph.dwSize = sizeof id;
        id.diph.dwHeaderSize = sizeof id.diph;
        id.diph.dwHow = DIPH_DEVICE;
        const bool have_id = SUCCEEDED(dev->GetProperty(DIPROP_JOYSTICKID, &id.diph));
        c.seen.name = c.seen.product + " [" + std::to_string(have_id ? id.dwData + 1 : 1) + "]";
        AxisScan scan;
        if (SUCCEEDED(dev->EnumObjects(&axis_cb, &scan, DIDFT_AXIS))) c.seen.shape.axes = scan.mask;
        DIDEVCAPS caps{};
        caps.dwSize = sizeof caps;
        if (SUCCEEDED(dev->GetCapabilities(&caps))) {
            c.seen.shape.buttons = static_cast<int>(caps.dwButtons < 32 ? caps.dwButtons : 32);
            c.seen.shape.povs = static_cast<int>(caps.dwPOVs < 4 ? caps.dwPOVs : 4);
        }
        out.push_back(std::move(c));
    }
    return out;
}

/// <summary>
/// Makes sure a proxy exists for every slot of the plan and attaches or detaches the real devices to match.
/// The mod keeps its own reference on each proxy for the whole session. Caller holds g_mutex.
/// </summary>
void apply_plan(const devslots::Plan& plan, std::vector<Connected>& connected, bool log_each) {
    for (size_t i = 0; i < plan.slots.size(); ++i) {
        const devslots::Slot& s = plan.slots[i];
        const int n = static_cast<int>(i);
        const Connected* c = s.seen >= 0 ? &connected[static_cast<size_t>(s.seen)] : nullptr;
        JoyProxy* proxy = g_proxies[i].load();
        if (!proxy) {
            proxy = JoyProxy::create(n, widen(s.record.product), widen(s.record.name), c ? c->product_guid : GUID{},
                                     c ? c->dev_type : kStandInType, s.record.shape);
            if (!proxy) {
                LOG("devices: slot %d %s: the proxy could not be created", n + 1, s.record.name.c_str());
                continue;
            }
            g_proxies[i] = proxy;
        }
        if (c) {
            proxy->attach(c->dev);
        } else if (proxy->attached()) {
            proxy->detach();
        }
        g_stand_in[i] = c == nullptr;
        if (log_each) LOG("devices: slot %d %s: %s", n + 1, s.record.name.c_str(), c ? "connected" : "not connected (stand-in)");
    }
}

void save_records(const std::vector<devslots::Record>& records) {
    const std::wstring dir = state_path();
    const bool ok = !dir.empty() && write_file(dir, dir + L"\\devices.ini", devslots::format_records(records));
    if (!ok && !g_save_failed_logged) {
        g_save_failed_logged = true;
        LOG("devices: devices.ini could not be written; the slots are kept in memory for this session");
    }
}

/// <summary>Builds the slots from the connected devices. Returns the number of slots, or -1 on failure.</summary>
int build_slots(IDirectInput8W* di) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const char* source = "devices.ini";
    bool from_map = false;
    size_t loaded = 0;
    if (!g_have_records) {
        std::vector<uint8_t> bytes;
        const std::wstring dir = state_path();
        if (!dir.empty() && read_file(dir + L"\\devices.ini", &bytes)) {
            int skipped = 0;
            g_records = devslots::parse_records(acmi::parse_ini(bytes.data(), bytes.size()), &skipped);
            if (skipped > 0) LOG("devices: %d unusable entries in devices.ini were skipped", skipped);
        } else {
            g_records = records_from_active_map();
            source = "control map";
            from_map = true;
        }
        g_have_records = true;
    }
    loaded = g_records.size();

    std::vector<Connected> connected = enumerate_connected(di);
    std::vector<devslots::Seen> seen;
    seen.reserve(connected.size());
    for (const Connected& c : connected) seen.push_back(c.seen);

    devslots::Plan plan = devslots::assign_slots(g_records, seen);
    g_records.clear();
    for (const auto& s : plan.slots) g_records.push_back(s.record);
    if (plan.records_changed || (from_map && !plan.slots.empty())) save_records(g_records);

    apply_plan(plan, connected, true);
    release_all(connected);
    LOG("devices: %zu slots (%zu new) from %s", plan.slots.size(), plan.slots.size() > loaded ? plan.slots.size() - loaded : 0,
        source);
    return static_cast<int>(plan.slots.size());
}

HRESULT STDMETHODCALLTYPE h_EnumDevices(IUnknown* self, DWORD dev_type, LPDIENUMDEVICESCALLBACKW cb, LPVOID ref,
                                        DWORD flags) {
    if (t_own_call || dev_type != kGameCtrlClass || !cb) return o_EnumDevices(self, dev_type, cb, ref, flags);

    int slots = -1;
    try {
        slots = build_slots(static_cast<IDirectInput8W*>(self));
    } catch (...) {
        LOG("devices: building the slots failed; the game enumerates its controllers as stock");
    }
    if (slots < 0) return o_EnumDevices(self, dev_type, cb, ref, flags);

    for (int i = 0; i < slots; ++i) {
        JoyProxy* proxy = g_proxies[static_cast<size_t>(i)].load();
        if (!proxy) continue;
        DIDEVICEINSTANCEW info{};
        info.dwSize = sizeof info;
        if (FAILED(proxy->GetDeviceInfo(&info))) continue;
        if (cb(&info, ref) == DIENUM_STOP) break;
    }
    return DI_OK;
}

// ControlMap.dll build and the per-command update. See lazy-sf2-recon: device-bindings recon 3.
constexpr DWORD kControlMapTimestamp = 0x51d21fd1;
constexpr DWORD kControlMapImageSize = 0x26000;
constexpr DWORD kUpdateCommandRva = 0x46a0;
constexpr size_t kCmdInvalid = 0x6c;  // int: 1 = the binding is unusable, the command keeps its default
constexpr size_t kCmdBinding = 0x70;  // four ints: type, slot, code, flags
constexpr int kBindJoyAxis = 4;
constexpr int kBindPov = 6;

using UpdateCommand_t = void(__fastcall*)(void* cmd, void* edx, float dt, int flag);
UpdateCommand_t o_UpdateCommand = nullptr;

std::atomic<bool> g_controlmap_hooked{false};

void __fastcall h_UpdateCommand(void* cmd, void* edx, float dt, int flag) {
    auto* base = static_cast<BYTE*>(cmd);
    auto* invalid = reinterpret_cast<int*>(base + kCmdInvalid);
    const auto* binding = reinterpret_cast<const int*>(base + kCmdBinding);
    if (*invalid == 0 && (binding[0] == kBindJoyAxis || binding[0] == kBindPov) && device_bindings_is_stand_in(binding[1])) {
        *invalid = 1;  // base value = default; the keyboard ramp on top is the original's
        o_UpdateCommand(cmd, edx, dt, flag);
        *invalid = 0;  // leave the validity the game computed
        return;
    }
    o_UpdateCommand(cmd, edx, dt, flag);
}

}  // namespace

void device_bindings_on_modules_loaded() {
    if (g_controlmap_hooked.load()) return;
    HMODULE cm = GetModuleHandleW(L"ControlMap.dll");
    if (!cm || g_controlmap_hooked.exchange(true)) return;
    if (!is_expected_build(cm, kControlMapTimestamp, kControlMapImageSize, "ControlMap.dll")) return;
    if (!create_and_enable(at_rva(cm, kUpdateCommandRva), reinterpret_cast<void*>(&h_UpdateCommand),
                           reinterpret_cast<void**>(&o_UpdateCommand), "ControlMap per-command update")) {
        LOG("devices: the control update could not be hooked; a stand-in's axes stay at their neutral value in flight");
        return;
    }
    LOG("devices: stand-in axes count as unbound in flight (ControlMap.dll+0x46a0)");
}

void device_bindings_hook_di(IUnknown* di) {
    if (!di || g_hooked.exchange(true)) return;
    IUnknown* w = nullptr;
    if (FAILED(di->QueryInterface(kIidDirectInput8W, reinterpret_cast<void**>(&w))) || !w) {
        LOG("devices: the game's DirectInput object is not the W interface; device slots are off");
        return;
    }
    if (!create_and_enable(vtable_slot(w, kDiEnumDevices), reinterpret_cast<void*>(&h_EnumDevices),
                           reinterpret_cast<void**>(&o_EnumDevices), "IDirectInput8W::EnumDevices")) {
        LOG("devices: EnumDevices could not be hooked; device slots are off");
    }
    w->Release();
}

bool device_bindings_create(REFGUID guid, IUnknown** out) {
    const int slot = slot_of_guid(guid);
    if (slot < 0 || !out) return false;
    JoyProxy* proxy = g_proxies[static_cast<size_t>(slot)].load();
    if (!proxy) return false;
    proxy->AddRef();
    *out = static_cast<IDirectInputDevice8W*>(proxy);
    return true;
}

bool device_bindings_is_stand_in(int slot) {
    if (slot < 0 || slot >= static_cast<int>(devslots::kMaxSlots)) return false;
    return g_stand_in[static_cast<size_t>(slot)].load();
}

}  // namespace LazyWorks::SF2Patch::hooks
