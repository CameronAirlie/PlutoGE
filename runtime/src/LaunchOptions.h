#pragma once

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace PlutoGE
{
    // Switches every way of running a project accepts (a plain run, --benchmark-project), wherever they appear:
    //   --scene=<reference>        starts in this scene instead of the project's startup scene
    //   --arg=<name>=<value>       a launch argument for scripts (Application.TryGetLaunchArgument); repeatable
    //   --record-audio=<file.wav>  writes the final audio mix to a WAV file as it plays (OpenAL Soft's wave output)
    //   --bake-terrain-overview    loads the scene, bakes every terrain world's overview from its tiles, and exits
    struct RuntimeLaunchOptions
    {
        // The environment variable launch arguments reach scripts through: "name=value" lines. Kept in step with
        // PlutoGE.ScriptCore's Application.LaunchArguments.
        static constexpr const char *ArgumentsVariable = "PLUTOGE_LAUNCH_ARGUMENTS";

        std::string scene;
        std::vector<std::pair<std::string, std::string>> arguments;
        std::filesystem::path recordAudio;
        bool bakeTerrainOverview = false;

        // Takes the launch switches out of argv: `remaining` gets every other argument, in order. False (with a
        // reason) on a malformed switch.
        static bool Extract(std::span<char *const> argv, RuntimeLaunchOptions &options, std::vector<char *> &remaining, std::string &error)
        {
            constexpr std::string_view scenePrefix = "--scene=", argPrefix = "--arg=", audioPrefix = "--record-audio=";
            for (char *argument : argv)
            {
                const std::string_view value(argument ? argument : "");
                if (value.starts_with(scenePrefix) && value.size() > scenePrefix.size())
                    options.scene = value.substr(scenePrefix.size());
                else if (value.starts_with(argPrefix))
                {
                    const auto entry = value.substr(argPrefix.size());
                    const auto equals = entry.find('=');
                    if (equals == 0 || equals == std::string_view::npos || entry.find('\n') != std::string_view::npos)
                    {
                        error = "Launch arguments are --arg=<name>=<value>: " + std::string(value);
                        return false;
                    }
                    options.arguments.emplace_back(entry.substr(0, equals), entry.substr(equals + 1));
                }
                else if (value.starts_with(audioPrefix) && value.size() > audioPrefix.size())
                    options.recordAudio = std::filesystem::path(std::string(value.substr(audioPrefix.size())));
                else if (value == "--bake-terrain-overview")
                    options.bakeTerrainOverview = true;
                else
                    remaining.push_back(argument);
            }
            return true;
        }

        // Puts the launch arguments and the audio recording into the environment: done before the engine starts, so
        // scripts (in this process) and OpenAL Soft, which reads its configuration when it first opens a device, see them.
        bool Apply(std::string &error) const
        {
            std::string lines;
            for (const auto &[name, value] : arguments)
                lines += name + "=" + value + "\n";
            if (!SetVariable(ArgumentsVariable, lines))
            {
                error = "Could not pass the launch arguments to scripts.";
                return false;
            }
            if (recordAudio.empty())
                return true;
            std::error_code ignored;
            const auto wav = std::filesystem::absolute(recordAudio, ignored);
            if (wav.has_parent_path())
                std::filesystem::create_directories(wav.parent_path(), ignored);
            auto config = wav;
            config.replace_extension(".alsoft.ini");
            {
                std::ofstream file(config, std::ios::trunc);
                file << "[general]\ndrivers=wave\n\n[wave]\nfile=" << wav.generic_string() << "\n";
                if (!file)
                {
                    error = "Could not write " + config.string() + ".";
                    return false;
                }
            }
            if (!SetVariable("ALSOFT_CONF", config.string()))
            {
                error = "Could not point OpenAL Soft at " + config.string() + ".";
                return false;
            }
            return true;
        }

    private:
        static bool SetVariable(const char *name, const std::string &value)
        {
#ifdef _WIN32
            return _putenv_s(name, value.c_str()) == 0;
#else
            return value.empty() ? unsetenv(name) == 0 : setenv(name, value.c_str(), 1) == 0;
#endif
        }
    };
}
