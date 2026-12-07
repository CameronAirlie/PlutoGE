#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace PlutoGE::core
{
    // Identifies the build in crash reports and logs: "<version> <git commit>[-dirty] <config> <date>".
    [[nodiscard]] const char *GetBuildId() noexcept;

    struct CrashReporterConfig
    {
        // Names the report folders ("<application>-<timestamp>"), e.g. "PlutoGERuntime".
        std::string application;
        // Reports go to "<directory>/Crashes". When it cannot be written (a game installed under Program Files, say)
        // they go to the user's local application data folder instead: %LOCALAPPDATA%\PlutoGE\Crashes on Windows,
        // $XDG_STATE_HOME/PlutoGE/Crashes (or ~/.local/state) elsewhere.
        std::filesystem::path directory;
        // Copies std::cout and std::cerr into the log tail kept for reports. They still print as before.
        bool captureStandardStreams = true;
        // After a crash, tells the player in a message box that the game stopped and where the report is (Windows).
        // For shipped games; tools and tests leave it off so a crash never waits for a click.
        // PLUTO_CRASH_DIALOG=0 or 1 overrides it.
        bool showDialog = false;
    };

    // Installs process-wide handlers for crashes: unhandled exceptions (access violations, stack overflow...),
    // std::terminate, abort, pure virtual calls and invalid CRT parameters on Windows; fatal signals elsewhere.
    //
    // Each crash writes a folder with:
    //   report.txt  build ID, crash phase, exception, system (OS, CPU, memory), context (GPU, driver, ...),
    //               symbolicated call stack of the crashing thread, log tail
    //   crash.dmp   a minidump (Windows) with every thread's stack, for a debugger with the build's PDBs
    // and prints its path to stderr. Install once, early in main; later calls only update the configuration.
    void InstallCrashReporter(const CrashReporterConfig &config);

    // Whether InstallCrashReporter has run.
    [[nodiscard]] bool IsCrashReporterInstalled() noexcept;

    // What the application is doing ("loading scene", "frame"), reported with a crash. Truncated to 127 characters.
    void SetCrashPhase(std::string_view phase) noexcept;

    // Records "key: value" for crash reports ("GPU", "Driver", "Scene"). Setting a key again replaces its value; an
    // empty value removes it. At most 32 keys. Thread-safe.
    void SetCrashContext(std::string_view key, std::string_view value) noexcept;

    // Adds a line to the log tail kept for crash reports (the last 256 lines). Thread-safe.
    void AddCrashLogLine(std::string_view line) noexcept;

    // The folder the last report was written to, or empty. For tests.
    [[nodiscard]] std::filesystem::path GetLastCrashReportDirectory();

    // Writes a report for the current thread without crashing ("reason" is recorded as the exception), and returns its
    // folder (empty on failure). For tests and for fatal errors the application handles itself.
    std::filesystem::path WriteCrashReport(std::string_view reason);
}
