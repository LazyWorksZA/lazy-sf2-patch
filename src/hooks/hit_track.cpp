// See hit_track.h.
#include "hooks/hit_track.h"

#include <windows.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "acmi/airfields.h"
#include "acmi/ini.h"
#include "hooks/hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/mission_content.h"
#include "hooks/perf_data.h"
#include "hooks/world_walk.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr size_t kMaxSampled = 256, kMaxChanges = 256;
constexpr size_t kTypeChars = 32;

struct Sampled {
    uint64_t seq = 0;
    char type[kTypeChars] = {};
    acmi::DamageSnap snap;
};
struct Kept {
    uint64_t seq = 0;
    acmi::DamageSnap snap;
};
struct Names {
    bool have = false;
    acmi::PartNames names;
};

Sampled g_sampled[kMaxSampled];
size_t g_n_sampled = 0;
bool g_fresh = false;  // a sample was taken since the last flush
std::vector<Kept> g_kept;
std::map<std::string, Names> g_names;  // by lower-case type, kept for the session

// An object's active flag; false when unreadable. No C++ objects (SEH).
bool is_active(const void* obj) {
    __try {
        return *reinterpret_cast<const volatile int*>(static_cast<const char*>(obj) + 0x04) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const Names& names_for(const char* type) {
    const std::string key = acmi::to_lower_ascii(type);
    auto it = g_names.find(key);
    if (it != g_names.end()) return it->second;
    Names n;
    const char* why = nullptr;
    if (key.empty() || !content_name_ok(type)) {
        why = "unknown type";
    } else {
        acmi::Ini data;
        std::string data_name;
        bool main_found = false;
        if (!perf::find_data_ini(type, &data, &data_name, &main_found)) {
            why = "data ini not found";
        } else {
            n.names = acmi::parse_part_names(data);
            n.have = !n.names.parts.empty();
            if (!n.have) why = "no Component entries";
        }
    }
    if (why) LOG("tacview: hits: %s: no part names (%s)", type[0] ? type : "?", why);
    return g_names.emplace(key, std::move(n)).first->second;
}

}  // namespace

void hit_track_reset() {
    g_n_sampled = 0;
    g_fresh = false;
    g_kept.clear();
}

void hit_track_sample(const LiveAircraft* list, size_t n, uintptr_t ao) {
    g_n_sampled = 0;
    g_fresh = true;
    for (size_t i = 0; i < n && g_n_sampled < kMaxSampled; ++i) {
        if (!is_active(list[i].obj)) continue;
        Sampled& s = g_sampled[g_n_sampled];
        if (!read_damage_snap(list[i].obj, ao, &s.snap)) continue;
        s.seq = list[i].seq;
        size_t k = 0;
        for (; k + 1 < kTypeChars && list[i].type_name[k]; ++k) s.type[k] = list[i].type_name[k];
        s.type[k] = '\0';
        ++g_n_sampled;
    }
}

size_t hit_track_flush(double t, acmi::TacviewRec* out, size_t cap) {
    if (!g_fresh) return 0;
    g_fresh = false;
    // Aircraft gone from the sample (destroyed or removed) are forgotten.
    for (size_t i = 0; i < g_kept.size();) {
        bool seen = false;
        for (size_t k = 0; k < g_n_sampled && !seen; ++k) seen = g_sampled[k].seq == g_kept[i].seq;
        if (seen) ++i;
        else g_kept.erase(g_kept.begin() + static_cast<std::ptrdiff_t>(i));
    }
    size_t used = 0;
    for (size_t k = 0; k < g_n_sampled; ++k) {
        const Sampled& s = g_sampled[k];
        Kept* kept = nullptr;
        for (Kept& e : g_kept)
            if (e.seq == s.seq) kept = &e;
        if (!kept) {
            g_kept.push_back({s.seq, s.snap});
            continue;
        }
        acmi::HitChange changes[kMaxChanges];
        const size_t nc = acmi::diff_damage(kept->snap, s.snap, changes, kMaxChanges);
        kept->snap = s.snap;
        if (!nc) continue;
        const Names& nm = names_for(s.type);
        uint8_t pcls = acmi::TacviewRec::kAircraft;
        uint64_t pseq = 0;
        if (s.snap.attacker != 0xffffffffu && !world_walk_object_ref(s.snap.attacker, &pcls, &pseq)) pseq = 0;
        for (size_t c = 0; c < nc && used < cap; ++c) {
            acmi::TacviewRec& r = out[used++];
            r = acmi::TacviewRec{};
            r.kind = acmi::TacviewRec::kHit;
            r.obj_class = acmi::TacviewRec::kAircraft;
            r.seq = s.seq;
            r.parent_class = pseq ? pcls : acmi::TacviewRec::kAircraft;
            r.parent_seq = pseq;
            r.t = t;
            const std::string text = acmi::describe_hit(changes[c], nm.have ? &nm.names : nullptr);
            const size_t len = acmi::utf8_prefix(text, acmi::kRecNameChars);
            std::memcpy(r.name, text.data(), len);
            r.name[len] = '\0';
        }
    }
    return used;
}

}  // namespace LazyWorks::SF2Patch::hooks
