#pragma once
// The parallel runner of lazysf2-net-tests: shares the groups out over child processes, runs them (each in a private
// temporary folder, all in one kill-on-close job object), and reads each child's transcript back. Windows only; no
// dependency on the test macros, so the logic has tests of its own (see runner_tests.cpp).
//
// A child prints marker lines, each in front of a newline of its own:
//   @@begin <id> <name>  /  @@end <id> <fails> <checks> <secs>   around the output of one group
//   @@failed <text>  /  @@root <text>                       the failed checks and root causes of the child
//   @@done <fails> <checks>                                 the closing line: without it the child counts as failed
//   @@crash <report>                                        written by the crash handler (crash_report.h); the last line that counts

#include <windows.h>

#include "crash_report.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <istream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::testrun {

/// <summary>Shares the groups `ids` (est: seconds a group takes, indexed by id) out over at most `children` children, longest
/// first onto the least loaded child. No child is empty; each share lists its ids in ascending (table) order.</summary>
inline std::vector<std::vector<size_t>> plan_shares(const std::vector<size_t>& ids, const std::vector<int>& est, size_t children) {
    std::vector<std::vector<size_t>> out;
    if (ids.empty() || children == 0) return out;
    const size_t n = std::min(children, ids.size());
    out.resize(n);
    std::vector<long> load(n, 0);
    std::vector<size_t> order = ids;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return est[a] > est[b]; });
    for (const size_t id : order) {
        size_t best = 0;
        for (size_t i = 1; i < n; ++i)
            if (load[i] < load[best]) best = i;
        out[best].push_back(id);
        load[best] += std::max(est[id], 1);
    }
    for (auto& share : out) std::sort(share.begin(), share.end());
    return out;
}

struct GroupOut {
    size_t id = 0;
    std::string name;
    std::string text;
    int fails = 0, checks = 0;
    double secs = 0;
    bool ended = false;
};

struct Transcript {
    std::vector<GroupOut> groups;
    std::vector<std::string> failed, roots;
    std::string crash;  // the crash report, if there is one
    bool done = false;
    int fails = 0, checks = 0;
};

/// <summary>Splits a child's output into groups and its closing line. A group that has no @@end (a crash in it) keeps what it
/// printed, with ended false.</summary>
inline Transcript parse_transcript(std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    Transcript t;
    GroupOut* cur = nullptr;
    size_t pos = 0;
    const auto starts = [](const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; };
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (!starts(line, "@@")) {
            if (cur) cur->text += line + "\n";
            continue;
        }
        if (cur && cur->text.size() >= 2 && cur->text.compare(cur->text.size() - 2, 2, "\n\n") == 0) cur->text.pop_back();  // our own newline
        const char* num = line.c_str();
        char* e = nullptr;
        const auto next_ull = [&](unsigned long long* v) {
            *v = std::strtoull(num, &e, 10);
            const bool ok = e != num;
            num = e;
            return ok;
        };
        const auto next_int = [&](int* v) {
            *v = static_cast<int>(std::strtol(num, &e, 10));
            const bool ok = e != num;
            num = e;
            return ok;
        };
        unsigned long long id = 0;
        int f = 0, c = 0;
        double secs = 0;
        if (starts(line, "@@crash ")) {
            t.crash = line.substr(8);
            if (pos > text.size()) t.crash += t.crash.empty() ? "(cut off)" : " (cut off)";  // the report is written with its newline
            break;  // the other threads ran on for a moment: what they printed does not count
        } else if (starts(line, "@@begin ")) {
            num += 8;
            if (next_ull(&id)) {
                t.groups.push_back({});
                cur = &t.groups.back();
                cur->id = static_cast<size_t>(id);
                if (*num == ' ') cur->name = num + 1;
            }
        } else if (starts(line, "@@end ")) {
            num += 6;
            if (next_ull(&id) && next_int(&f) && next_int(&c)) {
                secs = std::strtod(num, nullptr);
                if (cur && cur->id == id) {
                    cur->fails = f;
                    cur->checks = c;
                    cur->secs = secs;
                    cur->ended = true;
                }
                cur = nullptr;
            }
        } else if (starts(line, "@@failed ")) {
            t.failed.push_back(line.substr(9));
        } else if (starts(line, "@@root ")) {
            t.roots.push_back(line.substr(7));
        } else if (starts(line, "@@done ")) {
            num += 7;
            if (next_int(&f) && next_int(&c)) {
                t.done = true;
                t.fails = f;
                t.checks = c;
                cur = nullptr;
            }
        }
    }
    return t;
}

/// <summary>The function (or data) at `offset` from the start of a module, from the linker's map of it: "<name>+0x<n> (<object
/// file>)". The name is as the linker has it. Empty if the map has nothing there.</summary>
inline std::string resolve_in_map(std::istream& map, unsigned long offset) {
    unsigned long base = 0, best = 0;
    std::string best_text, line;
    while (std::getline(map, line)) {
        if (const char* preferred = " Preferred load address is "; line.find(preferred) == 0) base = std::strtoul(line.c_str() + std::strlen(preferred), nullptr, 16);
        std::istringstream s(line);
        std::string where, name, address, rest, object;  // " 0001:001bf480  ?f@@YAXXZ  005c0480 f  x.obj"
        if (!(s >> where >> name >> address) || where.size() != 13 || where[4] != ':' || address.size() != 8 ||
            address.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            continue;
        while (s >> rest) object = rest;
        const unsigned long at = std::strtoul(address.c_str(), nullptr, 16);
        if (at < base || at - base > offset || (at <= best && !best_text.empty())) continue;
        best = at;
        best_text = name + "|" + object;
    }
    if (best_text.empty()) return {};
    char plus[24];
    std::snprintf(plus, sizeof(plus), "+0x%lX", offset - (best - base));
    const size_t bar = best_text.rfind('|');
    return best_text.substr(0, bar) + plus + " (" + best_text.substr(bar + 1) + ")";
}

struct ChildSpec {
    std::wstring cmdline;
    std::wstring dir;  // the child's own folder: TEMP, TMP, LOCALAPPDATA and APPDATA point into it; its output goes to out.txt
};

struct ChildResult {
    bool started = false, timed_out = false;
    DWORD exit_code = 0, limit_ms = 0;
    std::string error;  // why it did not start
    std::string output;
};

/// <summary>", while running <group>" for the group the child was in at its end, "no group" if it was in none.</summary>
inline std::string while_running(const Transcript& t) {
    const bool in_group = !t.groups.empty() && !t.groups.back().ended;
    return ", while running " + (in_group ? t.groups.back().name : "no group");
}

/// <summary>"; <crash report>" if the child wrote one.</summary>
inline std::string crash_details(const Transcript& t) { return t.crash.empty() ? "" : "; " + t.crash; }

/// <summary>Why a child counts as failed, or empty if it ran to its closing line and its exit code agrees with it. Its start is
/// parsed by tools/test/net-tests-loop.ps1.</summary>
inline std::string child_problem(const ChildResult& r, const Transcript& t) {
    char buf[160];
    if (!r.started) return "did not start: " + r.error;
    if (r.timed_out) {
        std::snprintf(buf, sizeof(buf), "hung: no end after %lu s, killed", static_cast<unsigned long>(r.limit_ms / 1000));
        return buf + while_running(t) + crash_details(t);
    }
    if (!t.crash.empty()) {  // also with exit code 0: the main thread can get to its end while another one reports
        std::snprintf(buf, sizeof(buf), "crashed: exit code 0x%08lX, %s closing line", static_cast<unsigned long>(r.exit_code), t.done ? "after its" : "no");
        return buf + while_running(t) + crash_details(t);
    }
    if (!t.done) {
        if (r.exit_code != 0) std::snprintf(buf, sizeof(buf), "crashed: exit code 0x%08lX, no closing line", static_cast<unsigned long>(r.exit_code));
        else std::snprintf(buf, sizeof(buf), "ended without its closing line");
        return buf + while_running(t);
    }
    if (r.exit_code != (t.fails ? 1u : 0u)) {
        std::snprintf(buf, sizeof(buf), "exit code %lu does not match its closing line (%d failed)", static_cast<unsigned long>(r.exit_code), t.fails);
        return buf + while_running(t);
    }
    return {};
}

/// <summary>The path of this program.</summary>
inline std::wstring exe_path() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return exe;
}

/// <summary>A job object that kills its processes when its last handle closes (the runner's end, however it comes).</summary>
inline HANDLE make_kill_on_close_job() {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

/// <summary>The environment of this process, with the given variables set (or added), as a block for CreateProcess.</summary>
inline std::wstring make_env_block(const std::vector<std::pair<std::wstring, std::wstring>>& set) {
    std::vector<std::wstring> entries;
    if (wchar_t* env = GetEnvironmentStringsW()) {
        for (const wchar_t* p = env; *p; p += std::wcslen(p) + 1) {
            const std::wstring e = p;
            const size_t eq = e.find(L'=', 1);  // a leading '=' is a drive's current folder
            const std::wstring name = e.substr(0, eq);
            bool replaced = false;
            for (const auto& s : set) replaced = replaced || _wcsicmp(s.first.c_str(), name.c_str()) == 0;
            if (!replaced) entries.push_back(e);
        }
        FreeEnvironmentStringsW(env);
    }
    for (const auto& s : set) entries.push_back(s.first + L"=" + s.second);
    std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    std::wstring block;
    for (const auto& e : entries) {
        block += e;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

/// <summary>Makes a new folder at path, or at path-2, path-3... if a failed run with the same process id left one there. Returns
/// its path.</summary>
inline std::wstring make_run_folder(const std::wstring& path) {
    std::wstring dir = path;
    std::error_code ec;
    for (int n = 2; !std::filesystem::create_directories(dir, ec) && !ec; ++n) dir = path + L"-" + std::to_wstring(n);
    return dir;
}

struct Spawned {
    HANDLE process = nullptr;
    std::shared_ptr<crash::DumpLink> link;
    bool ok = false;
    std::string error;
};

/// <summary>Starts one child in the job, its output in dir\out.txt, its temporary and per-user folders inside dir.</summary>
inline Spawned spawn_child(HANDLE job, const ChildSpec& spec) {
    Spawned s;
    std::error_code ec;
    for (const wchar_t* sub : {L"T", L"L", L"R"}) std::filesystem::create_directories(std::filesystem::path(spec.dir) / sub, ec);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE out = CreateFileW((spec.dir + L"\\out.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    if (out == INVALID_HANDLE_VALUE || in == INVALID_HANDLE_VALUE) {
        s.error = "cannot open the output file";
        if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
        if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
        return s;
    }
    const std::wstring env = make_env_block({{L"TEMP", spec.dir + L"\\T"}, {L"TMP", spec.dir + L"\\T"},
                                             {L"LOCALAPPDATA", spec.dir + L"\\L"}, {L"APPDATA", spec.dir + L"\\R"}});
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = out;
    si.hStdError = out;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = spec.cmdline;
    const BOOL made = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, const_cast<wchar_t*>(env.c_str()),
                                     nullptr, &si, &pi);
    const DWORD err = GetLastError();
    CloseHandle(out);
    CloseHandle(in);
    if (!made) {
        s.error = "CreateProcess failed, error " + std::to_string(err);
        return s;
    }
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        s.error = "cannot put the child in the job, error " + std::to_string(GetLastError());
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return s;
    }
    s.link = std::make_shared<crash::DumpLink>();
    s.link->create(pi.dwProcessId);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    s.process = pi.hProcess;
    s.ok = true;
    return s;
}

/// <summary>Runs all children at once and waits for each; one that has not ended after limit_ms is killed (timed_out). Output is
/// read back from each child's out.txt; the dump of a crashed child goes to crash.dmp next to it.</summary>
inline std::vector<ChildResult> run_children(HANDLE job, const std::vector<ChildSpec>& specs, DWORD limit_ms) {
    std::vector<ChildResult> res(specs.size());
    std::vector<HANDLE> procs(specs.size(), nullptr);
    std::vector<std::shared_ptr<crash::DumpLink>> links(specs.size());
    std::vector<DWORD> started_at(specs.size(), 0);
    for (size_t i = 0; i < specs.size(); ++i) {
        res[i].limit_ms = limit_ms;
        const Spawned s = spawn_child(job, specs[i]);
        res[i].started = s.ok;
        res[i].error = s.error;
        procs[i] = s.process;
        links[i] = s.link;
        started_at[i] = GetTickCount();
    }
    for (;;) {
        std::vector<HANDLE> wait;
        std::vector<size_t> who;
        for (size_t i = 0; i < procs.size(); ++i)
            if (procs[i]) {
                wait.push_back(procs[i]);
                who.push_back(i);
            }
        if (wait.empty()) break;
        for (size_t base = 0; base < wait.size(); base += MAXIMUM_WAIT_OBJECTS) {
            const DWORD n = static_cast<DWORD>(std::min<size_t>(MAXIMUM_WAIT_OBJECTS, wait.size() - base));
            const DWORD r = WaitForMultipleObjects(n, wait.data() + base, FALSE, wait.size() > MAXIMUM_WAIT_OBJECTS ? 20 : 100);
            if (r < WAIT_OBJECT_0 + n) {
                const size_t i = who[base + (r - WAIT_OBJECT_0)];
                GetExitCodeProcess(procs[i], &res[i].exit_code);
                CloseHandle(procs[i]);
                procs[i] = nullptr;
            }
        }
        for (size_t i = 0; i < procs.size(); ++i)
            if (procs[i]) crash::serve_dump(*links[i], procs[i], specs[i].dir + L"\\crash.dmp");
        for (size_t i = 0; i < procs.size(); ++i)
            if (procs[i] && GetTickCount() - started_at[i] > limit_ms) {
                TerminateProcess(procs[i], 1);
                WaitForSingleObject(procs[i], 10000);
                res[i].timed_out = true;
                CloseHandle(procs[i]);
                procs[i] = nullptr;
            }
    }
    for (size_t i = 0; i < specs.size(); ++i) {
        FILE* f = nullptr;
        if (_wfopen_s(&f, (specs[i].dir + L"\\out.txt").c_str(), L"rb") == 0 && f) {
            char buf[8192];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) res[i].output.append(buf, n);
            std::fclose(f);
        }
    }
    return res;
}

}  // namespace LazyWorks::SF2Patch::testrun
