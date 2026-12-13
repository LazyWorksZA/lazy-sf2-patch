// The jet controls' memory access (see jet_mirror.h), with AircraftObject's base given. SEH-guarded, no logging, so
// the tests can run it on a fake aircraft. Fixed offsets, July 2013 AircraftObject.dll only.
#include <windows.h>

#include <cstring>

#include "acmi/hit_events.h"
#include "hooks/hit_track.h"
#include "hooks/jet_layout.h"
#include "hooks/jet_mirror.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

// The engine's slot 22 (set running) if it is the function we read. SEH only.
void* engine_setter(const BYTE* eng, uintptr_t ao) {
    void** vt = *reinterpret_cast<void** const*>(eng);
    const uintptr_t v = reinterpret_cast<uintptr_t>(vt);
    if (v < ao || v >= ao + jet::kAoSize) return nullptr;
    void* f = vt[jet::kEngSetRunningSlot];
    return reinterpret_cast<uintptr_t>(f) == ao + jet::kRvaEngSetRunning ? f : nullptr;
}

int engine_count(const BYTE* o) {
    int16_t n = 0;
    std::memcpy(&n, o + jet::kEngineCount, 2);
    return n < 0 ? 0 : n > 8 ? 8 : n;
}

}  // namespace

namespace {

// The aircraft's own fields for a damage snapshot. SEH only (no C++ objects).
bool read_snap_head(const BYTE* o, acmi::DamageSnap* s) {
    __try {
        uint32_t flags = 0, state = 0;
        int32_t ncomp = 0;
        std::memcpy(&flags, o + jet::kFlags, 4);
        std::memcpy(&state, o + jet::kStateWord, 4);
        std::memcpy(&ncomp, o + jet::kComponents + jet::kListCount, 4);
        std::memcpy(&s->attacker, o + jet::kObjAttacker, 4);
        s->fire = (flags & jet::kFlagFire) != 0;
        s->pilot_gone = (state & jet::kStatePilotGone) != 0;
        BYTE* const* comps = *reinterpret_cast<BYTE* const* const*>(o + jet::kComponents + jet::kListArray);
        const int n = ncomp < 0 ? 0 : ncomp > 64 ? 64 : ncomp;
        s->parts = static_cast<uint8_t>(n);
        for (int i = 0; comps && i < n; ++i) {
            const BYTE* c = comps[i];
            if (!c) continue;
            int32_t att = 1, shows = 0;
            float dmg = 0;
            std::memcpy(&att, c + jet::kCompAttached, 4);
            std::memcpy(&dmg, c + jet::kCompDamage, 4);
            std::memcpy(&shows, c + jet::kCompShowsDamage, 4);
            if (!att) s->lost |= 1ull << i;
            if (dmg > 0 || shows != 0) s->damaged |= 1ull << i;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool system_working(const BYTE* sys) {
    __try {
        int32_t w = 1;
        std::memcpy(&w, sys + jet::kSysWorking, 4);
        return w != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

}  // namespace

bool read_damage_snap(const void* obj, uintptr_t ao, acmi::DamageSnap* out) {
    if (!obj || !ao || !out) return false;
    acmi::DamageSnap s;
    if (!read_snap_head(static_cast<const BYTE*>(obj), &s)) return false;
    SysRef sys[256];
    const int n = jet_list_systems(const_cast<void*>(obj), ao, sys, 256);
    for (int i = 0; i < n && s.systems < acmi::kHitMaxSystems; ++i) {
        const jet::SysKind k = jet::sys_kind(sys[i].vt, nullptr);
        if (k != jet::SysKind::JetEngine && k != jet::SysKind::FuelTank && k != jet::SysKind::FixedGun) continue;
        if (!system_working(sys[i].sys)) s.dead |= 1ull << s.systems;
        s.sys_part[s.systems] = static_cast<uint8_t>(sys[i].comp);
        s.sys_index[s.systems] = static_cast<uint8_t>(sys[i].index);
        ++s.systems;
    }
    s.valid = true;
    *out = s;
    return true;
}

int jet_list_systems(void* obj, uintptr_t ao, SysRef* out, int max) {
    int k = 0;
    if (!obj || !ao) return 0;
    __try {
        BYTE* o = static_cast<BYTE*>(obj);
        int32_t ncomp = 0;
        std::memcpy(&ncomp, o + jet::kComponents + jet::kListCount, 4);
        BYTE* const* comps = *reinterpret_cast<BYTE* const* const*>(o + jet::kComponents + jet::kListArray);
        for (int i = 0; comps && i < ncomp && i < 64 && k < max; ++i) {
            BYTE* c = comps[i];
            if (!c) continue;
            int32_t nsys = 0;
            std::memcpy(&nsys, c + jet::kCompSystems + jet::kListCount, 4);
            BYTE* const* sys = *reinterpret_cast<BYTE* const* const*>(c + jet::kCompSystems + jet::kListArray);
            for (int j = 0; sys && j < nsys && j < 64 && k < max; ++j) {
                BYTE* s = sys[j];
                if (!s) continue;
                const uintptr_t vt = *reinterpret_cast<uintptr_t*>(s);
                out[k].sys = s;
                out[k].vt = vt >= ao && vt < ao + jet::kAoSize ? static_cast<uint32_t>(vt - ao) : 0;
                out[k].comp = i;
                out[k].index = j;
                ++k;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return k;
}

bool jet_read_controls_at(const void* obj, uintptr_t ao, JetControls* out) {
    if (!ao || !obj) return false;
    JetControls c;
    __try {
        const BYTE* o = static_cast<const BYTE*>(obj);
        const float* in = *reinterpret_cast<const float* const*>(o + jet::kInputs);
        if (!in) return false;
        c.throttle = in[jet::kInputThrottle];
        if (in[jet::kInputGun1] > 0.0f) c.guns |= 1;
        if (in[jet::kInputGun2] > 0.0f) c.guns |= 2;
        const int n = engine_count(o);
        c.engine_count = static_cast<uint8_t>(n);
        for (int i = 0; i < n; ++i) {
            const BYTE* e = *reinterpret_cast<const BYTE* const*>(o + jet::kEngines + 4 * i);
            int16_t run = 1;  // an engine we cannot read is reported running, so no avatar switches it off
            if (e && engine_setter(e, ao)) std::memcpy(&run, e + jet::kEngRunning, 2);
            if (run) c.engines |= static_cast<uint8_t>(1u << i);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    *out = c;
    return true;
}

JetWriteResult jet_write_controls_at(void* obj, uintptr_t ao, const JetControls& c, bool inputs) {
    JetWriteResult r;
    if (!ao || !obj) return r;
    __try {
        BYTE* o = static_cast<BYTE*>(obj);
        if (inputs) {
            float* in = *reinterpret_cast<float* const*>(o + jet::kInputs);
            if (!in) return r;
            for (size_t k = jet::kInputThrottle; k <= jet::kInputThrottleLast; ++k) in[k] = c.throttle;
            in[jet::kInputGun1] = (c.guns & 1) ? 1.0f : 0.0f;
            in[jet::kInputGun2] = (c.guns & 2) ? 1.0f : 0.0f;
        }
        r.ok = true;
        const int n = engine_count(o) < c.engine_count ? engine_count(o) : c.engine_count;
        for (int i = 0; i < n; ++i) {
            BYTE* e = *reinterpret_cast<BYTE* const*>(o + jet::kEngines + 4 * i);
            if (!e) continue;
            void* set = engine_setter(e, ao);
            if (!set) {
                r.engines_refused |= static_cast<uint8_t>(1u << i);
                continue;
            }
            int16_t run = 0;
            int32_t failed = 0;
            std::memcpy(&run, e + jet::kEngRunning, 2);
            std::memcpy(&failed, e + jet::kEngFire, 4);
            const bool want = (c.engines >> i) & 1u;
            if ((run != 0) == want || (want && failed)) continue;  // a failed engine is not restarted
            reinterpret_cast<void(__fastcall*)(void*, void*, int)>(set)(e, nullptr, want ? 1 : 0);
            r.engines_set |= static_cast<uint8_t>(1u << i);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        r.ok = false;
    }
    return r;
}

bool jet_read_axes_at(const void* obj, uintptr_t ao, JetAxes* out) {
    if (!ao || !obj) return false;
    JetAxes a;
    __try {
        const float* in = *reinterpret_cast<const float* const*>(static_cast<const BYTE*>(obj) + jet::kInputs);
        if (!in) return false;
        for (size_t i = 0; i < 6; ++i) a.v[i] = in[jet::kInputAxes[i]];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    *out = a;
    return true;
}

bool jet_write_axes_at(void* obj, uintptr_t ao, const JetAxes& a) {
    if (!ao || !obj) return false;
    __try {
        float* in = *reinterpret_cast<float* const*>(static_cast<BYTE*>(obj) + jet::kInputs);
        if (!in) return false;
        for (size_t i = 0; i < 6; ++i) in[jet::kInputAxes[i]] = a.v[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool jet_takeover_at(void* obj, uintptr_t ao, JetControls* taken) {
    if (!jet_read_controls_at(obj, ao, taken)) return false;
    __try {
        float* in = *reinterpret_cast<float* const*>(static_cast<BYTE*>(obj) + jet::kInputs);
        in[jet::kInputGun1] = 0.0f;
        in[jet::kInputGun2] = 0.0f;
        in[jet::kInputFire] = 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
