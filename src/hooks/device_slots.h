// Device slot records and matching for the device-aware control bindings. Pure: no Windows or game calls.
#pragma once

#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "acmi/ini.h"

namespace LazyWorks::SF2Patch::hooks::devslots {

constexpr size_t kMaxSlots = 32;

/// <summary>Axis bits as in the game's mask: X=1, Y=2, Z=4, Rx=0x10, Ry=0x20, Rz=0x40, slider1=0x100, slider2=0x200.</summary>
struct Shape {
    uint32_t axes = 0x377;  // all eight: used when the shape is unknown
    int buttons = 32;
    int povs = 4;
    bool operator==(const Shape&) const = default;
};

/// <summary>A remembered device. name is the full name the game shows ("product [n]"); guid is the instance GUID, upper case, empty when unknown.</summary>
struct Record {
    std::string product;
    std::string name;
    std::string guid;
    Shape shape;
    bool shape_known = false;
    bool operator==(const Record&) const = default;
};

/// <summary>A connected device.</summary>
struct Seen {
    std::string product;
    std::string name;
    std::string guid;
    Shape shape;
};

/// <summary>A slot; seen is an index into the connected list, -1 for a stand-in.</summary>
struct Slot {
    Record record;
    int seen = -1;
};

struct Plan {
    std::vector<Slot> slots;
    bool records_changed = false;
    std::vector<int> dropped;  // connected devices left out because all kMaxSlots slots are taken
};

/// <summary>Strips a trailing " [digits]".</summary>
inline std::string product_of(std::string_view name) {
    if (name.size() >= 4 && name.back() == ']') {
        size_t i = name.size() - 1;
        size_t digits = 0;
        while (i > 0 && std::isdigit(static_cast<unsigned char>(name[i - 1]))) {
            --i;
            ++digits;
        }
        if (digits > 0 && i >= 2 && name[i - 1] == '[' && name[i - 2] == ' ')
            return std::string(name.substr(0, i - 2));
    }
    return std::string(name);
}

namespace detail {
inline bool ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}
}  // namespace detail

/// <summary>
/// Matches the remembered records to the connected devices, each device claimed at most once: GUID (case-insensitive),
/// then full name, then product. Unclaimed devices are appended as new records. A matched record takes the device's
/// guid and shape. Its name never changes: the name the game sees must stay stable, because the game's [DeviceName]
/// remap matches on it; the device's current name is used for matching only.
/// </summary>
inline Plan assign_slots(std::vector<Record> records, const std::vector<Seen>& connected) {
    Plan plan;
    if (records.size() > kMaxSlots) records.resize(kMaxSlots);
    std::vector<bool> claimed(connected.size(), false);
    plan.slots.resize(records.size());
    for (size_t i = 0; i < records.size(); ++i) plan.slots[i].record = std::move(records[i]);

    for (int pass = 0; pass < 3; ++pass) {
        for (auto& slot : plan.slots) {
            if (slot.seen >= 0) continue;
            const Record& r = slot.record;
            for (size_t c = 0; c < connected.size(); ++c) {
                if (claimed[c]) continue;
                const Seen& s = connected[c];
                const bool hit = pass == 0   ? (!r.guid.empty() && detail::ieq(r.guid, s.guid))
                                 : pass == 1 ? r.name == s.name
                                             : r.product == s.product;
                if (!hit) continue;
                claimed[c] = true;
                slot.seen = static_cast<int>(c);
                break;
            }
        }
    }
    for (auto& slot : plan.slots) {
        if (slot.seen < 0) continue;
        const Seen& s = connected[static_cast<size_t>(slot.seen)];
        Record& r = slot.record;
        if (r.guid != s.guid || !r.shape_known || !(r.shape == s.shape)) plan.records_changed = true;
        r.guid = s.guid;
        r.shape = s.shape;
        r.shape_known = true;
    }
    for (size_t c = 0; c < connected.size(); ++c) {
        if (claimed[c]) continue;
        if (plan.slots.size() >= kMaxSlots) {
            plan.dropped.push_back(static_cast<int>(c));
            continue;
        }
        Slot slot;
        slot.record.product = connected[c].product;
        slot.record.name = connected[c].name;
        slot.record.guid = connected[c].guid;
        slot.record.shape = connected[c].shape;
        slot.record.shape_known = true;
        slot.seen = static_cast<int>(c);
        plan.slots.push_back(std::move(slot));
        plan.records_changed = true;
    }
    return plan;
}

/// <summary>One change the hot-plug watcher makes to a slot's proxy.</summary>
struct HotplugAction {
    enum class Kind { Attach, Detach, Reattach };
    size_t slot = 0;
    Kind kind = Kind::Attach;
    int seen = -1;  // index into the connected list; -1 for Detach
};

struct HotplugDiff {
    std::vector<HotplugAction> actions;
    std::vector<Record> records;  // the slot records after matching (the slots only; new devices are not added)
    std::vector<int> new_seen;    // connected devices that belong to no slot
};

/// <summary>
/// Compares the slots with the connected devices using the start-up matching rules. A slot whose device is back gets
/// Attach, one whose device is gone gets Detach. With force_reattach (a removal was seen), a slot that stays attached is
/// attached again, because its old device object may be dead.
/// </summary>
inline HotplugDiff diff_hotplug(const std::vector<Record>& records, const std::vector<bool>& attached,
                                const std::vector<Seen>& connected, bool force_reattach) {
    HotplugDiff diff;
    const size_t n = records.size() < kMaxSlots ? records.size() : kMaxSlots;
    Plan plan = assign_slots(records, connected);
    for (size_t i = 0; i < plan.slots.size(); ++i) {
        if (i >= n) {
            diff.new_seen.push_back(plan.slots[i].seen);
            continue;
        }
        const int seen = plan.slots[i].seen;
        const bool was = i < attached.size() && attached[i];
        diff.records.push_back(plan.slots[i].record);
        if (seen >= 0 && !was) diff.actions.push_back({i, HotplugAction::Kind::Attach, seen});
        else if (seen >= 0 && force_reattach) diff.actions.push_back({i, HotplugAction::Kind::Reattach, seen});
        else if (seen < 0 && was) diff.actions.push_back({i, HotplugAction::Kind::Detach, -1});
    }
    return diff;
}

constexpr int kHotplugMaxRetries = 4;  // every 500 ms: 2 s

/// <summary>
/// Whether to look again after a debounced device event: an arrival that attached nothing while a slot has no device,
/// or a removal that detached nothing while a slot has one, or a check that failed, up to kHotplugMaxRetries times.
/// </summary>
inline bool hotplug_should_retry(bool arrival, bool removal, int attached, int detached, bool have_stand_in,
                                 bool have_attached, int retries_done, bool failed = false) {
    if (retries_done >= kHotplugMaxRetries) return false;
    if (failed) return true;  // the check itself did not run: look again whatever the event was
    return (arrival && have_stand_in && attached == 0) || (removal && have_attached && detached == 0);
}

/// <summary>Records from a control map's [DeviceName] JOYSTICKnn=name entries, in nn order; the shape is unknown.</summary>
inline std::vector<Record> records_from_map(const acmi::Ini& control_map) {
    std::vector<Record> out;
    const acmi::IniSection* sec = control_map.find("devicename");
    if (!sec) return out;
    std::vector<std::pair<int, std::string>> found;
    for (const auto& [key, value] : sec->items) {
        if (key.size() <= 8 || key.compare(0, 8, "joystick") != 0 || value.empty()) continue;
        int n = 0;
        const char* b = key.data() + 8;
        const char* e = key.data() + key.size();
        const auto res = std::from_chars(b, e, n);
        if (res.ec != std::errc() || res.ptr != e) continue;
        found.emplace_back(n, value);
    }
    for (size_t i = 1; i < found.size(); ++i)  // stable insertion sort by nn
        for (size_t j = i; j > 0 && found[j - 1].first > found[j].first; --j) std::swap(found[j - 1], found[j]);
    for (auto& [n, name] : found) {
        if (out.size() >= kMaxSlots) break;
        Record r;
        r.name = name;
        r.product = product_of(name);
        out.push_back(std::move(r));
    }
    return out;
}

namespace detail {
inline bool parse_uint(const std::string& v, int base, uint32_t* out) {
    std::string_view s = v;
    if (base == 16 && s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.remove_prefix(2);
    if (s.empty()) return false;
    uint32_t n = 0;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), n, base);
    if (res.ec != std::errc() || res.ptr != s.data() + s.size()) return false;
    *out = n;
    return true;
}
}  // namespace detail

/// <summary>Reads [DeviceNNN] sections in file order; skipped counts the unusable ones.</summary>
inline std::vector<Record> parse_records(const acmi::Ini& devices_ini, int* skipped) {
    std::vector<Record> out;
    int bad = 0;
    for (const auto& sec : devices_ini.sections) {
        if (sec.name.size() <= 6 || sec.name.compare(0, 6, "device") != 0) continue;
        if (out.size() >= kMaxSlots) break;
        const std::string* product = devices_ini.get(sec.name, "product");
        const std::string* name = devices_ini.get(sec.name, "name");
        if (!product || !name || product->empty() || name->empty()) {
            ++bad;
            continue;
        }
        Record r;
        r.product = *product;
        r.name = *name;
        if (const std::string* g = devices_ini.get(sec.name, "guid")) {
            r.guid = *g;
            for (auto& ch : r.guid) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }
        const std::string* a = devices_ini.get(sec.name, "axes");
        const std::string* b = devices_ini.get(sec.name, "buttons");
        const std::string* p = devices_ini.get(sec.name, "povs");
        bool ok = true;
        if (a && b && p) {
            uint32_t av = 0, bv = 0, pv = 0;
            if (detail::parse_uint(*a, 16, &av) && detail::parse_uint(*b, 10, &bv) && detail::parse_uint(*p, 10, &pv) &&
                bv <= 128 && pv <= 8) {
                r.shape.axes = av;
                r.shape.buttons = static_cast<int>(bv);
                r.shape.povs = static_cast<int>(pv);
                r.shape_known = true;
            } else {
                ok = false;
            }
        } else if (a || b || p) {
            ok = false;
        }
        if (!ok) {
            ++bad;
            continue;
        }
        out.push_back(std::move(r));
    }
    if (skipped) *skipped = bad;
    return out;
}

/// <summary>The devices.ini text for the records, one [DeviceNNN] section per slot in order (UTF-8, CRLF).</summary>
inline std::string format_records(const std::vector<Record>& records) {
    std::string out;
    char buf[64];
    for (size_t i = 0; i < records.size() && i < kMaxSlots; ++i) {
        const Record& r = records[i];
        std::snprintf(buf, sizeof buf, "[Device%03u]\r\n", static_cast<unsigned>(i + 1));
        out += buf;
        out += "Product=" + r.product + "\r\n";
        out += "Name=" + r.name + "\r\n";
        out += "Guid=" + r.guid + "\r\n";
        if (r.shape_known) {
            std::snprintf(buf, sizeof buf, "Axes=0x%04X\r\nButtons=%d\r\nPOVs=%d\r\n", r.shape.axes, r.shape.buttons,
                          r.shape.povs);
            out += buf;
        }
        out += "\r\n";
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::hooks::devslots
