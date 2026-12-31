#include "thread_list.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <thread>

#include "test_checks.h"

namespace {

std::uintptr_t start_address(HANDLE thread) {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    constexpr int kWin32StartAddress = 9;
    std::uintptr_t start = 0;
    return query && query(thread, kWin32StartAddress, &start, sizeof(start), nullptr) >= 0 ? start : 0;
}

/// <summary>The DLL that was last unloaded from this address, from the list of the last 64 that ntdll keeps, as name+0xoffset; empty if none.</summary>
std::string unloaded_place(std::uintptr_t address) {
    struct Event {  // RTL_UNLOAD_EVENT_TRACE
        void* base;
        SIZE_T size;
        ULONG sequence, timestamp, checksum;
        WCHAR name[32];
        ULONG version[2];
    };
    using Trace = void(NTAPI*)(ULONG** element_size, ULONG** element_count, void** events);
    const auto trace = reinterpret_cast<Trace>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetUnloadEventTraceEx"));
    ULONG *size = nullptr, *count = nullptr;
    void* events = nullptr;
    if (trace) trace(&size, &count, &events);
    const char* first = events ? *static_cast<const char**>(events) : nullptr;
    if (!first || !size || !count) return {};
    const Event* found = nullptr;
    for (ULONG i = 0; i < *count; ++i) {
        const auto* e = reinterpret_cast<const Event*>(first + i * *size);
        const auto base = reinterpret_cast<std::uintptr_t>(e->base);
        if (base && address >= base && address - base < e->size && (!found || e->sequence > found->sequence)) found = e;
    }
    if (!found) return {};
    char text[64];
    std::snprintf(text, sizeof(text), "%.32ls+0x%X", found->name, static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(found->base)));
    return text;
}

/// <summary>The memory at an address that is in no image: its kind, protection, place in the region and first bytes.</summary>
std::string memory_place(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return "free memory";
    char text[96];
    std::snprintf(text, sizeof(text), "%s memory 0x%08X+0x%X, protection 0x%lX, bytes",
                  mbi.Type == MEM_PRIVATE ? "private" : mbi.Type == MEM_MAPPED ? "mapped" : "image",
                  static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(mbi.AllocationBase)),
                  static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(mbi.AllocationBase)), mbi.Protect);
    std::string out = text;
    unsigned char bytes[16];
    SIZE_T got = 0;
    ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), bytes, sizeof(bytes), &got);
    for (SIZE_T i = 0; i < got; ++i) {
        std::snprintf(text, sizeof(text), " %02X", bytes[i]);
        out += text;
    }
    return out;
}

/// <summary>module+0xoffset, or what is known of the address when no module is loaded there (any more).</summary>
std::string place_of(std::uintptr_t address) {
    char text[MAX_PATH + 32], path[MAX_PATH] = {};
    HMODULE m = nullptr;
    if (address && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      reinterpret_cast<LPCSTR>(address), &m) && GetModuleFileNameA(m, path, MAX_PATH)) {
        const char* slash = std::strrchr(path, '\\');
        std::snprintf(text, sizeof(text), "%s+0x%X", slash ? slash + 1 : path, static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(m)));
    } else {
        std::snprintf(text, sizeof(text), "0x%08X, ", static_cast<unsigned>(address));
        const std::string unloaded = unloaded_place(address);
        return text + (unloaded.empty() ? "no module, " + memory_place(address) : unloaded + " (unloaded)");
    }
    return text;
}

/// <summary>Where Windows starts the workers of its thread pool, asked from inside one of them. 0 if there was no answer: then no thread is taken for a worker.</summary>
std::uintptr_t pool_worker_start() {
    static const std::uintptr_t start = [] {
        std::uintptr_t found = 0;
        PTP_WORK work = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* p, PTP_WORK) { *static_cast<std::uintptr_t*>(p) = start_address(GetCurrentThread()); },
                                             &found, nullptr);
        if (!work) return found;
        SubmitThreadpoolWork(work);
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
        return found;
    }();
    return start;
}

}  // namespace

std::vector<ThreadInfo> list_threads() {
    std::vector<ThreadInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    THREADENTRY32 e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
        ThreadInfo t;
        t.id = e.th32ThreadID;
        if (HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, t.id)) {
            FILETIME created{}, ended{}, kernel{}, user{};
            if (GetThreadTimes(h, &created, &ended, &kernel, &user))
                t.created = (std::uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
            t.start = start_address(h);
            CloseHandle(h);
        }
        out.push_back(t);
    }
    CloseHandle(snap);
    return out;
}

std::vector<ThreadInfo> threads_left(const std::vector<ThreadInfo>& before, const std::vector<ThreadInfo>& now) {
    if (now.empty()) return {ThreadInfo{}};
    const std::uintptr_t pool = pool_worker_start();
    std::vector<ThreadInfo> left;
    for (const ThreadInfo& t : now) {
        const bool was_there = std::any_of(before.begin(), before.end(), [&](const ThreadInfo& b) { return b.id == t.id && b.created == t.created; });
        const bool pool_worker = pool && t.start == pool;
        if (!was_there && !pool_worker) left.push_back(t);
    }
    return left;
}

std::string describe_threads(const std::vector<ThreadInfo>& threads) {
    std::string text;
    for (const ThreadInfo& t : threads) {
        if (!text.empty()) text += "; ";
        text += t.id ? std::to_string(t.id) + " started at " + place_of(t.start) : "the threads could not be listed";
    }
    return text.empty() ? "none" : text;
}

/// <summary>What threads_left counts and what it leaves out, with real threads of this program and of the Windows thread pool.</summary>
void thread_list_tests() {
    tprintf("thread list\n");
    HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const auto before = list_threads();
    expect(!before.empty() && threads_left(before, before).empty(), "thread list: the threads of before are not left behind");
    {
        std::thread own([&] { WaitForSingleObject(go, INFINITE); });
        const auto left = threads_left(before);
        note("left: %s", describe_threads(left).c_str());
        expect(left.size() == 1 && left[0].id == GetThreadId(own.native_handle()), "thread list: a new thread of the program is left behind");
        expect(describe_threads(left).find("lazysf2-net-tests.exe+0x") != std::string::npos, "thread list: and its description names the module where it started");
        SetEvent(go);
        own.join();
    }
    {  // several at once, so that the pool needs new threads
        ResetEvent(go);
        struct Shared { HANDLE go; volatile LONG running = 0; } shared{go};
        PTP_WORK work = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* p, PTP_WORK) {
            auto* s = static_cast<Shared*>(p);
            InterlockedIncrement(&s->running);
            WaitForSingleObject(s->go, INFINITE);
        }, &shared, nullptr);
        const auto earlier = list_threads();
        for (int i = 0; i < 8; ++i) SubmitThreadpoolWork(work);
        for (int i = 0; i < 3000 && shared.running < 8; ++i) Sleep(10);
        const auto now = list_threads();
        const auto left = threads_left(earlier, now);
        note("left: %s", describe_threads(left).c_str());
        expect(shared.running == 8 && now.size() > earlier.size() && left.empty(), "thread list: new workers of the Windows thread pool are not");
        SetEvent(go);
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
    }
    CloseHandle(go);
    {  // code that is in no image, as another program puts it into a process
        void* code = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        const std::string text = describe_threads({{102, 8, reinterpret_cast<std::uintptr_t>(code) + 0x10}});
        note("%s", text.c_str());
        expect(text.find("private memory") != std::string::npos && text.find("+0x10") != std::string::npos,
               "thread list: a start in memory of no module is described by that memory");
        VirtualFree(code, 0, MEM_RELEASE);
    }
    {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dll = exe;
        dll = dll.substr(0, dll.find_last_of(L'\\') + 1) + L"LazySF2NetLifeTest.dll";
        HMODULE m = LoadLibraryW(dll.c_str());
        const auto start = m ? reinterpret_cast<std::uintptr_t>(GetProcAddress(m, "life_hits")) : 0;
        if (m) FreeLibrary(m);
        const std::string text = describe_threads({{103, 9, start}});
        note("%s", text.c_str());
        expect(start && text.find("LazySF2NetLifeTest.dll+0x") != std::string::npos && text.find("unloaded") != std::string::npos,
               "thread list: a start in a DLL that is unloaded names that DLL");
    }
    const ThreadInfo old{100, 5, 0x1000};
    expect(threads_left({old}, {{100, 6, 0x1000}}).size() == 1, "thread list: a new thread with the id of an old one is left behind");
    expect(threads_left({old}, {old, {101, 7, 0}}).size() == 1, "thread list: so is a thread whose start is not known");
    const auto unread = threads_left({old}, {});
    expect(unread.size() == 1 && describe_threads(unread).find("could not be listed") != std::string::npos,
           "thread list: without a list of the threads now, something may be left behind, and the description says so");
}
