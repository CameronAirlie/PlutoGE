#include "PlutoGE/core/CrashReporter.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <system_error>
#include <typeinfo>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <intrin.h>
#include <psapi.h>
#else
#include <execinfo.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

namespace PlutoGE::core
{
    namespace
    {
        // The last lines written to the log, kept for crash reports.
        struct LogTail
        {
            static constexpr std::size_t Capacity = 256;
            std::mutex mutex;
            std::array<std::string, Capacity> lines;
            std::size_t next = 0;
            std::size_t count = 0;

            void Add(std::string_view line)
            {
                std::lock_guard lock(mutex);
                lines[next].assign(line.data(), std::min<std::size_t>(line.size(), 2048));
                next = (next + 1) % Capacity;
                count = std::min(count + 1, Capacity);
            }

            // At crash time the crashing thread may hold the lock; read without it rather than wait.
            void Write(std::ostream &out)
            {
                std::unique_lock lock(mutex, std::try_to_lock);
                const std::size_t first = (next + Capacity - count) % Capacity;
                for (std::size_t index = 0; index < count; ++index)
                    out << lines[(first + index) % Capacity] << '\n';
            }
        };

        // Never destroyed: streams can still write during static destruction.
        LogTail &Tail()
        {
            static auto *tail = new LogTail;
            return *tail;
        }

        // Forwards to the original stream buffer and copies complete lines into the log tail.
        class TeeBuffer final : public std::streambuf
        {
        public:
            explicit TeeBuffer(std::streambuf *target) : m_target(target) {}
            std::streambuf *Target() const noexcept { return m_target; }

        protected:
            int_type overflow(int_type character) override
            {
                if (traits_type::eq_int_type(character, traits_type::eof()))
                    return traits_type::not_eof(character);
                const char value = traits_type::to_char_type(character);
                std::lock_guard lock(m_mutex);
                Append(&value, 1);
                return m_target->sputc(value);
            }

            std::streamsize xsputn(const char *data, std::streamsize count) override
            {
                std::lock_guard lock(m_mutex);
                Append(data, static_cast<std::size_t>(count));
                return m_target->sputn(data, count);
            }

            int sync() override { return m_target->pubsync(); }

        private:
            void Append(const char *data, std::size_t count)
            {
                for (std::size_t index = 0; index < count; ++index)
                {
                    if (data[index] == '\n')
                    {
                        Tail().Add(m_line);
                        m_line.clear();
                    }
                    else if (data[index] != '\r' && m_line.size() < 2048)
                        m_line.push_back(data[index]);
                }
            }

            std::streambuf *m_target;
            std::mutex m_mutex;
            std::string m_line;
        };

        struct ReporterState
        {
            std::atomic<bool> installed = false;
            std::mutex configMutex;
            std::string application = "PlutoGE";
            std::vector<std::filesystem::path> roots;
            // Never destroyed: std::cout and std::cerr keep pointing at them until the process ends.
            TeeBuffer *coutTee = nullptr, *cerrTee = nullptr;
            std::filesystem::path lastReport;
            // Written without a lock: a torn phase string is harmless.
            char phase[128] = "startup";
            std::atomic<bool> crashed = false;
            bool showDialog = false;
            std::mutex contextMutex;
            std::vector<std::pair<std::string, std::string>> context;
        };

        ReporterState &State()
        {
            static auto *state = new ReporterState;
            return *state;
        }

        std::vector<std::filesystem::path> ReportRoots(const std::filesystem::path &directory)
        {
            std::vector<std::filesystem::path> roots;
            if (!directory.empty())
                roots.push_back(directory / "Crashes");
#ifdef _WIN32
            if (const char *localAppData = std::getenv("LOCALAPPDATA"); localAppData && *localAppData)
                roots.push_back(std::filesystem::path(localAppData) / "PlutoGE" / "Crashes");
#else
            if (const char *stateHome = std::getenv("XDG_STATE_HOME"); stateHome && *stateHome)
                roots.push_back(std::filesystem::path(stateHome) / "PlutoGE" / "Crashes");
            else if (const char *home = std::getenv("HOME"); home && *home)
                roots.push_back(std::filesystem::path(home) / ".local" / "state" / "PlutoGE" / "Crashes");
#endif
            roots.push_back(std::filesystem::temp_directory_path() / "PlutoGE" / "Crashes");
            return roots;
        }

        std::string Timestamp(const char *format)
        {
            const std::time_t now = std::time(nullptr);
            std::tm local{};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            char buffer[64] = {};
            std::strftime(buffer, sizeof(buffer), format, &local);
            return buffer;
        }

        // Creates "<root>/<application>-<timestamp>-<pid>" under the first root that can be written.
        std::filesystem::path CreateReportDirectory()
        {
            auto &state = State();
            std::unique_lock lock(state.configMutex, std::try_to_lock);
            const auto roots = state.roots.empty() ? ReportRoots({}) : state.roots;
#ifdef _WIN32
            const auto pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
            const auto pid = static_cast<unsigned long>(getpid());
#endif
            const std::string name = state.application + "-" + Timestamp("%Y%m%d-%H%M%S") + "-" + std::to_string(pid);
            for (const auto &root : roots)
            {
                std::error_code error;
                auto directory = root / name;
                for (int suffix = 1; std::filesystem::exists(directory, error) && suffix < 100; ++suffix)
                    directory = root / (name + "-" + std::to_string(suffix));
                if (std::filesystem::create_directories(directory, error) && !error)
                    return directory;
            }
            return {};
        }

        void WriteHeader(std::ostream &out, std::string_view reason)
        {
            auto &state = State();
            out << "PlutoGE crash report\n"
                << "Application: " << state.application << '\n'
                << "Build: " << GetBuildId() << '\n'
                << "Time: " << Timestamp("%Y-%m-%d %H:%M:%S") << '\n'
                << "Phase: " << std::string_view(state.phase, strnlen(state.phase, sizeof(state.phase))) << '\n'
                << "Reason: " << reason << "\n\n";
        }

        std::string Megabytes(std::uint64_t bytes) { return std::to_string(bytes / (1024ull * 1024ull)) + " MB"; }

#ifdef _WIN32
        std::string OperatingSystem()
        {
            // GetVersionEx reports the version the executable is manifested for; RtlGetVersion reports the real one.
            using RtlGetVersionFunction = LONG(WINAPI *)(OSVERSIONINFOW *);
            OSVERSIONINFOW version{sizeof(version)};
            const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            const auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFunction>(
                                                   reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion")))
                                             : nullptr;
            if (!rtlGetVersion || rtlGetVersion(&version) != 0)
                return "Windows (unknown version)";
            return "Windows " + std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) +
                   " build " + std::to_string(version.dwBuildNumber);
        }

        std::string ProcessorName()
        {
#if defined(_M_X64) || defined(_M_IX86)
            int registers[4] = {};
            __cpuid(registers, 0x80000000);
            if (static_cast<unsigned>(registers[0]) >= 0x80000004u)
            {
                char brand[49] = {};
                for (int leaf = 0; leaf < 3; ++leaf)
                {
                    __cpuid(registers, 0x80000002 + leaf);
                    std::memcpy(brand + leaf * 16, registers, sizeof(registers));
                }
                std::string name(brand);
                const auto first = name.find_first_not_of(' ');
                return first == std::string::npos ? std::string("unknown") : name.substr(first);
            }
#endif
            return "unknown";
        }
#endif

        // Machine and process state: what a report needs to tell "out of memory on an old laptop" from a real bug.
        void WriteSystem(std::ostream &out)
        {
            out << "System:\n";
#ifdef _WIN32
            out << "  OS: " << OperatingSystem() << '\n';
            SYSTEM_INFO system{};
            GetNativeSystemInfo(&system);
            out << "  CPU: " << ProcessorName() << " (" << system.dwNumberOfProcessors << " logical processors)\n";
            MEMORYSTATUSEX memory{sizeof(memory)};
            if (GlobalMemoryStatusEx(&memory))
                out << "  Memory: " << Megabytes(memory.ullAvailPhys) << " free of " << Megabytes(memory.ullTotalPhys)
                    << ", page file " << Megabytes(memory.ullAvailPageFile) << " free of "
                    << Megabytes(memory.ullTotalPageFile) << '\n';
            PROCESS_MEMORY_COUNTERS_EX process{};
            if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&process),
                                        sizeof(process)))
                out << "  Process: " << Megabytes(process.WorkingSetSize) << " working set ("
                    << Megabytes(process.PeakWorkingSetSize) << " peak), " << Megabytes(process.PrivateUsage)
                    << " committed\n";
#else
            utsname name{};
            if (uname(&name) == 0)
                out << "  OS: " << name.sysname << ' ' << name.release << ' ' << name.machine << '\n';
            out << "  CPU: " << sysconf(_SC_NPROCESSORS_ONLN) << " logical processors\n";
            const long pages = sysconf(_SC_PHYS_PAGES), available = sysconf(_SC_AVPHYS_PAGES), size = sysconf(_SC_PAGESIZE);
            if (pages > 0 && size > 0)
                out << "  Memory: " << Megabytes(static_cast<std::uint64_t>(available) * size) << " free of "
                    << Megabytes(static_cast<std::uint64_t>(pages) * size) << '\n';
#endif
            // The crashing thread may hold the lock; skip the context rather than wait.
            auto &state = State();
            std::unique_lock lock(state.contextMutex, std::try_to_lock);
            if (lock.owns_lock())
                for (const auto &[key, value] : state.context)
                    out << "  " << key << ": " << value << '\n';
            out << '\n';
        }

        void Announce(const std::filesystem::path &directory)
        {
            State().lastReport = directory;
            const std::string message = directory.empty()
                                            ? std::string("PlutoGE: crash report could not be written\n")
                                            : "PlutoGE: crash report written to " + directory.string() + "\n";
            // Straight to the process's stderr: std::cerr may be the tee whose lock the crashing thread holds.
            std::fwrite(message.data(), 1, message.size(), stderr);
            std::fflush(stderr);
        }

#ifdef _WIN32
        // MSVC's C++ exception records (code 0xE06D7363) describe the thrown object's types with image-relative
        // offsets on 64-bit targets. Mirrors of the compiler's internal layouts (ehdata.h).
        struct MsvcThrowInfo { unsigned attributes; int unwind, forwardCompat, catchableTypes; };
        struct MsvcCatchableTypeArray { int count; int types[1]; };
        struct MsvcCatchableType { unsigned properties; int typeDescriptor; int memberDisplacement, vbtableDisplacement, vbaseDisplacement; int size, copy; };
        struct MsvcTypeDescriptor { const void *vftable; void *spare; char name[1]; };

        const char *ExceptionWhat(const std::exception *exception) noexcept
        {
            __try
            {
                return exception->what();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // The message of a thrown std::exception (or a class derived from it), or empty.
        std::string CppExceptionMessage(const EXCEPTION_RECORD &record)
        {
#if defined(_M_X64) || defined(_M_ARM64)
            if (record.ExceptionCode != 0xE06D7363 || record.NumberParameters < 4)
                return {};
            const auto object = record.ExceptionInformation[1];
            const auto *throwInfo = reinterpret_cast<const MsvcThrowInfo *>(record.ExceptionInformation[2]);
            const auto base = record.ExceptionInformation[3];
            if (!object || !throwInfo || !base || !throwInfo->catchableTypes)
                return {};
            const auto *types = reinterpret_cast<const MsvcCatchableTypeArray *>(base + throwInfo->catchableTypes);
            for (int index = 0; index < types->count && index < 64; ++index)
            {
                const auto *type = reinterpret_cast<const MsvcCatchableType *>(base + types->types[index]);
                const auto *descriptor = reinterpret_cast<const MsvcTypeDescriptor *>(base + type->typeDescriptor);
                if (std::strcmp(descriptor->name, ".?AVexception@std@@") != 0)
                    continue;
                const auto *exception = reinterpret_cast<const std::exception *>(object + type->memberDisplacement);
                const auto *first = reinterpret_cast<const MsvcCatchableType *>(base + types->types[0]);
                const auto *thrown = reinterpret_cast<const MsvcTypeDescriptor *>(base + first->typeDescriptor);
                const char *what = ExceptionWhat(exception);
                return std::string(thrown->name) + ": " + (what ? what : "(message unavailable)");
            }
#endif
            return {};
        }

        std::string DescribeException(const EXCEPTION_RECORD &record)
        {
            char buffer[256] = {};
            const auto code = record.ExceptionCode;
            const char *name = nullptr;
            switch (code)
            {
            case EXCEPTION_ACCESS_VIOLATION: name = "access violation"; break;
            case EXCEPTION_STACK_OVERFLOW: name = "stack overflow"; break;
            case EXCEPTION_ILLEGAL_INSTRUCTION: name = "illegal instruction"; break;
            case EXCEPTION_INT_DIVIDE_BY_ZERO: name = "integer divide by zero"; break;
            case EXCEPTION_PRIV_INSTRUCTION: name = "privileged instruction"; break;
            case EXCEPTION_IN_PAGE_ERROR: name = "in-page error"; break;
            case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: name = "array bounds exceeded"; break;
            case EXCEPTION_DATATYPE_MISALIGNMENT: name = "datatype misalignment"; break;
            case EXCEPTION_BREAKPOINT: name = "breakpoint"; break;
            case 0xC0000409: name = "stack buffer overrun / fail fast"; break;
            case 0xC0000374: name = "heap corruption"; break;
            case 0xE06D7363: name = "unhandled C++ exception"; break;
            default: break;
            }
            std::snprintf(buffer, sizeof(buffer), "exception 0x%08lX (%s) at %p", static_cast<unsigned long>(code),
                          name ? name : "unknown", record.ExceptionAddress);
            std::string description = buffer;
            if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) && record.NumberParameters >= 2)
            {
                const auto operation = record.ExceptionInformation[0];
                std::snprintf(buffer, sizeof(buffer), ", %s address 0x%llX",
                              operation == 0 ? "reading" : operation == 8 ? "executing" : "writing",
                              static_cast<unsigned long long>(record.ExceptionInformation[1]));
                description += buffer;
            }
            if (const auto message = CppExceptionMessage(record); !message.empty())
                description += ": " + message;
            return description;
        }

        void WriteStack(std::ostream &out, HANDLE thread, const CONTEXT &capturedContext)
        {
            const HANDLE process = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS |
                          SYMOPT_NO_PROMPTS);
            // The executable's folder holds its PDBs; _NT_SYMBOL_PATH is honoured as well.
            wchar_t executable[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, executable, MAX_PATH);
            const auto searchPath = std::filesystem::path(executable).parent_path().string();
            const bool symbols = SymInitialize(process, searchPath.c_str(), TRUE) != FALSE;

            CONTEXT context = capturedContext;
            STACKFRAME64 frame{};
#if defined(_M_X64)
            const DWORD machine = IMAGE_FILE_MACHINE_AMD64;
            frame.AddrPC.Offset = context.Rip;
            frame.AddrFrame.Offset = context.Rbp;
            frame.AddrStack.Offset = context.Rsp;
#elif defined(_M_ARM64)
            const DWORD machine = IMAGE_FILE_MACHINE_ARM64;
            frame.AddrPC.Offset = context.Pc;
            frame.AddrFrame.Offset = context.Fp;
            frame.AddrStack.Offset = context.Sp;
#else
            const DWORD machine = IMAGE_FILE_MACHINE_I386;
            frame.AddrPC.Offset = context.Eip;
            frame.AddrFrame.Offset = context.Ebp;
            frame.AddrStack.Offset = context.Esp;
#endif
            frame.AddrPC.Mode = frame.AddrFrame.Mode = frame.AddrStack.Mode = AddrModeFlat;

            alignas(SYMBOL_INFO) char symbolStorage[sizeof(SYMBOL_INFO) + MAX_SYM_NAME] = {};
            auto *symbol = reinterpret_cast<SYMBOL_INFO *>(symbolStorage);
            out << "Call stack:\n";
            for (int index = 0; index < 128; ++index)
            {
                if (!StackWalk64(machine, process, thread, &frame, &context, nullptr, SymFunctionTableAccess64,
                                 SymGetModuleBase64, nullptr) ||
                    frame.AddrPC.Offset == 0)
                    break;
                const DWORD64 address = frame.AddrPC.Offset;
                char line[1024] = {};
                int length = std::snprintf(line, sizeof(line), "  #%-3d 0x%016llX", index,
                                           static_cast<unsigned long long>(address));

                IMAGEHLP_MODULE64 module{};
                module.SizeOfStruct = sizeof(module);
                const bool hasModule = symbols && SymGetModuleInfo64(process, address, &module);
                if (hasModule)
                    length += std::snprintf(line + length, sizeof(line) - length, " %s+0x%llX", module.ModuleName,
                                            static_cast<unsigned long long>(address - module.BaseOfImage));

                symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                symbol->MaxNameLen = MAX_SYM_NAME;
                DWORD64 displacement = 0;
                if (symbols && SymFromAddr(process, address, &displacement, symbol) && length < static_cast<int>(sizeof(line)))
                    length += std::snprintf(line + length, sizeof(line) - length, "  %s+0x%llX", symbol->Name,
                                            static_cast<unsigned long long>(displacement));

                IMAGEHLP_LINE64 source{};
                source.SizeOfStruct = sizeof(source);
                DWORD lineDisplacement = 0;
                if (symbols && SymGetLineFromAddr64(process, address, &lineDisplacement, &source) &&
                    length < static_cast<int>(sizeof(line)))
                    std::snprintf(line + length, sizeof(line) - length, "  [%s:%lu]", source.FileName,
                                  static_cast<unsigned long>(source.LineNumber));
                out << line << '\n';
            }
            if (!symbols)
                out << "  (symbols unavailable: SymInitialize failed)\n";
            if (symbols)
                SymCleanup(process);
        }

        // A crash is written on a thread made for it: the crashing thread may have overflowed its stack or hold
        // locks, and MiniDumpWriteDump walks a thread most reliably from outside it.
        struct CrashRequest
        {
            EXCEPTION_POINTERS *exception = nullptr;
            DWORD threadId = 0;
            const char *reason = nullptr;
            std::filesystem::path result;
        };

        struct CrashWorker
        {
            HANDLE thread = nullptr;
            HANDLE request = nullptr;
            HANDLE done = nullptr;
            CrashRequest pending;
        };

        CrashWorker &Worker()
        {
            static CrashWorker worker;
            return worker;
        }

        std::filesystem::path WriteReport(const CrashRequest &request)
        {
            const auto directory = CreateReportDirectory();
            if (directory.empty())
                return {};

            // The dump comes first: it is the most useful file and needs the least of a possibly damaged heap.
            const HANDLE dumpFile = CreateFileW((directory / "crash.dmp").wstring().c_str(), GENERIC_WRITE, 0, nullptr,
                                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            bool dumped = false;
            if (dumpFile != INVALID_HANDLE_VALUE)
            {
                MINIDUMP_EXCEPTION_INFORMATION exceptionInfo{request.threadId, request.exception, FALSE};
                const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory |
                                                             MiniDumpWithDataSegs | MiniDumpWithThreadInfo |
                                                             MiniDumpWithUnloadedModules | MiniDumpWithHandleData);
                dumped = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dumpFile, type,
                                           request.exception ? &exceptionInfo : nullptr, nullptr, nullptr) != FALSE;
                CloseHandle(dumpFile);
            }

            std::ofstream report(directory / "report.txt", std::ios::out | std::ios::trunc);
            std::string reason = request.reason ? request.reason : "";
            if (request.exception && request.exception->ExceptionRecord)
            {
                const auto description = DescribeException(*request.exception->ExceptionRecord);
                reason = reason.empty() ? description : reason + " (" + description + ")";
            }
            WriteHeader(report, reason);
            WriteSystem(report);
            report << "Thread: " << request.threadId << '\n';
            report << "Minidump: " << (dumped ? "crash.dmp" : "not written") << "\n\n";
            if (request.exception && request.exception->ContextRecord)
            {
                const HANDLE thread = OpenThread(THREAD_ALL_ACCESS, FALSE, request.threadId);
                WriteStack(report, thread ? thread : GetCurrentThread(), *request.exception->ContextRecord);
                if (thread)
                    CloseHandle(thread);
            }
            report << "\nLog tail:\n";
            Tail().Write(report);
            report.flush();
            return directory;
        }

        DWORD WINAPI CrashWorkerMain(void *)
        {
            auto &worker = Worker();
            for (;;)
            {
                if (WaitForSingleObject(worker.request, INFINITE) != WAIT_OBJECT_0)
                    return 0;
                worker.pending.result = WriteReport(worker.pending);
                SetEvent(worker.done);
            }
        }

        std::filesystem::path Report(EXCEPTION_POINTERS *exception, const char *reason)
        {
            auto &worker = Worker();
            CrashRequest request{exception, GetCurrentThreadId(), reason, {}};
            if (!worker.thread || GetCurrentThreadId() == GetThreadId(worker.thread))
                return WriteReport(request);
            worker.pending = request;
            SetEvent(worker.request);
            // Long enough for a slow symbol load; a hung writer must not keep a crashed game on screen forever.
            if (WaitForSingleObject(worker.done, 60000) != WAIT_OBJECT_0)
                return {};
            return worker.pending.result;
        }

        std::filesystem::path ReportHere(const char *reason)
        {
            CONTEXT context{};
            RtlCaptureContext(&context);
            EXCEPTION_RECORD record{};
            record.ExceptionCode = 0xE0504C55; // "PLU": a report the application asked for.
#if defined(_M_X64)
            record.ExceptionAddress = reinterpret_cast<void *>(context.Rip);
#elif defined(_M_ARM64)
            record.ExceptionAddress = reinterpret_cast<void *>(context.Pc);
#endif
            EXCEPTION_POINTERS pointers{&record, &context};
            return Report(&pointers, reason);
        }

        // Tells a player the game stopped, rather than letting the window vanish.
        void ShowCrashDialog(const std::filesystem::path &directory)
        {
            if (!State().showDialog)
                return;
            std::wstring text = L"Sorry, " + std::filesystem::path(State().application).wstring() +
                                L" stopped working.\n\n";
            text += directory.empty() ? std::wstring(L"A crash report could not be written.")
                                      : L"A crash report was saved to:\n" + directory.wstring() +
                                            L"\n\nPlease include this folder when you report the problem.";
            // Fullscreen windows can cover the box: it asks to be topmost and in the foreground.
            MessageBoxW(nullptr, text.c_str(), L"Crash", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
        }

        [[noreturn]] void ReportFatalAndExit(const char *reason, unsigned exitCode)
        {
            auto &state = State();
            if (!state.crashed.exchange(true))
            {
                const auto directory = ReportHere(reason);
                Announce(directory);
                ShowCrashDialog(directory);
            }
            TerminateProcess(GetCurrentProcess(), exitCode);
            std::abort();
        }

        LONG WINAPI UnhandledExceptionFilterCallback(EXCEPTION_POINTERS *exception)
        {
            auto &state = State();
            if (!state.crashed.exchange(true))
            {
                const auto directory = Report(exception, nullptr);
                Announce(directory);
                ShowCrashDialog(directory);
            }
            return EXCEPTION_EXECUTE_HANDLER;
        }

        void PureCallHandler() { ReportFatalAndExit("pure virtual function call", 3); }

        void InvalidParameterHandler(const wchar_t *, const wchar_t *, const wchar_t *, unsigned, uintptr_t)
        {
            ReportFatalAndExit("invalid parameter passed to a C runtime function", 3);
        }

        void AbortSignalHandler(int) { ReportFatalAndExit("abort() called", 3); }

        void InstallPlatformHandlers()
        {
            auto &worker = Worker();
            if (!worker.thread)
            {
                worker.request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                worker.done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (worker.request && worker.done)
                    worker.thread = CreateThread(nullptr, 1 << 20, CrashWorkerMain, nullptr, 0, nullptr);
            }
            // Leaves room for the filter to run after a stack overflow.
            ULONG guarantee = 64 * 1024;
            SetThreadStackGuarantee(&guarantee);
            SetUnhandledExceptionFilter(UnhandledExceptionFilterCallback);
            _set_purecall_handler(PureCallHandler);
            _set_invalid_parameter_handler(InvalidParameterHandler);
            _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
            std::signal(SIGABRT, AbortSignalHandler);
        }
#else
        const char *SignalName(int signal)
        {
            switch (signal)
            {
            case SIGSEGV: return "SIGSEGV (segmentation fault)";
            case SIGBUS: return "SIGBUS (bus error)";
            case SIGILL: return "SIGILL (illegal instruction)";
            case SIGFPE: return "SIGFPE (arithmetic error)";
            case SIGABRT: return "SIGABRT (abort)";
            default: return "fatal signal";
            }
        }

        std::filesystem::path ReportHere(const char *reason)
        {
            const auto directory = CreateReportDirectory();
            if (directory.empty())
                return {};
            std::ofstream report(directory / "report.txt", std::ios::out | std::ios::trunc);
            WriteHeader(report, reason ? reason : "");
            WriteSystem(report);
            report << "Call stack:\n";
            report.flush();
            void *frames[128];
            const int count = backtrace(frames, 128);
            if (char **symbols = backtrace_symbols(frames, count))
            {
                for (int index = 0; index < count; ++index)
                    report << "  #" << index << ' ' << symbols[index] << '\n';
                std::free(symbols);
            }
            report << "\nLog tail:\n";
            Tail().Write(report);
            report.flush();
            return directory;
        }

        [[noreturn]] void ReportFatalAndExit(const char *reason, unsigned exitCode)
        {
            auto &state = State();
            if (!state.crashed.exchange(true))
                Announce(ReportHere(reason));
            _exit(static_cast<int>(exitCode));
        }

        void FatalSignalHandler(int signal)
        {
            auto &state = State();
            if (!state.crashed.exchange(true))
                Announce(ReportHere(SignalName(signal)));
            std::signal(signal, SIG_DFL);
            std::raise(signal);
        }

        void InstallPlatformHandlers()
        {
            // Handlers run on their own stack so a stack overflow can still be reported.
            static std::vector<char> alternateStack(256 * 1024);
            stack_t stack{};
            stack.ss_sp = alternateStack.data();
            stack.ss_size = alternateStack.size();
            sigaltstack(&stack, nullptr);
            struct sigaction action{};
            action.sa_handler = FatalSignalHandler;
            action.sa_flags = SA_ONSTACK;
            sigemptyset(&action.sa_mask);
            for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
                sigaction(signal, &action, nullptr);
        }
#endif

        void TerminateHandler()
        {
            std::string reason = "std::terminate called";
            if (const auto exception = std::current_exception())
            {
                try
                {
                    std::rethrow_exception(exception);
                }
                catch (const std::exception &error)
                {
                    reason += ": unhandled ";
                    reason += typeid(error).name();
                    reason += ": ";
                    reason += error.what();
                }
                catch (...)
                {
                    reason += ": unhandled non-standard exception";
                }
            }
            ReportFatalAndExit(reason.c_str(), 3);
        }
    }

    void InstallCrashReporter(const CrashReporterConfig &config)
    {
        auto &state = State();
        {
            std::lock_guard lock(state.configMutex);
            if (!config.application.empty())
                state.application = config.application;
            state.roots = ReportRoots(config.directory);
            state.showDialog = config.showDialog;
            if (const char *dialog = std::getenv("PLUTO_CRASH_DIALOG"); dialog && (*dialog == '0' || *dialog == '1'))
                state.showDialog = *dialog == '1';
            if (config.captureStandardStreams && !state.coutTee)
            {
                state.coutTee = new TeeBuffer(std::cout.rdbuf());
                state.cerrTee = new TeeBuffer(std::cerr.rdbuf());
                std::cout.rdbuf(state.coutTee);
                std::cerr.rdbuf(state.cerrTee);
            }
        }
        // Libraries (the .NET host, drivers) can replace the unhandled-exception filter, so each call reinstalls it.
        InstallPlatformHandlers();
        std::set_terminate(TerminateHandler);
        if (!state.installed.exchange(true))
            AddCrashLogLine(std::string("Build ") + GetBuildId());
    }

    bool IsCrashReporterInstalled() noexcept { return State().installed.load(); }

    void SetCrashPhase(std::string_view phase) noexcept
    {
        auto &state = State();
        const std::size_t length = std::min(phase.size(), sizeof(state.phase) - 1);
        std::memcpy(state.phase, phase.data(), length);
        state.phase[length] = '\0';
    }

    void SetCrashContext(std::string_view key, std::string_view value) noexcept
    {
        try
        {
            auto &state = State();
            std::lock_guard lock(state.contextMutex);
            auto &context = state.context;
            const auto found = std::find_if(context.begin(), context.end(),
                                            [&](const auto &entry) { return entry.first == key; });
            if (value.empty())
            {
                if (found != context.end())
                    context.erase(found);
            }
            else if (found != context.end())
                found->second.assign(value.data(), std::min<std::size_t>(value.size(), 512));
            else if (context.size() < 32)
                context.emplace_back(std::string(key), std::string(value.substr(0, 512)));
        }
        catch (...)
        {
        }
    }

    void AddCrashLogLine(std::string_view line) noexcept
    {
        try
        {
            Tail().Add(line);
        }
        catch (...)
        {
        }
    }

    std::filesystem::path GetLastCrashReportDirectory() { return State().lastReport; }

    std::filesystem::path WriteCrashReport(std::string_view reason)
    {
        const std::string text(reason);
        const auto directory = ReportHere(text.c_str());
        State().lastReport = directory;
        return directory;
    }
}
