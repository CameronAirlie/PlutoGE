# Crash reports

The editor, the runtime and exported games write a report when they crash. `PlutoGE::core::InstallCrashReporter`
(`engine/core/include/PlutoGE/core/CrashReporter.h`) installs the handlers at the start of `main`.

## What a crash writes

A folder `Crashes/<application>-<date>-<time>-<pid>/` beside the executable. When that folder cannot be written, for
example for a game installed under Program Files, the folder goes to `%LOCALAPPDATA%\PlutoGE\Crashes` instead
(`$XDG_STATE_HOME/PlutoGE/Crashes` or `~/.local/state/PlutoGE/Crashes` on Linux). Exported games use their executable's
name as `<application>`.

| File | Contents |
| --- | --- |
| `report.txt` | Build ID, crash phase, the exception (code, address, access type; for C++ exceptions the type and `what()`), the crashing thread's call stack with modules, functions and source lines, and the last 256 log lines |
| `crash.dmp` | Windows minidump: every thread's stack and referenced memory, module list, handles |

The process prints the folder's path to stderr.

### What is caught

| Crash | Windows | Linux |
| --- | --- | --- |
| Access violations, stack overflow, illegal instructions, divide by zero, heap corruption | yes | `SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE` |
| Uncaught C++ exceptions, `std::terminate` | yes | yes |
| `abort()`, failed assertions | yes | `SIGABRT` |
| Pure virtual calls, invalid CRT parameters | yes | n/a |

With a debugger attached, Windows hands the exception to the debugger instead.

## Reading a report

- **Call stack.** Release builds produce PDBs (`/Zi`, `/DEBUG` in the root `CMakeLists.txt`). When the PDBs sit beside
  the executable, `report.txt` names functions and lines. Without them it lists `module+offset`, which the dump resolves
  later.
- **Minidump.** Open `crash.dmp` in Visual Studio (File > Open > File, then Debug with Native Only) or WinDbg
  (`.symfix; .sympath+ <folder with the PDBs>; .reload; !analyze -v`). The PDBs must come from the same build. The
  build ID in `report.txt` identifies it.
- **Build ID.** `<version> <commit>[-dirty] <configuration>`, from `core::GetBuildId()`.
  `engine/core/cmake/WriteBuildInfo.cmake` writes it at every build, but rewrites the file only when the ID changes.
  `-dirty` means the build had uncommitted changes to tracked files.
- **Phase.** What the application said it was doing (`core::SetCrashPhase`): the runtime reports
  `load project manifest`, `engine initialize`, `load startup scene`, `scene update`, `render frame` and `shutdown`; the
  editor reports `editor` once its window is up.
- **Log tail.** `std::cout` and `std::cerr` output, the runtime's `PlutoGERuntime.log` lines (script logs included), and
  anything passed to `core::AddCrashLogLine`. `printf` output is not captured.

## Shipping games

Keep the PDBs of every build you ship: dumps from players resolve only against the matching PDBs. They do not need to
ship with the game. Ask players for the whole `Crashes/...` folder.

## How it works

- Windows writes the report on a thread made for that purpose at install time. The crashing thread may have overflowed
  its stack or hold locks, so it only signals and waits, for up to 60 seconds. The report thread calls
  `MiniDumpWriteDump` first, then walks the crashing thread's stack from the exception context with DbgHelp.
- The .NET host and graphics drivers can replace the process's unhandled-exception filter. The runtime and editor
  therefore install again after engine initialization. Repeat calls only update the configuration.
- Only the first crash is reported. A second one, from a thread already crashing, exits without another report.

## Tests

`PlutoGECrashReporterTests` writes a requested report. It also runs itself as child processes that crash with an
access violation and with an uncaught `std::runtime_error`, then checks each report's build ID, phase, reason, captured
output, minidump and symbolicated frames.
