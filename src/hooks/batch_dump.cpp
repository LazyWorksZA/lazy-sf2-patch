#include "hooks/batch_dump.h"

#include <windows.h>

#include <cstdio>
#include <mutex>
#include <string>

#include "hooks/hooks.h"
#include "log.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {
constexpr unsigned kKeep = 2000;
std::mutex g_mx;
FILE* g_file = nullptr;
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
    if (!g_file && !g_tried) {
        g_tried = true;
        const std::wstring path = std::wstring(probe_output_dir()) + L"\net-batches.bin";
        if (_wfopen_s(&g_file, path.c_str(), L"wb") != 0) g_file = nullptr;
        LOG("probe: net batch dump %s", g_file ? "on (first 2000 PeerFrames and 2000 WorldStates)" : "could not open its file");
    }
    if (!g_file) return;
    const uint32_t n = static_cast<uint32_t>(len);
    std::fwrite(&n, sizeof(n), 1, g_file);
    std::fwrite(data, 1, len, g_file);
    if (++g_n[kind] % 100 == 0) std::fflush(g_file);
    if (g_n[0] >= kKeep && g_n[1] >= kKeep) {
        std::fclose(g_file);
        g_file = nullptr;
        LOG("probe: net batch dump complete");
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
