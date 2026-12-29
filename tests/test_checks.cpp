#include "test_checks.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int g_fail = 0;
int g_checks = 0;
std::string g_table_name;
std::vector<std::string> g_failed;
std::vector<std::string> g_roots;

namespace {

const auto g_run_start = std::chrono::steady_clock::now();
// LAZYSF2_TEST_VERBOSE=1 prints the context notes as they are taken; otherwise only a failed check shows them.
const bool g_verbose = [] {
    char* v = nullptr;
    size_t n = 0;
    const bool on = _dupenv_s(&v, &n, "LAZYSF2_TEST_VERBOSE") == 0 && v && *v && *v != '0';
    std::free(v);
    return on;
}();
std::string g_group;                 // the last unindented line printed: the test group
std::string g_root;                  // the root cause logged in this group, if any
std::vector<std::string> g_notes;    // context of the current group
size_t g_notes_shown = 0;

}  // namespace

double run_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_run_start).count(); }

static std::string vformat(const char* fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    const int n = std::vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n) + 1, '\0');
    std::vsnprintf(out.data(), out.size(), fmt, ap);
    out.resize(static_cast<size_t>(n));
    return out;
}

void tprintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string out = vformat(fmt, ap);
    va_end(ap);
    std::fwrite(out.data(), 1, out.size(), stdout);
    if (!out.empty() && out[0] != ' ' && out[0] != '\n') {
        g_group = out.substr(0, out.find('\n'));
        g_notes.clear();
        g_notes_shown = 0;
        g_root.clear();
    }
}

void note(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::string line = vformat(fmt, ap);
    va_end(ap);
    if (g_verbose) std::printf("    [ctx t=%.1f] %s\n", run_seconds(), line.c_str());
    g_notes.push_back(std::move(line));
    if (g_notes.size() > 60) {
        g_notes.erase(g_notes.begin());
        if (g_notes_shown) --g_notes_shown;
    }
    if (g_verbose) g_notes_shown = g_notes.size();
}

static const char* base_name(const char* path) {
    const char* a = std::strrchr(path, '\\');
    const char* b = std::strrchr(path, '/');
    const char* c = a > b ? a : b;
    return c ? c + 1 : path;
}

void root_cause(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string line = vformat(fmt, ap);
    va_end(ap);
    std::printf("  [ROOT] %s (group: %s, t=%.1f s)\n", line.c_str(), g_group.c_str(), run_seconds());
    g_root = line;
    g_roots.push_back(g_group + ": " + line);
}

void expect(bool ok, const char* what, std::source_location loc) {
    ++g_checks;
    if (ok) {
        std::printf("  [ok] %s\n", what);
        return;
    }
    ++g_fail;
    char where[160];
    std::snprintf(where, sizeof(where), "%s:%u", base_name(loc.file_name()), loc.line());
    const std::string repeat = "repeat: --group \"" + g_table_name + "\"";
    std::printf("  [FAIL] %s  {group: %s; %s; t=%.1f s%s; %s}\n", what, g_group.c_str(), where, run_seconds(),
                g_root.empty() ? "" : "; after the root cause above", repeat.c_str());
    char tail[64];
    std::snprintf(tail, sizeof(tail), " (%s, t=%.1f s)%s", where, run_seconds(), g_root.empty() ? "" : " [after root cause]");
    g_failed.push_back("[" + g_group + "] " + what + tail + "; " + repeat);
    if (g_notes_shown < g_notes.size()) {
        for (size_t i = g_notes_shown; i < g_notes.size(); ++i) std::printf("    [ctx] %s\n", g_notes[i].c_str());
        g_notes_shown = g_notes.size();
    }
}

static void print_failures() {
    if (!g_roots.empty()) {
        std::printf("root causes:\n");
        for (const std::string& r : g_roots) std::printf("  - %s\n", r.c_str());
    }
    if (g_failed.empty()) return;
    std::printf("failed checks:\n");
    for (const std::string& f : g_failed) std::printf("  - %s\n", f.c_str());
}

int finish() {
    print_failures();
    std::printf("%d checks, %.1f s\n", g_checks, run_seconds());
    std::printf(g_fail ? "FAILED (%d)\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
