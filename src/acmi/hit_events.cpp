#include "acmi/hit_events.h"

#include <cstdio>

namespace LazyWorks::SF2Patch::acmi {

namespace {

bool bit(uint64_t v, size_t i) { return i < 64 && ((v >> i) & 1u) != 0; }

bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::string key_at(const char* prefix, size_t n) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%s[%03zu]", prefix, n);
    return buf;
}

}  // namespace

size_t diff_damage(const DamageSnap& was, const DamageSnap& now, HitChange* out, size_t cap) {
    if (!was.valid || !now.valid) return 0;
    size_t n = 0;
    auto add = [&](HitChange::Kind k, size_t part, size_t index) {
        if (n < cap) {
            out[n].kind = k;
            out[n].part = static_cast<uint8_t>(part);
            out[n].index = static_cast<uint8_t>(index);
        }
        if (n < cap) ++n;
    };
    const size_t parts = now.parts < 64 ? now.parts : 64;
    for (size_t i = 0; i < parts; ++i)
        if (bit(now.lost, i) && !bit(was.lost, i)) add(HitChange::PartLost, i, 0);
    for (size_t i = 0; i < parts; ++i)
        if (bit(now.damaged, i) && !bit(was.damaged, i) && !bit(now.lost, i)) add(HitChange::PartDamaged, i, 0);
    const size_t sys = now.systems < kHitMaxSystems ? now.systems : kHitMaxSystems;
    const size_t wsys = was.systems < kHitMaxSystems ? was.systems : kHitMaxSystems;
    for (size_t j = 0; j < sys; ++j) {
        if (!bit(now.dead, j)) continue;
        for (size_t k = 0; k < wsys; ++k) {
            if (was.sys_part[k] != now.sys_part[j] || was.sys_index[k] != now.sys_index[j]) continue;
            if (!bit(was.dead, k)) add(HitChange::SystemDestroyed, now.sys_part[j], now.sys_index[j]);
            break;
        }
    }
    if (now.fire && !was.fire) add(HitChange::Fire, 0, 0);
    if (now.pilot_gone && !was.pilot_gone) add(HitChange::PilotGone, 0, 0);
    return n;
}

PartNames parse_part_names(const Ini& data) {
    PartNames r;
    for (size_t i = 1; i <= 64; ++i) {
        const std::string* v = data.get("AircraftData", key_at("Component", i));
        if (!v) break;
        r.parts.push_back(*v);
    }
    r.systems.resize(r.parts.size());
    for (size_t p = 0; p < r.parts.size(); ++p) {
        for (size_t i = 1; i <= 64; ++i) {
            const std::string* v = data.get(r.parts[p], key_at("SystemName", i));
            if (!v) break;
            r.systems[p].push_back(*v);
        }
    }
    return r;
}

std::string humanize_name(std::string_view raw) {
    std::string s;
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '_') { s += ' '; continue; }
        if (i > 0) {
            const char p = raw[i - 1];
            if ((is_upper(c) && (is_lower(p) || is_digit(p))) || (is_digit(c) && (is_lower(p) || is_upper(p)))) s += ' ';
        }
        s += is_upper(c) ? static_cast<char>(c - 'A' + 'a') : c;
    }
    std::string r;
    for (char c : s) {
        if (c == ' ' && (r.empty() || r.back() == ' ')) continue;
        r += c;
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}

std::string describe_hit(const HitChange& c, const PartNames* names) {
    const bool part_known = names && c.part < names->parts.size();
    const std::string part = part_known ? humanize_name(names->parts[c.part]) : "part " + std::to_string(c.part);
    switch (c.kind) {
        case HitChange::PartDamaged: return part + " damaged";
        case HitChange::PartLost: return part + " lost";
        case HitChange::SystemDestroyed:
            if (part_known && c.part < names->systems.size() && c.index < names->systems[c.part].size())
                return humanize_name(names->systems[c.part][c.index]) + " destroyed";
            return "system " + std::to_string(c.index) + " of part " + std::to_string(c.part) + " destroyed";
        case HitChange::Fire: return "on fire";
        case HitChange::PilotGone: return "pilot ejected or killed";
    }
    return {};
}

}  // namespace LazyWorks::SF2Patch::acmi
