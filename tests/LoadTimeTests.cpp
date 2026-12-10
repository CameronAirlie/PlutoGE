// Load-time machinery: the load profile (core/LoadProfile.h), persisted imported-file checks
// (assets::ImportedFileCheckCache) and background Vulkan pipeline compilation (rhi/vulkan/VulkanPipelines.h).
#include "PlutoGE/assets/AssetDatabase.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/LoadProfile.h"
#include "PlutoGE/platform/ContentDigest.h"
#include "rhi/vulkan/VulkanPipelines.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace PlutoGE;

namespace
{
    void Require(bool value, const char *message)
    {
        if (!value) throw std::runtime_error(message);
    }

    struct Scratch
    {
        std::filesystem::path root = std::filesystem::temp_directory_path() /
            ("PlutoGE-load-time-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Scratch() { std::filesystem::create_directories(root); }
        ~Scratch() { std::error_code error; std::filesystem::remove_all(root, error); }
    };

    void WriteFile(const std::filesystem::path &path, const std::string &text)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    }

    std::string ReadFile(const std::filesystem::path &path)
    {
        std::ifstream input(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(input), {}};
    }

    void Profile(const Scratch &scratch)
    {
        auto &profile = core::LoadProfile::Get();
        // Disabled: nothing is recorded.
        {
            const core::LoadProfile::Phase phase("Ignored", true);
            const core::CpuScope scope("Ignored scope");
        }
        Require(profile.Milestones().empty() && profile.Scopes().empty(), "A disabled profile records nothing");

        const auto report = scratch.root / "profile.txt";
        profile.Enable(report);
        profile.Mark("Start");
        {
            const core::LoadProfile::Phase phase("Loading", true);
            {
                const core::CpuScope outer("Outer");
                const core::CpuScope inner("Inner");
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            {
                // A phase inside a phase is a scope of it; recursion counts its time once.
                const core::LoadProfile::Phase nested("Nested");
                const core::CpuScope again("Outer");
                const core::CpuScope deeper("Outer");
            }
        }
        const auto milestones = profile.Milestones();
        Require(milestones.size() == 2 && milestones[0].name == "Start" && milestones[1].name == "Loading" &&
                    milestones[1].ms >= milestones[0].ms,
                "Milestones are marked in order, a marking phase at its end");
        const auto scopes = profile.Scopes();
        const auto find = [&](const char *name) {
            const auto found = std::find_if(scopes.begin(), scopes.end(), [&](const auto &scope) { return scope.name == name; });
            if (found == scopes.end()) throw std::runtime_error(std::string("Missing scope ") + name);
            return *found;
        };
        const auto loading = find("Loading"), outer = find("Outer"), inner = find("Inner"), nested = find("Nested");
        Require(loading.calls == 1 && nested.calls == 1 && inner.calls == 1, "Each scope is counted per call");
        Require(outer.calls == 3 && outer.totalMs <= loading.totalMs + 0.5, "Recursive scopes count their time once");
        Require(inner.selfMs >= 4.0 && outer.selfMs < inner.selfMs, "Self time excludes nested scopes");
        Require(profile.Write() && ReadFile(report).find("Loading") != std::string::npos, "The report names its scopes");
    }

    void FileChecks(const Scratch &scratch)
    {
        const auto library = scratch.root / "Project" / "Library";
        const auto artifact = library / "Artifacts" / "abc" / "mesh.bin";
        WriteFile(artifact, "original bytes");
        content::ContentDigest digest{};
        Require(content::HashFileContent(artifact, digest), "The fixture hashes");
        const auto checksFile = library / std::string(assets::kImportedFileChecksFileName);

        assets::ImportedFileCheckCache first;
        Require(first.Verify(artifact, digest), "A matching file verifies");
        // Resolved directories can end in a separator; files below still belong to them.
        Require(first.Save(checksFile, library / ""), "Checks save");
        Require(ReadFile(checksFile).find("mesh.bin") != std::string::npos, "Saved checks name the Library's files");

        // Same size and modification time: a later session trusts the check without hashing again.
        const auto modified = std::filesystem::last_write_time(artifact);
        WriteFile(artifact, "tampered bytes");
        std::filesystem::last_write_time(artifact, modified);
        assets::ImportedFileCheckCache second;
        second.Load(checksFile, library);
        Require(second.Verify(artifact, digest), "Loaded checks are trusted for unchanged files");
        // Unchanged since it was loaded: nothing to write.
        const auto before = std::filesystem::last_write_time(checksFile);
        Require(second.Save(checksFile, library) && std::filesystem::last_write_time(checksFile) == before,
                "An unchanged cache does not rewrite its file");
        // A changed file is hashed again (and fails).
        std::filesystem::last_write_time(artifact, modified + std::chrono::seconds(5));
        Require(!second.Verify(artifact, digest), "A changed file is verified again");

        // Damaged files add nothing: the tampered file (with its old time) is hashed, not trusted.
        std::filesystem::last_write_time(artifact, modified);
        WriteFile(checksFile, "PLUTOFILECHECKS\t1\nArtifacts/abc/mesh.bin\tnot-a-size\t0\tzz\n");
        assets::ImportedFileCheckCache third;
        third.Load(checksFile, library);
        Require(!third.Verify(artifact, digest), "A damaged checks file is ignored, not trusted");
    }

    VkPipeline FakePipeline(std::uintptr_t value)
    {
#if VK_USE_64_BIT_PTR_DEFINES
        return reinterpret_cast<VkPipeline>(value);
#else
        return static_cast<VkPipeline>(value);
#endif
    }

    void PipelineCompiles()
    {
        using render::rhi::vulkan::VulkanPipelineCompiler;
        // Serial: compiled as submitted.
        {
            VulkanPipelineCompiler serial(0);
            const auto job = serial.Submit([](VkPipeline &pipeline) { pipeline = FakePipeline(1); return VK_SUCCESS; });
            Require(serial.IsSerial() && job->IsDone() && job->Resolve() == FakePipeline(1), "A serial compiler compiles at once");
        }
        // Background: a resolver takes a compile no worker has started, rather than waiting behind a long one.
        {
            std::mutex mutex;
            std::condition_variable release;
            bool released = false;
            std::atomic<int> idleCalls{0};
            VulkanPipelineCompiler compiler(1);
            compiler.SetIdleCallback([&] { ++idleCalls; });
            const auto slow = compiler.Submit([&](VkPipeline &pipeline) {
                std::unique_lock lock(mutex);
                release.wait(lock, [&] { return released; });
                pipeline = FakePipeline(2);
                return VK_SUCCESS;
            });
            const auto callerThread = std::this_thread::get_id();
            std::thread::id compiledOn;
            const auto quick = compiler.Submit([&](VkPipeline &pipeline) {
                compiledOn = std::this_thread::get_id();
                pipeline = FakePipeline(3);
                return VK_SUCCESS;
            });
            const auto failing = compiler.Submit([](VkPipeline &) { return VK_ERROR_OUT_OF_HOST_MEMORY; });
            Require(quick->Resolve() == FakePipeline(3) && compiledOn == callerThread, "A queued compile runs on its resolver");
            VkResult result = VK_SUCCESS;
            Require(!failing->Resolve(&result) && result == VK_ERROR_OUT_OF_HOST_MEMORY, "A failed compile reports its result");
            Require(!slow->IsDone(), "The long compile is still running");
            {
                std::lock_guard lock(mutex);
                released = true;
            }
            release.notify_all();
            Require(slow->Resolve() == FakePipeline(2), "Resolving waits for a running compile");
            for (int wait = 0; wait < 200 && idleCalls == 0; ++wait)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            Require(idleCalls >= 1, "The compiler reports when it goes idle");
        }
        // The idle callback (persisting the cache) never runs on a frame's thread, even when that thread compiled last.
        {
            VulkanPipelineCompiler compiler(1);
            std::mutex mutex;
            std::optional<std::thread::id> idleOn;
            compiler.SetIdleCallback([&] { std::lock_guard lock(mutex); idleOn = std::this_thread::get_id(); });
            const auto job = compiler.Submit([](VkPipeline &pipeline) { pipeline = FakePipeline(4); return VK_SUCCESS; },
                                             "resolved here", VulkanPipelineCompiler::Start::OnFirstUse);
            Require(job->Resolve() == FakePipeline(4), "The resolver compiles its pipeline");
            bool called = false;
            for (int wait = 0; wait < 200 && !called; ++wait)
            {
                { std::lock_guard lock(mutex); called = idleOn.has_value(); }
                if (!called) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::lock_guard lock(mutex);
            Require(idleOn && *idleOn != std::this_thread::get_id(), "A worker, not the resolver, persists after the last compile");
        }
        // On first use: no worker starts it; the first resolver compiles it on its own thread.
        {
            VulkanPipelineCompiler compiler(2);
            std::atomic<int> runs{0};
            std::thread::id compiledOn;
            const auto job = compiler.Submit([&](VkPipeline &pipeline) {
                ++runs;
                compiledOn = std::this_thread::get_id();
                pipeline = FakePipeline(5);
                return VK_SUCCESS;
            }, "on first use", VulkanPipelineCompiler::Start::OnFirstUse);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            Require(runs == 0 && !job->IsDone(), "An on-first-use compile waits for its first resolve");
            Require(job->Resolve() == FakePipeline(5) && runs == 1 && compiledOn == std::this_thread::get_id(),
                    "The first resolve compiles an on-first-use pipeline on its thread");
            Require(job->Abandon() == FakePipeline(5), "Abandoning a compiled pipeline hands it over for destruction");
        }
        // Abandoning a compile that never started: it never runs, and what it owns is released.
        {
            VulkanPipelineCompiler compiler(1);
            std::atomic<int> runs{0};
            auto owned = std::make_shared<int>(0);
            std::weak_ptr<int> watch = owned;
            const auto job = compiler.Submit([&runs, owned = std::move(owned)](VkPipeline &pipeline) {
                ++runs;
                pipeline = FakePipeline(6);
                return VK_SUCCESS;
            }, "never used", VulkanPipelineCompiler::Start::OnFirstUse);
            Require(job->Abandon() == VK_NULL_HANDLE && job->IsDone(), "An abandoned compile has no pipeline");
            Require(runs == 0 && watch.expired(), "An abandoned compile never runs and releases what it owned");
            Require(job->Resolve() == VK_NULL_HANDLE && runs == 0, "Resolving an abandoned compile does not run it");
        }
        // Destruction finishes queued compiles.
        {
            std::atomic<int> compiled{0};
            {
                VulkanPipelineCompiler compiler(2);
                for (int i = 0; i < 16; ++i)
                    (void)compiler.Submit([&](VkPipeline &pipeline) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        ++compiled;
                        pipeline = FakePipeline(4);
                        return VK_SUCCESS;
                    });
            }
            Require(compiled == 16, "Every submitted compile runs before the compiler is gone");
        }
    }

    void PipelineCacheFiles(const Scratch &scratch)
    {
        using render::rhi::vulkan::VulkanPipelineCacheFile;
        const auto directory = scratch.root / "PipelineCache";
        std::filesystem::create_directories(directory);
        const auto cache = directory / "Game.vkpipelines";
        Require(VulkanPipelineCacheFile::ReadFile(cache, 1024).empty(), "A missing cache file reads empty");

        WriteFile(cache, "pipeline data");
        const auto data = VulkanPipelineCacheFile::ReadFile(cache, 1024);
        Require(std::string(data.begin(), data.end()) == "pipeline data", "A cache file within the limit is read whole");

        // Save copies: one left by a process that stopped mid-save, one another instance is writing now.
        const auto stale = directory / "Game.vkpipelines.100.tmp";
        const auto fresh = directory / "Game.vkpipelines.200.tmp";
        const auto otherGame = directory / "Other.vkpipelines.100.tmp";
        WriteFile(stale, "old");
        WriteFile(fresh, "new");
        WriteFile(otherGame, "old");
        const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
        std::filesystem::last_write_time(stale, old);
        std::filesystem::last_write_time(otherGame, old);
        (void)VulkanPipelineCacheFile::ReadFile(cache, 1024, std::chrono::minutes(10));
        Require(!std::filesystem::exists(stale), "An abandoned save copy is deleted");
        Require(std::filesystem::exists(fresh), "A save in progress is kept");
        Require(std::filesystem::exists(otherGame), "Another executable's save copies are left alone");

        Require(VulkanPipelineCacheFile::ReadFile(cache, 4).empty() && !std::filesystem::exists(cache),
                "A cache file past the limit is discarded");
        Require(VulkanPipelineCacheFile::MaxBytes() >= (std::uintmax_t(1) << 20), "The default limit holds a real cache");
    }
}

int main()
try
{
    Scratch scratch;
    Profile(scratch);
    FileChecks(scratch);
    PipelineCompiles();
    PipelineCacheFiles(scratch);
    std::cout << "Load time tests passed\n";
    return 0;
}
catch (const std::exception &error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
