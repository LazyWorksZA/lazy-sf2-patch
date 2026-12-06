#pragma once
// What a shared mission uses (the theatre, every aircraft type, the weapons in their loadouts, the theatre's ground
// object types), each with a hash of its defining files, so a joining PC can check it has the same (L4). The pure part
// is here (unit tested); the file reads are in mission_content.cpp.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "acmi/ini.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>One thing a mission uses. kind: 'T' theatre, 'A' aircraft, 'W' weapon, 'G' ground object, 'P' the pool
/// of ground object types the game picks from at run time (by category). hash 0: the PC has none ('P': could not be
/// read, which never counts as a match).</summary>
struct ContentEntry {
    char kind = 0;
    std::string name;
    uint32_t hash = 0;
};

/// <summary>A name taken from a game file, usable in a path and a sidecar line: 1..64 printable ASCII characters
/// (spaces inside, as folder names may have) without path separators, ':', '=' or "..".</summary>
inline bool content_name_ok(const std::string& n) {
    if (n.empty() || n.size() > 64 || n.find("..") != std::string::npos || n.front() == ' ' || n.back() == ' ')
        return false;
    for (char c : n)
        if (c < 0x20 || c > 0x7e || c == '\\' || c == '/' || c == ':' || c == '=') return false;
    return true;
}

/// <summary>mission_content_check's answer while this PC's own type list is still being built (ask again later).
/// </summary>
inline constexpr char kContentNotReady = '\x01';

/// <summary>The most content lines a client checks; a longer list is refused (it would cost the menu thread too
/// much).</summary>
inline constexpr size_t kMaxContentEntries = 512;

/// <summary>The mission file's theatre and its flights' aircraft types with their loadout names (in file order,
/// repeated types kept once per loadout).</summary>
struct MissionUses {
    std::string theatre;
    std::vector<std::pair<std::string, std::string>> aircraft;  // type, loadout section (may be empty)
    std::vector<std::string> dropped;                           // names that cannot be used (logged by the caller)
};

inline MissionUses mission_uses(const acmi::Ini& msn) {
    MissionUses u;
    if (const std::string* m = msn.get("MissionHeader", "MissionMap")) {
        if (content_name_ok(*m))
            u.theatre = *m;
        else
            u.dropped.push_back(*m);
    }
    auto add = [&](const std::string& type, const std::string& loadout) {
        if (!content_name_ok(type)) {
            if (!type.empty()) u.dropped.push_back(type);
            return;
        }
        for (const auto& a : u.aircraft)
            if (acmi::to_lower_ascii(a.first) == acmi::to_lower_ascii(type) && a.second == loadout) return;
        u.aircraft.emplace_back(type, loadout);
    };
    if (const std::string* t = msn.get("MissionHeader", "AircraftType")) add(*t, "");
    for (const acmi::IniSection& s : msn.sections) {
        if (s.name.rfind("aircraftmission", 0) != 0) continue;
        std::string type, loadout;
        for (const auto& kv : s.items) {
            if (kv.first == "aircrafttype") type = kv.second;
            if (kv.first == "loadout") loadout = kv.second;
        }
        add(type, loadout);
    }
    return u;
}

/// <summary>The weapons and racks a loadout section of an aircraft's loadout ini names (Loadout[nn].WeaponType and
/// .RackType), each once. Without that section (none named, or not in the file) the [Default] section, else none:
/// listing every section would name weapons nobody flies and refuse a smaller install (*no_section is set then).
/// </summary>
inline std::vector<std::string> loadout_weapons(const acmi::Ini& loadout_ini, const std::string& section,
                                                std::vector<std::string>* dropped = nullptr, bool* no_section = nullptr) {
    std::vector<std::string> out;
    std::vector<const acmi::IniSection*> from;
    if (no_section) *no_section = false;
    if (const acmi::IniSection* s = section.empty() ? nullptr : loadout_ini.find(section)) {
        from.push_back(s);
    } else if (const acmi::IniSection* d = loadout_ini.find("Default")) {
        from.push_back(d);
    } else if (no_section) {
        *no_section = true;
    }
    for (const acmi::IniSection* s : from) {
        for (const auto& kv : s->items) {
            const size_t dot = kv.first.rfind('.');
            if (dot == std::string::npos) continue;
            const std::string field = kv.first.substr(dot + 1);
            if (field != "weapontype" && field != "racktype") continue;
            if (!content_name_ok(kv.second)) {
                if (dropped && !kv.second.empty()) dropped->push_back(kv.second);
                continue;
            }
            bool seen = false;
            for (const auto& w : out) seen = seen || acmi::to_lower_ascii(w) == acmi::to_lower_ascii(kv.second);
            if (!seen) out.push_back(kv.second);
        }
    }
    return out;
}

/// <summary>The ground object types a theatre's types ini uses (UseGroundObject=TRUE: Name is the object's folder).
/// </summary>
inline std::vector<std::string> theatre_ground_objects(const acmi::Ini& types) {
    std::vector<std::string> out;
    for (const acmi::IniSection& s : types.sections) {
        std::string name;
        bool ground = false;
        for (const auto& kv : s.items) {
            if (kv.first == "name") name = kv.second;
            if (kv.first == "usegroundobject") ground = acmi::to_lower_ascii(kv.second) == "true";
        }
        if (!ground || !content_name_ok(name)) continue;
        bool seen = false;
        for (const auto& g : out) seen = seen || acmi::to_lower_ascii(g) == acmi::to_lower_ascii(name);
        if (!seen) out.push_back(name);
    }
    return out;
}

/// <summary>Which aircraft ini a canonical form is made of: the main ini, the aircraft data ini, or any other file
/// (loadout, avionics: nothing is left out).</summary>
enum class AircraftIniKind { Main, Data, Other };

namespace detail {
inline bool starts_with_digits(const std::string& s, const char* prefix) {
    const size_t n = std::char_traits<char>::length(prefix);
    if (s.size() <= n || s.compare(0, n, prefix) != 0) return false;
    for (size_t i = n; i < s.size(); ++i)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}
inline bool ends_with(const std::string& s, const char* suffix) {
    const size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}
inline bool cosmetic_section(AircraftIniKind kind, const std::string& sec) {
    if (kind == AircraftIniKind::Main)
        return starts_with_digits(sec, "textureset") || starts_with_digits(sec, "lod") || sec == "shadow" || sec == "damagetexture";
    return kind == AircraftIniKind::Data && sec == "sound";
}
inline bool is_number(const std::string& v) {
    if (v.empty()) return false;
    char* end = nullptr;
    std::strtod(v.c_str(), &end);
    return end && *end == '\0';
}
inline bool cosmetic_key(AircraftIniKind kind, const std::string& key, const std::string& value) {
    if (kind == AircraftIniKind::Main)
        return key == "cockpitdatafile" || key == "loadoutimage" || key == "hangarscreen" || key == "loadingscreen" || key == "userlist";
    if (kind != AircraftIniKind::Data) return false;
    if (key == "destroyedmodel" || key == "pilotmodelname" || key == "seatmodelname" || ends_with(key, "effectsize")) return true;
    // A name, not a number: a numeric value of such a key may gate behaviour in a mod. effectsize is the exception.
    return !is_number(value) && (ends_with(key, "sound") || ends_with(key, "soundname") || ends_with(key, "effect") ||
                                 ends_with(key, "emittername"));
}
}  // namespace detail

/// <summary>The text an aircraft ini is hashed as: sections sorted by name, the keys of each sorted (a stable sort,
/// so repeated keys keep their file order), as "[section]" and "key=value" lines. Names are lower case and values
/// trimmed (the parser's); comments, blank lines, byte order and encoding do not matter. Left out: in the main ini
/// the livery ([TextureSetNNN]), model ([LODnnn]), [Shadow] and [DamageTexture] sections and the cockpit, screen and
/// user-list references; in the data ini the [Sound] section and the keys that name sounds, effects, emitters and the
/// destroyed, pilot and seat models. Model node names (ModelNodeName, DestroyedNodeName and the like) stay: whether
/// they steer which component a hit lands on is not settled (lazy-sf2-recon: recon-notes §35).</summary>
inline std::string canonical_aircraft_ini(const acmi::Ini& ini, AircraftIniKind kind) {
    std::vector<const acmi::IniSection*> secs;
    for (const acmi::IniSection& s : ini.sections)
        if (!detail::cosmetic_section(kind, s.name)) secs.push_back(&s);
    std::stable_sort(secs.begin(), secs.end(), [](const acmi::IniSection* a, const acmi::IniSection* b) { return a->name < b->name; });
    std::string out = "#ini\n";  // a present file never hashes like a missing one, even when all of it is left out
    for (const acmi::IniSection* s : secs) {
        std::vector<const std::pair<std::string, std::string>*> items;
        for (const auto& kv : s->items)
            if (!detail::cosmetic_key(kind, kv.first, kv.second)) items.push_back(&kv);
        std::stable_sort(items.begin(), items.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
        out += '[' + s->name + "]\n";
        for (const auto* kv : items) out += kv->first + '=' + kv->second + '\n';
    }
    return out;
}

/// <summary>FNV-1a over bytes, continuing from h.</summary>
inline uint32_t content_fnv(uint32_t h, const uint8_t* d, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        h ^= d[i];
        h *= 0x01000193u;
    }
    return h;
}

/// <summary>Sidecar lines: "content=A:F-105D:1a2b3c4d" (an old client ignores them).</summary>
inline std::string format_content(const std::vector<ContentEntry>& es) {
    std::string out;
    char line[96];
    for (const ContentEntry& e : es) {
        if (!content_name_ok(e.name)) continue;
        std::snprintf(line, sizeof(line), "content=%c:%s:%08lx\n", e.kind, e.name.c_str(), static_cast<unsigned long>(e.hash));
        out += line;
    }
    return out;
}

/// <summary>The content lines of a sidecar text; malformed ones are skipped.</summary>
inline std::vector<ContentEntry> parse_content(const std::string& text) {
    std::vector<ContentEntry> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("content=", 0) != 0) continue;
        const std::string v = line.substr(8);
        const size_t last = v.rfind(':');
        if (v.size() < 5 || v[1] != ':' || last == std::string::npos || last < 3) continue;
        const char kind = v[0];
        if (kind != 'T' && kind != 'A' && kind != 'W' && kind != 'G' && kind != 'P') continue;
        const std::string name = v.substr(2, last - 2), hex = v.substr(last + 1);
        if (!content_name_ok(name) || hex.empty() || hex.size() > 8) continue;
        char* end = nullptr;
        const unsigned long h = std::strtoul(hex.c_str(), &end, 16);
        if (*end) continue;
        out.push_back({kind, name, static_cast<uint32_t>(h)});
    }
    return out;
}

/// <summary>"missing: F-4E_67, AIM-9B; differs: AGM-12B": the host's entries this PC lacks (hash 0 here) or has
/// otherwise, at most max_names named (then "and N more"). Empty when all match. An entry the host lacks (hash 0)
/// matches whatever this PC has: the host's flight never uses it.</summary>
inline std::string content_diff(const std::vector<ContentEntry>& host, const std::vector<ContentEntry>& local,
                                size_t max_names = 4) {
    std::vector<std::string> missing, differs;
    for (const ContentEntry& h : host) {
        uint32_t mine = 0;
        for (const ContentEntry& l : local)
            if (l.kind == h.kind && acmi::to_lower_ascii(l.name) == acmi::to_lower_ascii(h.name)) mine = l.hash;
        if (h.kind == 'P') {
            // The ground object pool: the same set or the units placed from one seed differ; unreadable never matches.
            if (h.hash != 0 && mine == h.hash) continue;
            differs.push_back(h.hash == 0 || mine == 0 ? "ground objects (could not be compared)" : "ground objects");
            continue;
        }
        if (mine == h.hash || h.hash == 0) continue;  // the host lacks it too: its flight never uses it
        (mine == 0 ? missing : differs).push_back(h.name);
    }
    std::string out;
    size_t named = 0, more = 0;
    auto list = [&](const char* label, const std::vector<std::string>& v) {
        if (v.empty()) return;
        if (named == max_names) {
            more += v.size();
            return;
        }
        if (!out.empty()) out += "; ";
        out += label;
        bool first = true;
        for (const auto& n : v) {
            if (named == max_names) {
                ++more;
                continue;
            }
            out += first ? " " : ", ";
            out += n;
            first = false;
            ++named;
        }
    };
    list("missing:", missing);
    list("differs:", differs);
    if (more) out += "; and " + std::to_string(more) + " more";
    return out;
}

/// <summary>The host's view of whether one joined pilot can fly its mission, from the pilot's inventory (aircraft and
/// ground object types with hashes) alone: "missing: ...; differs: ..." as content_diff words it, empty when the
/// pilot can. Aircraft ('A') and ground ('G') entries are compared by hash. The ground pool ('P') hashes each type's
/// category, which an inventory does not carry, so the pool is compared by the set of ground type names (the hash's
/// category part is not rebuilt); it is left out when host_pool is empty or the mission's pool hash is 0. The theatre
/// and the weapons are not in an inventory: they are not checked here (the pilot's own check covers them).</summary>
inline std::string host_check_pilot(const std::vector<ContentEntry>& mission, const std::vector<std::string>& host_pool,
                                    const std::vector<ContentEntry>& pilot_inv, bool pool_is_shared_subset = false,
                                    size_t max_names = 4) {
    std::vector<ContentEntry> local;
    std::vector<ContentEntry> wanted;
    for (const ContentEntry& e : mission) {
        ContentEntry m = e;
        if (e.kind == 'A' || e.kind == 'G') {
            m.hash = 0;
            for (const ContentEntry& p : pilot_inv)
                if (p.kind == e.kind && acmi::to_lower_ascii(p.name) == acmi::to_lower_ascii(e.name)) m.hash = p.hash;
        } else if (e.kind == 'P') {
            if (e.hash == 0 || host_pool.empty()) continue;
            std::vector<std::string> a, b;
            for (const std::string& n : host_pool) a.push_back(acmi::to_lower_ascii(n));
            std::sort(a.begin(), a.end());
            a.erase(std::unique(a.begin(), a.end()), a.end());
            for (const ContentEntry& p : pilot_inv) {
                if (p.kind != 'G') continue;
                const std::string n = acmi::to_lower_ascii(p.name);
                // A filtered mission's pool is the shared set: the pilot's other types are not in it.
                if (pool_is_shared_subset && !std::binary_search(a.begin(), a.end(), n)) continue;
                b.push_back(n);
            }
            std::sort(b.begin(), b.end());
            b.erase(std::unique(b.begin(), b.end()), b.end());
            m.hash = a == b ? e.hash : e.hash ^ 1u;
        }
        wanted.push_back(e);
        local.push_back(m);
    }
    return content_diff(wanted, local, max_names);
}

/// <summary>The host's results of checking joined pilots against the armed mission, by pilot tag (callsigns are not
/// unique). A result holds for one publication of the mission and one version of the pilot's inventory.</summary>
class HostCheckCache {
public:
    bool fresh(uint32_t tag, uint32_t seq, uint32_t version) const {
        const auto it = m_.find(tag);
        return it != m_.end() && it->second.seq == seq && it->second.version == version;
    }
    /// <summary>Keeps a result; true when it should be logged: the pilot's first for this mission, or a different diff.
    /// </summary>
    bool store(uint32_t tag, uint32_t seq, uint32_t version, const std::string& diff) {
        const auto it = m_.find(tag);
        const bool log = it == m_.end() || it->second.seq != seq || it->second.diff != diff;
        m_[tag] = Entry{seq, version, diff};
        return log;
    }
    const std::string* diff(uint32_t tag) const {
        const auto it = m_.find(tag);
        return it == m_.end() ? nullptr : &it->second.diff;
    }
    /// <summary>Forgets the pilots that are not in tags.</summary>
    void prune(const std::vector<uint32_t>& tags) {
        for (auto it = m_.begin(); it != m_.end();)
            it = std::find(tags.begin(), tags.end(), it->first) != tags.end() ? std::next(it) : m_.erase(it);
    }

private:
    struct Entry {
        uint32_t seq, version;
        std::string diff;
    };
    std::map<uint32_t, Entry> m_;
};

/// <summary>The host screen's compatibility line: the pilots that cannot fly the armed mission (callsign, diff) and
/// those not checked yet. Empty when both are empty. One lacking pilot gets the diff in full; several are named (three
/// at most, then "+N more") with the details left to the log.</summary>
inline std::string host_warning_text(const std::vector<std::pair<std::string, std::string>>& lacking,
                                     const std::vector<std::string>& waiting = {}) {
    auto names = [](const std::vector<std::string>& v) {
        std::string s;
        for (size_t i = 0; i < v.size() && i < 3; ++i) s += (i ? ", " : "") + v[i];
        if (v.size() > 3) s += ", +" + std::to_string(v.size() - 3) + " more";
        return s;
    };
    std::string out;
    if (lacking.size() == 1) {
        out = lacking[0].first + " cannot fly this mission: " + lacking[0].second + ".";
    } else if (lacking.size() > 1) {
        std::vector<std::string> n;
        for (const auto& l : lacking) n.push_back(l.first);
        out = std::to_string(lacking.size()) + " pilots cannot fly this mission: " + names(n) + " (details in the log).";
    }
    if (!waiting.empty()) out += std::string(out.empty() ? "" : " ") + names(waiting) + ": not checked yet.";
    return out;
}

/// <summary>mission_content.cpp: the hash of an aircraft ('A') or ground object ('G') type from its own folder (a
/// type record's data path, absolute or relative to the game folder), as the content list hashes it. 0 if missing.
/// </summary>
uint32_t content_hash_in(char kind, const std::wstring& dir, const std::string& name);

/// <summary>mission_content.cpp: reads a game file by its path under the game folder (the player's folder first, then
/// the game folder, then the cats), as the content list does.</summary>
bool read_aircraft_file(const std::wstring& rel, std::vector<uint8_t>* out);

/// <summary>mission_content.cpp: an aircraft type's display name ([AircraftData] AircraftFullName of its main ini),
/// cached per type; menu thread only. Empty if the ini or the key is missing.</summary>
std::wstring aircraft_full_name(const std::string& type);

}  // namespace LazyWorks::SF2Patch::hooks
