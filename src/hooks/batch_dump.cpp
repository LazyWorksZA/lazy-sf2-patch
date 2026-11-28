#include "hooks/batch_dump.h"

#include <windows.h>

#include <mutex>
#include <string>

#include "hooks/hooks.h"
#include "log.h"
#include "net/batch_dump_file.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {
constexpr unsigned kKeep = 2000;
std::mutex g_mx;
net::BatchDumpFile g_file;
bool g_tried = false;
unsigned g_n[2] = {};  // PeerFrames, WorldStates
}  // namespace

void batch_dump(const uint8_t* data, size_t len) {
    const uint8_t type = net::peek_world_type(data, len);
    const int kind = type == static_cast<uint8_t>(net::WorldType::PeerFrames)   ? 0
                     : type == static_cast<uint8_t>(net::WorldType::WorldStates) ? 1
                                                                                 : -1;
    if (kind < 0 || !probe_output_dir()) return;
    std::lock_guard<std::mutex> lock(g_mx);
    if (g_n[kind] >= kKeep) return;
    if (!g_file.is_open() && !g_tried) {
        g_tried = true;
        const bool ok = g_file.open(probe_output_dir());
        LOG("probe: net batch dump %s", ok ? "on (first 2000 PeerFrames and 2000 WorldStates)" : "could not open its file");
    }
    if (!g_file.is_open()) return;
    g_file.add(data, len);
    ++g_n[kind];
    if (g_n[0] >= kKeep && g_n[1] >= kKeep) {
        g_file.close();
        LOG("probe: net batch dump complete");
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
