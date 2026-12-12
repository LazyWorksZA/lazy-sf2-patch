#include "hooks/ground_roles.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "acmi/ini.h"
#include "acmi/object_types.h"
#include "config.h"
#include "hooks/game_files.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

std::unordered_map<std::string, std::string> g_roles;  // lower-case name -> role ("" for a miss)
std::wstring g_dir;                                    // <data dir>\Objects\GroundObject, "" until asked
bool g_dir_tried = false;
size_t g_with_role = 0;
LONGLONG g_ticks = 0;

std::wstring widen(const std::string& s) {
    std::wstring w;
    for (char c : s) w += static_cast<wchar_t>(static_cast<unsigned char>(c));
    return w;
}

bool read_ini(const std::wstring& path, acmi::Ini& out) {
    std::vector<uint8_t> bytes;
    if (!read_game_file(path, bytes)) return false;
    out = acmi::parse_ini(bytes.data(), bytes.size());
    return true;
}

std::string resolve(const std::string& name) {
    if (!g_dir_tried) {
        g_dir_tried = true;
        const std::wstring base = config::game_data_dir();  // the shell: once per recording
        if (!base.empty()) g_dir = base + L"\\Objects\\GroundObject";
    }
    if (g_dir.empty() || name.empty()) return {};
    for (char c : name)
        if (c == '\\' || c == '/' || c == ':') return {};
    const std::wstring folder = g_dir + L"\\" + widen(name) + L"\\";
    acmi::Ini object_ini;
    if (!read_ini(folder + widen(name) + L".ini", object_ini)) return {};
    const std::string data_name = acmi::object_data_file(object_ini);
    if (data_name.empty()) return {};
    for (char c : data_name)
        if (c == '\\' || c == '/' || c == ':') return {};
    acmi::Ini data_ini;
    if (!read_ini(folder + widen(data_name), data_ini)) return {};
    return acmi::ground_object_role(data_ini);
}

}  // namespace

const char* ground_role(const char* sf2_name) {
    if (!sf2_name || !*sf2_name) return "";
    const std::string key = acmi::to_lower_ascii(sf2_name);
    const auto it = g_roles.find(key);
    if (it != g_roles.end()) return it->second.c_str();
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    std::string role = resolve(sf2_name);
    QueryPerformanceCounter(&t1);
    g_ticks += t1.QuadPart - t0.QuadPart;
    if (!role.empty()) ++g_with_role;
    return g_roles.emplace(key, std::move(role)).first->second.c_str();
}

void ground_roles_reset() {
    g_roles.clear();
    g_dir.clear();
    g_dir_tried = false;
    g_with_role = 0;
    g_ticks = 0;
}

void ground_roles_log() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const double ms = f.QuadPart ? 1000.0 * static_cast<double>(g_ticks) / static_cast<double>(f.QuadPart) : 0.0;
    LOG("tacview: ground roles: %zu names, %zu with a role, %.1f ms reading", g_roles.size(), g_with_role, ms);
}

}  // namespace LazyWorks::SF2Patch::hooks
