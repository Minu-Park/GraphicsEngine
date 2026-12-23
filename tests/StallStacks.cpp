// Windows only. When a test process runs longer than GE_TEST_STALL_SECONDS, a
// second instance of the same executable writes the stacks of all its threads
// to stderr. That instance starts with the test and waits: a stalled thread may
// hold the heap lock, and then neither a stack walk nor CreateProcessW works in
// the test process. CTest kills a stalled test, so the limit must be below TIMEOUT.
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace
{
constexpr auto writerArgument = "--write-stacks-of";

void writeFrame(HANDLE process, DWORD64 address)
{
    IMAGEHLP_MODULE64 module{};
    module.SizeOfStruct = sizeof(module);
    const bool hasModule = SymGetModuleInfo64(process, address, &module);
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = MAX_SYM_NAME;
    DWORD64 offset = 0;
    const bool hasSymbol = SymFromAddr(process, address, &offset, symbol);
    if (!hasSymbol) offset = hasModule ? address - module.BaseOfImage : address;
    std::fprintf(stderr, "    %s!%s+0x%llx\n", hasModule ? module.ModuleName : "?",
                 hasSymbol ? symbol->Name : "", offset);
}

void writeStack(HANDLE process, DWORD threadId)
{
    const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                     FALSE, threadId);
    if (!thread) return;
    PWSTR name = nullptr;
    GetThreadDescription(thread, &name);
    std::fprintf(stderr, "  thread %lu %ls\n", threadId, name ? name : L"");
    LocalFree(name);
    if (SuspendThread(thread) != DWORD(-1)) {
        alignas(16) CONTEXT context{};
        context.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(thread, &context)) {
            STACKFRAME64 frame{};
            frame.AddrPC = {context.Rip, 0, AddrModeFlat};
            frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
            frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
            for (int depth = 0; depth < 100
                 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr,
                                SymFunctionTableAccess64, SymGetModuleBase64, nullptr)
                 && frame.AddrPC.Offset; ++depth)
                writeFrame(process, frame.AddrPC.Offset);
        }
        ResumeThread(thread);
    }
    CloseHandle(thread);
}

int writeStacks(DWORD processId)
{
    const HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, processId);
    const HANDLE threads = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    if (!process || threads == INVALID_HANDLE_VALUE || !SymInitialize(process, nullptr, TRUE)) {
        std::fprintf(stderr, "STALL_STACKS failed, error %lu\n", GetLastError());
        return 1;
    }
    std::fprintf(stderr, "STALL_STACKS process %lu\n", processId);
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(threads, &entry); more; more = Thread32Next(threads, &entry))
        if (entry.th32OwnerProcessID == processId) writeStack(process, entry.th32ThreadID);
    std::fprintf(stderr, "STALL_STACKS end\n");
    return 0;
}

int writeStacksAfterLimit(DWORD processId, DWORD seconds)
{
    const HANDLE test = OpenProcess(SYNCHRONIZE, FALSE, processId);
    if (!test) return 0;
    const DWORD wait = WaitForSingleObject(test, seconds * 1000);
    CloseHandle(test);
    return wait == WAIT_TIMEOUT ? writeStacks(processId) : 0;
}

void startWriter(std::wstring command)
{
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION writer{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &writer)) {
        std::fprintf(stderr, "STALL_STACKS writer failed to start, error %lu\n", GetLastError());
        return;
    }
    CloseHandle(writer.hThread);
    CloseHandle(writer.hProcess);
}
}

// Call this before anything else in main(). It does not return in the writer.
void saveStacksOnStall()
{
    if (__argc == 4 && std::strcmp(__argv[1], writerArgument) == 0)
        std::_Exit(writeStacksAfterLimit(std::strtoul(__argv[2], nullptr, 10),
                                         std::strtoul(__argv[3], nullptr, 10)));
    const char* limit = std::getenv("GE_TEST_STALL_SECONDS");
    const int seconds = limit ? std::atoi(limit) : 0;
    if (seconds <= 0) return;
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    startWriter(L"\"" + std::wstring(path) + L"\" --write-stacks-of "
                + std::to_wstring(GetCurrentProcessId()) + L" " + std::to_wstring(seconds));
}
