// What a game build ships (assets/ExportPolicy.h) and the packaging settings that decide it (PackagingSettings.h).
#include "PlutoGE/assets/ExportPolicy.h"
#include "PlutoGE/assets/PackagingSettings.h"
#include "PlutoGE/assets/Project.h"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

using namespace PlutoGE;
using namespace PlutoGE::assets;

namespace
{
    void Require(bool value, const char *message)
    {
        if (!value) throw std::runtime_error(message);
    }

    DotnetVersion V(const char *text)
    {
        const auto version = DotnetVersion::Parse(text);
        if (!version) throw std::runtime_error(std::string("Bad test version ") + text);
        return *version;
    }

    std::string Select(const char *requested, const char *rollForward, std::vector<DotnetVersion> installed)
    {
        DotnetFrameworkRequest request;
        request.version = V(requested);
        request.rollForward = rollForward;
        const auto selected = SelectDotnetFramework(request, installed);
        return selected ? selected->ToString() : "none";
    }

    void Versions()
    {
        Require(V("8.0.34") > V("8.0.28") && V("10.0.0") > V("9.0.23"), "Versions compare numerically");
        Require(V("10.0.0") > V("10.0.0-rc.2") && V("10.0.0-rc.2") > V("10.0.0-rc.1"), "A release follows its pre-releases");
        Require(!DotnetVersion::Parse("8.0") && !DotnetVersion::Parse("8.x.1") && !DotnetVersion::Parse("8.0.1-"),
                "Malformed versions are rejected");
        Require(V("10.0.0-rc.1").ToString() == "10.0.0-rc.1", "Versions print as parsed");
    }

    void RollForward()
    {
        // This machine's runtimes on 2026-11-30, which export used to copy whole.
        const std::vector<DotnetVersion> machine{V("8.0.28"), V("8.0.34"), V("9.0.17"), V("9.0.23"), V("10.0.9"), V("10.0.15")};
        Require(Select("8.0.0", "Major", machine) == "8.0.34", "Major keeps an installed major at its latest patch");
        Require(Select("8.0.0", "Minor", machine) == "8.0.34", "Minor (the default) takes the latest patch");
        Require(Select("8.0.0", "LatestPatch", machine) == "8.0.34", "LatestPatch stays on the requested minor");
        Require(Select("8.0.0", "LatestMajor", machine) == "10.0.15", "LatestMajor takes the newest");
        Require(Select("8.0.0", "Disable", machine) == "none", "Disable needs the exact version");
        Require(Select("8.0.28", "Disable", machine) == "8.0.28", "Disable takes the exact version");
        Require(Select("8.0.40", "LatestPatch", machine) == "none", "A newer patch than any installed fails");

        const std::vector<DotnetVersion> later{V("8.2.1"), V("8.3.4"), V("9.0.1"), V("9.1.0"), V("11.0.0-preview.1")};
        Require(Select("8.1.0", "Minor", later) == "8.2.1", "Minor rolls to the lowest higher minor");
        Require(Select("8.1.0", "LatestMinor", later) == "8.3.4", "LatestMinor takes the highest minor");
        Require(Select("7.0.0", "Minor", later) == "none", "Minor never changes major");
        Require(Select("7.0.0", "Major", later) == "8.2.1", "Major rolls to the lowest higher major and its lowest minor");
        Require(Select("8.4.0", "Major", later) == "9.0.1", "Major passes over a major without a high enough minor");
        Require(Select("10.0.0", "LatestMajor", later) == "none", "Pre-releases are not candidates for a release request");
        Require(Select("11.0.0-preview.1", "Minor", later) == "11.0.0-preview.1", "A pre-release request may run on one");
    }

    void RuntimeConfig()
    {
        const auto request = DotnetFrameworkRequest::ParseRuntimeConfig(R"({
          "runtimeOptions": {
            "tfm": "net8.0",
            "rollForward": "Major",
            "framework": { "name": "Microsoft.NETCore.App", "version": "8.0.0" },
            "configProperties": { "System.Reflection.Metadata.MetadataUpdater.IsSupported": false, "Path": "C:\\Temp\\x" }
          }
        })");
        Require(request && request->version == V("8.0.0") && request->rollForward == "Major",
                "The framework and roll-forward policy are read");
        const auto frameworks = DotnetFrameworkRequest::ParseRuntimeConfig(R"({"runtimeOptions":{"frameworks":[
            {"name":"Microsoft.AspNetCore.App","version":"9.0.0"},{"name":"Microsoft.NETCore.App","version":"9.0.0"}]}})");
        Require(frameworks && frameworks->version == V("9.0.0") && frameworks->rollForward == "Minor",
                "The core framework is found in a frameworks list, with the default policy");
        std::string error;
        Require(!DotnetFrameworkRequest::ParseRuntimeConfig(R"({"runtimeOptions":{}})", &error) && !error.empty(),
                "A config without a framework is an error");
        Require(!DotnetFrameworkRequest::ParseRuntimeConfig(R"({"runtimeOptions":{"framework":)") ,
                "Truncated JSON is rejected");
    }

    void Targets()
    {
        ProjectManifest manifest;
        manifest.graphicsApi = render::rhi::GraphicsApi::Vulkan;
        manifest.packaging.includeDlss = false;
        manifest.buildShipping = true;
        const auto vulkan = ExportTarget::FromManifest(manifest);
        Require(!vulkan.ShipsShaderFile("BasicLit.fragment.glsl") && vulkan.ShipsShaderFile("BasicLit.fragment.spv"),
                "Vulkan builds ship SPIR-V, not GLSL");
        Require(!vulkan.ShipsShaderFile("BasicLit.fragment.glsl.raw") && !vulkan.ShipsShaderFile("source/.stamp"),
                "Build intermediates never ship");
        Require(!vulkan.ShipsShaderFile("source/shaders/BasicLit.slang") && !vulkan.ShipsRuntimeLibrary("slang-compiler.dll"),
                "Precompiled shader graphs ship no shader sources or Slang");
        manifest.packaging.precompileShaderGraphs = false;
        const auto interpreted = ExportTarget::FromManifest(manifest);
        Require(interpreted.ShipsShaderFile("source/shaders/BasicLit.slang") && interpreted.ShipsRuntimeLibrary("slang-compiler.dll"),
                "Runtime graph compilation ships its sources and Slang");
        manifest.packaging.precompileShaderGraphs = true;
        Require(!vulkan.ShipsRuntimeLibrary("nvngx_dlss.dll") && !vulkan.ShipsRuntimeLibrary("sl.interposer.dll") &&
                    vulkan.ShipsRuntimeLibrary("OpenAL32.dll"),
                "DLSS and Streamline ship only when enabled");
        // A player may pick FSR 3.1 from a settings menu, so AMD's runtime ships with every build (docs/FSR3.md).
        Require(vulkan.ShipsRuntimeLibrary("amd_fidelityfx_loader_vk.dll") &&
                    vulkan.ShipsRuntimeLibrary("amd_fidelityfx_upscaler_vk.dll"),
                "FSR 3.1's loader and upscaler always ship");
        Require(!vulkan.ShipsCookedReference("project://Managed/Game.pdb") &&
                    !vulkan.ShipsCookedReference("project://Managed/PlutoGE.ScriptCore.xml") &&
                    vulkan.ShipsCookedReference("project://Managed/Game.dll") &&
                    vulkan.ShipsCookedReference("project://UI/Layout.xml"),
                "Shipping drops debug symbols and managed documentation, not other XML");

        manifest.packaging.includeDlss = true;
        manifest.buildShipping = false;
        const auto development = ExportTarget::FromManifest(manifest);
        Require(!development.ShipsShaderFile("BasicLit.fragment.glsl") && development.ShipsRuntimeLibrary("NVNGX_DLSS.DLL"),
                "Leftover GLSL never ships; DLSS ships when enabled, by any case");
        Require(development.ShipsCookedReference("project://Managed/Game.pdb"), "Development keeps debug symbols");
    }

    void Settings()
    {
        ProjectPackagingSettings settings;
        std::ostringstream defaults;
        WritePackagingSettings(defaults, settings);
        Require(defaults.str().empty(), "Default settings write nothing, so existing manifests stay unchanged");

        settings.includeDlss = false;
        std::ostringstream written;
        WritePackagingSettings(written, settings);
        Require(written.str() == "PACKAGING_DLSS\t0\n", "A changed setting writes one line");
        ProjectPackagingSettings read;
        const std::vector<std::string> line{"PACKAGING_DLSS", "0"};
        Require(ParsePackagingSetting(line, read) && read == settings, "Settings read back as written");
        const std::vector<std::string> other{"BUILD_OUTPUT", "Game.exe"};
        Require(!ParsePackagingSetting(other, read), "Other manifest keys are left to the manifest");
    }
}

int main()
try
{
    Versions();
    RollForward();
    RuntimeConfig();
    Targets();
    Settings();
    std::cout << "Export policy tests passed\n";
    return 0;
}
catch (const std::exception &error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
