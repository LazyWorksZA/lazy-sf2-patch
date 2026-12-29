// The tests of the parallel runner (test_runner.h) and its crash report (crash_report.h), and the fake children they start.
#include "test_checks.h"
#include "test_runner.h"
#include "text_codec.h"

#include <atomic>
#include <fstream>
#include <iterator>
#include <thread>

namespace testrun = LazyWorks::SF2Patch::testrun;

/// <summary>A real access violation, in a function that is easy to find in the map.</summary>
__declspec(noinline) void fake_bad_write() { *reinterpret_cast<volatile int*>(0x1230) = 84; }

/// <summary>Made before main, so it goes last at the end of the process: a crash there comes after everything else is gone.</summary>
struct CrashAtExit {
    bool on = false;
    ~CrashAtExit() {
        if (on) fake_bad_write();
    }
} g_crash_at_exit;

__declspec(noinline) int fake_overflow(int n) {
    volatile char fill[4096];
    fill[0] = static_cast<char>(n);
    return n == 0 ? 0 : fake_overflow(n + 1) + fill[0];
}

/// <summary>The same inside a Windows function, called from here.</summary>
__declspec(noinline) void fake_bad_windows_call() {
    using Memset = void*(__cdecl*)(void*, int, size_t);
    const auto fill = reinterpret_cast<Memset>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "memset")));
    fill(reinterpret_cast<void*>(0x1230), 84, 4);
    std::printf("still here\n");  // no tail call: this function stays on the stack
}

/// <summary>A stand-in for a child of the runner, for runner_logic_tests: it ends well, crashes, hangs, stops without its closing
/// line, ends with a failed check (in its group or after it), or reports its folders.</summary>
int fake_child(const char* mode) {
    const auto env = [](const wchar_t* name) {
        wchar_t v[MAX_PATH * 2] = {};
        const DWORD n = GetEnvironmentVariableW(name, v, static_cast<DWORD>(std::size(v)));
        return n > 0 && n < std::size(v) ? LazyWorks::SF2Patch::text::wide_to_utf8(v) : std::string();
    };
    std::printf("\n@@begin 0 fake_group\n  [ok] fake group says %s, error mode 0x%x\n", mode, GetErrorMode());
    if (!std::strcmp(mode, "env"))
        std::printf("  TEMP=%s\n  TMP=%s\n  LOCALAPPDATA=%s\n  APPDATA=%s\n", env(L"TEMP").c_str(), env(L"TMP").c_str(), env(L"LOCALAPPDATA").c_str(),
                    env(L"APPDATA").c_str());
    if (!std::strcmp(mode, "crash")) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    if (!std::strcmp(mode, "write")) fake_bad_write();
    if (!std::strcmp(mode, "threadwrite")) std::thread([] { fake_bad_write(); }).join();
    if (!std::strcmp(mode, "windowswrite")) fake_bad_windows_call();
    if (!std::strcmp(mode, "exitcrash")) g_crash_at_exit.on = true;
    if (!std::strcmp(mode, "overflow")) std::printf("%d\n", fake_overflow(1));
    if (!std::strcmp(mode, "heapbusy")) {
        for (int i = 0; i < 4; ++i)
            std::thread([] {
                for (size_t n = 1;; n = n * 7 % 4001) std::free(std::malloc(n));
            }).detach();
        std::thread([] {
            Sleep(20);
            fake_bad_write();
        }).join();
    }
    if (!std::strcmp(mode, "crashatend")) {  // the main thread gets to its end while the other one still reports
        static std::atomic<bool> go{false};
        std::thread([] {
            volatile char deep[800 * 1024];  // a stack that takes long to look through
            for (size_t i = 0; i < sizeof(deep); ++i) deep[i] = 0;
            go = true;
            fake_bad_write();
            deep[0] = 1;
        }).detach();
        while (!go) {}
        const double until = run_seconds() + 0.01;
        while (run_seconds() < until) {}
    }
    if (!std::strcmp(mode, "hang")) Sleep(INFINITE);
    if (!std::strcmp(mode, "failcheck")) {
        g_table_name = "fake group";
        expect(false, "a check that fails");
        std::printf("\n@@failed %s\n", g_failed.back().c_str());
    }
    const bool failed = !std::strcmp(mode, "failexit") || g_fail;
    std::printf("\n@@end 0 %d 1 0.1\n", failed ? 1 : 0);
    if (!std::strcmp(mode, "nodone")) return 0;
    if (!std::strcmp(mode, "latefail")) {
        std::printf("\n@@failed a check after the group\n\n@@done 1 1\n");
        return 1;
    }
    std::printf("\n@@done %d 1\n", failed ? 1 : 0);
    return failed ? 1 : 0;
}

void runner_logic_tests() {
    tprintf("test runner: sharing out, transcripts, children\n");
    namespace tr = testrun;
    {  // sharing out
        const std::vector<int> est = {10, 9, 8, 7, 1, 1};
        const std::vector<size_t> all = {0, 1, 2, 3, 4, 5};
        const auto s = tr::plan_shares(all, est, 3);
        std::vector<size_t> seen;
        std::vector<int> load;
        bool sorted = true;
        for (const auto& share : s) {
            int l = 0;
            for (const size_t id : share) {
                seen.push_back(id);
                l += est[id];
            }
            load.push_back(l);
            sorted = sorted && std::is_sorted(share.begin(), share.end());
        }
        std::sort(seen.begin(), seen.end());
        expect(s.size() == 3 && seen == all, "sharing out: three children, every group exactly once");
        expect(sorted, "sharing out: a share lists its groups in table order");
        expect(*std::max_element(load.begin(), load.end()) <= 15 && *std::min_element(load.begin(), load.end()) >= 10,
               "sharing out: longest first onto the least loaded child (10 / 11 / 15)");
        const auto big = tr::plan_shares(all, est, 20);
        expect(big.size() == 6 && std::all_of(big.begin(), big.end(), [](const auto& v) { return v.size() == 1; }),
               "sharing out: more children than groups makes one group each, no empty child");
        const auto one = tr::plan_shares(all, est, 1);
        expect(one.size() == 1 && one[0] == all, "sharing out: one child gets all, in order");
        const auto subset = tr::plan_shares({0, 2}, est, 4);
        expect(subset.size() == 2 && subset[0].size() + subset[1].size() == 2 && (subset[0][0] == 0 || subset[1][0] == 0),
               "sharing out: only the groups asked for are shared");
        expect(tr::plan_shares({}, est, 4).empty() && tr::plan_shares(all, est, 0).empty(), "sharing out: nothing to share, no children: no shares");
    }
    {  // the transcript of a child
        const std::string good =
            "\n@@begin 3\nheading\n  [ok] a\n\n@@end 3 0 1 0.5\n"
            "\n@@begin 4\npartial line without a newline\n  [FAIL] x\n\n@@end 4 1 2 0.2\n"
            "\n@@root r1\n\n@@failed [g] x (f.cpp:1)\n\n@@done 1 3\n";
        const tr::Transcript t = tr::parse_transcript(good);
        expect(t.groups.size() == 2 && t.groups[0].id == 3 && t.groups[1].id == 4 && t.groups[0].ended && t.groups[1].ended,
               "transcript: two groups with their ids");
        expect(t.groups[0].text == "heading\n  [ok] a\n" && t.groups[1].text == "partial line without a newline\n  [FAIL] x\n",
               "transcript: a group's text comes back whole, without the runner's own newlines");
        expect(t.groups[1].fails == 1 && t.groups[1].checks == 2 && t.groups[0].fails == 0, "transcript: fails and checks of a group");
        expect(t.done && t.fails == 1 && t.checks == 3 && t.failed.size() == 1 && t.failed[0] == "[g] x (f.cpp:1)" && t.roots.size() == 1,
               "transcript: the closing line, the failed checks and the root causes");
        const tr::Transcript crash = tr::parse_transcript("\n@@begin 7\nhalf a group\n");
        expect(crash.groups.size() == 1 && !crash.groups[0].ended && !crash.done && crash.groups[0].text == "half a group\n",
               "transcript: a child cut off in a group keeps what that group printed, not ended, not done");
        expect(tr::parse_transcript("\r\n@@begin 1\r\nx\r\n\r\n@@end 1 0 1 0\r\n\r\n@@done 0 1\r\n").done, "transcript: CRLF line ends are read");
        expect(tr::parse_transcript("").groups.empty() && !tr::parse_transcript("").done, "transcript: no output is no groups and not done");
        tr::ChildResult ok;
        ok.started = true;
        tr::ChildResult hung = ok;
        hung.timed_out = true;
        hung.limit_ms = 300000;
        tr::ChildResult crashed = ok;
        crashed.exit_code = 0xC0000005;
        tr::ChildResult failed_exit = ok;
        failed_exit.exit_code = 1;
        const tr::Transcript done_ok = tr::parse_transcript("\n@@done 0 5\n"), done_fail = tr::parse_transcript("\n@@done 2 5\n"), none;
        expect(tr::child_problem(ok, done_ok).empty() && tr::child_problem(failed_exit, done_fail).empty(),
               "verdict: a child that ended with its closing line and an exit code that agrees is fine, failed checks or not");
        expect(tr::child_problem(hung, none).find("hung") == 0, "verdict: a hung child is named as hung");
        expect(tr::child_problem(crashed, none).find("crashed: exit code 0xC0000005") == 0, "verdict: a crash gives its exit code");
        expect(tr::child_problem(ok, none).find("without its closing line") != std::string::npos,
               "verdict: an exit 0 without the closing line is a failure");
        expect(!tr::child_problem(ok, done_fail).empty() && !tr::child_problem(failed_exit, done_ok).empty(),
               "verdict: an exit code that disagrees with the closing line is a failure");
        tr::ChildResult unstarted;
        unstarted.error = "no such file";
        expect(tr::child_problem(unstarted, none).find("did not start: no such file") == 0, "verdict: a child that did not start says why");
        const tr::Transcript in_group = tr::parse_transcript("\n@@begin 3 first_tests\n\n@@end 3 0 1 0.5\n\n@@begin 4 second_tests\nhalf\n");
        expect(tr::child_problem(crashed, in_group) == "crashed: exit code 0xC0000005, no closing line, while running second_tests" &&
                   tr::child_problem(hung, in_group) == "hung: no end after 300 s, killed, while running second_tests" &&
                   tr::child_problem(ok, in_group) == "ended without its closing line, while running second_tests",
               "verdict: a child that crashed, hung or stopped early names the group that was running");
        const std::string report = "0xC0000005 on another thread at a.exe+0x12, reading 0x00000004, stack: a.exe+0x34";
        const std::string in_second = "\n@@begin 3 first_tests\n\n@@end 3 0 1 0.5\n\n@@begin 4 second_tests\nhalf\n\n@@crash " + report;
        expect(tr::child_problem(crashed, tr::parse_transcript(in_second + "\n")) ==
                   "crashed: exit code 0xC0000005, no closing line, while running second_tests; " + report,
               "verdict: a crash report follows the group");
        expect(tr::child_problem(crashed, tr::parse_transcript(in_second)) ==
                       "crashed: exit code 0xC0000005, no closing line, while running second_tests; " + report + " (cut off)" &&
                   tr::child_problem(crashed, tr::parse_transcript("\n@@begin 4 second_tests\n\n@@crash ")) ==
                       "crashed: exit code 0xC0000005, no closing line, while running second_tests; (cut off)" &&
                   tr::child_problem(crashed, tr::parse_transcript("\n@@begin 4 second_tests\n\n@@cra")) ==
                       "crashed: exit code 0xC0000005, no closing line, while running second_tests",
               "verdict: a crash report that is cut off says so");
        // The other threads run on while one reports: what they print then does not count, nor does an exit code of theirs.
        const std::string ran_on = "\n\n@@end 4 0 1 0.5\n\n@@done 0 5\n";
        expect(tr::child_problem(ok, tr::parse_transcript(in_second + ran_on)) ==
                   "crashed: exit code 0x00000000, no closing line, while running second_tests; " + report,
               "verdict: a child that reported a crash has failed, also if its main thread still got to the end");
        expect(tr::child_problem(ok, tr::parse_transcript("\n@@done 0 5\n\n@@crash " + report + "\n")) ==
                   "crashed: exit code 0x00000000, after its closing line, while running no group; " + report,
               "verdict: a crash report after the closing line is a failure");
        expect(tr::child_problem(hung, tr::parse_transcript(in_second + "\n")) ==
                   "hung: no end after 300 s, killed, while running second_tests; " + report,
               "verdict: a child that hangs after its crash report still gives the report");
        const tr::Transcript between = tr::parse_transcript("\n@@begin 3 first_tests\n\n@@end 3 0 1 0.5\n");
        expect(tr::child_problem(crashed, none) == "crashed: exit code 0xC0000005, no closing line, while running no group" &&
                   tr::child_problem(crashed, between) == "crashed: exit code 0xC0000005, no closing line, while running no group",
               "verdict: a child that crashed outside its groups says that none was running");
        expect(tr::child_problem(crashed, done_ok) == "exit code 3221225477 does not match its closing line (0 failed), while running no group" &&
                   tr::child_problem(crashed, done_fail) == "exit code 3221225477 does not match its closing line (2 failed), while running no group",
               "verdict: a crash after the closing line is a failure, also when checks failed");
    }
    {  // real children: the same exe, in fake modes
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring root = std::wstring(tmp) + L"lzr" + std::to_wstring(GetCurrentProcessId());
        const std::wstring exe = tr::exe_path();
        const auto spec = [&](const wchar_t* mode, int n) {
            tr::ChildSpec s;
            s.cmdline = L"\"" + exe + L"\" --fake-child " + mode;
            s.dir = root + L"\\f" + std::to_wstring(n);
            return s;
        };
        const std::wstring kept = tr::make_run_folder(root + L"\\run"), next = tr::make_run_folder(root + L"\\run");
        expect(kept != next && std::filesystem::is_directory(kept) && std::filesystem::is_directory(next),
               "runs: a run never takes the kept folder of an earlier one, also with the same process id");
        HANDLE job = tr::make_kill_on_close_job();
        expect(job != nullptr, "children: the kill-on-close job is made");
        // What agents' shells pass on: it turns the crash report of Windows off, and with it any message box.
        const UINT mode_before = SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        if (job) {
            const auto res = tr::run_children(job, {spec(L"ok", 0), spec(L"crash", 1), spec(L"nodone", 2), spec(L"failexit", 3), spec(L"env", 4),
                                                    spec(L"failcheck", 7)}, 60000);
            std::vector<tr::Transcript> t;
            std::vector<std::string> why;
            for (const auto& r : res) {
                t.push_back(tr::parse_transcript(r.output));
                why.push_back(tr::child_problem(r, t.back()));
            }
            expect(res.size() == 6 && res[0].started && t[0].done && why[0].empty() && t[0].groups.size() == 1 && t[0].groups[0].ended,
                   "children: a child that ends well is read back whole");
            expect(!why[1].empty() && why[1].find("crashed") == 0 && !t[1].done && t[1].groups.size() == 1 && !t[1].groups[0].ended,
                   "children: a child that crashes in a group is named as crashed and the group is not ended");
            expect(why[1].find(", while running fake_group") != std::string::npos, "children: the verdict of a crashed child names its group");
            expect(why[2].find("without its closing line") != std::string::npos, "children: a child that stops without its closing line is a failure");
            expect(why[3].empty() && res[3].exit_code == 1 && t[3].fails == 1, "children: the exit code and the failed checks are passed on");
            const std::string repeat = "repeat: --group \"fake group\"";
            expect(t[5].failed.size() == 1 && t[5].failed[0].find(repeat) != std::string::npos && t[5].groups.size() == 1 &&
                       t[5].groups[0].text.find(repeat) != std::string::npos,
                   "children: a failed check says how to repeat its group, where it failed and in the summary");
            const std::string env = t[4].groups.empty() ? std::string() : t[4].groups[0].text;
            const std::string dir = LazyWorks::SF2Patch::text::wide_to_utf8(root);
            const auto has = [&](const char* key) { return env.find(std::string(key) + "=" + dir + "\\f4\\") != std::string::npos; };
            expect(has("TEMP") && has("TMP") && has("LOCALAPPDATA") && has("APPDATA"),
                   "children: each has its own TEMP, TMP, LOCALAPPDATA and APPDATA folders, not the player's");

            // Children that really crash.
            const auto crashes = tr::run_children(job, {spec(L"write", 20), spec(L"threadwrite", 21), spec(L"windowswrite", 22)}, 15000);
            std::vector<std::string> crash_why;
            for (const auto& r : crashes) crash_why.push_back(tr::child_problem(r, tr::parse_transcript(r.output)));
            expect(crashes[0].output.find("error mode 0x3") != std::string::npos, "crash: the child starts with the error mode of an agent's shell");
            const std::string start = "crashed: exit code 0xC0000005, no closing line, while running fake_group; ";
            const std::string where = "0xC0000005 on the main thread at lazysf2-net-tests.exe+0x";
            expect(crash_why[0].find(start + where) == 0 && crash_why[0].find(", writing 0x00001230") != std::string::npos,
                   "crash: the verdict has the code, the group, the thread, the module with an offset and the address written");
            expect(std::all_of(crashes.begin(), crashes.end(), [](const auto& r) { return r.exit_code == EXCEPTION_ACCESS_VIOLATION; }),
                   "crash: the exit code is that of the crash");
            expect(crash_why[1].find(start + "0xC0000005 on another thread at lazysf2-net-tests.exe+0x") == 0,
                   "crash: a crash on a second thread is reported as such");
            const size_t stack = crash_why[2].find(", stack: ");
            expect(crash_why[2].find("on the main thread at ntdll.dll+0x") != std::string::npos && stack != std::string::npos &&
                       crash_why[2].find("lazysf2-net-tests.exe+0x", stack) != std::string::npos,
                   "crash: a fault inside a Windows function leads to the test program by the return addresses on the stack");

            const auto dump_of = [&](int n) { return std::filesystem::path(root) / (L"f" + std::to_wstring(n)) / "crash.dmp"; };
            const auto is_dump = [](const std::filesystem::path& p) {
                std::ifstream f(p, std::ios::binary);
                char magic[4] = {};
                f.read(magic, 4);
                return f && std::memcmp(magic, "MDMP", 4) == 0;
            };
            expect(is_dump(dump_of(20)) && is_dump(dump_of(21)) && is_dump(dump_of(22)), "crash: the child's folder has a dump");
            const auto written = [&](const wchar_t* file) {
                std::error_code e;
                return std::filesystem::last_write_time(std::filesystem::path(root) / L"f20" / file, e);  // the least time if it is not there
            };
            expect(written(L"out.txt") <= written(L"crash.dmp"), "crash: the report goes out before the dump is written");
            expect(why[0].empty() && t[0].crash.empty() && !std::filesystem::exists(dump_of(0)), "crash: a child that ends well gives no report and no dump");

            const auto busy = tr::run_children(job, {spec(L"heapbusy", 30), spec(L"heapbusy", 31), spec(L"heapbusy", 32)}, 15000);
            bool busy_ok = true;
            for (int i = 0; i < 3; ++i)
                busy_ok = busy_ok && busy[i].exit_code == EXCEPTION_ACCESS_VIOLATION && is_dump(dump_of(30 + i)) &&
                          !tr::parse_transcript(busy[i].output).crash.empty();
            expect(busy_ok, "crash: the report, the dump and the exit code come also while other threads use the heap");
            const auto at_end = tr::run_children(job, {spec(L"crashatend", 33), spec(L"crashatend", 34), spec(L"crashatend", 35), spec(L"crashatend", 36)}, 15000);
            // One is enough: under load the main thread can be gone before the other one is at its crash.
            expect(std::any_of(at_end.begin(), at_end.end(), [](const auto& r) { return !tr::child_problem(r, tr::parse_transcript(r.output)).empty(); }),
                   "crash: a crash while the main thread is ending is not lost");
            const auto exiting = tr::run_children(job, {spec(L"exitcrash", 38)}, 15000);
            const std::string exit_why = tr::child_problem(exiting[0], tr::parse_transcript(exiting[0].output));
            note("exitcrash: %s", exit_why.c_str());
            expect(exit_why.find("crashed: exit code 0xC0000005, after its closing line, while running no group; " + where) == 0 && is_dump(dump_of(38)),
                   "crash: a crash while the process ends gives a report, a dump and its exit code");
            const auto over = tr::run_children(job, {spec(L"overflow", 37)}, 15000);
            const std::string over_why = tr::child_problem(over[0], tr::parse_transcript(over[0].output));
            note("overflow: %s", over_why.c_str());
            expect(over[0].exit_code == EXCEPTION_STACK_OVERFLOW && over_why.find("; 0xC00000FD on the main thread at ") != std::string::npos && is_dump(dump_of(37)),
                   "crash: a stack overflow gives a report, a dump and its own exit code");

            // Whole runs of the runner, each over one fake child. Their own TEMP is f<n>\T, so the folder of a run lands there.
            const auto run_spec = [&](const wchar_t* mode, int n) {
                tr::ChildSpec s = spec(mode, n);
                s.cmdline = L"\"" + exe + L"\" --fake-run " + mode;
                return s;
            };
            const auto runs = tr::run_children(job, {run_spec(L"ok", 10), run_spec(L"crash", 11), run_spec(L"failcheck", 12), run_spec(L"latefail", 13),
                                                     run_spec(L"write", 14), run_spec(L"windowswrite", 15)}, 60000);
            const auto left = [&](int n) {
                std::vector<std::filesystem::path> v;
                std::error_code e;
                for (const auto& d : std::filesystem::directory_iterator(root + L"\\f" + std::to_wstring(n) + L"\\T", e)) v.push_back(d.path());
                return v;
            };
            const auto keeps = [&](const tr::ChildResult& r, int n, const char* in_output) {
                const auto dirs = left(n);
                if (r.exit_code != 1 || dirs.size() != 1) return false;
                const size_t line = r.output.find("kept: " + LazyWorks::SF2Patch::text::wide_to_utf8(dirs[0].wstring()));
                std::ifstream f(dirs[0] / "c0" / "out.txt", std::ios::binary);
                const std::string text((std::istreambuf_iterator<char>(f)), {});
                return line != std::string::npos && line > r.output.find("failed checks:") && text.find(in_output) != std::string::npos;
            };
            expect(keeps(runs[1], 11, "fake group says crash"), "runs: a run with a crashed child keeps its folder with the full output and prints the path near the end");
            expect(keeps(runs[2], 12, "a check that fails"), "runs: a run with a failed check keeps its folder too");
            expect(keeps(runs[3], 13, "says latefail") && runs[3].output.find("FAILED (1)") != std::string::npos,
                   "runs: a check that fails outside the groups fails the run");
            expect(runs[1].output.find("(output of the failed children: c0\\out.txt)") != std::string::npos,
                   "runs: the line of the kept folder names the output files of the failed children");
            expect(runs[0].exit_code == 0 && runs[0].output.find("ALL PASSED") != std::string::npos && left(10).empty() &&
                       runs[0].output.find("kept:") == std::string::npos,
                   "runs: a run that passes deletes its folder");

            // A crashed child: what the kept folder has, and what the maps in it make of the offsets.
            const auto crash_dirs = left(14), windows_dirs = left(15);
            const auto has_file = [&](const char* name) {
                std::error_code e;
                return crash_dirs.size() == 1 && std::filesystem::file_size(crash_dirs[0] / name, e) > 0 && !e;
            };
            expect(crash_dirs.size() == 1 && is_dump(crash_dirs[0] / "c0" / "crash.dmp"), "runs: the kept folder of a crashed run has the dump");
            const bool maps = has_file("lazysf2-net-tests.map") && has_file("LazySF2NetLifeTest.map") && has_file("LazySF2NetMpTest.map");
            expect(maps, "runs: the kept folder of a crashed run has the maps of the test program and its test DLLs");
            const auto resolved = [&](const std::string& output, const char* after, const std::vector<std::filesystem::path>& dirs, int n) {
                const std::string module = "lazysf2-net-tests.exe+";
                const size_t from = output.find(after), at = from == std::string::npos ? from : output.find(module, from);
                if (at == std::string::npos || dirs.size() != 1) return std::string("no offset");
                const std::string offset = output.substr(at + module.size(), output.find_first_of(",\r\n", at) - at - module.size());
                tr::ChildSpec s = spec(L"", n);
                s.cmdline = L"\"" + exe + L"\" --resolve \"" + (dirs[0] / "lazysf2-net-tests.map").wstring() + L"\" " + std::wstring(offset.begin(), offset.end());
                return tr::run_children(job, {s}, 60000)[0].output;
            };
            if (maps) {
                const std::string place = resolved(runs[4].output, " thread at ", crash_dirs, 16);
                const std::string caller = resolved(runs[5].output, ", stack: ", windows_dirs, 17);
                note("place: %s caller: %s", place.c_str(), caller.c_str());
                expect(place.find("fake_bad_write") != std::string::npos, "runs: the map resolves the offset of a crash to its function");
                expect(caller.find("fake_bad_windows_call") != std::string::npos, "runs: the map resolves a return address to the calling function");
            }

            const DWORD t0 = GetTickCount();
            const auto hang = tr::run_children(job, {spec(L"hang", 5)}, 1500);
            const DWORD took = GetTickCount() - t0;
            expect(hang.size() == 1 && hang[0].timed_out && took >= 1400 && took < 20000 &&
                       tr::child_problem(hang[0], tr::parse_transcript(hang[0].output)).find("hung") == 0,
                   "children: a child that hangs is killed at its limit and named as hung");
            CloseHandle(job);
        }
        SetErrorMode(mode_before);
        {  // the job ends its children with the runner
            HANDLE job2 = tr::make_kill_on_close_job();
            const tr::Spawned sp = job2 ? tr::spawn_child(job2, spec(L"hang", 6)) : tr::Spawned{};
            expect(sp.ok, "children: a hanging child starts in a job of its own");
            if (sp.ok) {
                const bool alive = WaitForSingleObject(sp.process, 300) == WAIT_TIMEOUT;
                CloseHandle(job2);
                const bool gone = WaitForSingleObject(sp.process, 10000) == WAIT_OBJECT_0;
                expect(alive && gone, "children: closing the job (the runner's end) kills the child");
                CloseHandle(sp.process);
            } else if (job2) {
                CloseHandle(job2);
            }
        }
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
}
