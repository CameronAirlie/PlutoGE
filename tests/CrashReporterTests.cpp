// Crash reports (engine/core CrashReporter.h): a requested report, and child processes that crash with an access
// violation and an uncaught C++ exception must each leave a report folder with the build ID, phase, reason, a
// symbolicated call stack and the log tail (and a minidump on Windows).
#include "PlutoGE/core/CrashReporter.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    bool g_failed = false;

    void Require(bool condition, std::string_view message)
    {
        if (!condition)
        {
            std::cerr << "FAIL: " << message << "\n";
            g_failed = true;
        }
    }

    std::string ReadFile(const std::filesystem::path &path)
    {
        std::ifstream file(path, std::ios::binary);
        std::stringstream contents;
        contents << file.rdbuf();
        return contents.str();
    }

    std::vector<std::filesystem::path> Reports(const std::filesystem::path &root)
    {
        std::vector<std::filesystem::path> reports;
        std::error_code error;
        for (const auto &entry : std::filesystem::directory_iterator(root / "Crashes", error))
            if (entry.is_directory())
                reports.push_back(entry.path());
        return reports;
    }

    void Install(const std::filesystem::path &root)
    {
        PlutoGE::core::InstallCrashReporter({"CrashReporterTests", root, true});
        PlutoGE::core::SetCrashPhase("crash reporter test");
        std::cout << "log line through std::cout\n";
        PlutoGE::core::AddCrashLogLine("log line added directly");
        PlutoGE::core::SetCrashContext("Test context", "first value");
        PlutoGE::core::SetCrashContext("Test context", "second value");
        PlutoGE::core::SetCrashContext("Removed context", "gone");
        PlutoGE::core::SetCrashContext("Removed context", "");
    }

    // Not inlined, so the stack shows a named frame the report must symbolicate.
#ifdef _MSC_VER
    __declspec(noinline)
#else
    __attribute__((noinline))
#endif
    void CrashWithAccessViolation()
    {
        volatile int *pointer = nullptr;
        *pointer = 42;
    }

    int RunChild(const std::filesystem::path &executable, std::string_view mode, const std::filesystem::path &root)
    {
        // cmd.exe strips the outer quotes of a command line that starts with one, hence the extra pair.
        const std::string command = "\"\"" + executable.string() + "\" " + std::string(mode) + " \"" + root.string() + "\"\"";
#ifdef _WIN32
        return std::system(command.c_str());
#else
        return std::system(command.substr(1, command.size() - 2).c_str());
#endif
    }

    void CheckChildReport(const std::filesystem::path &root, std::string_view expectedReason, std::string_view label)
    {
        const auto reports = Reports(root);
        Require(reports.size() == 1, std::string(label) + ": one report folder");
        if (reports.empty())
            return;
        const auto report = ReadFile(reports.front() / "report.txt");
        Require(report.find(PlutoGE::core::GetBuildId()) != std::string::npos, std::string(label) + ": build ID");
        Require(report.find("Phase: crash reporter test") != std::string::npos, std::string(label) + ": phase");
        Require(report.find(expectedReason) != std::string::npos, std::string(label) + ": reason");
        Require(report.find("log line through std::cout") != std::string::npos, std::string(label) + ": captured stdout");
        Require(report.find("log line added directly") != std::string::npos, std::string(label) + ": log line");
        Require(report.find("System:") != std::string::npos && report.find("  CPU: ") != std::string::npos,
                std::string(label) + ": system section");
        Require(report.find("  Test context: second value") != std::string::npos, std::string(label) + ": context");
#ifdef _WIN32
        Require(std::filesystem::exists(reports.front() / "crash.dmp") &&
                    std::filesystem::file_size(reports.front() / "crash.dmp") > 0,
                std::string(label) + ": minidump");
#endif
        if (g_failed)
            std::cerr << report << "\n";
    }
}

int main(int argc, char **argv)
{
    if (argc == 3 && std::string_view(argv[1]) == "--access-violation")
    {
        Install(argv[2]);
        CrashWithAccessViolation();
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--uncaught-exception")
    {
        Install(argv[2]);
        throw std::runtime_error("deliberate test failure");
    }

    const auto root = std::filesystem::temp_directory_path() / "PlutoGECrashReporterTests";
    std::error_code error;
    std::filesystem::remove_all(root, error);

    // A report requested without crashing.
    {
        const auto requested = root / "requested";
        Install(requested);
        Require(PlutoGE::core::IsCrashReporterInstalled(), "installed");
        Require(std::string_view(PlutoGE::core::GetBuildId()).size() > 0, "build ID");
        const auto directory = PlutoGE::core::WriteCrashReport("requested test report");
        Require(!directory.empty() && std::filesystem::exists(directory / "report.txt"), "requested report written");
        Require(directory.parent_path() == requested / "Crashes", "report under the configured directory");
        const auto report = ReadFile(directory / "report.txt");
        Require(report.find("Reason: requested test report") != std::string::npos, "requested reason");
        Require(report.find("log line through std::cout") != std::string::npos, "requested captured stdout");
        Require(report.find("Call stack:") != std::string::npos, "requested stack");
        Require(report.find("  Memory: ") != std::string::npos, "requested memory");
        Require(report.find("  Test context: second value") != std::string::npos, "requested context replaced");
        Require(report.find("first value") == std::string::npos && report.find("Removed context") == std::string::npos,
                "requested context removed");
#ifdef _WIN32
        // Release test builds carry PDBs, so the caller is named.
        Require(report.find("main") != std::string::npos, "requested stack names main");
#endif
        if (g_failed)
            std::cerr << report << "\n";
    }

    const std::filesystem::path executable = std::filesystem::absolute(argv[0]);
    {
        const auto crashRoot = root / "access-violation";
        const int status = RunChild(executable, "--access-violation", crashRoot);
        Require(status != 0, "access violation exits with failure");
#ifdef _WIN32
        CheckChildReport(crashRoot, "access violation", "access violation");
        const auto reports = Reports(crashRoot);
        if (!reports.empty())
            Require(ReadFile(reports.front() / "report.txt").find("CrashWithAccessViolation") != std::string::npos,
                    "access violation: symbolicated crashing frame");
#else
        CheckChildReport(crashRoot, "SIGSEGV", "access violation");
#endif
    }
    {
        const auto crashRoot = root / "uncaught-exception";
        const int status = RunChild(executable, "--uncaught-exception", crashRoot);
        Require(status != 0, "uncaught exception exits with failure");
        CheckChildReport(crashRoot, "deliberate test failure", "uncaught exception");
    }

    if (!g_failed)
        std::filesystem::remove_all(root, error);
    std::cout << (g_failed ? "Crash reporter tests failed\n" : "Crash reporter tests passed\n");
    return g_failed ? 1 : 0;
}
