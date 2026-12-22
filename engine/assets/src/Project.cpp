#include "PlutoGE/assets/AssetPathPolicy.h"
#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/platform/ContentCipher.h"
#include "PlutoGE/platform/FilesystemPaths.h"
#include "PlutoGE/assets/Project.h"
#include "PlutoGE/assets/ExportPolicy.h"
#include "PlutoGE/assets/ExportCookSteps.h"
#include "PlutoGE/assets/TextureCook.h"
#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/render/RenderTexture.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <sstream>
#include <iomanip>
#include <limits>
#include <system_error>
#include <vector>

namespace PlutoGE::assets
{
    render::DynamicResolutionSettings ProjectManifest::GetDynamicResolutionSettings() const noexcept
    {
        render::DynamicResolutionSettings settings;
        settings.enabled = runtimeDynamicResolution;
        settings.targetGpuMs = 1000.0f / std::clamp(runtimeDynamicResolutionTargetFps, 10.0f, 500.0f);
        settings.minimumScale = std::clamp(runtimeDynamicResolutionMinimumScale, 0.25f, 1.0f);
        return settings;
    }

    render::rhi::TemporalUpscalerOptions ProjectManifest::GetTemporalUpscalerOptions() const noexcept
    {
        render::rhi::TemporalUpscalerOptions options;
        options.technology = runtimeUpscaler == RuntimeUpscalerMode::Fsr2
                                 ? render::rhi::TemporalUpscaler::Fsr2
                             : runtimeUpscaler == RuntimeUpscalerMode::Fsr3
                                 ? render::rhi::TemporalUpscaler::Fsr3
                             : runtimeUpscaler == RuntimeUpscalerMode::Dlss
                                 ? render::rhi::TemporalUpscaler::Dlss
                                 : render::rhi::TemporalUpscaler::None;
        options.quality = runtimeUpscalerQuality;
        options.sharpness = std::clamp(runtimeUpscaleSharpness, 0.0f, 1.0f);
        return options;
    }

    namespace
    {
        constexpr std::string_view kProjectHeader = "PLUTOPROJECT";
        constexpr int kProjectVersion = 3; // Default for new projects; affine scenes require explicit opt-in.
        constexpr int kMaximumProjectVersion = 4;
        constexpr int kRuntimeSearchAncestorLimit = 8;
        constexpr std::string_view kBundledDotnetRuntimeDirectory = "DotnetRuntime";

        std::filesystem::path NormalizeAbsolutePath(const std::filesystem::path &path)
        {
            std::error_code errorCode;
            if (path.is_absolute())
            {
                return path.lexically_normal();
            }

            return std::filesystem::absolute(path, errorCode).lexically_normal();
        }

        std::string PathToUtf8String(const std::filesystem::path &path)
        {
#ifdef _WIN32
            const auto utf8Path = path.u8string();
            std::string result;
            result.reserve(utf8Path.size());
            for (const auto character : utf8Path)
            {
                result.push_back(static_cast<char>(character));
            }
            return result;
#else
            return path.string();
#endif
        }

        std::string PathToGenericUtf8String(const std::filesystem::path &path)
        {
#ifdef _WIN32
            const auto utf8Path = path.generic_u8string();
            std::string result;
            result.reserve(utf8Path.size());
            for (const auto character : utf8Path)
            {
                result.push_back(static_cast<char>(character));
            }
            return result;
#else
            return path.generic_string();
#endif
        }

        bool TryMakeRelativePath(const std::filesystem::path &target,
                                 const std::filesystem::path &base,
                                 std::filesystem::path &relativePath)
        {
            std::error_code errorCode;
            relativePath = std::filesystem::relative(NormalizeAbsolutePath(target), NormalizeAbsolutePath(base), errorCode);
            if (errorCode || relativePath.empty())
            {
                return false;
            }

            const auto normalizedRelativePath = relativePath.lexically_normal();
            const auto genericRelativePath = PathToGenericUtf8String(normalizedRelativePath);
            if (genericRelativePath == "." || genericRelativePath.rfind("../", 0) == 0 || genericRelativePath == "..")
            {
                return false;
            }

            relativePath = normalizedRelativePath;
            return true;
        }

        std::string EscapeText(std::string_view text)
        {
            std::string escaped;
            escaped.reserve(text.size());

            for (const char character : text)
            {
                switch (character)
                {
                case '\\':
                    escaped += "\\\\";
                    break;
                case '\n':
                    escaped += "\\n";
                    break;
                case '\t':
                    escaped += "\\t";
                    break;
                default:
                    escaped.push_back(character);
                    break;
                }
            }

            return escaped;
        }

        std::vector<std::string> SplitEscaped(std::string_view text, char delimiter)
        {
            std::vector<std::string> parts;
            std::string current;
            bool escaping = false;

            for (const char character : text)
            {
                if (escaping)
                {
                    switch (character)
                    {
                    case 'n':
                        current.push_back('\n');
                        break;
                    case 't':
                        current.push_back('\t');
                        break;
                    case '\\':
                        current.push_back('\\');
                        break;
                    default:
                        current.push_back(character);
                        break;
                    }

                    escaping = false;
                    continue;
                }

                if (character == '\\')
                {
                    escaping = true;
                    continue;
                }

                if (character == delimiter)
                {
                    parts.push_back(current);
                    current.clear();
                    continue;
                }

                current.push_back(character);
            }

            parts.push_back(current);
            return parts;
        }

        void SetError(std::string *errorMessage, std::string message)
        {
            if (errorMessage)
            {
                *errorMessage = std::move(message);
            }
        }

        bool ParseInteger(std::string_view value, int &parsedValue)
        {
            const auto *begin = value.data();
            const auto *end = value.data() + value.size();
            const auto result = std::from_chars(begin, end, parsedValue);
            return result.ec == std::errc() && result.ptr == end;
        }

        bool ParseUnsignedInteger(std::string_view value, std::uintmax_t &parsedValue)
        {
            const auto *begin = value.data();
            const auto *end = value.data() + value.size();
            const auto result = std::from_chars(begin, end, parsedValue);
            return result.ec == std::errc() && result.ptr == end;
        }

        bool ParseFloat(std::string_view value, float &parsedValue)
        {
            std::string buffer(value);
            char *parseEnd = nullptr;
            parsedValue = std::strtof(buffer.c_str(), &parseEnd);
            return parseEnd != nullptr && *parseEnd == '\0';
        }

        std::filesystem::path FindNewestRuntimeExecutableInTree(const std::filesystem::path &searchRoot,
                                                                const std::string &runtimeFileName)
        {
            if (searchRoot.empty() || !std::filesystem::exists(searchRoot))
            {
                return {};
            }

            std::filesystem::path bestMatch;
            const std::filesystem::path runtimeFilePath(runtimeFileName);
            std::error_code errorCode;
            for (std::filesystem::recursive_directory_iterator iterator(searchRoot, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 iterator != end;
                 iterator.increment(errorCode))
            {
                if (errorCode)
                {
                    errorCode.clear();
                    continue;
                }

                std::error_code statusErrorCode;
                if (!iterator->is_regular_file(statusErrorCode))
                {
                    continue;
                }

                const auto path = iterator->path();
                if (path.filename() != runtimeFilePath || !IsRuntimeContentPackCompatible(path))
                {
                    continue;
                }

                if (bestMatch.empty())
                {
                    bestMatch = path;
                    continue;
                }

                std::error_code timeErrorCode;
                const auto bestWriteTime = std::filesystem::last_write_time(bestMatch, timeErrorCode);
                const auto candidateWriteTime = std::filesystem::last_write_time(path, timeErrorCode);
                if (!timeErrorCode && candidateWriteTime > bestWriteTime)
                {
                    bestMatch = path;
                }
            }

            return bestMatch;
        }

        std::string GetExecutableExtension()
        {
#ifdef _WIN32
            return ".exe";
#else
            return {};
#endif
        }

        bool CopyDirectoryRecursive(const std::filesystem::path &sourceDirectory,
                                    const std::filesystem::path &destinationDirectory,
                                    std::string *errorMessage)
        {
            if (!std::filesystem::exists(sourceDirectory))
            {
                return true;
            }

            std::error_code errorCode;
            std::filesystem::create_directories(destinationDirectory, errorCode);
            if (errorCode)
            {
                SetError(errorMessage, "Failed to create export asset directory: " + PathToUtf8String(destinationDirectory));
                return false;
            }

            for (std::filesystem::recursive_directory_iterator iterator(sourceDirectory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 iterator != end;
                 iterator.increment(errorCode))
            {
                if (errorCode)
                {
                    SetError(errorMessage, "Failed while enumerating project assets in: " + PathToUtf8String(sourceDirectory));
                    return false;
                }

                const auto &sourcePath = iterator->path();
                const auto relativePath = std::filesystem::relative(sourcePath, sourceDirectory, errorCode);
                if (errorCode)
                {
                    SetError(errorMessage, "Failed to build export path for: " + PathToUtf8String(sourcePath));
                    return false;
                }

                const auto destinationPath = destinationDirectory / relativePath;
                if (iterator->is_directory())
                {
                    errorCode.clear();
                    std::filesystem::create_directories(destinationPath, errorCode);
                    if (errorCode)
                    {
                        SetError(errorMessage, "Failed to create export directory: " + PathToUtf8String(destinationPath) + " (" + errorCode.message() + ")");
                        return false;
                    }
                    continue;
                }

                if (sourcePath.extension() == ".cs")
                {
                    continue;
                }

                const auto normalizedSourcePath = NormalizeAbsolutePath(sourcePath);
                const auto normalizedDestinationPath = NormalizeAbsolutePath(destinationPath);
                if (normalizedSourcePath == normalizedDestinationPath)
                {
                    continue;
                }

                errorCode.clear();
                std::filesystem::create_directories(destinationPath.parent_path(), errorCode);
                if (errorCode)
                {
                    SetError(errorMessage, "Failed to create export asset parent directory: " + PathToUtf8String(destinationPath.parent_path()) + " (" + errorCode.message() + ")");
                    return false;
                }

                errorCode.clear();
                if (std::filesystem::exists(destinationPath))
                {
                    std::filesystem::remove(destinationPath, errorCode);
                    if (errorCode)
                    {
                        SetError(errorMessage, "Failed to replace existing export asset: " + PathToUtf8String(destinationPath) + " (" + errorCode.message() + ")");
                        return false;
                    }
                }

                errorCode.clear();
                std::filesystem::copy_file(sourcePath,
                                           destinationPath,
                                           std::filesystem::copy_options::none,
                                           errorCode);
                if (errorCode)
                {
                    SetError(errorMessage,
                             "Failed to copy asset to export: " + PathToUtf8String(sourcePath) + " -> " + PathToUtf8String(destinationPath) + " (" + errorCode.message() + ")");
                    return false;
                }
            }

            return true;
        }

        // The PDB keeps the runtime's name: the executable's debug directory records "PlutoGERuntime.pdb", which is
        // what debuggers look for, even after the game renames the executable.
        void CopyRuntimeSymbols(const std::filesystem::path &runtimeExecutablePath,
                                const std::filesystem::path &destinationExecutablePath)
        {
            auto symbols = runtimeExecutablePath;
            symbols.replace_extension(".pdb");
            std::error_code errorCode;
            if (!std::filesystem::is_regular_file(symbols, errorCode))
                return;
            const auto directory = ExportSymbolsDirectory(destinationExecutablePath);
            std::filesystem::create_directories(directory, errorCode);
            std::filesystem::copy_file(symbols, directory / symbols.filename(),
                                       std::filesystem::copy_options::overwrite_existing, errorCode);
            if (!errorCode)
            {
                std::ofstream readme(directory / "README.txt", std::ios::trunc);
                readme << "Debug symbols for " << PathToUtf8String(destinationExecutablePath.filename())
                       << ". Do not ship this folder.\n"
                          "Open a player's crash.dmp in Visual Studio or WinDbg with this folder on the symbol path\n"
                          "to see the full call stacks. Keep a copy for every build you release: the symbols only\n"
                          "match the executable they were exported with.\n";
            }
        }

        bool CopyRuntimeSidecarFiles(const std::filesystem::path &runtimeExecutablePath,
                                     const std::filesystem::path &destinationDirectory,
                                     const ExportTarget &target,
                                     std::string *errorMessage)
        {
            const auto sourceDirectory = runtimeExecutablePath.parent_path();
            std::error_code errorCode;
            for (std::filesystem::directory_iterator iterator(sourceDirectory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 iterator != end;
                 iterator.increment(errorCode))
            {
                if (errorCode)
                {
                    SetError(errorMessage, "Failed while enumerating runtime dependencies in: " + PathToUtf8String(sourceDirectory));
                    return false;
                }

                std::error_code statusErrorCode;
                if (!iterator->is_regular_file(statusErrorCode))
                {
                    continue;
                }

                const auto sourcePath = iterator->path();
                if (NormalizeAbsolutePath(sourcePath) == NormalizeAbsolutePath(runtimeExecutablePath))
                {
                    continue;
                }

                const auto extension = sourcePath.extension().string();
#ifdef _WIN32
                if (extension != ".dll" && extension != ".DLL")
#else
                if (sourcePath.filename().string().find(".so") == std::string::npos)
#endif
                {
                    continue;
                }
                if (!target.ShipsRuntimeLibrary(sourcePath.filename()))
                {
                    continue;
                }

                const auto destinationPath = destinationDirectory / sourcePath.filename();
                errorCode.clear();
                std::filesystem::copy_file(sourcePath,
                                           destinationPath,
                                           std::filesystem::copy_options::overwrite_existing,
                                           errorCode);
                if (errorCode)
                {
                    SetError(errorMessage, "Failed to copy runtime dependency: " + PathToUtf8String(sourcePath) + " (" + errorCode.message() + ")");
                    return false;
                }
            }

            return true;
        }

        std::filesystem::path GetEnvironmentPath(const char *name)
        {
            if (const char *value = std::getenv(name))
            {
                return value;
            }

            return {};
        }

        std::vector<std::filesystem::path> GetDotnetRootCandidates()
        {
            std::vector<std::filesystem::path> candidates;

            if (const auto dotnetRoot = GetEnvironmentPath("DOTNET_ROOT"); !dotnetRoot.empty())
            {
                candidates.emplace_back(dotnetRoot);
            }

#ifdef _WIN32
            if (const auto programFiles = GetEnvironmentPath("ProgramFiles"); !programFiles.empty())
            {
                candidates.emplace_back(programFiles / "dotnet");
            }
#else
            candidates.emplace_back("/usr/share/dotnet");
            candidates.emplace_back("/usr/lib/dotnet");
#endif

            return candidates;
        }

        bool IsDotnetRuntimeRoot(const std::filesystem::path &dotnetRoot)
        {
            const auto fxrDirectory = dotnetRoot / "host" / "fxr";
            const auto sharedRuntimeDirectory = dotnetRoot / "shared" / "Microsoft.NETCore.App";
            if (!std::filesystem::exists(fxrDirectory) || !std::filesystem::exists(sharedRuntimeDirectory))
            {
                return false;
            }

            std::error_code errorCode;
            for (std::filesystem::directory_iterator iterator(fxrDirectory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 iterator != end;
                 iterator.increment(errorCode))
            {
                if (errorCode)
                {
                    errorCode.clear();
                    continue;
                }

                if (iterator->is_directory() &&
#ifdef _WIN32
                    std::filesystem::exists(iterator->path() / "hostfxr.dll")
#else
                    std::filesystem::exists(iterator->path() / "libhostfxr.so")
#endif
                )
                {
                    return true;
                }
            }
            return false;
        }

        std::filesystem::path FindDotnetRuntimeRoot()
        {
            for (const auto &candidate : GetDotnetRootCandidates())
            {
                if (IsDotnetRuntimeRoot(candidate))
                {
                    return NormalizeAbsolutePath(candidate);
                }
            }

            return {};
        }

        // The versions in a .NET directory whose subdirectories are named by version (shared/<framework>, host/fxr).
        std::vector<std::pair<DotnetVersion, std::filesystem::path>> InstalledDotnetVersions(const std::filesystem::path &directory)
        {
            std::vector<std::pair<DotnetVersion, std::filesystem::path>> versions;
            std::error_code errorCode;
            for (std::filesystem::directory_iterator iterator(directory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 !errorCode && iterator != end; iterator.increment(errorCode))
                if (const auto version = DotnetVersion::Parse(iterator->path().filename().string()); version && iterator->is_directory())
                    versions.emplace_back(*version, iterator->path());
            std::sort(versions.begin(), versions.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
            return versions;
        }

        // Bundles the one shared framework the game runs on: the version the .NET host would pick for the script host's
        // runtimeconfig.json (PlutoGE.ScriptCore.runtimeconfig.json beside the script assembly), and the newest host
        // resolver (hostfxr is backward compatible with older frameworks).
        bool CopyBundledDotnetRuntime(const std::filesystem::path &destinationDirectory,
                                      const std::filesystem::path &runtimeConfigPath,
                                      std::string *errorMessage)
        {
            const auto dotnetRoot = FindDotnetRuntimeRoot();
            if (dotnetRoot.empty())
            {
                SetError(errorMessage, "Failed to locate a .NET runtime to bundle. Install the .NET runtime or set DOTNET_ROOT before exporting.");
                return false;
            }
            std::string configText, configError;
            if (!content::ReadFile(runtimeConfigPath, configText, &configError))
            {
                SetError(errorMessage, "Cannot read the script runtime configuration to choose a .NET runtime: " + PathToUtf8String(runtimeConfigPath));
                return false;
            }
            const auto request = DotnetFrameworkRequest::ParseRuntimeConfig(configText, &configError);
            if (!request)
            {
                SetError(errorMessage, configError + ": " + PathToUtf8String(runtimeConfigPath));
                return false;
            }

            const auto frameworks = InstalledDotnetVersions(dotnetRoot / "shared" / request->name);
            std::vector<DotnetVersion> installed;
            for (const auto &[version, path] : frameworks) installed.push_back(version);
            const auto selected = SelectDotnetFramework(*request, installed);
            if (!selected)
            {
                SetError(errorMessage, "No installed .NET runtime satisfies " + request->name + " " + request->version.ToString() +
                                       " (rollForward " + request->rollForward + ") in " + PathToUtf8String(dotnetRoot) +
                                       ". Install it before exporting.");
                return false;
            }
            const auto hosts = InstalledDotnetVersions(dotnetRoot / "host" / "fxr");
            if (hosts.empty())
            {
                SetError(errorMessage, "Failed to locate the .NET host resolver (host/fxr) in " + PathToUtf8String(dotnetRoot));
                return false;
            }

            const auto bundledRuntimeDirectory = destinationDirectory / std::filesystem::path(kBundledDotnetRuntimeDirectory);
            // A previous export may hold other versions; the host would still pick correctly, but they waste space.
            std::error_code errorCode;
            std::filesystem::remove_all(bundledRuntimeDirectory, errorCode);
            const auto framework = std::find_if(frameworks.begin(), frameworks.end(), [&](const auto &entry) { return entry.first == *selected; });
            const auto &host = hosts.back();
            return CopyDirectoryRecursive(framework->second, bundledRuntimeDirectory / "shared" / request->name / framework->second.filename(), errorMessage) &&
                   CopyDirectoryRecursive(host.second, bundledRuntimeDirectory / "host" / "fxr" / host.second.filename(), errorMessage);
        }

        // The runtime's shader directory, without the files this target never reads (ExportTarget::ShipsShaderFile).
        bool CopyRuntimeShaders(const std::filesystem::path &sourceDirectory, const std::filesystem::path &destinationDirectory,
                                const ExportTarget &target, std::string *errorMessage)
        {
            std::error_code errorCode;
            // Files from an earlier export for another target (OpenGL shaders, say) must not stay behind.
            std::filesystem::remove_all(destinationDirectory, errorCode);
            for (std::filesystem::recursive_directory_iterator iterator(sourceDirectory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 !errorCode && iterator != end; iterator.increment(errorCode))
            {
                if (!iterator->is_regular_file()) continue;
                const auto relative = iterator->path().lexically_relative(sourceDirectory);
                if (!target.ShipsShaderFile(relative)) continue;
                const auto destination = destinationDirectory / relative;
                std::filesystem::create_directories(destination.parent_path(), errorCode);
                if (!errorCode)
                    std::filesystem::copy_file(iterator->path(), destination, std::filesystem::copy_options::overwrite_existing, errorCode);
                if (errorCode) break;
            }
            if (errorCode)
            {
                SetError(errorMessage, "Failed to copy runtime shaders: " + errorCode.message());
                return false;
            }
            return true;
        }

    }

    Project::Project(std::filesystem::path manifestPath, ProjectManifest manifest)
        : m_manifestPath(NormalizeAbsolutePath(manifestPath)),
          m_rootDirectory(m_manifestPath.parent_path()),
          m_manifest(std::move(manifest))
    {
    }

    std::unique_ptr<Project> Project::Create(const std::filesystem::path &manifestPath,
                                             std::string projectName,
                                             std::string *errorMessage)
    {
        const auto normalizedManifestPath = NormalizeAbsolutePath(manifestPath);
        std::error_code errorCode;
        std::filesystem::create_directories(normalizedManifestPath.parent_path(), errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create project directory: " + PathToUtf8String(normalizedManifestPath.parent_path()));
            return nullptr;
        }

        ProjectManifest manifest;
        manifest.assetPipelineVersion = kProjectVersion;
        if (!projectName.empty())
        {
            manifest.name = std::move(projectName);
        }
        manifest.windowTitle = manifest.name;

        auto project = std::make_unique<Project>(normalizedManifestPath, manifest);
        std::filesystem::create_directories(project->GetAssetDirectoryPath(), errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create project asset directory: " + PathToUtf8String(project->GetAssetDirectoryPath()));
            return nullptr;
        }

        std::filesystem::create_directories(project->GetAssetDirectoryPath() / "Scenes", errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create default Scenes directory.");
            return nullptr;
        }

        std::filesystem::create_directories(project->GetAssetDirectoryPath() / "Meshes", errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create default Meshes directory.");
            return nullptr;
        }

        std::filesystem::create_directories(project->GetAssetDirectoryPath() / "Materials", errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create default Materials directory.");
            return nullptr;
        }

        project->RefreshAssetRegistry();
        if (!project->Save(errorMessage))
        {
            return nullptr;
        }

        return project;
    }

    std::unique_ptr<Project> Project::Load(const std::filesystem::path &manifestPath,
                                           std::string *errorMessage)
    {
        const auto normalizedManifestPath = NormalizeAbsolutePath(manifestPath);
        content::InputFile manifestInput(normalizedManifestPath);
        if (!manifestInput.is_open())
        {
            SetError(errorMessage, "Failed to open project manifest for reading.");
            return nullptr;
        }

        // Editor state (camera, font) lives in a per-user file beside the project. When it exists, editor lines left
        // in the manifest by older versions are ignored so list-valued state is not read twice.
        std::string manifestText((std::istreambuf_iterator<char>(manifestInput)), std::istreambuf_iterator<char>());
        std::ifstream editorStateInput(GetEditorStatePath(normalizedManifestPath));
        if (editorStateInput.is_open())
        {
            std::istringstream lines(manifestText);
            std::string kept;
            for (std::string manifestLine; std::getline(lines, manifestLine);)
                if (!manifestLine.starts_with("EDITOR_"))
                    kept += manifestLine + '\n';
            kept.append(std::istreambuf_iterator<char>(editorStateInput), std::istreambuf_iterator<char>());
            manifestText = std::move(kept);
        }
        std::istringstream input(manifestText);

        ProjectManifest manifest;
        bool hasValidHeader = false;

        std::string line;
        while (std::getline(input, line))
        {
            // Manifests saved on Windows have CRLF line endings.
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto tokens = SplitEscaped(line, '\t');
            if (tokens.empty())
            {
                continue;
            }

            if (tokens[0] == kProjectHeader && tokens.size() >= 2)
            {
                int version = 0;
                if (!ParseInteger(tokens[1], version) || version < 1 || version > kMaximumProjectVersion)
                {
                    SetError(errorMessage, "Unsupported project manifest version.");
                    return nullptr;
                }
                manifest.assetPipelineVersion = static_cast<std::uint32_t>(version);
                hasValidHeader = true;
                continue;
            }

            if (tokens[0] == "NAME" && tokens.size() >= 2)
            {
                manifest.name = tokens[1];
                continue;
            }

            if (tokens[0] == "ASSET_DIR" && tokens.size() >= 2)
            {
                manifest.assetDirectory = tokens[1];
                continue;
            }

            if (tokens[0] == "STARTUP_SCENE" && tokens.size() >= 2)
            {
                manifest.startupScene = tokens[1];
                continue;
            }

            if (tokens[0] == "BUILD_USED_ASSETS_ONLY" && tokens.size() >= 2)
            {
                manifest.buildUsedAssetsOnly = tokens[1] == "1";
                continue;
            }

            if (tokens[0] == "BUILD_PROFILE" && tokens.size() >= 2)
            {
                manifest.buildShipping = tokens[1] == "Shipping";
                continue;
            }

            if (ParsePackagingSetting(tokens, manifest.packaging)) continue;
            if (tokens[0] == "BUILD_OUTPUT" && tokens.size() >= 2)
            {
                manifest.buildOutput = tokens[1];
                continue;
            }
            if (tokens[0] == "BUILD_ALWAYS_INCLUDE" && tokens.size() >= 2)
            {
                manifest.buildAlwaysInclude.push_back(tokens[1]);
                continue;
            }
            if (tokens[0] == "SERVER_SCENE" && tokens.size() >= 2) { manifest.server.startupScene = tokens[1]; continue; }
            if (tokens[0] == "SERVER_OUTPUT" && tokens.size() >= 2) { manifest.server.outputExecutable = tokens[1]; continue; }
            if (tokens[0] == "SERVER_TICK_RATE" && tokens.size() >= 2)
            {
                const auto &text = tokens[1];
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), manifest.server.tickRate);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                { SetError(errorMessage, "Invalid SERVER_TICK_RATE"); return nullptr; }
                continue;
            }
            if (tokens[0] == "SERVER_SCRIPT" && tokens.size() >= 2) { manifest.server.scripts.push_back(tokens[1]); continue; }
            if (tokens[0] == "SERVER_ENV" && tokens.size() >= 3) { manifest.server.environment.push_back({tokens[1], tokens[2]}); continue; }

            if (tokens[0] == "SCRIPT_ASSEMBLY" && tokens.size() >= 2)
            {
                manifest.scriptAssembly = tokens[1];
                // Older Linux editor builds passed project:// references through
                // std::filesystem::path. POSIX path normalization collapsed the
                // scheme and could also prepend the editor working directory,
                // producing values such as /path/to/PlutoGE/project:/Managed/...
                if (!IsProjectAssetReference(manifest.scriptAssembly))
                {
                    constexpr std::string_view collapsedScheme = "project:/";
                    const auto collapsedPosition = manifest.scriptAssembly.find(collapsedScheme);
                    if (collapsedPosition != std::string::npos)
                    {
                        auto relativeReference = manifest.scriptAssembly.substr(collapsedPosition + collapsedScheme.size());
                        while (!relativeReference.empty() && (relativeReference.front() == '/' || relativeReference.front() == '\\'))
                        {
                            relativeReference.erase(relativeReference.begin());
                        }
                        manifest.scriptAssembly = std::string(kProjectAssetScheme) + relativeReference;
                    }
                }
                continue;
            }

            if (tokens[0] == "LOADING_SCREEN" && tokens.size() >= 2)
            {
                manifest.loadingScreen = tokens[1];
                continue;
            }
            // Styled the removed built-in loading screen. Accepted so older
            // manifests load; dropped on the next save.
            if (tokens[0] == "LOADING_TITLE" || tokens[0] == "LOADING_ACCENT")
            {
                continue;
            }
            if (tokens[0] == "QUALITY_TIER")
            {
                // QUALITY_TIER <index> enabled=1 <id>=<value>...: every setting by id (FormatGraphicsQuality). Settings
                // a record lacks take the tier's engine default; ids since removed are ignored.
                int index = -1;
                std::string text, parseError;
                bool valid = tokens.size() >= 2 && ParseInteger(tokens[1], index) && index >= 0 &&
                             index < static_cast<int>(render::GraphicsPresetCount);
                render::GraphicsQuality quality;
                if (valid)
                {
                    quality = render::GraphicsQuality::FromPreset(static_cast<render::GraphicsPreset>(index));
                    for (std::size_t token = 2; token < tokens.size(); ++token)
                        text.append(tokens[token]).push_back('\t');
                    valid = render::ParseGraphicsQuality(text, quality, render::UnknownGraphicsQualityKeys::Ignore,
                                                         &parseError);
                }
                if (!valid || !quality.IsValid())
                {
                    SetError(errorMessage, "Invalid QUALITY_TIER record in project manifest" +
                                               (parseError.empty() ? std::string(".") : ": " + parseError));
                    return nullptr;
                }
                manifest.graphicsQualityPresets.tiers[static_cast<std::size_t>(index)] = quality;
                continue;
            }
            if (tokens[0] == "QUALITY_PRESET")
            {
                // The positional record projects wrote before QUALITY_TIER: fourteen fields, fifteen with foliage
                // detail, eighteen with contact shadows, grass density and grass distance, nineteen with traced
                // shadows, twenty with foliage shadow sway, twenty-one with terrain anti-tiling, or twenty-four with the
                // fog's steps, resolution and froxel detail. Everything a record predates takes the tier's default.
                int index = -1, enabled = -1, resolution = 0, cascades = 0;
                float distance = 0;
                bool valid = tokens.size() == 14 || tokens.size() == 15 || tokens.size() == 18 || tokens.size() == 19 ||
                             tokens.size() == 20 || tokens.size() == 21 || tokens.size() == 24;
                if (valid)
                    valid = ParseInteger(tokens[1], index) && index >= 0 && index < 4 &&
                        ParseInteger(tokens[2], enabled) && (enabled == 0 || enabled == 1) &&
                        ParseInteger(tokens[3], resolution) && ParseInteger(tokens[4], cascades) &&
                        !tokens[5].empty() && ParseFloat(tokens[5], distance);
                render::GraphicsQuality quality;
                if (valid)
                {
                    quality = render::GraphicsQuality::FromPreset(static_cast<render::GraphicsPreset>(index));
                    quality.enabled = enabled != 0;
                    quality.shadowResolution = static_cast<std::uint32_t>(resolution);
                    quality.shadowCascades = static_cast<std::uint32_t>(cascades);
                    quality.shadowDistance = distance;
                    // Switches at fixed positions: the eight policy flags, then the later single switches.
                    const auto readFlag = [&](std::size_t token, bool &flag)
                    {
                        int value = -1;
                        if (!ParseInteger(tokens[token], value) || (value != 0 && value != 1)) valid = false;
                        flag = value == 1;
                    };
                    const std::array<bool *, 8> flags{&quality.cascadedShadows, &quality.ambientOcclusion,
                        &quality.globalIllumination, &quality.reflections, &quality.volumetrics,
                        &quality.bloom, &quality.depthOfField, &quality.motionBlur};
                    for (std::size_t flag = 0; flag < flags.size(); ++flag)
                        readFlag(flag + 6, *flags[flag]);
                    const auto readFloat = [&](std::size_t token, float &value)
                    { valid = valid && !tokens[token].empty() && ParseFloat(tokens[token], value); };
                    if (tokens.size() >= 15) readFloat(14, quality.foliageDetail);
                    if (tokens.size() >= 18)
                    {
                        readFlag(15, quality.contactShadows);
                        readFloat(16, quality.grassDensity);
                        readFloat(17, quality.grassDistance);
                    }
                    if (tokens.size() >= 19) readFlag(18, quality.tracedShadows);
                    if (tokens.size() >= 20) readFlag(19, quality.foliageShadowSway);
                    if (tokens.size() >= 21) readFlag(20, quality.terrainAntiTiling);
                    if (tokens.size() == 24)
                    {
                        int steps = -1;
                        valid = valid && ParseInteger(tokens[21], steps) && steps >= 0;
                        quality.fogSteps = static_cast<std::uint32_t>(std::max(steps, 0));
                        readFloat(22, quality.fogResolution);
                        readFloat(23, quality.fogFroxelDetail);
                    }
                }
                if (!valid || !quality.IsValid())
                {
                    SetError(errorMessage, "Invalid QUALITY_PRESET record in project manifest.");
                    return nullptr;
                }
                manifest.graphicsQualityPresets.tiers[static_cast<std::size_t>(index)] = quality;
                continue;
            }
            if (tokens[0] == "WINDOW_TITLE" && tokens.size() >= 2)
            {
                manifest.windowTitle = tokens[1];
                continue;
            }

            if (tokens[0] == "WINDOW_SIZE" && tokens.size() >= 3)
            {
                ParseInteger(tokens[1], manifest.windowWidth);
                ParseInteger(tokens[2], manifest.windowHeight);
                continue;
            }

            if (tokens[0] == "VSYNC" && tokens.size() >= 2)
            {
                manifest.vSyncEnabled = tokens[1] == "1" || tokens[1] == "true";
                continue;
            }

            if (tokens[0] == "HDR_OUTPUT" && tokens.size() >= 2)
            {
                manifest.displayOutput = tokens[1] == "HDR10"   ? render::rhi::DisplayOutputMode::Hdr10
                                         : tokens[1] == "scRGB" ? render::rhi::DisplayOutputMode::ScRgb
                                                                : render::rhi::DisplayOutputMode::Sdr;
                float paperWhite = 0.0f, peak = 0.0f;
                if (tokens.size() >= 3 && ParseFloat(tokens[2], paperWhite) && std::isfinite(paperWhite))
                    manifest.displayLuminance.paperWhiteNits = std::clamp(paperWhite, 80.0f, 500.0f);
                if (tokens.size() >= 4 && ParseFloat(tokens[3], peak) && std::isfinite(peak))
                    manifest.displayLuminance.peakNits = std::clamp(peak, 80.0f, 10000.0f);
                manifest.displayLuminance.peakNits =
                    std::max(manifest.displayLuminance.peakNits, manifest.displayLuminance.paperWhiteNits);
                continue;
            }

            if (tokens[0] == "MAX_FRAME_RATE" && tokens.size() >= 2)
            {
                float rate = 0.0f;
                if (ParseFloat(tokens[1], rate) && std::isfinite(rate))
                    manifest.maxFrameRate = std::max(rate, 0.0f);
                continue;
            }

            // Vulkan is the only backend: manifests that still say OpenGL load as Vulkan and are written back so.
            if (tokens[0] == "GRAPHICS_API" && tokens.size() >= 2)
            {
                manifest.graphicsApi = render::rhi::GraphicsApi::Vulkan;
                continue;
            }

            if (tokens[0] == "RUNTIME_UPSCALER" && tokens.size() >= 2)
            {
                manifest.runtimeUpscaler = tokens[1] == "Spatial" ? RuntimeUpscalerMode::Spatial
                                           : tokens[1] == "DLSS" ? RuntimeUpscalerMode::Dlss
                                           : tokens[1] == "FSR2" ? RuntimeUpscalerMode::Fsr2
                                           : tokens[1] == "FSR3" ? RuntimeUpscalerMode::Fsr3
                                                                  : RuntimeUpscalerMode::None;
                continue;
            }

            if ((tokens[0] == "RUNTIME_UPSCALER_QUALITY" || tokens[0] == "RUNTIME_DLSS_QUALITY") &&
                tokens.size() >= 2)
            {
                manifest.runtimeUpscalerQuality = tokens[1] == "Performance" ? render::rhi::UpscalerQuality::Performance
                                              : tokens[1] == "Balanced" ? render::rhi::UpscalerQuality::Balanced
                                              : tokens[1] == "UltraPerformance" ? render::rhi::UpscalerQuality::UltraPerformance
                                              : tokens[1] == "DLAA" ? render::rhi::UpscalerQuality::Dlaa
                                                                    : render::rhi::UpscalerQuality::Quality;
                continue;
            }

            if (tokens[0] == "OCCLUSION_CULLING" && tokens.size() >= 2)
            {
                manifest.rendering.occlusionCulling = render::ParseOcclusionMode(tokens[1]).value_or(render::OcclusionMode::Off);
                continue;
            }

            if (tokens[0] == "RETAIN_SHADOW_CASCADES" && tokens.size() >= 2)
            {
                manifest.rendering.retainShadowCascades = tokens[1] != "0" && tokens[1] != "false";
                continue;
            }

            if (tokens[0] == "SHADOW_CASTER_MIN_TEXELS" && tokens.size() >= 2)
            {
                ParseFloat(tokens[1], manifest.rendering.shadowCasterMinimumTexels);
                manifest.rendering.shadowCasterMinimumTexels = std::clamp(manifest.rendering.shadowCasterMinimumTexels, 0.0f, 8.0f);
                continue;
            }

            if (tokens[0] == "RAY_TRACED_MIN_INSTANCE_RADIUS" && tokens.size() >= 2)
            {
                ParseFloat(tokens[1], manifest.rendering.rayTracedMinimumInstanceRadius);
                manifest.rendering.rayTracedMinimumInstanceRadius =
                    std::clamp(manifest.rendering.rayTracedMinimumInstanceRadius, 0.0f, 16.0f);
                continue;
            }
            // TEXTURE_STREAMING <0|1> [budget MB, 0 = from the device]
            if (tokens[0] == "TEXTURE_STREAMING" && tokens.size() >= 2)
            {
                manifest.rendering.textureStreaming = tokens[1] == "1";
                int budget = 0;
                if (tokens.size() >= 3 && ParseInteger(tokens[2], budget))
                    manifest.rendering.textureStreamingBudgetMB = static_cast<std::uint32_t>(
                        std::clamp(budget, 0, static_cast<int>(render::RenderingSettings::MaxTextureStreamingBudgetMB)));
                continue;
            }
            if (tokens[0] == "TRACED_SHADOW_LIGHTS" && tokens.size() >= 2)
            {
                int lights = 0;
                if (ParseInteger(tokens[1], lights))
                    manifest.rendering.tracedShadowLights = static_cast<std::uint32_t>(
                        std::clamp(lights, 0, static_cast<int>(render::RenderingSettings::MaxTracedShadowLights)));
                continue;
            }

            if (tokens[0] == "RAY_TRACED_GEOMETRY_DETAIL" && tokens.size() >= 2)
            {
                if (const auto detail = render::ParseRayTracedGeometryDetail(tokens[1]))
                    manifest.rendering.rayTracedGeometryDetail = *detail;
                continue;
            }

            if (tokens[0] == "RUNTIME_RENDER_SCALE" && tokens.size() >= 2)
            {
                ParseFloat(tokens[1], manifest.runtimeRenderScale);
                manifest.runtimeRenderScale = std::clamp(manifest.runtimeRenderScale, 0.5f, 1.0f);
                continue;
            }

            if (tokens[0] == "RUNTIME_DYNAMIC_RESOLUTION" && tokens.size() >= 4)
            {
                manifest.runtimeDynamicResolution = tokens[1] == "1";
                ParseFloat(tokens[2], manifest.runtimeDynamicResolutionTargetFps);
                ParseFloat(tokens[3], manifest.runtimeDynamicResolutionMinimumScale);
                manifest.runtimeDynamicResolutionTargetFps = std::clamp(manifest.runtimeDynamicResolutionTargetFps, 10.0f, 500.0f);
                manifest.runtimeDynamicResolutionMinimumScale = std::clamp(manifest.runtimeDynamicResolutionMinimumScale, 0.25f, 1.0f);
                continue;
            }

            if (tokens[0] == "RUNTIME_UPSCALE_SHARPNESS" && tokens.size() >= 2)
            {
                ParseFloat(tokens[1], manifest.runtimeUpscaleSharpness);
                manifest.runtimeUpscaleSharpness = std::clamp(manifest.runtimeUpscaleSharpness, 0.0f, 1.0f);
                continue;
            }

            if (tokens[0] == "EDITOR_FONT_SIZE" && tokens.size() >= 2)
            {
                ParseFloat(tokens[1], manifest.editorFontSize);
                manifest.editorFontSize = std::clamp(manifest.editorFontSize, 10.0f, 24.0f);
                continue;
            }

            if (tokens[0] == "EDITOR_FONT" && tokens.size() >= 2)
            {
                manifest.editorFont = tokens[1];
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_POSITION" && tokens.size() >= 4)
            {
                ParseFloat(tokens[1], manifest.editorCamera.positionX);
                ParseFloat(tokens[2], manifest.editorCamera.positionY);
                ParseFloat(tokens[3], manifest.editorCamera.positionZ);
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_SPEED" && tokens.size() >= 2)
            {
                ParseFloat(tokens[1], manifest.editorCamera.moveSpeed);
                manifest.editorCamera.moveSpeed = std::clamp(manifest.editorCamera.moveSpeed, 0.1f, 1000.0f);
                continue;
            }
            if (tokens[0] == "EDITOR_CAMERA_RUNTIME_UI" && tokens.size() >= 2)
            {
                manifest.editorCamera.renderRuntimeUI = tokens[1] == "1" || tokens[1] == "true";
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_ROTATION" && tokens.size() >= 3)
            {
                ParseFloat(tokens[1], manifest.editorCamera.yawDegrees);
                ParseFloat(tokens[2], manifest.editorCamera.pitchDegrees);
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_LENS" && tokens.size() >= 4)
            {
                ParseFloat(tokens[1], manifest.editorCamera.fovY);
                ParseFloat(tokens[2], manifest.editorCamera.nearPlane);
                ParseFloat(tokens[3], manifest.editorCamera.farPlane);
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_POST_PROCESS_PRESET" && tokens.size() >= 2)
            {
                manifest.editorCameraPostProcessPreset = tokens[1];
                continue;
            }

            if (tokens[0] == "EDITOR_LAST_SCENE" && tokens.size() >= 2)
            {
                manifest.editorLastScene = tokens[1];
                continue;
            }

            if (tokens[0] == "EDITOR_SCENE_CAMERA" && tokens.size() >= 7)
            {
                ProjectEditorSceneCamera sceneCamera;
                sceneCamera.scene = tokens[1];
                ParseFloat(tokens[2], sceneCamera.positionX);
                ParseFloat(tokens[3], sceneCamera.positionY);
                ParseFloat(tokens[4], sceneCamera.positionZ);
                ParseFloat(tokens[5], sceneCamera.yawDegrees);
                ParseFloat(tokens[6], sceneCamera.pitchDegrees);
                manifest.editorSceneCameras.push_back(std::move(sceneCamera));
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_EFFECT" && tokens.size() >= 3)
            {
                ProjectPostProcessEffect effect;
                effect.typeName = tokens[1];
                effect.enabled = tokens[2] == "1" || tokens[2] == "true";
                manifest.editorCameraPostProcessEffects.push_back(std::move(effect));
                continue;
            }

            if (tokens[0] == "EDITOR_CAMERA_EFFECT_PARAM" && tokens.size() >= 5)
            {
                int effectIndex = -1;
                int parameterType = 0;
                if (!ParseInteger(tokens[1], effectIndex) ||
                    effectIndex < 0 ||
                    static_cast<std::size_t>(effectIndex) >= manifest.editorCameraPostProcessEffects.size())
                {
                    continue;
                }

                ParseInteger(tokens[3], parameterType);

                ProjectPostProcessParameter parameter;
                parameter.name = tokens[2];
                parameter.type = parameterType;
                parameter.value = tokens[4];
                manifest.editorCameraPostProcessEffects[static_cast<std::size_t>(effectIndex)].parameters.push_back(std::move(parameter));
                continue;
            }

            if (tokens[0] == "ASSET" && tokens.size() >= 3)
            {
                ProjectAssetEntry entry;
                entry.reference = tokens[1];
                ParseUnsignedInteger(tokens[2], entry.size);
                entry.type = tokens.size() >= 4 ? Project::ParseAssetTypeName(tokens[3])
                                                : Project::GetAssetTypeForReference(entry.reference);
                manifest.assetEntries.push_back(std::move(entry));
                continue;
            }
        }

        if (!hasValidHeader)
        {
            SetError(errorMessage, "Invalid project manifest header.");
            return nullptr;
        }

        return std::make_unique<Project>(normalizedManifestPath, std::move(manifest));
    }

    bool Project::IsProjectAssetReference(std::string_view reference)
    {
        return reference.rfind(kProjectAssetScheme, 0) == 0;
    }

    bool Project::IsEngineAssetReference(std::string_view reference)
    {
        return reference.rfind(kEngineAssetScheme, 0) == 0;
    }

    std::vector<std::string> Project::GetBuiltinAssetReferences()
    {
        return {
            std::string(kBuiltinCubeMeshReference),
            std::string(kBuiltinSphereMeshReference),
            std::string(kBuiltinPlaneMeshReference),
            std::string(kBuiltinCylinderMeshReference),
            std::string(kBuiltinQuadMeshReference),
            std::string(kBuiltinDefaultMaterialReference),
            std::string(kBuiltinDefaultShadedMaterialReference),
            std::string(kBuiltinDefaultShaderGraphReference),
            std::string(kBuiltinDefaultUnlitShaderGraphReference),
            std::string(kBuiltinWaterSplashParticlesReference),
        };
    }

    namespace
    {

    }

    ProjectAssetType Project::GetAssetTypeForReference(std::string_view reference)
    {
        static_assert(render::RenderTexture::kAssetExtension == kRenderTextureAssetExtension);
        return ClassifyAssetReference(reference);
    }

    std::string_view Project::GetAssetTypeName(ProjectAssetType type)
    {
        switch (type)
        {
        case ProjectAssetType::Scene:
            return "Scene";
        case ProjectAssetType::Prefab:
            return "Prefab";
        case ProjectAssetType::Script:
            return "Script";
        case ProjectAssetType::Mesh:
            return "Mesh";
        case ProjectAssetType::Animation:
            return "Animation";
        case ProjectAssetType::AnimationClip:
            return "Animation Clip";
        case ProjectAssetType::Model:
            return "Model";
        case ProjectAssetType::Material:
            return "Material";
        case ProjectAssetType::ShaderGraph:
            return "Shader Graph";
        case ProjectAssetType::AnimationGraph:
            return "Animation Graph";
        case ProjectAssetType::SurfaceResponse: return "Surface Response";
        case ProjectAssetType::FoliageType: return "Foliage Type";
        case ProjectAssetType::ParticleSystem:
            return "Particle System";
        case ProjectAssetType::PostProcessPreset:
            return "Post Process Preset";
        case ProjectAssetType::Audio:
            return "Audio";
        case ProjectAssetType::Texture:
            return "Texture";
        case ProjectAssetType::Assembly:
            return "Assembly";
        case ProjectAssetType::ScriptableObject:
            return "Scriptable Object";
        case ProjectAssetType::LoadingScreen: return "Loading Screen";
        case ProjectAssetType::UITheme: return "UI Theme";
        case ProjectAssetType::RmlDocument:
            return "RML Document";
        case ProjectAssetType::InputMapping:
            return "Input Mapping";
        case ProjectAssetType::Unknown:
        case ProjectAssetType::Count:
        default:
            return "Unknown";
        }
    }

    ProjectAssetType Project::ParseAssetTypeName(std::string_view typeName)
    {
        if (typeName == "Scene")
            return ProjectAssetType::Scene;
        if (typeName == "Prefab")
            return ProjectAssetType::Prefab;
        if (typeName == "Script")
            return ProjectAssetType::Script;
        if (typeName == "Mesh")
            return ProjectAssetType::Mesh;
        if (typeName == "Animation")
            return ProjectAssetType::Animation;
        if (typeName == "Animation Clip" || typeName == "AnimationClip")
            return ProjectAssetType::AnimationClip;
        if (typeName == "Model")
            return ProjectAssetType::Model;
        if (typeName == "Material")
            return ProjectAssetType::Material;
        if (typeName == "Shader Graph" || typeName == "ShaderGraph")
            return ProjectAssetType::ShaderGraph;
        if (typeName == "Animation Graph" || typeName == "AnimationGraph")
            return ProjectAssetType::AnimationGraph;
        if (typeName == "Surface Response" || typeName == "SurfaceResponse") return ProjectAssetType::SurfaceResponse;
        if (typeName == "Foliage Type" || typeName == "FoliageType") return ProjectAssetType::FoliageType;
        if (typeName == "Particle System" || typeName == "ParticleSystem")
            return ProjectAssetType::ParticleSystem;
        if (typeName == "Post Process Preset" || typeName == "PostProcessPreset")
            return ProjectAssetType::PostProcessPreset;
        if (typeName == "Audio")
            return ProjectAssetType::Audio;
        if (typeName == "Texture")
            return ProjectAssetType::Texture;
        if (typeName == "Assembly")
            return ProjectAssetType::Assembly;
        if (typeName == "Scriptable Object" || typeName == "ScriptableObject")
            return ProjectAssetType::ScriptableObject;
        if (typeName == "Loading Screen" || typeName == "LoadingScreen") return ProjectAssetType::LoadingScreen;
        if (typeName == "UI Theme" || typeName == "UITheme") return ProjectAssetType::UITheme;
        if (typeName == "RML Document" || typeName == "RmlDocument")
            return ProjectAssetType::RmlDocument;
        if (typeName == "Input Mapping" || typeName == "InputMapping")
            return ProjectAssetType::InputMapping;
        return ProjectAssetType::Unknown;
    }

    namespace
    {
        // Personal editor state goes to its own file so camera moves do not change the shared project file.
        std::string BuildEditorStateText(const ProjectManifest &manifest)
        {
            std::ostringstream output;
            output << "EDITOR_FONT_SIZE\t" << std::clamp(manifest.editorFontSize, 10.0f, 24.0f) << '\n';
            output << "EDITOR_FONT\t" << EscapeText(manifest.editorFont) << '\n';
            output << "EDITOR_CAMERA_POSITION\t"
                   << manifest.editorCamera.positionX << '\t'
                   << manifest.editorCamera.positionY << '\t'
                   << manifest.editorCamera.positionZ << '\n';
            output << "EDITOR_CAMERA_SPEED\t" << std::clamp(manifest.editorCamera.moveSpeed, 0.1f, 1000.0f) << '\n';
            output << "EDITOR_CAMERA_RUNTIME_UI\t" << (manifest.editorCamera.renderRuntimeUI ? 1 : 0) << '\n';
            output << "EDITOR_CAMERA_ROTATION\t"
                   << manifest.editorCamera.yawDegrees << '\t'
                   << manifest.editorCamera.pitchDegrees << '\n';
            output << "EDITOR_CAMERA_LENS\t"
                   << manifest.editorCamera.fovY << '\t'
                   << manifest.editorCamera.nearPlane << '\t'
                   << manifest.editorCamera.farPlane << '\n';
            output << "EDITOR_CAMERA_POST_PROCESS_PRESET\t" << EscapeText(manifest.editorCameraPostProcessPreset) << '\n';
            for (std::size_t effectIndex = 0; effectIndex < manifest.editorCameraPostProcessEffects.size(); ++effectIndex)
            {
                const auto &effect = manifest.editorCameraPostProcessEffects[effectIndex];
                output << "EDITOR_CAMERA_EFFECT\t"
                       << EscapeText(effect.typeName) << '\t'
                       << (effect.enabled ? 1 : 0) << '\n';

                for (const auto &parameter : effect.parameters)
                {
                    output << "EDITOR_CAMERA_EFFECT_PARAM\t"
                           << effectIndex << '\t'
                           << EscapeText(parameter.name) << '\t'
                           << parameter.type << '\t'
                           << EscapeText(parameter.value) << '\n';
                }
            }
            if (!manifest.editorLastScene.empty())
                output << "EDITOR_LAST_SCENE\t" << EscapeText(manifest.editorLastScene) << '\n';
            for (const auto &sceneCamera : manifest.editorSceneCameras)
            {
                if (sceneCamera.scene.empty())
                    continue;
                output << "EDITOR_SCENE_CAMERA\t" << EscapeText(sceneCamera.scene) << '\t'
                       << sceneCamera.positionX << '\t' << sceneCamera.positionY << '\t' << sceneCamera.positionZ << '\t'
                       << sceneCamera.yawDegrees << '\t' << sceneCamera.pitchDegrees << '\n';
            }
            return output.str();
        }
    }

    bool Project::SaveEditorState() const
    {
        if (!m_persistEditorState)
            return true;
        const auto editorStatePath = GetEditorStatePath(m_manifestPath);
        std::error_code directoryError;
        std::filesystem::create_directories(editorStatePath.parent_path(), directoryError);
        std::ofstream editorOutput(editorStatePath, std::ios::out | std::ios::trunc);
        if (!editorOutput.is_open())
            return false;
        editorOutput << BuildEditorStateText(m_manifest);
        return static_cast<bool>(editorOutput);
    }

    bool Project::Save(std::string *errorMessage) const
    {
        if (m_manifest.assetPipelineVersion < 1 || m_manifest.assetPipelineVersion > kMaximumProjectVersion)
        {
            SetError(errorMessage, "Unsupported asset pipeline version; project was not written.");
            return false;
        }
        if (!m_manifest.graphicsQualityPresets.IsValid())
        {
            SetError(errorMessage, "Invalid graphics quality presets; project was not written.");
            return false;
        }
        std::ofstream output(m_manifestPath, std::ios::out | std::ios::trunc);
        if (!output.is_open())
        {
            SetError(errorMessage, "Failed to open project manifest for writing.");
            return false;
        }

        output << kProjectHeader << '\t' << m_manifest.assetPipelineVersion << '\n';
        output << "NAME\t" << EscapeText(m_manifest.name) << '\n';
        output << "ASSET_DIR\t" << EscapeText(m_manifest.assetDirectory) << '\n';
        output << "STARTUP_SCENE\t" << EscapeText(m_manifest.startupScene) << '\n';
        output << "BUILD_USED_ASSETS_ONLY\t" << (m_manifest.buildUsedAssetsOnly ? 1 : 0) << '\n';
        output << "BUILD_PROFILE\t" << (m_manifest.buildShipping ? "Shipping" : "Development") << '\n';
        if (!m_manifest.buildOutput.empty())
            output << "BUILD_OUTPUT\t" << EscapeText(m_manifest.buildOutput) << '\n';
        for (const auto &reference : m_manifest.buildAlwaysInclude)
            output << "BUILD_ALWAYS_INCLUDE\t" << EscapeText(reference) << '\n';
        WritePackagingSettings(output, m_manifest.packaging);
        output << "SERVER_SCENE\t" << EscapeText(m_manifest.server.startupScene) << '\n';
        output << "SERVER_OUTPUT\t" << EscapeText(m_manifest.server.outputExecutable) << '\n';
        output << "SERVER_TICK_RATE\t" << m_manifest.server.tickRate << '\n';
        for (const auto &script : m_manifest.server.scripts)
            output << "SERVER_SCRIPT\t" << EscapeText(script) << '\n';
        for (const auto &variable : m_manifest.server.environment)
            output << "SERVER_ENV\t" << EscapeText(variable.name) << '\t' << EscapeText(variable.value) << '\n';
        output << "SCRIPT_ASSEMBLY\t" << EscapeText(m_manifest.scriptAssembly) << '\n';
        if (!m_manifest.loadingScreen.empty())
            output << "LOADING_SCREEN\t" << EscapeText(m_manifest.loadingScreen) << '\n';
        for (std::size_t index = 0; index < m_manifest.graphicsQualityPresets.tiers.size(); ++index)
        {
            output << "QUALITY_TIER\t" << index << '\t'
                   << render::FormatGraphicsQuality(m_manifest.graphicsQualityPresets.tiers[index]) << '\n';
        }
        output << "WINDOW_TITLE\t" << EscapeText(m_manifest.windowTitle) << '\n';
        output << "WINDOW_SIZE\t" << m_manifest.windowWidth << '\t' << m_manifest.windowHeight << '\n';
        output << "VSYNC\t" << (m_manifest.vSyncEnabled ? 1 : 0) << '\n';
        if (m_manifest.displayOutput != render::rhi::DisplayOutputMode::Sdr ||
            m_manifest.displayLuminance != render::rhi::DisplayOutputLuminance{})
            output << "HDR_OUTPUT\t"
                   << (m_manifest.displayOutput == render::rhi::DisplayOutputMode::Hdr10   ? "HDR10"
                       : m_manifest.displayOutput == render::rhi::DisplayOutputMode::ScRgb ? "scRGB"
                                                                                          : "Off")
                   << '\t' << m_manifest.displayLuminance.paperWhiteNits << '\t'
                   << m_manifest.displayLuminance.peakNits << '\n';
        output << "MAX_FRAME_RATE\t" << m_manifest.maxFrameRate << '\n';
        output << "GRAPHICS_API\tVulkan\n";
        output << "RUNTIME_UPSCALER\t"
               << (m_manifest.runtimeUpscaler == RuntimeUpscalerMode::Spatial ? "Spatial"
                   : m_manifest.runtimeUpscaler == RuntimeUpscalerMode::Dlss ? "DLSS"
                   : m_manifest.runtimeUpscaler == RuntimeUpscalerMode::Fsr2 ? "FSR2"
                   : m_manifest.runtimeUpscaler == RuntimeUpscalerMode::Fsr3 ? "FSR3" : "None") << '\n';
        const auto upscalerQuality = m_manifest.runtimeUpscalerQuality == render::rhi::UpscalerQuality::Performance ? "Performance"
                                     : m_manifest.runtimeUpscalerQuality == render::rhi::UpscalerQuality::Balanced ? "Balanced"
                                     : m_manifest.runtimeUpscalerQuality == render::rhi::UpscalerQuality::UltraPerformance ? "UltraPerformance"
                                     : m_manifest.runtimeUpscalerQuality == render::rhi::UpscalerQuality::Dlaa ? "DLAA" : "Quality";
        output << "RUNTIME_UPSCALER_QUALITY\t" << upscalerQuality << '\n';
        output << "OCCLUSION_CULLING\t" << render::OcclusionModeName(m_manifest.rendering.occlusionCulling) << '\n';
        output << "RETAIN_SHADOW_CASCADES\t" << (m_manifest.rendering.retainShadowCascades ? "1" : "0") << '\n';
        output << "SHADOW_CASTER_MIN_TEXELS\t" << m_manifest.rendering.shadowCasterMinimumTexels << '\n';
        output << "RAY_TRACED_MIN_INSTANCE_RADIUS\t" << m_manifest.rendering.rayTracedMinimumInstanceRadius << '\n';
        output << "TRACED_SHADOW_LIGHTS\t" << m_manifest.rendering.tracedShadowLights << '\n';
        output << "TEXTURE_STREAMING\t" << (m_manifest.rendering.textureStreaming ? "1" : "0") << '\t'
               << m_manifest.rendering.textureStreamingBudgetMB << '\n';
        output << "RAY_TRACED_GEOMETRY_DETAIL\t"
               << render::RayTracedGeometryDetailName(m_manifest.rendering.rayTracedGeometryDetail) << '\n';
        output << "RUNTIME_RENDER_SCALE\t" << std::clamp(m_manifest.runtimeRenderScale, 0.5f, 1.0f) << '\n';
        output << "RUNTIME_UPSCALE_SHARPNESS\t" << std::clamp(m_manifest.runtimeUpscaleSharpness, 0.0f, 1.0f) << '\n';
        if (m_manifest.runtimeDynamicResolution)
            output << "RUNTIME_DYNAMIC_RESOLUTION\t1\t" << m_manifest.runtimeDynamicResolutionTargetFps << '\t'
                   << m_manifest.runtimeDynamicResolutionMinimumScale << '\n';
        SaveEditorState();
        for (const auto &assetEntry : m_manifest.assetEntries)
        {
            output << "ASSET\t"
                   << EscapeText(assetEntry.reference) << '\t'
                   << assetEntry.size << '\t'
                   << GetAssetTypeName(assetEntry.type) << '\n';
        }

        return true;
    }

    std::filesystem::path Project::GetEditorStatePath(const std::filesystem::path &manifestPath)
    {
        return manifestPath.parent_path() / ".plutoge-editor" / (manifestPath.stem().string() + ".editor-state");
    }

    void Project::RefreshAssetRegistry()
    {
        m_manifest.assetEntries.clear();

        for (const auto &builtinReference : GetBuiltinAssetReferences())
        {
            m_manifest.assetEntries.push_back(ProjectAssetEntry{
                .reference = builtinReference,
                .size = 0,
                .type = GetAssetTypeForReference(builtinReference),
            });
        }

        const auto assetDirectoryPath = GetAssetDirectoryPath();
        if (!std::filesystem::exists(assetDirectoryPath))
        {
            return;
        }

        std::error_code errorCode;
        for (std::filesystem::recursive_directory_iterator iterator(assetDirectoryPath, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
             iterator != end;
             iterator.increment(errorCode))
        {
            if (IsAssetInfrastructurePath(GetRootDirectory(), iterator->path()) || iterator->path().lexically_normal() == m_manifestPath.lexically_normal())
            {
                iterator.disable_recursion_pending();
                continue;
            }
            if (errorCode || !iterator->is_regular_file())
            {
                continue;
            }

            if (iterator->path().extension() == ".plutometa" || iterator->path().extension() == ".plutomodel")
            {
                continue;
            }

            ProjectAssetEntry entry;
            // Found under the asset directory (the walk does not follow links out of it), so its reference is its
            // lexical path there: no canonicalisation, which costs file-system calls per asset.
            const auto relative = iterator->path().lexically_relative(assetDirectoryPath);
            entry.reference = !relative.empty() && *relative.begin() != ".."
                ? std::string(kProjectAssetScheme) + PathToGenericUtf8String(relative)
                : MakeAssetReference(iterator->path());
            entry.size = iterator->file_size(errorCode);
            entry.type = GetAssetTypeForReference(entry.reference);
            if (!entry.reference.empty())
            {
                m_manifest.assetEntries.push_back(std::move(entry));
            }
            errorCode.clear();
        }

        std::sort(m_manifest.assetEntries.begin(),
                  m_manifest.assetEntries.end(),
                  [](const ProjectAssetEntry &left, const ProjectAssetEntry &right)
                  {
                      return left.reference < right.reference;
                  });
    }

    bool Project::RefreshAssetEntry(const std::filesystem::path &filePath, std::string *errorMessage)
    {
        const auto path = NormalizeAbsolutePath(filePath);
        auto reference = MakeAssetReference(path);
        // Resolve missing parents with the shared Windows-aware path utility.
        // Do not reinterpret an existing symlink whose target is outside Assets.
        std::error_code existenceError;
        if (!IsProjectAssetReference(reference) && !std::filesystem::exists(path, existenceError) && !existenceError)
        {
            std::filesystem::path parent, root;
            if (content::ResolveDirectoryForCreation(path.parent_path(), parent) &&
                content::ResolveDirectoryForCreation(GetAssetDirectoryPath(), root) &&
                content::IsPathWithinDirectory(parent / path.filename(), root))
                reference = std::string(kProjectAssetScheme) + PathToGenericUtf8String((parent / path.filename()).lexically_relative(root));
        }
        if (!IsProjectAssetReference(reference) || IsAssetInfrastructurePath(GetRootDirectory(), path) ||
            path == m_manifestPath || path.extension() == ".plutometa" || path.extension() == ".plutomodel")
        {
            SetError(errorMessage, "The file is not a visible project asset: " + PathToUtf8String(path));
            return false;
        }
        std::error_code error;
        const bool exists = std::filesystem::exists(path, error);
        if (error)
        {
            SetError(errorMessage, "Cannot inspect project asset: " + error.message());
            return false;
        }
        std::uintmax_t size = 0;
        if (exists)
        {
            size = std::filesystem::file_size(path, error);
            if (error)
            {
                SetError(errorMessage, "Cannot inspect project asset size: " + error.message());
                return false;
            }
        }
        auto &entries = m_manifest.assetEntries;
        const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto &entry) { return entry.reference == reference; });
        if (!exists)
        {
            if (found != entries.end()) entries.erase(found);
        }
        else
        {
            ProjectAssetEntry entry{.reference=reference, .size=size, .type=GetAssetTypeForReference(reference)};
            if (found != entries.end()) *found = std::move(entry);
            else
            {
                entries.push_back(std::move(entry));
                std::sort(entries.begin(), entries.end(), [](const auto &left, const auto &right) { return left.reference < right.reference; });
            }
        }
        if (errorMessage) errorMessage->clear();
        return true;
    }

    std::string Project::MakeAssetReference(const std::filesystem::path &filePath) const
    {
        const auto genericPath = PathToGenericUtf8String(filePath);
        if (IsProjectAssetReference(genericPath) || IsEngineAssetReference(genericPath))
        {
            return genericPath;
        }

        std::filesystem::path relativePath;
        if (TryMakeRelativePath(filePath, GetAssetDirectoryPath(), relativePath))
        {
            return std::string(kProjectAssetScheme) + PathToGenericUtf8String(relativePath);
        }

        return PathToUtf8String(NormalizeAbsolutePath(filePath));
    }

    std::filesystem::path Project::ResolveAssetReference(std::string_view reference) const
    {
        if (!IsProjectAssetReference(reference))
        {
            return std::filesystem::path(reference);
        }

        const auto relativePath = std::filesystem::path(reference.substr(kProjectAssetScheme.size()));
        return (GetAssetDirectoryPath() / relativePath).lexically_normal();
    }

    std::string Project::FindSceneAssetReference(std::string_view nameOrReference) const
    {
        if (nameOrReference.empty())
            return {};

        const std::string requested(nameOrReference);
        if (GetAssetTypeForReference(requested) == ProjectAssetType::Scene)
        {
            if (IsProjectAssetReference(requested))
                return content::Exists(ResolveAssetReference(requested)) ? requested : std::string{};
            const std::filesystem::path requestedPath(requested);
            if (requestedPath.is_absolute())
                return content::Exists(requestedPath) ? requestedPath.lexically_normal().string() : std::string{};
        }

        std::filesystem::path requestedPath(requested);
        std::string requestedFileName = requestedPath.filename().string();
        std::string requestedStem = requestedPath.stem().string();
        if (requestedPath.extension().empty())
            requestedFileName += ".plutoscene";

        for (const auto &entry : m_manifest.assetEntries)
        {
            if (entry.type != ProjectAssetType::Scene)
                continue;
            std::string relative = entry.reference;
            if (IsProjectAssetReference(relative))
                relative.erase(0, kProjectAssetScheme.size());
            const std::filesystem::path entryPath(relative);
            if (relative == requested || entryPath.generic_string() == requested ||
                entryPath.filename().string() == requestedFileName || entryPath.stem().string() == requestedStem)
                return entry.reference;
        }
        return {};
    }

    bool Project::IsInAssetDirectory(const std::filesystem::path &filePath) const
    {
        std::filesystem::path relativePath;
        return TryMakeRelativePath(filePath, GetAssetDirectoryPath(), relativePath);
    }

    std::filesystem::path Project::GetAssetDirectoryPath() const
    {
        return (m_rootDirectory / m_manifest.assetDirectory).lexically_normal();
    }

    std::filesystem::path GetRuntimeManifestPathForExecutable(const std::filesystem::path &executablePath)
    {
        auto manifestFileName = executablePath.stem();
        manifestFileName += ".plutoproject";
        return executablePath.parent_path() / manifestFileName;
    }

    std::filesystem::path GetRuntimeContentPackPathForExecutable(const std::filesystem::path &executablePath)
    {
        auto packFileName = executablePath.stem();
        packFileName += ".plutopack";
        return executablePath.parent_path() / packFileName;
    }

    namespace
    {
        bool RuntimeHasMarker(const std::filesystem::path &runtimeExecutablePath, std::string_view marker)
        {
            std::ifstream input(runtimeExecutablePath, std::ios::binary);
            std::array<char, 64 * 1024> buffer{};
            std::string window;
            while (input)
            {
                input.read(buffer.data(), buffer.size());
                window.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
                if (window.find(marker) != std::string::npos) return true;
                if (window.size() >= marker.size())
                    window.erase(0, window.size() - (marker.size() - 1));
            }
            return false;
        }

    }

    bool IsRuntimeContentPackCompatible(const std::filesystem::path &runtimeExecutablePath)
    {
        return RuntimeHasMarker(runtimeExecutablePath, kRuntimeContentPackMarker);
    }

    bool IsRuntimeAssetPipelineCompatible(const std::filesystem::path &runtimeExecutablePath, std::uint32_t version)
    {
        if (version < 1 || version > 4 || !IsRuntimeContentPackCompatible(runtimeExecutablePath)) return false;
        return version == 1 || RuntimeHasMarker(runtimeExecutablePath, kRuntimeAssetPipelineMarker) ||
            (version <= 3 && RuntimeHasMarker(runtimeExecutablePath, "PLUTOGE_RUNTIME_ASSET_PIPELINE_VERSION=3")) ||
            (version == 2 && RuntimeHasMarker(runtimeExecutablePath, "PLUTOGE_RUNTIME_ASSET_PIPELINE_VERSION=2"));
    }

    namespace
    {
        std::filesystem::path FindRuntimeInHostLayout(const std::filesystem::path &searchRoot,
                                                     const std::string &name, bool headless)
        {
            const auto root = NormalizeAbsolutePath(searchRoot);
            // Installed hosts are adjacent; CMake multi-config hosts live in
            // sibling editor/<config> and runtime/<config> directories.
            const std::array candidates{root / name, root.parent_path() / "runtime" / name,
                root.parent_path().parent_path() / "runtime" / root.filename() / name};
            for (const auto &candidate : candidates)
                if (IsRuntimeContentPackCompatible(candidate) &&
                    (!headless || RuntimeHasMarker(candidate, kHeadlessServerMarker)))
                    return candidate.lexically_normal();
            return {};
        }
    }

    std::filesystem::path FindRuntimeExecutable(const std::filesystem::path &searchRoot)
    {
        const std::string runtimeFileName = "PlutoGERuntime" + GetExecutableExtension();
        if (const auto adjacent = FindRuntimeInHostLayout(searchRoot, runtimeFileName, false); !adjacent.empty()) return adjacent;
        auto candidateRoot = NormalizeAbsolutePath(searchRoot);
        for (int depth = 0; depth < kRuntimeSearchAncestorLimit && !candidateRoot.empty(); ++depth)
        {
            if (const auto bestMatch = FindNewestRuntimeExecutableInTree(candidateRoot, runtimeFileName); !bestMatch.empty())
            {
                return bestMatch;
            }

            const auto parentRoot = candidateRoot.parent_path();
            if (parentRoot.empty() || parentRoot == candidateRoot)
            {
                break;
            }

            candidateRoot = parentRoot;
        }

        return {};
    }

    std::filesystem::path ExportSymbolsDirectory(const std::filesystem::path &destinationExecutablePath)
    {
        const auto exportDirectory = NormalizeAbsolutePath(destinationExecutablePath).parent_path();
        // An export straight into a drive root has no folder name to extend.
        if (exportDirectory.filename().empty() || exportDirectory.parent_path() == exportDirectory)
            return exportDirectory / "Symbols";
        return exportDirectory.parent_path() / (exportDirectory.filename().string() + "-Symbols");
    }

    bool ExportStandaloneProject(const Project &project,
                                 const std::filesystem::path &destinationExecutablePath,
                                 const std::filesystem::path &runtimeExecutablePath,
                                 std::string *errorMessage,
                                 const ExportOptions &options)
    {
        const auto normalizedRuntimeExecutablePath = NormalizeAbsolutePath(runtimeExecutablePath);
        if (!std::filesystem::exists(normalizedRuntimeExecutablePath))
        {
            SetError(errorMessage, "Runtime executable was not found: " + PathToUtf8String(normalizedRuntimeExecutablePath));
            return false;
        }

        if (!IsRuntimeAssetPipelineCompatible(normalizedRuntimeExecutablePath, project.GetManifest().assetPipelineVersion))
        {
            SetError(errorMessage, "The selected runtime does not advertise support for this content pack and asset pipeline version. Rebuild PlutoGERuntime and export again: " +
                                   PathToUtf8String(normalizedRuntimeExecutablePath));
            return false;
        }

        const auto &manifest = project.GetManifest();
        if (!manifest.scriptAssembly.empty() && !Project::IsEngineAssetReference(manifest.scriptAssembly))
        {
            const auto scriptAssemblyPath = project.ResolveAssetReference(manifest.scriptAssembly);
            if (scriptAssemblyPath.empty() || !std::filesystem::exists(scriptAssemblyPath))
            {
                SetError(errorMessage,
                         "Project script assembly was not found. Build project scripts before exporting: " +
                             (scriptAssemblyPath.empty() ? manifest.scriptAssembly : PathToUtf8String(scriptAssemblyPath)));
                return false;
            }
        }

        if (options.progress) options.progress(0.05f);
        const auto normalizedDestinationExecutablePath = NormalizeAbsolutePath(destinationExecutablePath);
        const std::filesystem::path assetDirectoryPath(manifest.assetDirectory);
        const auto normalizedAssetDirectory = assetDirectoryPath.lexically_normal().generic_string();
        if (assetDirectoryPath.empty() || assetDirectoryPath.is_absolute() || normalizedAssetDirectory == "." ||
            normalizedAssetDirectory == ".." || normalizedAssetDirectory.rfind("../", 0) == 0)
        {
            SetError(errorMessage, "The project asset directory must be a safe relative directory before it can be exported.");
            return false;
        }
        std::error_code errorCode;
        std::filesystem::create_directories(normalizedDestinationExecutablePath.parent_path(), errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create export directory: " + PathToUtf8String(normalizedDestinationExecutablePath.parent_path()));
            return false;
        }

        std::filesystem::copy_file(normalizedRuntimeExecutablePath,
                                   normalizedDestinationExecutablePath,
                                   std::filesystem::copy_options::overwrite_existing,
                                   errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to copy runtime executable into export directory.");
            return false;
        }

        const auto target = ExportTarget::FromManifest(project.GetManifest());
        if (project.GetManifest().packaging.encrypt)
        {
            std::string keyError;
            if (!target.encryptionKey)
            {
                SetError(errorMessage, "Content encryption is on but the project has no valid encryption key (PACKAGING_ENCRYPTION_KEY). "
                                       "Turn encryption off and on in Project Settings > Build to create one.");
                return false;
            }
            // The game reads its own packs with the key in its executable (content::EmbeddedPackKey).
            if (!content::EmbedPackKey(normalizedDestinationExecutablePath, *target.encryptionKey, &keyError))
            {
                SetError(errorMessage, keyError);
                return false;
            }
        }
        if (!CopyRuntimeSidecarFiles(normalizedRuntimeExecutablePath, normalizedDestinationExecutablePath.parent_path(), target, errorMessage))
        {
            return false;
        }
        if (options.keepSymbols)
            CopyRuntimeSymbols(normalizedRuntimeExecutablePath, normalizedDestinationExecutablePath);

        if (options.progress) options.progress(.15f);
        const auto runtimeShaders = normalizedRuntimeExecutablePath.parent_path() / "Shaders";
        const auto exportedShaders = normalizedDestinationExecutablePath.parent_path() / "Shaders";
        if (std::filesystem::is_directory(runtimeShaders) && runtimeShaders != exportedShaders &&
            !CopyRuntimeShaders(runtimeShaders, exportedShaders, target, errorMessage))
        {
            return false;
        }

        if (!manifest.scriptAssembly.empty())
        {
            const auto runtimeConfig = project.ResolveAssetReference(manifest.scriptAssembly).parent_path() /
                                       "PlutoGE.ScriptCore.runtimeconfig.json";
            if (!CopyBundledDotnetRuntime(normalizedDestinationExecutablePath.parent_path(), runtimeConfig, errorMessage))
                return false;
        }

        if (options.progress) options.progress(.30f);
        const auto stagingDirectory = normalizedDestinationExecutablePath.parent_path() / (".pluto-pack-" + normalizedDestinationExecutablePath.stem().string());
        std::filesystem::remove_all(stagingDirectory, errorCode);
        errorCode.clear();
        std::filesystem::create_directories(stagingDirectory, errorCode);
        if (errorCode)
        {
            SetError(errorMessage, "Failed to create the content-pack staging directory.");
            return false;
        }
        const auto exportedAssetDirectory = stagingDirectory / project.GetManifest().assetDirectory;
        Project cookProject(project.GetManifestPath(), project.GetManifest());
        CookOptions cookOptions;
        cookOptions.includeUnreferencedAssets = !options.pruneUnused;
        cookOptions.alwaysInclude = options.alwaysInclude;
        cookOptions.shipsReference = [target](std::string_view reference) { return target.ShipsCookedReference(reference); };
        CookReport cookReport;
        cookOptions.report = &cookReport;
        if (!CookProjectContent(cookProject, exportedAssetDirectory, cookOptions, errorMessage))
        {
            return false;
        }

        if (options.progress) options.progress(.70f);
        Project exportedProject(stagingDirectory / GetRuntimeManifestPathForExecutable(normalizedDestinationExecutablePath).filename(), project.GetManifest());
        exportedProject.SetPersistEditorState(false);
        exportedProject.RefreshAssetRegistry();
        if (!exportedProject.Save(errorMessage))
        {
            return false;
        }

        // After the runtime manifest names every asset: a source a step leaves out keeps its registry entry and catalog
        // object, and the game resolves it to its cooked form.
        const ExportCookContext cookContext{project, stagingDirectory, manifest, target, options, cookReport, runtimeShaders};
        for (const auto &step : CreateExportCookSteps(options))
        {
            std::string stepError;
            if (!step->Run(cookContext, &stepError))
            {
                SetError(errorMessage, std::string(step->Name()) + ": " + (stepError.empty() ? "failed" : stepError));
                std::filesystem::remove_all(stagingDirectory, errorCode);
                return false;
            }
        }

        if (options.progress) options.progress(.80f);
        const auto contentPackPath = GetRuntimeContentPackPathForExecutable(normalizedDestinationExecutablePath);
        // Content groups: each folder's staged files move into a pack of their own, written beside the base pack.
        for (const auto &group : manifest.packaging.groups)
        {
            const auto groupStaging = stagingDirectory.parent_path() / (stagingDirectory.filename().string() + "-" + group.name);
            std::filesystem::remove_all(groupStaging, errorCode);
            const auto folder = Project::IsProjectAssetReference(group.folder)
                ? group.folder.substr(Project::kProjectAssetScheme.size()) : group.folder;
            const auto relative = std::filesystem::path(manifest.assetDirectory) / std::filesystem::u8path(folder);
            errorCode.clear();
            if (std::filesystem::is_directory(stagingDirectory / relative))
            {
                std::filesystem::create_directories((groupStaging / relative).parent_path(), errorCode);
                if (!errorCode) std::filesystem::rename(stagingDirectory / relative, groupStaging / relative, errorCode);
            }
            else
                std::filesystem::create_directories(groupStaging, errorCode);
            auto groupOptions = target.PackOptions(options.compress);
            groupOptions.group = group.name;
            auto groupPack = contentPackPath;
            groupPack.replace_filename(contentPackPath.stem().string() + "-" + group.name + contentPackPath.extension().string());
            const bool packed = !errorCode && content::WritePack(groupStaging, groupPack, groupOptions, errorMessage);
            std::filesystem::remove_all(groupStaging, errorCode);
            if (!packed)
            {
                if (errorMessage && errorMessage->empty()) *errorMessage = "Cannot write content group " + group.name;
                std::filesystem::remove_all(stagingDirectory, errorCode);
                return false;
            }
        }
        if (!content::WritePack(stagingDirectory, contentPackPath, target.PackOptions(options.compress), errorMessage))
        {
            std::filesystem::remove_all(stagingDirectory, errorCode);
            return false;
        }
        std::filesystem::remove_all(stagingDirectory, errorCode);

        // Remove files produced by older loose-content exports only after the new pack is complete.
        std::filesystem::remove_all(normalizedDestinationExecutablePath.parent_path() / project.GetManifest().assetDirectory, errorCode);
        std::filesystem::remove(GetRuntimeManifestPathForExecutable(normalizedDestinationExecutablePath), errorCode);
        if (options.progress) options.progress(1.0f);

        return true;
    }

    std::filesystem::path FindServerExecutable(const std::filesystem::path &searchRoot)
    {
        const auto name = "PlutoGEServer" + GetExecutableExtension();
        if (const auto adjacent = FindRuntimeInHostLayout(searchRoot, name, true); !adjacent.empty()) return adjacent;
        auto root = NormalizeAbsolutePath(searchRoot);
        for (int depth = 0; depth < kRuntimeSearchAncestorLimit && !root.empty(); ++depth)
        {
            const auto adjacent = root / name;
            if (RuntimeHasMarker(adjacent, kHeadlessServerMarker) && IsRuntimeContentPackCompatible(adjacent)) return adjacent;
            const auto match = FindNewestRuntimeExecutableInTree(root, name);
            if (!match.empty() && RuntimeHasMarker(match, kHeadlessServerMarker)) return match;
            const auto parent = root.parent_path();
            if (parent == root) break;
            root = parent;
        }
        return {};
    }

    bool IsServerEnvironmentName(std::string_view name)
    {
        std::string upper(name);
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (name.empty() || upper == "PLUTOGE_HEADLESS") return false;
        const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
        if (!letter(name.front())) return false;
        return std::all_of(name.begin(), name.end(), [&](char c) { return letter(c) || (c >= '0' && c <= '9'); });
    }

    bool ValidateServerSettings(const Project &project, std::string *errorMessage)
    {
        const auto &settings = project.GetManifest().server;
        const auto fail = [&](const std::string &message) { SetError(errorMessage, message); return false; };
        if (settings.tickRate < 10 || settings.tickRate > 240) return fail("Server tick rate must be between 10 and 240 Hz.");
        if (settings.startupScene.empty() || Project::GetAssetTypeForReference(settings.startupScene) != ProjectAssetType::Scene)
            return fail("Select a server startup scene in Project Settings.");
        std::error_code error;
        if (!content::IsRegularFile(project.ResolveAssetReference(settings.startupScene), error))
            return fail("Server startup scene was not found: " + settings.startupScene);
        if (settings.scripts.empty()) return fail("Select at least one simulation script in the server allow list.");
        std::vector<std::string> scripts;
        for (const auto &script : settings.scripts)
        {
            if (script.empty() || std::find(scripts.begin(), scripts.end(), script) != scripts.end())
                return fail("Server script names must be nonempty and unique.");
            scripts.push_back(script);
        }
        std::vector<std::string> names;
        for (const auto &variable : settings.environment)
        {
            std::string name = variable.name;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            if (!IsServerEnvironmentName(variable.name) || variable.value.find('\0') != std::string::npos ||
                std::find(names.begin(), names.end(), name) != names.end())
                return fail("Server environment names must be valid and unique; PLUTOGE_HEADLESS is reserved.");
            names.push_back(name);
        }
        return true;
    }

    bool ExportHeadlessProject(const Project &project,
                               const std::filesystem::path &destinationExecutablePath,
                               const std::filesystem::path &serverExecutablePath,
                               std::string *errorMessage,
                               const ExportOptions &options) try
    {
        if (!ValidateServerSettings(project, errorMessage)) return false;
        const auto comparisonPath = [](const std::filesystem::path &path)
        {
            auto canonical = std::filesystem::weakly_canonical(path).native();
#ifdef _WIN32
            std::transform(canonical.begin(), canonical.end(), canonical.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
#endif
            return std::filesystem::path(canonical);
        };
        const auto outputDirectory = comparisonPath(NormalizeAbsolutePath(destinationExecutablePath).parent_path());
        const auto projectRoot = comparisonPath(project.GetRootDirectory());
        const auto within = [](const std::filesystem::path &path, const std::filesystem::path &root)
        {
            const auto relative = path.lexically_relative(root);
            return !relative.empty() && *relative.begin() != "..";
        };
        if (destinationExecutablePath.filename().empty() || outputDirectory == projectRoot ||
            within(outputDirectory, comparisonPath(project.GetAssetDirectoryPath())) ||
            within(outputDirectory, comparisonPath(project.GetRootDirectory() / "Library")) ||
            comparisonPath(NormalizeAbsolutePath(destinationExecutablePath)) == comparisonPath(NormalizeAbsolutePath(serverExecutablePath)))
        {
            SetError(errorMessage, "Choose a separate server output directory, outside project Assets and Library (for example Build/Server/GameServer.exe).");
            return false;
        }
        if (!RuntimeHasMarker(serverExecutablePath, kHeadlessServerMarker))
        {
            SetError(errorMessage, "The selected host does not support saved headless server settings. Rebuild PlutoGEServer.");
            return false;
        }
        // Cook from the simulation scene without changing the author's graphical startup scene.
        auto manifest = project.GetManifest();
        manifest.startupScene = manifest.server.startupScene;
        Project serverProject(project.GetManifestPath(), std::move(manifest));
        return ExportStandaloneProject(serverProject, destinationExecutablePath, serverExecutablePath, errorMessage, options);
    }
    catch (const std::filesystem::filesystem_error &error)
    {
        SetError(errorMessage, "Could not export dedicated server: " + std::string(error.what()));
        return false;
    }
}
