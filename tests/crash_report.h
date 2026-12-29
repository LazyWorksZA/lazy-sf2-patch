#pragma once
// The crash report of a child of lazysf2-net-tests. It works without Windows Error Reporting, which the error mode that agents'
// shells pass on turns off. An unhandled exception writes one marker line to the output:
//   @@crash 0x<code> on <the main|another> thread at <module>+0x<offset>[, <reading|writing|executing> 0x<address>]
//       , stack: <module>+0x<offset>, ...
// The process is broken by then, and another thread may hold any lock, so the child uses only system calls and static memory: no
// heap, C runtime or loader. For the same reason the runner writes the dump, from outside, when the child asks for it.
// See test_runner.h for the parser.

#include <windows.h>
#include <dbghelp.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>

namespace LazyWorks::SF2Patch::testrun::crash {

/// <summary>What a crashed child tells the runner: named objects that the runner makes before the child runs. All null in a child
/// that has no runner.</summary>
struct DumpLink {
    struct Request {
        DWORD thread;
        EXCEPTION_POINTERS* info;  // an address in the child
    };
    HANDLE ask = nullptr, done = nullptr, memory = nullptr;
    Request* request = nullptr;

    DumpLink() = default;
    DumpLink(const DumpLink&) = delete;
    DumpLink& operator=(const DumpLink&) = delete;
    ~DumpLink() {
        if (request) UnmapViewOfFile(request);
        for (HANDLE h : {ask, done, memory})
            if (h) CloseHandle(h);
    }
    static std::wstring name(DWORD pid, const wchar_t* part) { return L"Local\\lazysf2-net-tests-" + std::to_wstring(pid) + part; }
    void create(DWORD pid) {
        ask = CreateEventW(nullptr, FALSE, FALSE, name(pid, L"-ask").c_str());
        done = CreateEventW(nullptr, TRUE, FALSE, name(pid, L"-done").c_str());
        memory = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Request), name(pid, L"-request").c_str());
        map();
    }
    void open(DWORD pid) {
        ask = OpenEventW(EVENT_MODIFY_STATE, FALSE, name(pid, L"-ask").c_str());
        done = OpenEventW(SYNCHRONIZE, FALSE, name(pid, L"-done").c_str());
        memory = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name(pid, L"-request").c_str());
        map();
    }
    bool ready() const { return ask && done && request; }

private:
    void map() {
        if (memory) request = static_cast<Request*>(MapViewOfFile(memory, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Request)));
    }
};

/// <summary>The runner's side: writes the dump if the child asks for one. The child waits for it.</summary>
inline void serve_dump(const DumpLink& link, HANDLE process, const std::wstring& path) {
    if (!link.ready() || WaitForSingleObject(link.ask, 0) != WAIT_OBJECT_0) return;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION e{link.request->thread, link.request->info, TRUE};
        const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithUnloadedModules | MiniDumpWithThreadInfo);
        MiniDumpWriteDump(process, GetProcessId(process), f, type, &e, nullptr, nullptr);
        CloseHandle(f);
    }
    SetEvent(link.done);
}

constexpr DWORD kDumpLimitMs = 10000;  // how long a crashed child waits for its dump
inline DWORD g_main_thread = 0;
inline HANDLE g_main_handle = nullptr;
inline volatile LONG g_owner = 0;  // the thread that reports; the first one to crash
inline DumpLink* g_link = nullptr;

using NtQueryVirtualMemoryFn = LONG(NTAPI*)(HANDLE, const void*, int, void*, SIZE_T, SIZE_T*);
inline NtQueryVirtualMemoryFn g_query = nullptr;

struct Line {
    char buf[2048];
    size_t n = 0;
    void put(char c) {
        if (n < sizeof(buf)) buf[n++] = c;
    }
    void str(const char* s) {
        while (*s) put(*s++);
    }
    void hex(uint32_t v, int digits) {
        str("0x");
        for (int i = 7; i >= 0; --i)
            if (i < digits || (v >> (4 * i)) != 0) put("0123456789ABCDEF"[(v >> (4 * i)) & 15]);
    }
};

/// <summary>Writes "module+0xoffset", or "no module, 0xaddress" (an unloaded DLL, a wild jump).</summary>
inline void put_place(Line& line, uintptr_t address) {
    MEMORY_BASIC_INFORMATION mbi{};
    // UNICODE_STRING and its text; GetMappedFileName would use the heap.
    alignas(8) static unsigned char name[sizeof(USHORT) * 4 + 2 * 1024];
    constexpr int kMappedFileName = 2;  // MemoryMappedFilenameInformation
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof(mbi)) || mbi.Type != MEM_IMAGE || !g_query ||
        g_query(GetCurrentProcess(), mbi.AllocationBase, kMappedFileName, name, sizeof(name), nullptr) < 0) {
        line.str("no module, ");
        line.hex(static_cast<uint32_t>(address), 8);
        return;
    }
    USHORT bytes = 0;
    const wchar_t* text = nullptr;
    std::memcpy(&bytes, name, sizeof(bytes));
    std::memcpy(&text, name + 4, sizeof(text));
    size_t len = bytes / sizeof(wchar_t), from = len;
    while (from > 0 && text[from - 1] != L'\\') --from;
    for (; from < len; ++from) line.put(text[from] > 32 && text[from] < 127 ? static_cast<char>(text[from]) : '?');
    line.put('+');
    line.hex(static_cast<uint32_t>(address - reinterpret_cast<uintptr_t>(mbi.AllocationBase)), 1);
}

/// <summary>Reads memory that may not be there.</summary>
inline bool peek(uintptr_t address, void* to, size_t size) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), to, size, &got) && got == size;
}

/// <summary>True if the code just before `address` is a call instruction: E8 rel32, or FF /2 in one of its lengths.</summary>
inline bool follows_call(uintptr_t address) {
    unsigned char c[7];
    if (address < sizeof(c) || !peek(address - sizeof(c), c, sizeof(c))) return false;
    if (c[2] == 0xE8) return true;
    for (const size_t length : {2, 3, 4, 6, 7})
        if (c[7 - length] == 0xFF && (c[7 - length + 1] & 0x38) == 0x10) return true;
    return false;
}

/// <summary>Lists the return addresses on the stack, innermost first. Release code keeps no frame pointers, so this looks at every
/// word: one left over from an earlier call can be among them.</summary>
inline void put_stack(Line& line, uintptr_t sp) {
    constexpr int kMaxPlaces = 24;
    const uintptr_t end = reinterpret_cast<uintptr_t>(reinterpret_cast<const NT_TIB*>(NtCurrentTeb())->StackBase);
    int places = 0;
    for (sp &= ~uintptr_t{3}; sp < end && places < kMaxPlaces; sp += 4) {
        uintptr_t word = 0;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!peek(sp, &word, sizeof(word))) return;
        if (!VirtualQuery(reinterpret_cast<const void*>(word), &mbi, sizeof(mbi)) || mbi.Type != MEM_IMAGE ||
            !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) || !follows_call(word))
            continue;
        line.str(places++ ? ", " : ", stack: ");
        put_place(line, word);
    }
}

inline LONG WINAPI on_crash(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& e = *info->ExceptionRecord;
    const LONG me = static_cast<LONG>(GetCurrentThreadId());
    if (InterlockedCompareExchange(&g_owner, me, 0) != 0) Sleep(INFINITE);  // the first one ends the process
    // The main thread must not end the process, with an exit code of its own, before the report is out.
    if (static_cast<DWORD>(me) != g_main_thread && g_main_handle) SuspendThread(g_main_handle);
    static Line line;
    line.str("\n@@crash ");
    line.hex(e.ExceptionCode, 8);
    line.str(static_cast<DWORD>(me) == g_main_thread ? " on the main thread at " : " on another thread at ");
    put_place(line, reinterpret_cast<uintptr_t>(e.ExceptionAddress));
    if ((e.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || e.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && e.NumberParameters >= 2) {
        const ULONG_PTR kind = e.ExceptionInformation[0];
        line.str(kind == 0 ? ", reading " : kind == 1 ? ", writing " : ", executing ");
        line.hex(static_cast<uint32_t>(e.ExceptionInformation[1]), 8);
    }
    put_stack(line, info->ContextRecord->Esp);
    line.put('\n');
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.buf, static_cast<DWORD>(line.n), &written, nullptr);
    if (g_link && g_link->ready()) {
        *g_link->request = {static_cast<DWORD>(me), info};
        SetEvent(g_link->ask);
        WaitForSingleObject(g_link->done, kDumpLimitMs);
    }
    TerminateProcess(GetCurrentProcess(), e.ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}

/// <summary>Call at the start of a child, on its main thread.</summary>
inline void install() {
    g_main_thread = GetCurrentThreadId();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_handle, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        g_query = reinterpret_cast<NtQueryVirtualMemoryFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryVirtualMemory")));
    g_link = new DumpLink;  // never deleted: the process can also crash while it ends
    g_link->open(GetCurrentProcessId());
    SetUnhandledExceptionFilter(on_crash);
}

}  // namespace LazyWorks::SF2Patch::testrun::crash
