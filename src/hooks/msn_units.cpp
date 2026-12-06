// Reads the stock Planning Map's unit data (flights, naval list, base table) from the loaded mission, for the lobby brief map.
// Menu thread only. See lazy-sf2-recon: recon-notes §40.7.
#include <windows.h>

#include <cstring>
#include <vector>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/map_units.h"
#include "hooks/msn_layout.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

template <class T>
T rd(const BYTE* p, size_t off) {
    T v;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

/// <summary>The list's record pointers, walked with our own node pointer. count < 0: until a null node (capped). SEH only.</summary>
bool walk_list(const BYTE* msn, size_t head_off, int count, std::vector<const BYTE*>* out) {
    out->clear();
    __try {
        const BYTE* node = rd<const BYTE*>(msn, head_off);
        for (int i = 0; (count < 0 || i < count) && i < msn::kMaxFlights; ++i) {
            if (!node) {
                if (count < 0) return true;
                return false;
            }
            const BYTE* rec = rd<const BYTE*>(node, msn::kNodeRec);
            if (!rec) return false;
            out->push_back(rec);
            node = rd<const BYTE*>(node, msn::kNodeNext);
        }
        return count >= 0 || node == nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_flight(const BYTE* r, units::Flight* f) {
    __try {
        f->flags = rd<uint32_t>(r, msn::kRecFlags);
        f->type = rd<int16_t>(r, msn::kRecType);
        f->f780 = rd<int32_t>(r, msn::kRecF780);
        f->count = rd<int16_t>(r, msn::kRecCount);
        f->side = rd<uint32_t>(r, msn::kFlightSide);
        f->x = rd<double>(r, msn::kRecX);
        f->y = rd<double>(r, msn::kRecY);
        f->first_cmd = rd<int16_t>(r, msn::kRecFirstCmd);
        f->first_x = rd<double>(r, msn::kRecFirstX);
        f->first_y = rd<double>(r, msn::kRecFirstY);
        f->base = rd<int32_t>(r, msn::kRecBase);
        f->f798 = rd<int32_t>(r, msn::kRecF798);
        f->target_area = rd<int32_t>(r, msn::kRecTargetArea);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_naval(const BYTE* r, units::Naval* n) {
    __try {
        n->flags = rd<uint32_t>(r, msn::kRecFlags);
        n->side = rd<uint32_t>(r, msn::kFlightSide);
        n->x = rd<double>(r, msn::kRecX);
        n->y = rd<double>(r, msn::kRecY);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The base table; empty on any failure. SEH only.</summary>
void read_bases(const BYTE* m, std::vector<units::Base>* out) {
    out->clear();
    __try {
        const int count = rd<int>(m, msn::kOffBaseCount);
        if (count <= 0 || count > msn::kMaxBases) return;
        const BYTE* arr = rd<const BYTE*>(m, msn::kOffBaseArray);
        if (!arr) return;
        out->resize(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const BYTE* e = arr + static_cast<size_t>(i) * msn::kBaseEntryBytes;
            __try {
                units::Base& b = (*out)[static_cast<size_t>(i)];
                b.flags = rd<uint32_t>(e, msn::kBaseFlags);
                b.x = rd<double>(e, msn::kBaseX);
                b.y = rd<double>(e, msn::kBaseY);
                b.ok = true;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                (*out)[static_cast<size_t>(i)] = units::Base{};
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out->clear();
    }
}

bool read_count(const BYTE* m, int* out) {
    __try {
        *out = rd<int>(m, msn::kOffFlightCount);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_side_mask(uint32_t* out) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return false;
    __try {
        *out = rd<uint32_t>(static_cast<const BYTE*>(at_rva(sm, msn::kRvaSideMask)), 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

bool read_unit_scene(int viewer_flight, units::Scene* out) {
    *out = units::Scene{};
    const BYTE* m = static_cast<const BYTE*>(sm_msn_object());
    if (!m) return false;

    std::vector<const BYTE*> recs;
    int count = 0;
    if (!read_count(m, &count) || count < 0 || count > msn::kMaxFlights || !walk_list(m, msn::kOffFlightHead, count, &recs)) return false;
    for (const BYTE* r : recs) {
        units::Flight f;
        if (!read_flight(r, &f)) {
            *out = units::Scene{};
            return false;
        }
        out->flights.push_back(f);
    }

    // The second list has no count in the notes: walk to the null node. A failure leaves it empty.
    if (walk_list(m, msn::kOffNavalHead, -1, &recs)) {
        for (const BYTE* r : recs) {
            units::Naval n;
            if (!read_naval(r, &n)) {
                out->naval.clear();
                break;
            }
            out->naval.push_back(n);
        }
    }

    read_bases(m, &out->bases);

    if (viewer_flight >= 0 && static_cast<size_t>(viewer_flight) < out->flights.size()) {
        out->viewer = viewer_flight;
        // The target area sits in the same table the stock slot +0x188 reads: the base entry with the flight's target area id.
        const units::Flight& v = out->flights[static_cast<size_t>(viewer_flight)];
        if (v.target_area >= 0 && static_cast<size_t>(v.target_area) < out->bases.size() &&
            out->bases[static_cast<size_t>(v.target_area)].ok) {
            out->have_target_pos = true;
            out->target_x = out->bases[static_cast<size_t>(v.target_area)].x;
            out->target_y = out->bases[static_cast<size_t>(v.target_area)].y;
        }
    }
    {  // the side mask is used only when it can tell two sides apart and holds the viewer's side; logged on change
        static uint32_t last_raw = 0xdeadbeef;
        static int last_why = -1;
        uint32_t raw = 0;
        const bool have = read_side_mask(&raw);
        int why = 0;  // 0 used, 1 unreadable, 2 fewer than two bits, 3 viewer side not in it
        if (!have) why = 1;
        else if ((raw & (raw - 1)) == 0) why = 2;
        else if (out->viewer >= 0 && (out->flights[static_cast<size_t>(out->viewer)].side & raw) == 0) why = 3;
        out->side_mask = why == 0 ? raw : 0;
        if (raw != last_raw || why != last_why) {
            last_raw = raw;
            last_why = why;
            static const char* kWhy[] = {"used", "unreadable", "fewer than two bits", "does not hold the viewer's side"};
            LOG("map icons: side mask 0x%x %s%s (neutral bit not read: a pair of different sides counts as opposing)", raw, kWhy[why],
                why == 0 ? "" : "; sides compare by equality");
        }
    }
    static int last[4] = {-2, -2, -2, -2};  // logged once per change, not per call
    const int now[4] = {static_cast<int>(out->flights.size()), static_cast<int>(out->naval.size()),
                        static_cast<int>(out->bases.size()), out->viewer};
    if (std::memcmp(last, now, sizeof(now)) != 0) {
        std::memcpy(last, now, sizeof(now));
        LOG("map icons: %d flights, %d naval, %d bases, viewer %d", now[0], now[1], now[2], now[3]);
    }
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
