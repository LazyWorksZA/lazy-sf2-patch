// Device-aware control bindings: the game sees one fixed joystick slot per remembered device, backed by a JoyProxy.
// See lazy-sf2-recon: device-bindings recon notes.
#include <windows.h>

#include <dbt.h>
#include <knownfolders.h>
#include <shlobj.h>

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <MinHook.h>

#include <algorithm>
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

/// <summary>Marks this thread's EnumDevices calls as the mod's own, also when an exception unwinds.</summary>
struct OwnCall {
    OwnCall() { t_own_call = true; }
    ~OwnCall() { t_own_call = false; }
    OwnCall(const OwnCall&) = delete;
    OwnCall& operator=(const OwnCall&) = delete;
};

std::mutex g_mutex;  // serialises building and changing the slots
bool g_slots_ready = false;  // the game is served by proxies; guarded by g_mutex
bool g_build_failed_logged = false;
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
/// The caller releases the devices. Runs the real EnumDevices; safe to call from any thread with its own DirectInput
/// object. enumerated, when given, tells a failed enumeration from an empty list.
/// </summary>
std::vector<Connected> enumerate_connected(IDirectInput8W* di, bool* enumerated = nullptr) {
    std::vector<EnumFound> found;
    HRESULT hr;
    {
        OwnCall own;
        hr = o_EnumDevices(di, kGameCtrlClass, &collect_cb, &found, DIEDFL_ATTACHEDONLY);
    }
    if (enumerated) *enumerated = SUCCEEDED(hr);
    std::vector<Connected> out;
    if (FAILED(hr)) {
        LOG("devices: enumerating the game controllers failed (0x%08lx)", hr);
        return out;
    }
    for (const EnumFound& f : found) {
        IDirectInputDevice8W* dev = nullptr;
        if (FAILED(di->CreateDevice(f.instance, &dev, nullptr)) || !dev) {
            static std::vector<std::string> logged;  // callers hold g_mutex; once per device and session
            const std::string id = guid_text(f.instance);
            if (std::find(logged.begin(), logged.end(), id) == logged.end()) {
                logged.push_back(id);
                LOG("devices: %s cannot be opened; treated as not connected", narrow(f.product).c_str());
            }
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
/// The mod keeps its own reference on each proxy for the whole session. Every proxy is created before any device is
/// attached, so a failure leaves the slots untouched. Returns -1, or the 0-based slot whose proxy could not be created.
/// Caller holds g_mutex.
/// </summary>
int apply_plan(const devslots::Plan& plan, std::vector<Connected>& connected, bool log_each) {
    for (size_t i = 0; i < plan.slots.size(); ++i) {
        if (g_proxies[i].load()) continue;
        const devslots::Slot& s = plan.slots[i];
        const Connected* c = s.seen >= 0 ? &connected[static_cast<size_t>(s.seen)] : nullptr;
        JoyProxy* proxy = JoyProxy::create(static_cast<int>(i), widen(s.record.product), widen(s.record.name),
                                           c ? c->product_guid : GUID{}, c ? c->dev_type : kStandInType, s.record.shape);
        if (!proxy) return static_cast<int>(i);
        g_proxies[i] = proxy;
    }
    for (size_t i = 0; i < plan.slots.size(); ++i) {
        const devslots::Slot& s = plan.slots[i];
        const int n = static_cast<int>(i);
        const Connected* c = s.seen >= 0 ? &connected[static_cast<size_t>(s.seen)] : nullptr;
        JoyProxy* proxy = g_proxies[i].load();
        if (c) {
            proxy->attach(c->dev);
        } else if (proxy->attached()) {
            proxy->detach();
        }
        g_stand_in[i] = c == nullptr;
        if (log_each) LOG("devices: slot %d %s: %s", n + 1, s.record.name.c_str(), c ? "connected" : "not connected (stand-in)");
    }
    return -1;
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
    int skipped = 0;
    if (!g_have_records) {
        std::vector<uint8_t> bytes;
        const std::wstring dir = state_path();
        if (!dir.empty() && read_file(dir + L"\\devices.ini", &bytes))
            g_records = devslots::parse_records(acmi::parse_ini(bytes.data(), bytes.size()), &skipped);
        else
            g_records.clear();
        if (g_records.empty()) {  // missing, unreadable or corrupt: start from the control map like a first run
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

    for (const int c : plan.dropped) {
        static std::vector<std::string> logged;  // once per device and session
        const devslots::Seen& s = seen[static_cast<size_t>(c)];
        const std::string id = s.guid.empty() ? s.name : s.guid;
        if (std::find(logged.begin(), logged.end(), id) == logged.end()) {
            logged.push_back(id);
            LOG("devices: %s has no slot: at most %zu devices are served", s.name.c_str(), devslots::kMaxSlots);
        }
    }
    const int failed = apply_plan(plan, connected, true);
    release_all(connected);
    if (failed >= 0) {
        // Serving fewer slots would shift the later ones in the game's callback loop: give the game its stock list.
        for (auto& flag : g_stand_in) flag = false;
        g_slots_ready = false;
        if (!g_build_failed_logged) {
            g_build_failed_logged = true;
            LOG("devices: the proxy for slot %d could not be created; the game enumerates its controllers as stock", failed + 1);
        }
        return -1;
    }
    g_slots_ready = true;
    LOG("devices: %zu slots (%zu new) from %s (%d unusable devices.ini entries skipped)", plan.slots.size(),
        plan.slots.size() > loaded ? plan.slots.size() - loaded : 0, source, skipped);
    return static_cast<int>(plan.slots.size());
}

struct HotplugResult {
    bool failed = false;  // the check did not run to the end; nothing was changed
    int attached = 0;
    int detached = 0;
    bool have_stand_in = false;
    bool have_attached = false;
};

/// <summary>
/// Matches the connected devices to the slots and attaches or detaches proxies to follow them. Runs on the watcher
/// thread with its own DirectInput object; never calls into the game. A device that belongs to no slot is logged once.
/// </summary>
HotplugResult attach_changes(IDirectInput8W* di, bool force_reattach, std::vector<std::string>* announced) {
    HotplugResult res;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_slots_ready) return res;

    bool enumerated = false;
    std::vector<Connected> connected = enumerate_connected(di, &enumerated);
    if (!enumerated) {  // keep the slots as they are
        res.failed = true;
        return res;
    }
    std::vector<devslots::Seen> seen;
    seen.reserve(connected.size());
    for (const Connected& c : connected) seen.push_back(c.seen);
    std::vector<bool> attached(g_records.size(), false);
    for (size_t i = 0; i < attached.size(); ++i) {
        const JoyProxy* proxy = g_proxies[i].load();
        attached[i] = proxy && proxy->attached();
    }

    const devslots::HotplugDiff diff = devslots::diff_hotplug(g_records, attached, seen, force_reattach);
    for (const devslots::HotplugAction& a : diff.actions) {
        JoyProxy* proxy = g_proxies[a.slot].load();
        if (!proxy) continue;
        const std::string& name = diff.records[a.slot].name;
        if (a.kind == devslots::HotplugAction::Kind::Detach) {
            proxy->detach();
            g_stand_in[a.slot] = true;
            ++res.detached;
            LOG("devices: slot %zu %s: unplugged", a.slot + 1, name.c_str());
        } else {
            proxy->attach(connected[static_cast<size_t>(a.seen)].dev);
            g_stand_in[a.slot] = false;
            if (a.kind == devslots::HotplugAction::Kind::Attach) {
                ++res.attached;
                LOG("devices: slot %zu %s: plugged in", a.slot + 1, name.c_str());
            }
        }
    }
    if (diff.records != g_records) {
        g_records = diff.records;
        save_records(g_records);
    }
    for (int idx : diff.new_seen) {
        const devslots::Seen& s = seen[static_cast<size_t>(idx)];
        if (std::find(announced->begin(), announced->end(), s.guid) != announced->end()) continue;
        announced->push_back(s.guid);
        LOG("devices: %s is new; it gets a slot at the next start", s.name.c_str());
    }
    for (size_t i = 0; i < g_records.size(); ++i) {
        const JoyProxy* proxy = g_proxies[i].load();
        const bool has = proxy && proxy->attached();
        res.have_attached |= has;
        res.have_stand_in |= !has;
    }
    release_all(connected);
    return res;
}

// --- The hot-plug watcher: one thread with a message-only window that listens for HID arrivals and removals.
constexpr GUID kHidInterface = {0x4D1E55B2, 0xF16F, 0x11CF, {0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};
constexpr UINT_PTR kTimerDebounce = 1;
constexpr UINT_PTR kTimerRetry = 2;
constexpr UINT kDebounceMs = 250;
constexpr UINT kRetryMs = 500;

struct Watcher {
    bool running = false;  // the thread was started; its handle is closed at once
    HANDLE stop = nullptr;  // signalled to end the thread
    HANDLE done = nullptr;  // signalled when the thread has cleaned up
    // The rest is used by the watcher thread only.
    HWND hwnd = nullptr;
    IDirectInput8W* di = nullptr;
    bool arrival = false;
    bool removal = false;
    bool force_reattach = false;
    int retries = 0;
    bool failed_logged = false;
    std::vector<std::string> announced;
};
Watcher g_watcher;
std::atomic<bool> g_watcher_started{false};

void hotplug_pass() {
    HotplugResult r;
    try {
        r = attach_changes(g_watcher.di, g_watcher.force_reattach, &g_watcher.announced);
    } catch (...) {
        r.failed = true;
        if (!g_watcher.failed_logged) {
            g_watcher.failed_logged = true;
            LOG("devices: a hot-plug check failed; the slots are left as they are");
        }
    }
    if (!r.failed) g_watcher.force_reattach = false;  // a failed check keeps the pending removal for the retry
    if (devslots::hotplug_should_retry(g_watcher.arrival, g_watcher.removal, r.attached, r.detached, r.have_stand_in,
                                       r.have_attached, g_watcher.retries, r.failed)) {
        ++g_watcher.retries;
        SetTimer(g_watcher.hwnd, kTimerRetry, kRetryMs, nullptr);
    } else {
        g_watcher.arrival = g_watcher.removal = false;
        g_watcher.force_reattach = false;
        g_watcher.retries = 0;
    }
}

LRESULT CALLBACK watcher_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DEVICECHANGE && (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)) {
        if (wp == DBT_DEVICEARRIVAL) {
            g_watcher.arrival = true;
        } else {
            g_watcher.removal = true;
            g_watcher.force_reattach = true;
        }
        g_watcher.retries = 0;
        KillTimer(hwnd, kTimerRetry);
        SetTimer(hwnd, kTimerDebounce, kDebounceMs, nullptr);  // restarts a running debounce
        return TRUE;
    }
    if (msg == WM_TIMER && (wp == kTimerDebounce || wp == kTimerRetry)) {
        KillTimer(hwnd, wp);
        hotplug_pass();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

DWORD WINAPI watcher_thread(LPVOID) {
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    HINSTANCE inst = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&watcher_proc), &inst);
    const wchar_t* const cls = L"LazySF2PatchHotplug";
    HDEVNOTIFY notify = nullptr;
    bool class_ok = false;

    const HRESULT hr = direct_input8_create_original(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, kIidDirectInput8W,
                                                     reinterpret_cast<void**>(&g_watcher.di));
    if (FAILED(hr) || !g_watcher.di) {
        g_watcher.di = nullptr;
        LOG("devices: the hot-plug watcher could not create its DirectInput object (0x%08lx); no hot-plug", hr);
    } else {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = &watcher_proc;
        wc.hInstance = inst;
        wc.lpszClassName = cls;
        class_ok = RegisterClassExW(&wc) != 0;
        if (class_ok) g_watcher.hwnd = CreateWindowExW(0, cls, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
        if (g_watcher.hwnd) {
            DEV_BROADCAST_DEVICEINTERFACE_W filter{};
            filter.dbcc_size = sizeof filter;
            filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
            filter.dbcc_classguid = kHidInterface;
            notify = RegisterDeviceNotificationW(g_watcher.hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
        }
        if (!notify) {
            LOG("devices: the hot-plug watcher could not register for HID notifications (error %lu); no hot-plug",
                GetLastError());
        } else {
            LOG("devices: hot-plug watcher running");
            for (;;) {
                const DWORD w = MsgWaitForMultipleObjects(1, &g_watcher.stop, FALSE, INFINITE, QS_ALLINPUT);
                if (w != WAIT_OBJECT_0 + 1) break;  // stop signalled, or the wait failed
                MSG m;
                bool quit = false;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    if (m.message == WM_QUIT) {
                        quit = true;
                        break;
                    }
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
                if (quit) break;
            }
        }
    }

    if (notify) UnregisterDeviceNotification(notify);
    if (g_watcher.hwnd) {
        KillTimer(g_watcher.hwnd, kTimerDebounce);
        KillTimer(g_watcher.hwnd, kTimerRetry);
        DestroyWindow(g_watcher.hwnd);
        g_watcher.hwnd = nullptr;
    }
    if (class_ok) UnregisterClassW(cls, inst);
    if (g_watcher.di) {
        g_watcher.di->Release();
        g_watcher.di = nullptr;
    }
    if (com) CoUninitialize();
    SetEvent(g_watcher.done);  // last: shutdown may return to the loader after this
    return 0;
}

/// <summary>Starts the hot-plug watcher once, after the game's first enumeration built the slots.</summary>
void start_watcher() {
    if (g_watcher_started.exchange(true)) return;
    g_watcher.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_watcher.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_watcher.stop && g_watcher.done) {
        if (HANDLE t = CreateThread(nullptr, 0, &watcher_thread, nullptr, 0, nullptr)) {
            CloseHandle(t);
            g_watcher.running = true;
        }
    }
    if (!g_watcher.running) LOG("devices: the hot-plug watcher could not be started (error %lu); no hot-plug", GetLastError());
}

HRESULT STDMETHODCALLTYPE h_EnumDevices(IUnknown* self, DWORD dev_type, LPDIENUMDEVICESCALLBACKW cb, LPVOID ref,
                                        DWORD flags) {
    if (t_own_call || dev_type != kGameCtrlClass || !cb) return o_EnumDevices(self, dev_type, cb, ref, flags);

    int slots = -1;
    try {
        {
            std::lock_guard<std::mutex> lock(g_mutex);  // built once: later enumerations serve the same proxies
            if (g_slots_ready) slots = static_cast<int>(g_records.size());
        }
        if (slots < 0) slots = build_slots(static_cast<IDirectInput8W*>(self));
    } catch (...) {
        LOG("devices: building the slots failed; the game enumerates its controllers as stock");
    }
    if (slots < 0) return o_EnumDevices(self, dev_type, cb, ref, flags);
    start_watcher();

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

void device_bindings_shutdown(bool process_exit) {
    if (!g_watcher.running) return;
    SetEvent(g_watcher.stop);
    if (process_exit) return;  // the OS has already ended the thread
    // Wait for the thread's cleanup, not for the thread itself: it cannot finish exiting while the loader lock is held.
    if (WaitForSingleObject(g_watcher.done, 1000) != WAIT_OBJECT_0) LOG("devices: the hot-plug watcher did not stop in time");
}

bool device_bindings_is_stand_in(int slot) {
    if (slot < 0 || slot >= static_cast<int>(devslots::kMaxSlots)) return false;
    return g_stand_in[static_cast<size_t>(slot)].load();
}

}  // namespace LazyWorks::SF2Patch::hooks
