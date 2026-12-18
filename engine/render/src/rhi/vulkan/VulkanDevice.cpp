#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/CrashReporter.h"
#include "PlutoGE/render/rhi/vulkan/VulkanDevice.h"
#include "../HandleRegistry.h"
#include "../NormalMipmaps.h"
#include "../TextureUpdates.h"
#include "VulkanPipelines.h"
#include "SurfaceFormatSelection.h"
#include "PlutoGE/render/rhi/FormatInfo.h"

#include <volk.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
#include <glm/gtc/packing.hpp>

#if PLUTO_HAS_FSR2
#include <ffx_fsr2.h>
#include <ffx_fsr2_vk.h>
#endif

#if PLUTO_HAS_FSR3
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <SoftPub.h>
#include <wintrust.h>
#include <ffx_api.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>
#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")
#endif

#if PLUTO_HAS_STREAMLINE
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <sl.h>
#include <sl_dlss.h>
#include <sl_helpers_vk.h>
#include "StreamlineSecurity.h"
#endif

#include <GLFW/glfw3.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <span>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace PlutoGE::render::rhi::vulkan
{
    namespace
    {
        template <typename Callback>
        class ScopeExit
        {
        public:
            explicit ScopeExit(Callback callback) : m_callback(std::move(callback)) {}
            ScopeExit(const ScopeExit &) = delete;
            ~ScopeExit() { if (m_active) m_callback(); }
            void Dismiss() noexcept { m_active = false; }
        private:
            Callback m_callback;
            bool m_active = true;
        };

        void Check(VkResult result, const char *operation)
        {
            if (result != VK_SUCCESS)
                throw std::runtime_error(std::string(operation) + " failed (VkResult " + std::to_string(result) + ")");
        }

        VkFormat ToVkFormat(Format format)
        {
            switch (format)
            {
            case Format::R8G8B8A8Unorm:
                return VK_FORMAT_R8G8B8A8_UNORM;
            case Format::R8G8B8A8Srgb:
                return VK_FORMAT_R8G8B8A8_SRGB;
            case Format::R16G16B16A16Float:
                return VK_FORMAT_R16G16B16A16_SFLOAT;
            case Format::R32Float:
                return VK_FORMAT_R32_SFLOAT;
            case Format::D32Float:
                return VK_FORMAT_D32_SFLOAT;
            case Format::R32Uint:
                return VK_FORMAT_R32_UINT;
            case Format::R32G32Float:
                return VK_FORMAT_R32G32_SFLOAT;
            case Format::R16G16Float:
                return VK_FORMAT_R16G16_SFLOAT;
            case Format::R32G32B32Float:
                return VK_FORMAT_R32G32B32_SFLOAT;
            case Format::R32G32B32A32Float:
                return VK_FORMAT_R32G32B32A32_SFLOAT;
            case Format::BC1RgbaUnorm:
                return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
            case Format::BC1RgbaSrgb:
                return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
            case Format::BC3RgbaUnorm:
                return VK_FORMAT_BC3_UNORM_BLOCK;
            case Format::BC3RgbaSrgb:
                return VK_FORMAT_BC3_SRGB_BLOCK;
            case Format::BC4RUnorm:
                return VK_FORMAT_BC4_UNORM_BLOCK;
            case Format::BC5RgUnorm:
                return VK_FORMAT_BC5_UNORM_BLOCK;
            case Format::BC7RgbaUnorm:
                return VK_FORMAT_BC7_UNORM_BLOCK;
            case Format::BC7RgbaSrgb:
                return VK_FORMAT_BC7_SRGB_BLOCK;
            default:
                throw std::invalid_argument("Unsupported Vulkan RHI format");
            }
        }

        std::size_t BytesPerPixel(Format format)
        {
            switch (format)
            {
            case Format::R8G8B8A8Unorm:
            case Format::R8G8B8A8Srgb:
            case Format::R32Float:
            case Format::R32Uint:
            case Format::R16G16Float:
                return 4;
            case Format::R32G32Float:
                return 8;
            case Format::R16G16B16A16Float:
                return 8;
            case Format::R32G32B32Float:
                return 12;
            case Format::R32G32B32A32Float:
                return 16;
            default:
                throw std::invalid_argument("Unsupported Vulkan readback format");
            }
        }

        std::vector<std::byte> ConvertToRgba8(const void *source, std::size_t pixelCount, Format format)
        {
            const auto *bytes = static_cast<const std::byte *>(source);
            if (format == Format::R8G8B8A8Unorm || format == Format::R8G8B8A8Srgb)
                return {bytes, bytes + pixelCount * 4};

            std::vector<std::byte> result(pixelCount * 4);
            const auto encode = [](float value)
            {
                return static_cast<std::byte>(static_cast<std::uint8_t>(
                    std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)));
            };
            const std::size_t channelCount = format == Format::R32Float || format == Format::R32Uint ? 1
                                             : format == Format::R32G32Float || format == Format::R16G16Float ? 2
                                                                                                       : format == Format::R32G32B32Float ? 3
                                                                                                                                          : 4;
            for (std::size_t pixel = 0; pixel < pixelCount; ++pixel)
            {
                if (format == Format::R32Uint)
                {
                    const auto value = reinterpret_cast<const std::uint32_t *>(source)[pixel];
                    result[pixel * 4] = static_cast<std::byte>(static_cast<std::uint8_t>(std::min(value, 255u)));
                }
                else if (format == Format::R16G16B16A16Float || format == Format::R16G16Float)
                {
                    const auto *values = reinterpret_cast<const std::uint16_t *>(source) + pixel * channelCount;
                    for (std::size_t channel = 0; channel < channelCount; ++channel)
                        result[pixel * 4 + channel] = encode(glm::unpackHalf1x16(values[channel]));
                }
                else
                {
                    const auto *values = static_cast<const float *>(source) + pixel * channelCount;
                    for (std::size_t channel = 0; channel < channelCount; ++channel)
                        result[pixel * 4 + channel] = encode(values[channel]);
                }
                if (channelCount == 1)
                    result[pixel * 4 + 1] = result[pixel * 4 + 2] = result[pixel * 4];
                result[pixel * 4 + 3] = static_cast<std::byte>(255);
            }
            return result;
        }

        VkCompareOp ToVkCompare(CompareOperation operation)
        {
            switch (operation)
            {
            case CompareOperation::Never:
                return VK_COMPARE_OP_NEVER;
            case CompareOperation::Less:
                return VK_COMPARE_OP_LESS;
            case CompareOperation::Equal:
                return VK_COMPARE_OP_EQUAL;
            case CompareOperation::LessOrEqual:
                return VK_COMPARE_OP_LESS_OR_EQUAL;
            case CompareOperation::Greater:
                return VK_COMPARE_OP_GREATER;
            case CompareOperation::NotEqual:
                return VK_COMPARE_OP_NOT_EQUAL;
            case CompareOperation::GreaterOrEqual:
                return VK_COMPARE_OP_GREATER_OR_EQUAL;
            case CompareOperation::Always:
                return VK_COMPARE_OP_ALWAYS;
            }
            return VK_COMPARE_OP_ALWAYS;
        }

        VkBufferUsageFlags BufferUsageFlags(BufferUsage usage)
        {
            switch (usage)
            {
            case BufferUsage::Vertex:
                return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            case BufferUsage::Index:
                return VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
            case BufferUsage::Storage:
                return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
            case BufferUsage::VertexStorage:
                return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            case BufferUsage::Uniform:
                return VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            }
            return 0;
        }

        float SrgbToLinear(std::uint8_t value)
        {
            const float encoded = static_cast<float>(value) / 255.0f;
            return encoded <= 0.04045f ? encoded / 12.92f
                                       : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
        }

        std::byte LinearToSrgb(float value)
        {
            const float linear = std::clamp(value, 0.0f, 1.0f);
            const float encoded = linear <= 0.0031308f ? linear * 12.92f
                                                       : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
            return static_cast<std::byte>(static_cast<std::uint8_t>(std::lround(encoded * 255.0f)));
        }

        struct BufferResource
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = VK_NULL_HANDLE;
            std::vector<std::byte> uniformData;
            bool immutable = false;
            // Immutable uniforms live in the persistent region from creation; others move there while they stop
            // changing (see EnsureUniformResident). Read and written atomically: parallel recorders bind concurrently.
            VkDeviceSize persistentOffset = VK_WHOLE_SIZE;
            // The uniform frame of the last update, for promotion.
            std::uint64_t lastUniformWrite = 0;
            std::array<VkDeviceSize, 3> uniformOffsets{VK_WHOLE_SIZE, VK_WHOLE_SIZE, VK_WHOLE_SIZE};
            std::array<std::uint64_t, 3> uniformEpochs{};
            std::size_t size = 0;
            BufferUsage usage{};
            // For uniform buffers: what made them, for the arena exhaustion report.
            std::string debugName;
        };

        // Top-level instance inputs are rewritten each frame into one of this many regions: the frames in flight.
        constexpr std::size_t AccelerationInstanceFrames = 3;

        // A buffer with a device address: acceleration structure storage, build scratch and instance inputs.
        struct AddressedBuffer
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = VK_NULL_HANDLE;
            VkDeviceAddress address = 0;
            void *mapped = nullptr;
            VkDeviceSize size = 0;
        };

        struct AccelerationStructureResource
        {
            VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
            AddressedBuffer storage;
            AddressedBuffer scratch;
            // Top level: AccelerationInstanceFrames regions of maxInstances instances, one written per frame, so a rebuild never
            // overwrites inputs a frame in flight still builds from.
            AddressedBuffer instances;
            bool topLevel = false;
            std::uint32_t maxInstances = 0;
            // Bottom level: the structure's device address, which top-level instances reference. Fixed at creation,
            // so it is queried once rather than per instance of every top-level build.
            VkDeviceAddress address = 0;
            std::vector<AccelerationStructureGeometry> geometries; // bottom level
            std::string debugName;
        };

        struct TextureResource
        {
            VkImage image = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            std::vector<VkImageView> storageViews;
            VmaAllocation allocation = VK_NULL_HANDLE;
            TextureDescriptor descriptor;
            VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
            // Stages that may have accessed the image since its last barrier: the source scope of its next
            // transition. All commands while unknown.
            VkPipelineStageFlags accessStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            // Bindless table slots that sample the image. Their reads are not bind-tracked, so its transitions
            // order against all earlier work and make it readable to every shader stage.
            std::uint32_t bindlessReferences = 0;
            std::uint32_t mipLevels = 1;
            std::uint32_t arrayLayers = 1;
        };

        // Bindless table size when the device allows it.
        constexpr std::uint32_t MaxBindlessTextures = 16384;

        // Shader stages that can read or write a bound texture. Bindings outlive pipeline switches, so a binding
        // made under one pipeline may be used by a graphics or compute pipeline bound later.
        constexpr VkPipelineStageFlags ShaderStages =
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

        struct SamplerResource
        {
            VkSampler sampler = VK_NULL_HANDLE;
        };

        struct PipelineResource
        {
            // Set once compiled: pipelines compile in the background (VulkanPipelineCompiler), so use Compiled or
            // ResolvePipeline rather than reading this directly.
            VkPipeline pipeline = VK_NULL_HANDLE;
            std::shared_ptr<VulkanPipelineCompiler::Job> compile;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            std::vector<VkDescriptorSetLayout> setLayouts;
            // Sets allocated per draw from bound resources; setLayouts may append the bindless set after them.
            std::size_t descriptorSetCount = 0;
            bool bindlessTextures = false;
            std::vector<bool> populatedSets;
            std::vector<std::vector<GraphicsPipelineDescriptor::ResourceBinding>> bindingsBySet;
            std::vector<std::vector<std::uint32_t>> dynamicUniformSlotsBySet;
            GraphicsPipelineDescriptor descriptor;
            std::vector<GraphicsPipelineDescriptor::ResourceBinding> resourceBindings;
            bool compute = false;
        };

        // The driver pipeline, once its compile has finished (waiting for it, or compiling it here); VK_NULL_HANDLE
        // when it failed.
        VkPipeline CompiledPipeline(const PipelineResource &resource) noexcept
        {
            return resource.compile ? resource.compile->Resolve() : resource.pipeline;
        }

        // The driver pipeline to destroy with its resource: a compile that has not started is abandoned, not run.
        VkPipeline PipelineToDestroy(const PipelineResource &resource) noexcept
        {
            return resource.compile ? resource.compile->Abandon() : resource.pipeline;
        }

        // The pipeline to bind. Throws when its compile failed, as creating it did before compiles were deferred.
        VkPipeline ResolvePipeline(const PipelineResource &resource)
        {
            if (!resource.compile)
                return resource.pipeline;
            std::optional<core::CpuScope> wait;
            if (!resource.compile->IsDone() && core::CpuTrace::current)
                wait.emplace("Pipeline compile wait: " + resource.descriptor.debugName, core::CpuCategory::Wait);
            VkResult result = VK_SUCCESS;
            if (const auto pipeline = resource.compile->Resolve(&result))
                return pipeline;
            throw std::runtime_error(std::string(resource.compute ? "vkCreateComputePipelines" : "vkCreateGraphicsPipelines") +
                                     " failed for '" + resource.descriptor.debugName + "' (VkResult " + std::to_string(result) + ")");
        }

        // A set keeps its prepared descriptors across a pipeline switch only when
        // both pipelines map the same RHI slots onto it.
        bool SameSetBindings(const PipelineResource &a, const PipelineResource &b, std::size_t set)
        {
            if (set >= a.bindingsBySet.size() || set >= b.bindingsBySet.size())
                return false;
            return std::ranges::equal(a.bindingsBySet[set], b.bindingsBySet[set], [](const auto &left, const auto &right)
                                      { return left.slot == right.slot && left.binding == right.binding &&
                                               left.type == right.type && left.stages == right.stages; });
        }

        // Pipelines with identical binding declarations share their Vulkan layouts.
        // A shared VkPipelineLayout keeps bound descriptor sets valid across
        // pipeline switches, and shared set layouts let descriptor sets cached for
        // one pipeline serve every compatible pipeline.
        class VulkanLayoutCache
        {
        public:
            VkDescriptorSetLayout AcquireSetLayout(VkDevice device, const std::vector<VkDescriptorSetLayoutBinding> &bindings,
                                                   const char *label)
            {
                std::vector<std::uint64_t> key;
                key.reserve(bindings.size());
                for (const auto &binding : bindings)
                    key.push_back((static_cast<std::uint64_t>(binding.binding) << 32u) |
                                  (static_cast<std::uint64_t>(binding.descriptorType) << 24u) |
                                  (static_cast<std::uint64_t>(binding.descriptorCount) << 16u) |
                                  static_cast<std::uint64_t>(binding.stageFlags & 0xffffu));
                std::ranges::sort(key);
                std::lock_guard lock(m_mutex);
                auto [entry, inserted] = m_setLayouts.try_emplace(std::move(key));
                if (inserted)
                {
                    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
                    info.bindingCount = static_cast<std::uint32_t>(bindings.size());
                    info.pBindings = bindings.data();
                    if (const VkResult result = vkCreateDescriptorSetLayout(device, &info, nullptr, &entry->second.handle);
                        result != VK_SUCCESS)
                    {
                        m_setLayouts.erase(entry);
                        throw std::runtime_error(std::string(label) + " failed (VkResult " + std::to_string(result) + ")");
                    }
                    m_setLayoutKeys.emplace(entry->second.handle, entry);
                }
                ++entry->second.references;
                return entry->second.handle;
            }

            VkPipelineLayout AcquirePipelineLayout(VkDevice device, const std::vector<VkDescriptorSetLayout> &setLayouts,
                                                   const char *label)
            {
                std::lock_guard lock(m_mutex);
                auto [entry, inserted] = m_pipelineLayouts.try_emplace(setLayouts);
                if (inserted)
                {
                    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
                    info.setLayoutCount = static_cast<std::uint32_t>(setLayouts.size());
                    info.pSetLayouts = setLayouts.data();
                    if (const VkResult result = vkCreatePipelineLayout(device, &info, nullptr, &entry->second.handle);
                        result != VK_SUCCESS)
                    {
                        m_pipelineLayouts.erase(entry);
                        throw std::runtime_error(std::string(label) + " failed (VkResult " + std::to_string(result) + ")");
                    }
                }
                ++entry->second.references;
                return entry->second.handle;
            }

            // Releases one pipeline's references; layouts are destroyed with their last user.
            void Release(VkDevice device, PipelineResource &resource)
            {
                std::lock_guard lock(m_mutex);
                if (resource.layout)
                    if (const auto entry = m_pipelineLayouts.find(resource.setLayouts);
                        entry != m_pipelineLayouts.end() && entry->second.handle == resource.layout &&
                        --entry->second.references == 0)
                    {
                        vkDestroyPipelineLayout(device, entry->second.handle, nullptr);
                        m_pipelineLayouts.erase(entry);
                    }
                for (const auto layout : resource.setLayouts)
                    if (const auto key = m_setLayoutKeys.find(layout);
                        key != m_setLayoutKeys.end() && --key->second->second.references == 0)
                    {
                        vkDestroyDescriptorSetLayout(device, layout, nullptr);
                        m_setLayouts.erase(key->second);
                        m_setLayoutKeys.erase(key);
                    }
                resource.layout = VK_NULL_HANDLE;
                resource.setLayouts.clear();
            }

        private:
            template <typename VkHandle>
            struct Entry
            {
                VkHandle handle = VK_NULL_HANDLE;
                std::uint32_t references = 0;
            };
            using SetLayoutMap = std::map<std::vector<std::uint64_t>, Entry<VkDescriptorSetLayout>>;
            std::mutex m_mutex;
            SetLayoutMap m_setLayouts;
            std::unordered_map<VkDescriptorSetLayout, SetLayoutMap::iterator> m_setLayoutKeys;
            std::map<std::vector<VkDescriptorSetLayout>, Entry<VkPipelineLayout>> m_pipelineLayouts;
        };

#if PLUTO_HAS_STREAMLINE
        class StreamlineVulkan
        {
        public:
            StreamlineVulkan()
            {
                // Explicit diagnostic opt-out; normal startup and DLSS support
                // remain unchanged. No vendor module is loaded in this mode.
                if (const char *disabled = std::getenv("PLUTOGE_DISABLE_STREAMLINE");
                    disabled && std::string_view(disabled) == "1")
                {
                    m_reason = "Streamline disabled by PLUTOGE_DISABLE_STREAMLINE";
                    return;
                }
                wchar_t executable[MAX_PATH]{};
                const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
                if (length == 0 || length == MAX_PATH)
                {
                    m_reason = "Unable to resolve the executable directory";
                    return;
                }
                std::filesystem::path pluginDirectory(executable);
                pluginDirectory = pluginDirectory.parent_path();
                const auto interposerPath = pluginDirectory / L"sl.interposer.dll";
                if (!sl::security::verifyEmbeddedSignature(interposerPath.c_str()))
                {
                    m_reason = "sl.interposer.dll failed NVIDIA signature verification";
                    return;
                }
                m_module = LoadLibraryW(interposerPath.c_str());
                if (!m_module)
                {
                    m_reason = "sl.interposer.dll was not found beside the executable";
                    return;
                }
                if (!LoadFunctions())
                {
                    m_reason = "The Streamline interposer does not export the required API";
                    return;
                }

                const sl::Feature features[]{sl::kFeatureDLSS};
                const wchar_t *pluginPath = pluginDirectory.c_str();
                sl::Preferences preferences{};
                preferences.featuresToLoad = features;
                preferences.numFeaturesToLoad = 1;
                preferences.pathsToPlugins = &pluginPath;
                preferences.numPathsToPlugins = 1;
                preferences.projectId = PLUTO_STREAMLINE_PROJECT_ID;
                preferences.engine = sl::EngineType::eCustom;
                preferences.engineVersion = "0.1.0";
                preferences.renderAPI = sl::RenderAPI::eVulkan;
                // Use only the SDK modules staged by this build. Preferences
                // default to OTA downloads, which makes the runtime layout
                // non-deterministic and can introduce modules that were not
                // selected (for example the Vulkan Reflex dependency).
                preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking |
                                    sl::PreferenceFlags::eUseManualHooking |
                                    sl::PreferenceFlags::eUseFrameBasedResourceTagging;
                const auto result = m_init(preferences, sl::kSDKVersion);
                if (result != sl::Result::eOk)
                {
                    m_reason = "Streamline initialization failed (result " +
                               std::to_string(static_cast<int>(result)) + ")";
                    return;
                }
                m_initialized = true;
                if (m_getRequirements(sl::kFeatureDLSS, m_requirements) != sl::Result::eOk ||
                    !(m_requirements.flags & sl::FeatureRequirementFlags::eVulkanSupported))
                {
                    m_reason = "The installed Streamline DLSS plugin does not support Vulkan";
                    return;
                }
                m_requirementsAvailable = true;
            }

            [[nodiscard]] PFN_vkGetInstanceProcAddr GetInstanceProcAddrProxy() const noexcept
            {
                return m_initialized && m_module
                           ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                                 GetProcAddress(m_module, "vkGetInstanceProcAddr"))
                           : nullptr;
            }

            ~StreamlineVulkan()
            {
                Shutdown();
                if (m_module)
                    FreeLibrary(m_module);
            }

            void Shutdown()
            {
                if (m_initialized)
                {
                    if (m_deviceConfigured && m_freeResources)
                        for (const auto viewportId : m_viewports)
                            m_freeResources(sl::kFeatureDLSS, sl::ViewportHandle(viewportId));
                    m_viewports.clear();
                    m_shutdown();
                    m_initialized = false;
                    m_deviceConfigured = false;
                    m_supported = false;
                }
            }

            [[nodiscard]] std::vector<const char *> InstanceExtensions() const
            {
                if (!m_requirementsAvailable)
                    return {};
                return {m_requirements.vkInstanceExtensions,
                        m_requirements.vkInstanceExtensions + m_requirements.vkNumInstanceExtensions};
            }

            [[nodiscard]] std::vector<const char *> DeviceExtensions() const
            {
                if (!m_requirementsAvailable)
                    return {};
                return {m_requirements.vkDeviceExtensions,
                        m_requirements.vkDeviceExtensions + m_requirements.vkNumDeviceExtensions};
            }

            [[nodiscard]] bool SupportsAdapter(VkPhysicalDevice physicalDevice) const
            {
                if (!m_requirementsAvailable)
                    return false;
                sl::AdapterInfo adapter{};
                adapter.vkPhysicalDevice = physicalDevice;
                if (m_isSupported(sl::kFeatureDLSS, adapter) != sl::Result::eOk)
                    return false;
                // Vendor support checks can succeed in remote sessions even
                // when the exposed Vulkan adapter lacks a plugin extension.
                std::uint32_t count = 0;
                if (vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr) != VK_SUCCESS)
                    return false;
                std::vector<VkExtensionProperties> available(count);
                if (vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, available.data()) != VK_SUCCESS)
                    return false;
                available.resize(count);
                for (const auto *required : DeviceExtensions())
                    if (std::ranges::none_of(available, [required](const auto &extension)
                                             { return std::strcmp(extension.extensionName, required) == 0; }))
                    {
                        std::clog << "DLSS disabled: Vulkan adapter is missing " << required << std::endl;
                        return false;
                    }
                return true;
            }

            bool ConfigureDevice(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
                                 std::uint32_t graphicsQueueFamily)
            {
                static_cast<void>(instance);
                static_cast<void>(device);
                static_cast<void>(graphicsQueueFamily);
                if (!SupportsAdapter(physicalDevice))
                {
                    m_reason = "DLSS is not supported by the selected Vulkan adapter or driver";
                    return false;
                }
                // Vulkan was created through the Streamline interposer proxy
                // loaded by volkInitializeCustom. The proxy has already
                // registered the instance, device, and queues. NVIDIA requires
                // slSetVulkanInfo only when vkCreateInstance/vkCreateDevice are
                // *not* routed through those proxies; mixing both paths is an
                // invalid integration and leaves feature functions unavailable.
                if (!LoadFeatureFunctions())
                {
                    m_reason = "The DLSS plugin functions could not be loaded";
                    return false;
                }
                m_deviceConfigured = true;
                m_supported = true;
                m_reason.clear();
                return true;
            }

            [[nodiscard]] TemporalUpscalerSupport Support() const
            {
                return {m_supported, m_supported ? std::string{} : m_reason};
            }

            [[nodiscard]] const std::string &EvaluationFailureReason() const noexcept
            {
                return m_evaluationFailureReason;
            }

            [[nodiscard]] bool HasViewport(std::uint64_t contextId) const
            {
                return m_viewports.contains(static_cast<std::uint32_t>(contextId));
            }

            void ReleaseViewport(std::uint64_t contextId)
            {
                const auto viewportId = static_cast<std::uint32_t>(contextId);
                if (m_viewports.erase(viewportId) != 0 && m_freeResources)
                    m_freeResources(sl::kFeatureDLSS, sl::ViewportHandle(viewportId));
            }

            [[nodiscard]] const sl::FeatureRequirements *Requirements() const noexcept
            {
                return m_requirementsAvailable ? &m_requirements : nullptr;
            }

            [[nodiscard]] Extent2D OptimalSize(const TemporalUpscalerOptions &options,
                                               Extent2D outputSize) const
            {
                if (!m_supported || outputSize.width == 0 || outputSize.height == 0)
                    return outputSize;
                sl::DLSSOptions native = MakeOptions(options, outputSize);
                sl::DLSSOptimalSettings settings{};
                return m_getOptimalSettings(native, settings) == sl::Result::eOk &&
                               settings.optimalRenderWidth != 0 && settings.optimalRenderHeight != 0
                           ? Extent2D{settings.optimalRenderWidth, settings.optimalRenderHeight}
                           : outputSize;
            }

            bool Evaluate(const TemporalUpscalerOptions &options, const TemporalUpscalerFrame &frame,
                          VkCommandBuffer commandBuffer, const std::array<TextureResource *, 4> &textures)
            {
                if (!m_supported)
                    return false;
                if (!commandBuffer)
                {
                    m_evaluationFailureReason = "DLSS evaluation has no active Vulkan command buffer";
                    return false;
                }
                if (std::ranges::any_of(textures, [](auto *value) { return !value; }))
                {
                    m_evaluationFailureReason = "DLSS evaluation is missing a required render resource";
                    return false;
                }
                sl::FrameToken *token = nullptr;
                const std::uint32_t frameIndex = static_cast<std::uint32_t>(frame.frameIndex);
                const auto tokenResult = m_getFrameToken(token, &frameIndex);
                if (tokenResult != sl::Result::eOk || !token)
                {
                    SetEvaluationFailure("slGetNewFrameToken", tokenResult);
                    return false;
                }

                const auto viewportId = static_cast<std::uint32_t>(frame.contextId);
                const sl::ViewportHandle viewport(viewportId);
                auto nativeOptions = MakeOptions(options, frame.outputSize);
                nativeOptions.preExposure = frame.preExposure;
                const auto optionsResult = m_setOptions(viewport, nativeOptions);
                if (optionsResult != sl::Result::eOk)
                {
                    SetEvaluationFailure("slDLSSSetOptions", optionsResult);
                    return false;
                }
                m_viewports.insert(viewportId);

                sl::Constants constants{};
                CopyMatrix(frame.cameraViewToClip, constants.cameraViewToClip);
                CopyMatrix(frame.clipToCameraView, constants.clipToCameraView);
                CopyMatrix(frame.clipToPreviousClip, constants.clipToPrevClip);
                CopyMatrix(frame.previousClipToClip, constants.prevClipToClip);
                constants.clipToLensClip = IdentityMatrix();
                constants.jitterOffset = {frame.jitterPixels[0], frame.jitterPixels[1]};
                // BasicLit stores current-minus-previous motion in Y-up UV
                // units. DLSS needs previous-minus-current in Y-down texture
                // space, just like FSR2, but normalized rather than in pixels.
                constants.mvecScale = {-frame.motionVectorScale[0], frame.motionVectorScale[1]};
                constants.cameraPinholeOffset = {0.0f, 0.0f};
                constants.cameraPos = MakeFloat3(frame.cameraPosition);
                constants.cameraUp = MakeFloat3(frame.cameraUp);
                constants.cameraRight = MakeFloat3(frame.cameraRight);
                constants.cameraFwd = MakeFloat3(frame.cameraForward);
                constants.cameraNear = frame.cameraNear;
                constants.cameraFar = frame.cameraFar;
                constants.cameraFOV = frame.cameraVerticalFovRadians;
                constants.cameraAspectRatio = frame.cameraAspectRatio;
                constants.orthographicProjection = frame.orthographicProjection ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                constants.depthInverted = frame.depthInverted ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                constants.cameraMotionIncluded = frame.motionVectorsIncludeCamera ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                constants.motionVectors3D = sl::Boolean::eFalse;
                constants.reset = frame.resetHistory ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                constants.motionVectorsJittered = frame.motionVectorsJittered ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                const auto constantsResult = m_setConstants(constants, *token, viewport);
                if (constantsResult != sl::Result::eOk)
                {
                    SetEvaluationFailure("slSetConstants", constantsResult);
                    return false;
                }

                std::array<sl::Resource, 4> resources{
                    MakeResource(*textures[0]), MakeResource(*textures[1]),
                    MakeResource(*textures[2]), MakeResource(*textures[3])};
                const sl::Extent renderExtent{0, 0, frame.renderSize.width, frame.renderSize.height};
                const sl::Extent outputExtent{0, 0, frame.outputSize.width, frame.outputSize.height};
                std::array<sl::ResourceTag, 4> tags{
                    sl::ResourceTag(&resources[0], sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent),
                    sl::ResourceTag(&resources[1], sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent),
                    sl::ResourceTag(&resources[2], sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent),
                    sl::ResourceTag(&resources[3], sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &outputExtent)};
                auto *nativeCommandBuffer = reinterpret_cast<sl::CommandBuffer *>(commandBuffer);
                const auto tagsResult = m_setTags(*token, viewport, tags.data(),
                                                  static_cast<std::uint32_t>(tags.size()), nativeCommandBuffer);
                if (tagsResult != sl::Result::eOk)
                {
                    SetEvaluationFailure("slSetTagForFrame", tagsResult);
                    return false;
                }
                const sl::BaseStructure *inputs[]{&viewport};
                const auto evaluateResult =
                    m_evaluate(sl::kFeatureDLSS, *token, inputs, 1, nativeCommandBuffer);
                if (evaluateResult != sl::Result::eOk)
                {
                    SetEvaluationFailure("slEvaluateFeature", evaluateResult);
                    return false;
                }
                m_evaluationFailureReason.clear();
                return true;
            }

        private:
            void SetEvaluationFailure(const char *operation, sl::Result result)
            {
                m_evaluationFailureReason = std::string(operation) + " failed (Streamline result " +
                                            std::to_string(static_cast<int>(result)) + ")";
            }

            template <typename T>
            bool Load(T *&function, const char *name)
            {
                function = reinterpret_cast<T *>(GetProcAddress(m_module, name));
                return function != nullptr;
            }

            bool LoadFunctions()
            {
                return Load(m_init, "slInit") && Load(m_shutdown, "slShutdown") &&
                       Load(m_isSupported, "slIsFeatureSupported") &&
                       Load(m_getRequirements, "slGetFeatureRequirements") &&
                       Load(m_getFrameToken, "slGetNewFrameToken") &&
                       Load(m_setTags, "slSetTagForFrame") && Load(m_setConstants, "slSetConstants") &&
                       Load(m_evaluate, "slEvaluateFeature") && Load(m_freeResources, "slFreeResources") &&
                       Load(m_getFeatureFunction, "slGetFeatureFunction");
            }

            bool LoadFeatureFunctions()
            {
                void *function = nullptr;
                if (m_getFeatureFunction(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", function) != sl::Result::eOk)
                    return false;
                m_getOptimalSettings = reinterpret_cast<PFun_slDLSSGetOptimalSettings *>(function);
                function = nullptr;
                if (m_getFeatureFunction(sl::kFeatureDLSS, "slDLSSSetOptions", function) != sl::Result::eOk)
                    return false;
                m_setOptions = reinterpret_cast<PFun_slDLSSSetOptions *>(function);
                return m_getOptimalSettings && m_setOptions;
            }

            static sl::DLSSOptions MakeOptions(const TemporalUpscalerOptions &options, Extent2D output)
            {
                sl::DLSSOptions result{};
                result.outputWidth = output.width;
                result.outputHeight = output.height;
                result.colorBuffersHDR = options.hdr ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                result.useAutoExposure = options.autoExposure ? sl::Boolean::eTrue : sl::Boolean::eFalse;
                switch (options.quality)
                {
                case UpscalerQuality::Performance: result.mode = sl::DLSSMode::eMaxPerformance; break;
                case UpscalerQuality::Balanced: result.mode = sl::DLSSMode::eBalanced; break;
                case UpscalerQuality::Quality: result.mode = sl::DLSSMode::eMaxQuality; break;
                case UpscalerQuality::UltraPerformance: result.mode = sl::DLSSMode::eUltraPerformance; break;
                case UpscalerQuality::Dlaa: result.mode = sl::DLSSMode::eDLAA; break;
                }
                return result;
            }

            static sl::Resource MakeResource(const TextureResource &texture)
            {
                sl::Resource result(sl::ResourceType::eTex2d, texture.image, nullptr, texture.view,
                                    static_cast<std::uint32_t>(texture.layout));
                result.width = texture.descriptor.width;
                result.height = texture.descriptor.height;
                result.nativeFormat = static_cast<std::uint32_t>(ToVkFormat(texture.descriptor.format));
                result.mipLevels = texture.mipLevels;
                result.arrayLayers = 1;
                result.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                               (texture.descriptor.sampled ? VK_IMAGE_USAGE_SAMPLED_BIT : 0) |
                               (texture.descriptor.storage ? VK_IMAGE_USAGE_STORAGE_BIT : 0) |
                               (texture.descriptor.usage == TextureUsage::ColorAttachment ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0) |
                               (texture.descriptor.usage == TextureUsage::DepthStencilAttachment ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0);
                return result;
            }

            static void CopyMatrix(const std::array<float, 16> &source, sl::float4x4 &destination)
            {
                for (std::size_t row = 0; row < 4; ++row)
                    destination.row[row] = {source[row * 4], source[row * 4 + 1],
                                            source[row * 4 + 2], source[row * 4 + 3]};
            }

            static sl::float4x4 IdentityMatrix()
            {
                sl::float4x4 result{};
                for (std::size_t row = 0; row < 4; ++row)
                    result.row[row] = {row == 0 ? 1.0f : 0.0f, row == 1 ? 1.0f : 0.0f,
                                       row == 2 ? 1.0f : 0.0f, row == 3 ? 1.0f : 0.0f};
                return result;
            }

            static sl::float3 MakeFloat3(const std::array<float, 3> &value)
            {
                return {value[0], value[1], value[2]};
            }

            HMODULE m_module = nullptr;
            bool m_initialized = false;
            bool m_requirementsAvailable = false;
            bool m_deviceConfigured = false;
            bool m_supported = false;
            std::string m_reason = "Streamline support was not initialized";
            std::string m_evaluationFailureReason;
            std::unordered_set<std::uint32_t> m_viewports;
            sl::FeatureRequirements m_requirements{};
            PFun_slInit *m_init = nullptr;
            PFun_slShutdown *m_shutdown = nullptr;
            PFun_slIsFeatureSupported *m_isSupported = nullptr;
            PFun_slGetFeatureRequirements *m_getRequirements = nullptr;
            PFun_slGetNewFrameToken *m_getFrameToken = nullptr;
            PFun_slSetTagForFrame *m_setTags = nullptr;
            PFun_slSetConstants *m_setConstants = nullptr;
            PFun_slEvaluateFeature *m_evaluate = nullptr;
            PFun_slFreeResources *m_freeResources = nullptr;
            PFun_slGetFeatureFunction *m_getFeatureFunction = nullptr;
            PFun_slDLSSGetOptimalSettings *m_getOptimalSettings = nullptr;
            PFun_slDLSSSetOptions *m_setOptions = nullptr;
        };
#endif

#if PLUTO_HAS_FSR2 || PLUTO_HAS_FSR3
        // AMD's per-axis render scale for each quality mode, shared by FSR 2 and FSR 3.1 (Native AA is 1.0).
        [[nodiscard]] Extent2D AmdQualityRenderSize(const TemporalUpscalerOptions &options, Extent2D output)
        {
            float scale = 1.0f;
            switch (options.quality)
            {
            case UpscalerQuality::Performance: scale = 0.5f; break;
            case UpscalerQuality::Balanced: scale = 1.0f / 1.7f; break;
            case UpscalerQuality::Quality: scale = 1.0f / 1.5f; break;
            case UpscalerQuality::UltraPerformance: scale = 1.0f / 3.0f; break;
            case UpscalerQuality::Dlaa: scale = 1.0f; break;
            }
            // Honor the selected quality ratio in docked viewports too.
            // A preview-size floor silently turns performance modes into
            // native-resolution reconstruction. Clamp only to a valid extent.
            return {std::max(1u, static_cast<std::uint32_t>(std::lround(output.width * scale))),
                    std::max(1u, static_cast<std::uint32_t>(std::lround(output.height * scale)))};
        }
#endif

#if PLUTO_HAS_FSR2
        class Fsr2Vulkan
        {
        public:
            Fsr2Vulkan(VkPhysicalDevice physicalDevice, VkDevice device)
                : m_physicalDevice(physicalDevice), m_device(device) {}

            ~Fsr2Vulkan() { Shutdown(); }

            void Shutdown(bool waitForDevice = true)
            {
                if (m_contextCreated)
                {
                    if (waitForDevice)
                        vkDeviceWaitIdle(m_device);
                    ffxFsr2ContextDestroy(&m_context);
                    m_contextCreated = false;
                }
                m_scratch.clear();
            }

            // FSR2 supports any render size up to the one its context was created for, so a context made for the
            // frame's maximum survives dynamic resolution changes below it.
            [[nodiscard]] static Extent2D MaximumRenderSize(const TemporalUpscalerFrame &frame)
            {
                return {(std::max)(frame.maxRenderSize.width, frame.renderSize.width),
                        (std::max)(frame.maxRenderSize.height, frame.renderSize.height)};
            }

            [[nodiscard]] bool RequiresRecreation(const TemporalUpscalerOptions &options,
                                                  const TemporalUpscalerFrame &frame) const
            {
                return m_contextCreated &&
                       (MaximumRenderSize(frame) != m_renderSize || frame.outputSize != m_outputSize ||
                        ContextFlags(options, frame) != m_flags);
            }

            [[nodiscard]] TemporalUpscalerSupport Support() const
            {
                return {!m_failed, m_failed ? m_reason : std::string{}};
            }

            [[nodiscard]] static Extent2D OptimalSize(const TemporalUpscalerOptions &options,
                                                      Extent2D output)
            {
                return AmdQualityRenderSize(options, output);
            }

            // reactiveInputs: opaque-only colour and the mask target, both or neither.
            bool Evaluate(const TemporalUpscalerOptions &options, const TemporalUpscalerFrame &frame,
                          VkCommandBuffer commandBuffer,
                          const std::array<TextureResource *, 4> &textures,
                          const std::array<TextureResource *, 2> &reactiveInputs)
            {
                if (!EnsureContext(options, frame) || !commandBuffer ||
                    std::ranges::any_of(textures, [](auto *texture) { return !texture; }))
                    return false;

                FfxFsr2DispatchDescription dispatch{};
                dispatch.commandList = ffxGetCommandListVK(commandBuffer);
                dispatch.color = Resource(*textures[0], L"FSR2 input color");
                dispatch.depth = Resource(*textures[1], L"FSR2 input depth");
                dispatch.motionVectors = Resource(*textures[2], L"FSR2 motion vectors");
                dispatch.output = Resource(*textures[3], L"FSR2 output", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
                dispatch.exposure = EmptyResource(L"FSR2 exposure");
                dispatch.reactive = EmptyResource(L"FSR2 reactive mask");
                if (reactiveInputs[0] && reactiveInputs[1])
                {
                    // AMD's recommended settings for translucent composition.
                    FfxFsr2GenerateReactiveDescription reactive{};
                    reactive.commandList = dispatch.commandList;
                    reactive.colorOpaqueOnly = Resource(*reactiveInputs[0], L"FSR2 opaque-only color");
                    reactive.colorPreUpscale = dispatch.color;
                    reactive.outReactive = Resource(*reactiveInputs[1], L"FSR2 reactive mask", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
                    reactive.renderSize = {frame.renderSize.width, frame.renderSize.height};
                    reactive.scale = 1.0f;
                    reactive.cutoffThreshold = 0.2f;
                    reactive.binaryValue = 0.9f;
                    reactive.flags = FFX_FSR2_AUTOREACTIVEFLAGS_APPLY_TONEMAP | FFX_FSR2_AUTOREACTIVEFLAGS_APPLY_THRESHOLD |
                                     FFX_FSR2_AUTOREACTIVEFLAGS_USE_COMPONENTS_MAX;
                    if (ffxFsr2ContextGenerateReactiveMask(&m_context, &reactive) == FFX_OK)
                        dispatch.reactive = reactive.outReactive;
                }
                dispatch.transparencyAndComposition = EmptyResource(L"FSR2 composition mask");
                dispatch.jitterOffset = {frame.jitterPixels[0], frame.jitterPixels[1]};
                // PlutoGE stores current-minus-previous motion in normalized UV
                // units. FSR2 expects previous-minus-current with Vulkan's Y
                // direction, expressed in render pixels.
                dispatch.motionVectorScale = {
                    -static_cast<float>(frame.renderSize.width) * frame.motionVectorScale[0],
                    static_cast<float>(frame.renderSize.height) * frame.motionVectorScale[1]};
                dispatch.renderSize = {frame.renderSize.width, frame.renderSize.height};
                // RCAS here runs on exposure-scaled linear HDR, where its range
                // limiter fails at bright/dark edges (checkered, ringing edges).
                // The renderer sharpens the output instead (UpscalerSharpening).
                dispatch.enableSharpening = false;
                const auto now = std::chrono::steady_clock::now();
                dispatch.frameTimeDelta = m_previousDispatch.time_since_epoch().count() == 0
                                              ? 16.67f
                                              : std::clamp(std::chrono::duration<float, std::milli>(
                                                                      now - m_previousDispatch).count(),
                                                           0.1f, 1000.0f);
                m_previousDispatch = now;
                dispatch.preExposure = std::max(frame.preExposure, 0.0001f);
                dispatch.reset = frame.resetHistory;
                dispatch.cameraNear = frame.depthInverted ? frame.cameraFar : frame.cameraNear;
                dispatch.cameraFar = frame.depthInverted ? frame.cameraNear : frame.cameraFar;
                dispatch.cameraFovAngleVertical = frame.cameraVerticalFovRadians;
                dispatch.orthographicViewWidth = frame.orthographicProjection ? frame.orthographicViewWidth : 0.0f;
                dispatch.orthographicViewHeight = frame.orthographicProjection ? frame.orthographicViewHeight : 0.0f;
                dispatch.viewSpaceToMetersFactor = 1.0f;

                if (ffxFsr2ContextDispatch(&m_context, &dispatch) == FFX_OK)
                    return true;
                Fail("AMD FSR2 dispatch failed; using the renderer fallback");
                return false;
            }

        private:
            bool EnsureContext(const TemporalUpscalerOptions &options,
                               const TemporalUpscalerFrame &frame)
            {
                const std::uint32_t flags = ContextFlags(options, frame);
                const auto maximumRenderSize = MaximumRenderSize(frame);
                if (m_contextCreated && maximumRenderSize == m_renderSize &&
                    frame.outputSize == m_outputSize && flags == m_flags)
                    return true;

                Shutdown();
                m_failed = false;
                m_reason.clear();
                m_renderSize = maximumRenderSize;
                m_outputSize = frame.outputSize;
                m_flags = flags;

                FfxFsr2ContextDescription description{};
                description.flags = flags;
                description.maxRenderSize = {maximumRenderSize.width, maximumRenderSize.height};
                description.displaySize = {frame.outputSize.width, frame.outputSize.height};
                description.device = ffxGetDeviceVK(m_device);
                const std::size_t scratchSize = ffxFsr2GetScratchMemorySizeVK(m_physicalDevice);
                if (scratchSize == 0)
                {
                    Fail("AMD FSR2 could not determine Vulkan backend memory requirements");
                    return false;
                }
                m_scratch.resize(scratchSize);
                if (ffxFsr2GetInterfaceVK(&description.callbacks, m_scratch.data(), m_scratch.size(),
                                          m_physicalDevice, vkGetDeviceProcAddr) != FFX_OK ||
                    ffxFsr2ContextCreate(&m_context, &description) != FFX_OK)
                {
                    Fail("AMD FSR2 context creation failed on the selected Vulkan adapter");
                    return false;
                }
                m_contextCreated = true;
                m_previousDispatch = {};
                return true;
            }

            FfxResource Resource(const TextureResource &texture, const wchar_t *name,
                                 FfxResourceStates state = FFX_RESOURCE_STATE_COMPUTE_READ)
            {
                return ffxGetTextureResourceVK(&m_context, texture.image, texture.view,
                                               texture.descriptor.width, texture.descriptor.height,
                                               ToVkFormat(texture.descriptor.format), name, state);
            }

            FfxResource EmptyResource(const wchar_t *name)
            {
                return ffxGetTextureResourceVK(&m_context, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                               1, 1, VK_FORMAT_UNDEFINED, name);
            }

            [[nodiscard]] static std::uint32_t ContextFlags(const TemporalUpscalerOptions &options,
                                                            const TemporalUpscalerFrame &frame)
            {
                return (options.hdr ? FFX_FSR2_ENABLE_HIGH_DYNAMIC_RANGE : 0u) |
                       (options.autoExposure ? FFX_FSR2_ENABLE_AUTO_EXPOSURE : 0u) |
                       (frame.depthInverted ? FFX_FSR2_ENABLE_DEPTH_INVERTED : 0u) |
                       (frame.motionVectorsJittered
                            ? FFX_FSR2_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION
                            : 0u);
            }

            void Fail(std::string reason)
            {
                m_failed = true;
                m_reason = std::move(reason);
            }

            VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
            VkDevice m_device = VK_NULL_HANDLE;
            FfxFsr2Context m_context{};
            std::vector<std::byte> m_scratch;
            Extent2D m_renderSize{};
            Extent2D m_outputSize{};
            std::uint32_t m_flags = 0;
            std::chrono::steady_clock::time_point m_previousDispatch{};
            bool m_contextCreated = false;
            bool m_failed = false;
            std::string m_reason;
        };
#endif

#if PLUTO_HAS_FSR3
        // Whether a file beside the executable carries a valid Authenticode signature from AMD. Revocation is not
        // checked, so verification never waits on the network.
        [[nodiscard]] bool HasAmdSignature(const std::filesystem::path &file)
        {
            WINTRUST_FILE_INFO fileInfo{sizeof(WINTRUST_FILE_INFO)};
            fileInfo.pcwszFilePath = file.c_str();
            GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
            WINTRUST_DATA data{};
            data.cbStruct = sizeof(data);
            data.dwUIChoice = WTD_UI_NONE;
            data.fdwRevocationChecks = WTD_REVOKE_NONE;
            data.dwUnionChoice = WTD_CHOICE_FILE;
            data.pFile = &fileInfo;
            data.dwStateAction = WTD_STATEACTION_VERIFY;
            data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
            bool amd = false;
            if (WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data) == ERROR_SUCCESS)
            {
                const auto *provider = WTHelperProvDataFromStateData(data.hWVTStateData);
                auto *signer = provider ? WTHelperGetProvSignerFromChain(const_cast<CRYPT_PROVIDER_DATA *>(provider), 0,
                                                                         FALSE, 0)
                                        : nullptr;
                const auto *certificate = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
                std::array<wchar_t, 256> name{};
                if (certificate && certificate->pCert &&
                    CertGetNameStringW(certificate->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name.data(),
                                       static_cast<DWORD>(name.size())) > 1)
                    amd = std::wstring_view(name.data()).starts_with(L"Advanced Micro Devices");
            }
            data.dwStateAction = WTD_STATEACTION_CLOSE;
            WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
            return amd;
        }

        // AMD's FidelityFX API: amd_fidelityfx_loader_vk.dll, which loads amd_fidelityfx_upscaler_vk.dll from the
        // same directory. Loaded once per device on first use of FSR 3.1. The upscaler module also provides FSR 2
        // and FSR 4; every context this device creates is pinned to the newest FSR 3.1 provider, so a driver
        // offering FSR 4 does not silently replace the technology the project chose.
        class FfxApiVulkan
        {
        public:
            FfxApiVulkan(VkPhysicalDevice physicalDevice, VkDevice device)
                : m_deviceContext{device, physicalDevice, vkGetDeviceProcAddr}
            {
                if (const char *disabled = std::getenv("PLUTOGE_DISABLE_FSR3");
                    disabled && std::string_view(disabled) == "1")
                {
                    m_reason = "FSR 3.1 disabled by PLUTOGE_DISABLE_FSR3";
                    return;
                }
                wchar_t executable[MAX_PATH]{};
                const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
                if (length == 0 || length == MAX_PATH)
                {
                    m_reason = "Unable to resolve the executable directory for the AMD FSR runtime";
                    return;
                }
                const auto directory = std::filesystem::path(executable).parent_path();
                const auto loaderPath = directory / L"amd_fidelityfx_loader_vk.dll";
                for (const auto &module : {loaderPath, directory / L"amd_fidelityfx_upscaler_vk.dll"})
                {
                    std::error_code error;
                    if (!std::filesystem::exists(module, error))
                    {
                        m_reason = module.filename().string() + " was not found beside the executable";
                        return;
                    }
                    if (!HasAmdSignature(module))
                    {
                        m_reason = module.filename().string() + " failed AMD signature verification";
                        return;
                    }
                }
                // Dependencies resolve from the loader's directory and System32 only, never the working directory.
                m_module = LoadLibraryExW(loaderPath.c_str(), nullptr,
                                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
                if (!m_module)
                {
                    m_reason = "amd_fidelityfx_loader_vk.dll could not be loaded";
                    return;
                }
                createContext = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(m_module, "ffxCreateContext"));
                destroyContext = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(m_module, "ffxDestroyContext"));
                configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(m_module, "ffxConfigure"));
                query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(m_module, "ffxQuery"));
                dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(m_module, "ffxDispatch"));
                if (!createContext || !destroyContext || !configure || !query || !dispatch)
                {
                    m_reason = "amd_fidelityfx_loader_vk.dll does not export the FidelityFX API";
                    return;
                }
                SelectVersion();
            }

            ~FfxApiVulkan()
            {
                if (m_module)
                    FreeLibrary(m_module);
            }

            FfxApiVulkan(const FfxApiVulkan &) = delete;
            FfxApiVulkan &operator=(const FfxApiVulkan &) = delete;

            [[nodiscard]] TemporalUpscalerSupport Support() const
            {
                return {m_versionId != 0, m_versionId != 0 ? std::string{} : m_reason};
            }
            [[nodiscard]] std::uint64_t VersionId() const noexcept { return m_versionId; }
            [[nodiscard]] const std::string &VersionName() const noexcept { return m_versionName; }
            [[nodiscard]] VkDeviceContext DeviceContext() const noexcept { return m_deviceContext; }

            PfnFfxCreateContext createContext = nullptr;
            PfnFfxDestroyContext destroyContext = nullptr;
            PfnFfxConfigure configure = nullptr;
            PfnFfxQuery query = nullptr;
            PfnFfxDispatch dispatch = nullptr;

        private:
            // Version names read "FSR 3.1.6", with a trailing " *" for versions the AMD driver provides.
            [[nodiscard]] static std::optional<std::array<unsigned, 3>> ParseVersion(const char *name)
            {
                if (!name)
                    return std::nullopt;
                const std::string_view text(name);
                const auto digit = text.find_first_of("0123456789");
                if (digit == std::string_view::npos)
                    return std::nullopt;
                std::array<unsigned, 3> version{};
                if (std::sscanf(name + digit, "%u.%u.%u", &version[0], &version[1], &version[2]) < 2)
                    return std::nullopt;
                return version;
            }

            void SelectVersion()
            {
                ffxQueryDescGetVersions versions{};
                versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
                versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
                versions.device = &m_deviceContext;
                std::uint64_t count = 0;
                versions.outputCount = &count;
                if (query(nullptr, &versions.header) != FFX_API_RETURN_OK || count == 0)
                {
                    m_reason = "The AMD FSR runtime offers no upscaler for this Vulkan device";
                    return;
                }
                std::vector<std::uint64_t> ids(count);
                std::vector<const char *> names(count);
                versions.versionIds = ids.data();
                versions.versionNames = names.data();
                if (query(nullptr, &versions.header) != FFX_API_RETURN_OK)
                {
                    m_reason = "The AMD FSR runtime could not list its upscaler versions";
                    return;
                }
                count = std::min<std::uint64_t>(count, ids.size());
                std::array<unsigned, 3> best{};
                std::string available;
                for (std::uint64_t index = 0; index < count; ++index)
                {
                    // Names may live in memory a later query overwrites: copy them now.
                    const std::string name = names[index] ? names[index] : "";
                    available += (available.empty() ? "" : ", ") + name;
                    const auto version = ParseVersion(names[index]);
                    if (!version || (*version)[0] != 3 || (*version)[1] < 1 || *version <= best)
                        continue;
                    best = *version;
                    m_versionId = ids[index];
                    m_versionName = name;
                }
                if (m_versionId == 0)
                {
                    m_reason = "The AMD FSR runtime offers no FSR 3.1 upscaler for this Vulkan device (available: " +
                               available + ")";
                    return;
                }
                std::cerr << "AMD FSR: using " << m_versionName << " (available: " << available << ")\n";
            }

            VkDeviceContext m_deviceContext{};
            HMODULE m_module = nullptr;
            std::uint64_t m_versionId = 0;
            std::string m_versionName;
            std::string m_reason;
        };

        // One FSR 3.1 context: a viewport's reconstruction history. Mirrors Fsr2Vulkan's frame contract (see
        // docs/FSR2.md), through the FidelityFX API instead of the statically linked FSR 2 SDK.
        class Fsr3Vulkan
        {
        public:
            Fsr3Vulkan(FfxApiVulkan &api, VkDevice device) : m_api(api), m_device(device) {}
            ~Fsr3Vulkan() { Shutdown(); }
            Fsr3Vulkan(const Fsr3Vulkan &) = delete;
            Fsr3Vulkan &operator=(const Fsr3Vulkan &) = delete;

            void Shutdown(bool waitForDevice = true)
            {
                if (!m_context)
                    return;
                if (waitForDevice)
                    vkDeviceWaitIdle(m_device);
                m_api.destroyContext(&m_context, nullptr);
                m_context = nullptr;
            }

            // A context made for the frame's maximum render size survives dynamic resolution below it.
            [[nodiscard]] static Extent2D MaximumRenderSize(const TemporalUpscalerFrame &frame)
            {
                return {(std::max)(frame.maxRenderSize.width, frame.renderSize.width),
                        (std::max)(frame.maxRenderSize.height, frame.renderSize.height)};
            }

            [[nodiscard]] bool RequiresRecreation(const TemporalUpscalerOptions &options,
                                                  const TemporalUpscalerFrame &frame) const
            {
                return m_context && (MaximumRenderSize(frame) != m_renderSize || frame.outputSize != m_outputSize ||
                                     ContextFlags(options, frame) != m_flags);
            }

            [[nodiscard]] TemporalUpscalerSupport Support() const
            {
                return {!m_failed, m_failed ? m_reason : std::string{}};
            }

            // reactiveInputs: opaque-only colour and the mask target, both or neither.
            bool Evaluate(const TemporalUpscalerOptions &options, const TemporalUpscalerFrame &frame,
                          VkCommandBuffer commandBuffer, const std::array<TextureResource *, 4> &textures,
                          const std::array<TextureResource *, 2> &reactiveInputs)
            {
                if (!commandBuffer || std::ranges::any_of(textures, [](auto *texture) { return !texture; }) ||
                    !EnsureContext(options, frame))
                    return false;

                ffxDispatchDescUpscale dispatch{};
                dispatch.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
                dispatch.commandList = commandBuffer;
                dispatch.color = Resource(*textures[0], FFX_API_RESOURCE_STATE_COMPUTE_READ);
                dispatch.depth = Resource(*textures[1], FFX_API_RESOURCE_STATE_COMPUTE_READ);
                dispatch.motionVectors = Resource(*textures[2], FFX_API_RESOURCE_STATE_COMPUTE_READ);
                dispatch.output = Resource(*textures[3], FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
                if (reactiveInputs[0] && reactiveInputs[1])
                {
                    // AMD's recommended settings for translucent composition.
                    ffxDispatchDescUpscaleGenerateReactiveMask reactive{};
                    reactive.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE_GENERATEREACTIVEMASK;
                    reactive.commandList = commandBuffer;
                    reactive.colorOpaqueOnly = Resource(*reactiveInputs[0], FFX_API_RESOURCE_STATE_COMPUTE_READ);
                    reactive.colorPreUpscale = dispatch.color;
                    reactive.outReactive = Resource(*reactiveInputs[1], FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
                    reactive.renderSize = {frame.renderSize.width, frame.renderSize.height};
                    reactive.scale = 1.0f;
                    reactive.cutoffThreshold = 0.2f;
                    reactive.binaryValue = 0.9f;
                    reactive.flags = FFX_UPSCALE_AUTOREACTIVEFLAGS_APPLY_TONEMAP |
                                     FFX_UPSCALE_AUTOREACTIVEFLAGS_APPLY_THRESHOLD |
                                     FFX_UPSCALE_AUTOREACTIVEFLAGS_USE_COMPONENTS_MAX;
                    if (m_api.dispatch(&m_context, &reactive.header) == FFX_API_RETURN_OK)
                        dispatch.reactive = reactive.outReactive;
                }
                dispatch.jitterOffset = {frame.jitterPixels[0], frame.jitterPixels[1]};
                // PlutoGE stores current-minus-previous motion in normalized UV units. FSR expects
                // previous-minus-current with Vulkan's Y direction, expressed in render pixels.
                dispatch.motionVectorScale = {
                    -static_cast<float>(frame.renderSize.width) * frame.motionVectorScale[0],
                    static_cast<float>(frame.renderSize.height) * frame.motionVectorScale[1]};
                dispatch.renderSize = {frame.renderSize.width, frame.renderSize.height};
                dispatch.upscaleSize = {frame.outputSize.width, frame.outputSize.height};
                // The renderer sharpens the output in a tone-mapped space instead (UpscalerSharpening); RCAS on
                // exposure-scaled linear HDR rings at bright/dark edges.
                dispatch.enableSharpening = false;
                dispatch.sharpness = 0.0f;
                const auto now = std::chrono::steady_clock::now();
                dispatch.frameTimeDelta = m_previousDispatch.time_since_epoch().count() == 0
                                              ? 16.67f
                                              : std::clamp(std::chrono::duration<float, std::milli>(
                                                               now - m_previousDispatch).count(),
                                                           0.1f, 1000.0f);
                m_previousDispatch = now;
                // AMD's input checker reports deltas below 1 ms (small editor views can render faster than that);
                // the value only paces auto-exposure history.
                dispatch.frameTimeDelta = std::max(dispatch.frameTimeDelta, 1.0f);
                dispatch.preExposure = std::max(frame.preExposure, 0.0001f);
                dispatch.reset = frame.resetHistory || m_firstDispatch;
                m_firstDispatch = false;
                dispatch.cameraNear = frame.depthInverted ? frame.cameraFar : frame.cameraNear;
                dispatch.cameraFar = frame.depthInverted ? frame.cameraNear : frame.cameraFar;
                dispatch.cameraFovAngleVertical = frame.cameraVerticalFovRadians;
                dispatch.viewSpaceToMetersFactor = 1.0f;
                dispatch.flags = 0;

                if (m_api.dispatch(&m_context, &dispatch.header) == FFX_API_RETURN_OK)
                    return true;
                Fail("AMD FSR 3.1 dispatch failed; using the renderer fallback");
                return false;
            }

        private:
            bool EnsureContext(const TemporalUpscalerOptions &options, const TemporalUpscalerFrame &frame)
            {
                const std::uint32_t flags = ContextFlags(options, frame);
                const auto maximumRenderSize = MaximumRenderSize(frame);
                if (m_context && maximumRenderSize == m_renderSize && frame.outputSize == m_outputSize &&
                    flags == m_flags)
                    return true;
                if (m_failed && maximumRenderSize == m_renderSize && frame.outputSize == m_outputSize &&
                    flags == m_flags)
                    return false; // Do not retry a failed creation every frame.

                Shutdown();
                m_failed = false;
                m_reason.clear();
                m_renderSize = maximumRenderSize;
                m_outputSize = frame.outputSize;
                m_flags = flags;

                ffxCreateContextDescUpscale description{};
                description.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
                description.flags = flags;
                description.maxRenderSize = {maximumRenderSize.width, maximumRenderSize.height};
                description.maxUpscaleSize = {frame.outputSize.width, frame.outputSize.height};
                description.fpMessage = (flags & FFX_UPSCALE_ENABLE_DEBUG_CHECKING) ? &Message : nullptr;
                ffxCreateBackendVKDesc backend{};
                backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
                backend.deviceContext = m_api.DeviceContext();
                ffxOverrideVersion version{};
                version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
                version.versionId = m_api.VersionId();
                ffxCreateContextDescUpscaleVersion apiVersion{};
                apiVersion.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
                apiVersion.version = FFX_UPSCALER_VERSION;
                description.header.pNext = &backend.header;
                backend.header.pNext = &version.header;
                version.header.pNext = &apiVersion.header;

                ffxContext context = nullptr;
                const auto result = m_api.createContext(&context, &description.header, nullptr);
                if (result != FFX_API_RETURN_OK || !context)
                {
                    Fail("AMD " + m_api.VersionName() + " context creation failed on the selected Vulkan adapter (" +
                         std::to_string(result) + ")");
                    return false;
                }
                m_context = context;
                m_previousDispatch = {};
                m_firstDispatch = true;
                return true;
            }

            // FSR reads the textures through its own views; the description says how to make them.
            static FfxApiResource Resource(const TextureResource &texture, std::uint32_t state)
            {
                FfxApiResourceDescription description{};
                description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
                const VkFormat format = ToVkFormat(texture.descriptor.format);
                description.format = ffxApiGetSurfaceFormatVK(format);
                description.width = texture.descriptor.width;
                description.height = texture.descriptor.height;
                description.depth = 1;
                description.mipCount = std::max(texture.mipLevels, 1u);
                description.flags = FFX_API_RESOURCE_FLAGS_NONE;
                description.usage = FFX_API_RESOURCE_USAGE_READ_ONLY;
                if (ffxApiIsDepthFormat(format))
                    description.usage |= FFX_API_RESOURCE_USAGE_DEPTHTARGET;
                if (texture.descriptor.storage)
                    description.usage |= FFX_API_RESOURCE_USAGE_UAV;
                return ffxApiGetResourceVK(reinterpret_cast<void *>(texture.image), description, state);
            }

            [[nodiscard]] static std::uint32_t ContextFlags(const TemporalUpscalerOptions &options,
                                                            const TemporalUpscalerFrame &frame)
            {
                // PLUTOGE_FSR3_DEBUG=1 enables AMD's input checker, which reports API misuse through Message.
                static const bool debugChecking = []
                {
                    const char *setting = std::getenv("PLUTOGE_FSR3_DEBUG");
                    return setting && std::string_view(setting) == "1";
                }();
                return (options.hdr ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : 0u) |
                       (options.autoExposure ? FFX_UPSCALE_ENABLE_AUTO_EXPOSURE : 0u) |
                       (frame.depthInverted ? FFX_UPSCALE_ENABLE_DEPTH_INVERTED : 0u) |
                       (frame.motionVectorsJittered ? FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION : 0u) |
                       (debugChecking ? FFX_UPSCALE_ENABLE_DEBUG_CHECKING : 0u);
            }

            static void Message(std::uint32_t type, const wchar_t *message)
            {
                std::string text;
                for (const wchar_t *character = message; character && *character; ++character)
                    text.push_back(*character < 128 ? static_cast<char>(*character) : '?');
                std::cerr << "AMD FSR 3.1 " << (type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning") << ": "
                          << text << '\n';
            }

            void Fail(std::string reason)
            {
                m_failed = true;
                m_reason = std::move(reason);
            }

            FfxApiVulkan &m_api;
            VkDevice m_device = VK_NULL_HANDLE;
            ffxContext m_context = nullptr;
            Extent2D m_renderSize{};
            Extent2D m_outputSize{};
            std::uint32_t m_flags = 0;
            std::chrono::steady_clock::time_point m_previousDispatch{};
            bool m_firstDispatch = true;
            bool m_failed = false;
            std::string m_reason;
        };
#endif

        VkImageAspectFlags Aspect(const TextureResource &texture)
        {
            return texture.descriptor.format == Format::D32Float ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        }
    }

    namespace
    {
        VkDescriptorPool CreateDescriptorPool(VkDevice device, const char *what, bool accelerationStructures)
        {
            std::array<VkDescriptorPoolSize, 5> sizes{{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 16384},
                                                       {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384},
                                                       {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16384},
                                                       {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1024}}};
            VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            descriptors.maxSets = 32768;
            // The acceleration structure type exists only with VK_KHR_acceleration_structure enabled.
            descriptors.poolSizeCount = static_cast<std::uint32_t>(sizes.size() - (accelerationStructures ? 0 : 1));
            descriptors.pPoolSizes = sizes.data();
            VkDescriptorPool pool = VK_NULL_HANDLE;
            Check(vkCreateDescriptorPool(device, &descriptors, nullptr, &pool), what);
            return pool;
        }

        // A frame slot's descriptor pools. Sets are cached across frames until the cache's set count reaches its cap,
        // but the pool's per-type capacities (samplers, storage images...) can run out first, and one heavy frame can
        // need more than a pool holds: rather than fail the draw, allocation moves on to another pool, created on
        // demand. Reset and Destroy cover every pool; the owner guarantees the GPU no longer uses them.
        struct DescriptorPoolChain
        {
            std::vector<VkDescriptorPool> pools;
            std::size_t current = 0;
            const char *what = "vkCreateDescriptorPool";
            bool accelerationStructures = false;

            void Create(VkDevice device, const char *operation, bool withAccelerationStructures)
            {
                what = operation;
                accelerationStructures = withAccelerationStructures;
                pools.push_back(CreateDescriptorPool(device, what, accelerationStructures));
                current = 0;
            }

            void Reset(VkDevice device, const char *operation)
            {
                for (auto pool : pools)
                    Check(vkResetDescriptorPool(device, pool, 0), operation);
                current = 0;
            }

            void Destroy(VkDevice device)
            {
                for (auto pool : pools)
                    vkDestroyDescriptorPool(device, pool, nullptr);
                pools.clear();
                current = 0;
            }

            [[nodiscard]] VkResult Allocate(VkDevice device, VkDescriptorSetAllocateInfo allocation, VkDescriptorSet *sets)
            {
                for (;;)
                {
                    if (current == pools.size())
                    {
                        pools.push_back(CreateDescriptorPool(device, what, accelerationStructures));
                        std::cerr << "Vulkan descriptor pool full: " << what << " grew to " << pools.size() << " pools\n";
                    }
                    allocation.descriptorPool = pools[current];
                    const auto result = vkAllocateDescriptorSets(device, &allocation, sets);
                    if ((result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL) ||
                        current + 1 > MaxPools)
                        return result;
                    ++current;
                }
            }

            // Bounds growth if something allocates without ever resetting (each pool holds 32768 sets).
            static constexpr std::size_t MaxPools = 16;
        };
    }

    namespace
    {
        // One line per stage of a new graphics pipeline: registers used, of those available, and scratch bytes. On GCN
        // a SIMD runs floor(256 / VGPRs) waves of a shader; scratch is register spill or a dynamically indexed array.
        void LogShaderStatistics(VkDevice device, VkPipeline pipeline, const GraphicsPipelineDescriptor &descriptor)
        {
            const auto get = reinterpret_cast<PFN_vkGetShaderInfoAMD>(vkGetDeviceProcAddr(device, "vkGetShaderInfoAMD"));
            if (!get) return;
            for (const auto stage : {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT})
            {
                VkShaderStatisticsInfoAMD statistics{};
                std::size_t size = sizeof(statistics);
                if (get(device, pipeline, stage, VK_SHADER_INFO_TYPE_STATISTICS_AMD, &size, &statistics) != VK_SUCCESS) continue;
                std::cerr << "Shader statistics: " << descriptor.debugName << (stage == VK_SHADER_STAGE_VERTEX_BIT ? " vertex" : " fragment")
                          << ": " << statistics.resourceUsage.numUsedVgprs << '/' << statistics.numAvailableVgprs << " VGPRs, "
                          << statistics.resourceUsage.numUsedSgprs << " SGPRs, " << statistics.resourceUsage.scratchMemUsageInBytes
                          << " scratch bytes, specialisation";
                // id=value for each constant, so a variant's registers can be traced to the paths it kept.
                for (const auto &constant : descriptor.specializationConstants)
                    std::cerr << ' ' << constant.id << '=' << constant.value;
                std::cerr << '\n';
            }
        }
    }

    struct VulkanDevice::Impl
    {
        // VK_AMD_shader_info is enabled for PLUTO_VULKAN_SHADER_STATS (LogShaderStatistics).
        bool shaderStatistics = false;
        // PLUTO_VULKAN_CONSERVATIVE_BARRIERS=1 orders every barrier after all earlier commands, as before
        // access tracking, for comparisons.
        const bool conservativeBarriers = []
        {
            const char *setting = std::getenv("PLUTO_VULKAN_CONSERVATIVE_BARRIERS");
            return setting && std::string_view(setting) == "1";
        }();
        VkInstance instance = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        // Whether the instance has GLFW's surface extensions, so other windows can present with this device.
        bool presentation = false;
        // Async compute (ICommandContext::BeginAsyncCompute): a queue of a compute-only family beside the graphics
        // queue, with a timeline semaphore per queue ordering their submissions. Null without such a family, or
        // with PLUTO_VULKAN_ASYNC_COMPUTE=0. Submissions share queueMutex.
        VkQueue asyncQueue = VK_NULL_HANDLE;
        std::array<std::uint32_t, 2> sharedQueueFamilies{};
        VkSemaphore graphicsTimeline = VK_NULL_HANDLE, computeTimeline = VK_NULL_HANDLE;
        std::uint64_t graphicsTimelineValue = 0, computeTimelineValue = 0;

        // Buffers may be used by both queue families; images never reach the async queue.
        void ShareBuffer(VkBufferCreateInfo &info) const noexcept
        {
            if (!asyncQueue)
                return;
            info.sharingMode = VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount = static_cast<std::uint32_t>(sharedQueueFamilies.size());
            info.pQueueFamilyIndices = sharedQueueFamilies.data();
        }

        // The bindless texture table (BindlessTextureSet): one update-after-bind, partially bound array of combined
        // image samplers that every opted-in pipeline shares. Guarded by sharedMutex.
        struct BindlessTable
        {
            VkDescriptorSetLayout layout = VK_NULL_HANDLE;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            VkDescriptorSet set = VK_NULL_HANDLE;
            std::uint32_t capacity = 0;
            std::uint32_t used = 0;                                         // slots below this were issued once
            std::vector<std::uint32_t> free;
            std::vector<std::pair<std::uint64_t, std::uint32_t>> retiring;  // (submission to complete, slot)
            std::vector<TextureHandle> textures;                            // the image each slot samples
        } bindless;
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        // Pipelines compile through a cache kept on disk, on background workers (VulkanPipelines.h).
        std::unique_ptr<VulkanPipelineCacheFile> pipelineCache;
        std::unique_ptr<VulkanPipelineCompiler> pipelineCompiler;
        VkQueue queue = VK_NULL_HANDLE;
        VkQueue presentQueue = VK_NULL_HANDLE;
        std::uint32_t queueFamily = 0;
        std::uint32_t presentQueueFamily = 0;
        VmaAllocator allocator = VK_NULL_HANDLE;
        VkCommandPool commandPool = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        struct ReadbackSlot
        {
            VkCommandPool commandPool = VK_NULL_HANDLE;
            VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = VK_NULL_HANDLE;
            void *mapped = nullptr;
            std::size_t byteCount = 0;
            Format format = Format::Undefined;
            std::size_t pixelCount = 0;
            bool pending = false;
            std::uint64_t sequence = 0;
            TextureHandle source;
        };
        std::array<ReadbackSlot, 3> readbacks;
        std::uint64_t nextReadbackSequence = 1;
        std::size_t activeFrameIndex = 0;
        // Per-frame uniform storage. Allocation and dirty-range tracking are lock-free: parallel recorders bind and
        // upload uniforms concurrently. `epoch` changes only when the frame begins.
        struct UniformArena
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = VK_NULL_HANDLE;
            void *mapped = nullptr;
            std::atomic<VkDeviceSize> cursor{0};
            std::atomic<VkDeviceSize> dirtyStart{VK_WHOLE_SIZE};
            std::atomic<VkDeviceSize> dirtyEnd{0};
            std::uint64_t epoch = 1;

            void MarkDirty(VkDeviceSize start, VkDeviceSize size) noexcept
            {
                auto low = dirtyStart.load(std::memory_order_relaxed);
                while (start < low && !dirtyStart.compare_exchange_weak(low, start, std::memory_order_relaxed)) {}
                auto high = dirtyEnd.load(std::memory_order_relaxed);
                while (start + size > high && !dirtyEnd.compare_exchange_weak(high, start + size, std::memory_order_relaxed)) {}
            }
        };
        std::array<UniformArena, 3> uniformArenas;
        VkDeviceSize uniformAlignment = 256;
        float maxSamplerAnisotropy = 1.0f;
        // VkPhysicalDeviceFeatures::textureCompressionBC, enabled when the device has it.
        bool textureCompressionBC = false;
        std::uint32_t maxIndexedIndirectBatchSize = 0;
        // VkPhysicalDeviceVulkan12Features::drawIndirectCount, enabled with multi-draw indirect.
        bool indirectCount = false;
        // Preserve the original transient capacity. Immutable records occupy a
        // bounded tail, shared by offsets across all buffered arena copies.
        static constexpr VkDeviceSize TransientUniformSize = 32ull * 1024ull * 1024ull;
        static constexpr VkDeviceSize UniformArenaSize = TransientUniformSize + 16ull * 1024ull * 1024ull;
        struct UniformRange { VkDeviceSize offset, size; };
        std::vector<UniformRange> freeUniformRanges{{TransientUniformSize, UniformArenaSize - TransientUniformSize}};
        // Guards freeUniformRanges and moving buffers in and out of the persistent region.
        std::mutex persistentUniformMutex;
        // A uniform buffer bound after this many frames without an update moves to the persistent region, so binding it
        // stops copying it into every frame's arena; updating it moves it back. Larger buffers stay transient.
        static constexpr std::uint64_t UniformPromotionFrames = 8;
        static constexpr std::size_t MaxPromotedUniformSize = 64 * 1024;
        std::atomic<std::uint64_t> uniformFrame{1};
        // Persistent ranges given up by updated buffers; frames still in flight may read them until they retire.
        struct RetiredUniformRange { std::uint64_t retireAfterSubmission = 0; UniformRange range; };
        std::vector<RetiredUniformRange> retiredUniformRanges;
        VkDeviceSize AlignUniform(VkDeviceSize size) const { return (size + uniformAlignment - 1) & ~(uniformAlignment - 1); }
        VkDeviceSize AllocatePersistentUniform(std::size_t size)
        {
            std::lock_guard lock(persistentUniformMutex);
            return AllocateUniformRangeLocked(AlignUniform(size));
        }
        VkDeviceSize AllocateUniformRangeLocked(VkDeviceSize alignedSize)
        {
            for (auto it = freeUniformRanges.begin(); it != freeUniformRanges.end(); ++it)
                if (it->size >= alignedSize)
                {
                    const auto offset = it->offset;
                    it->offset += alignedSize; it->size -= alignedSize;
                    if (!it->size) freeUniformRanges.erase(it);
                    return offset;
                }
            return VK_WHOLE_SIZE; // Capacity pressure uses the transient path.
        }
        void FreePersistentUniform(const BufferResource &resource)
        {
            if (resource.persistentOffset == VK_WHOLE_SIZE) return;
            std::lock_guard lock(persistentUniformMutex);
            FreeUniformRangeLocked({resource.persistentOffset, AlignUniform(resource.size)});
        }
        void FreeUniformRangeLocked(UniformRange range)
        {
            // The list stays sorted and coalesced, so a free only touches its
            // neighbours. Re-sorting per free made batch retirement quadratic:
            // parameter caches retire thousands of records at once.
            auto next = std::lower_bound(freeUniformRanges.begin(), freeUniformRanges.end(), range.offset,
                [](const UniformRange &free, VkDeviceSize offset) { return free.offset < offset; });
            const bool joinsPrevious = next != freeUniformRanges.begin() &&
                std::prev(next)->offset + std::prev(next)->size == range.offset;
            const bool joinsNext = next != freeUniformRanges.end() && range.offset + range.size == next->offset;
            if (joinsPrevious && joinsNext)
            {
                std::prev(next)->size += range.size + next->size;
                freeUniformRanges.erase(next);
            }
            else if (joinsPrevious)
                std::prev(next)->size += range.size;
            else if (joinsNext)
            {
                next->offset = range.offset;
                next->size += range.size;
            }
            else
                freeUniformRanges.insert(next, range);
        }
        std::string deviceName;
        float timestampPeriodNs = 1.0f;
        // Covers every submission on the graphics queue, including scene,
        // runtime UI, and swapchain copies, so retirement also accounts for a
        // presented texture's final read.
        std::uint64_t lastSubmittedSubmission = 0;
        std::uint64_t completedSubmission = 0;
        RenderDeviceTimingStats timingStats;
        std::unordered_map<std::string, RenderDeviceTimingStats> timingStatsBySubmission;
        // Serializes resource creation, updates, destruction and the uniform arena: parallel recorders create and
        // update resources lazily from worker threads. Recursive because creation paths nest (staging buffers).
        std::recursive_mutex sharedMutex;
        // Vulkan queues need external synchronization: a render thread submits and presents frames while other
        // threads create resources through immediate uploads. Taken after sharedMutex, never before it.
        std::recursive_mutex queueMutex;
        // Guards timingStatsBySubmission, written as frames are submitted and presented and read from any thread.
        mutable std::mutex timingMutex;
        // The thread recording frames (IRenderDevice::SetRecordingThread), or none. Meanwhile updates and destruction
        // requested from other threads wait in deferredWork, which the next frame to begin applies in request order.
        std::atomic<std::thread::id> recordingThread{};
        std::mutex deferredWorkMutex;
        std::vector<std::function<void()>> deferredWork;
        void RunDeferredWork()
        {
            std::vector<std::function<void()>> work;
            {
                std::lock_guard lock(deferredWorkMutex);
                work.swap(deferredWork);
            }
            for (auto &item : work)
            {
                try { item(); }
                catch (const std::exception &error) { std::cerr << "Deferred Vulkan device call failed: " << error.what() << '\n'; }
            }
        }
        void WaitIdle()
        {
            std::lock_guard lock(queueMutex);
            vkDeviceWaitIdle(device);
        }
        detail::HandleRegistry<BufferHandle, BufferResource> buffers;
        detail::HandleRegistry<TextureHandle, TextureResource> textures;
        detail::HandleRegistry<SamplerHandle, SamplerResource> samplers;
        detail::HandleRegistry<PipelineHandle, PipelineResource> pipelines;
        template <typename Resource>
        struct DeferredResource
        {
            std::uint64_t retireAfterSubmission = 0;
            Resource resource;
        };
        std::vector<DeferredResource<BufferResource>> deferredBuffers;
        std::vector<DeferredResource<TextureResource>> deferredTextures;
        std::vector<DeferredResource<SamplerResource>> deferredSamplers;
        std::vector<DeferredResource<PipelineResource>> deferredPipelines;
        // Hardware ray tracing: acceleration structures, ray queries and hit triangle positions, enabled when the
        // device has them all and PLUTO_VULKAN_RAY_TRACING is not "0"; otherwise the reason it is off.
        bool rayTracing = false;
        // Ray tracing with 64-bit shader integers and the bindless table (RayTracingSupport::texturedHits).
        bool rayTracedTextures = false;
        std::string rayTracingReason = "The Vulkan device has not been created";
        VkDeviceSize accelerationScratchAlignment = 256;
        detail::HandleRegistry<AccelerationStructureHandle, AccelerationStructureResource> accelerationStructures;
        std::vector<DeferredResource<AccelerationStructureResource>> deferredAccelerationStructures;

        AddressedBuffer CreateAddressedBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible,
                                              VkDeviceSize alignment = 0)
        {
            AddressedBuffer result;
            result.size = std::max<VkDeviceSize>(size, 4);
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = result.size;
            info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
            VmaAllocationCreateInfo allocation{};
            allocation.usage = VMA_MEMORY_USAGE_AUTO;
            if (hostVisible)
                allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo allocated{};
            Check(vmaCreateBufferWithAlignment(allocator, &info, &allocation, alignment, &result.buffer, &result.allocation,
                                               &allocated), "vmaCreateBufferWithAlignment(acceleration structure)");
            result.mapped = allocated.pMappedData;
            result.address = BufferAddress(result.buffer);
            return result;
        }
        void DestroyAddressedBuffer(AddressedBuffer &buffer)
        {
            if (buffer.buffer)
                vmaDestroyBuffer(allocator, buffer.buffer, buffer.allocation);
            buffer = {};
        }
        VkDeviceAddress BufferAddress(VkBuffer buffer) const
        {
            VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
            info.buffer = buffer;
            return vkGetBufferDeviceAddress(device, &info);
        }
        void DestroyAccelerationStructureResource(AccelerationStructureResource &resource)
        {
            if (resource.structure)
                vkDestroyAccelerationStructureKHR(device, resource.structure, nullptr);
            DestroyAddressedBuffer(resource.storage);
            DestroyAddressedBuffer(resource.scratch);
            DestroyAddressedBuffer(resource.instances);
            resource.structure = VK_NULL_HANDLE;
        }
        VulkanLayoutCache layoutCache;
        std::unique_ptr<VulkanCommandContext> context;
#if PLUTO_HAS_STREAMLINE
        std::unique_ptr<StreamlineVulkan> streamline;
#endif
#if PLUTO_HAS_FSR2
        // Each viewport needs independent reconstruction history. A shared
        // device may render the editor and game views at different sizes.
        std::unordered_map<std::uint64_t, std::unique_ptr<Fsr2Vulkan>> fsr2Contexts;
        std::string fsr2FailureReason;
        std::vector<DeferredResource<std::unique_ptr<Fsr2Vulkan>>> deferredFsr2Contexts;
#endif
#if PLUTO_HAS_FSR3
        // Declared before the contexts, which call into the module until they are destroyed.
        std::once_flag fsr3ApiOnce;
        std::unique_ptr<FfxApiVulkan> fsr3Api;
        std::unordered_map<std::uint64_t, std::unique_ptr<Fsr3Vulkan>> fsr3Contexts;
        std::string fsr3FailureReason;
        std::vector<DeferredResource<std::unique_ptr<Fsr3Vulkan>>> deferredFsr3Contexts;

        // Loads AMD's runtime the first time FSR 3.1 is asked for, so projects that never use it never load it.
        FfxApiVulkan &Fsr3Api()
        {
            std::call_once(fsr3ApiOnce, [this] { fsr3Api = std::make_unique<FfxApiVulkan>(physicalDevice, device); });
            return *fsr3Api;
        }
#endif

        void BeginUniformFrame(std::size_t frameIndex)
        {
            uniformFrame.fetch_add(1, std::memory_order_relaxed);
            activeFrameIndex = frameIndex;
            auto &arena = uniformArenas[frameIndex];
            arena.cursor.store(0, std::memory_order_relaxed);
            arena.dirtyStart.store(VK_WHOLE_SIZE, std::memory_order_relaxed);
            arena.dirtyEnd.store(0, std::memory_order_relaxed);
            ++arena.epoch;
            if (arena.epoch == 0)
                arena.epoch = 1;
        }

        // Copies a uniform buffer into this frame's arena once (persistent ones once ever) and returns its offset.
        // Lock-free, for parallel recorders: the epoch is published after the offset, and two threads racing to make
        // one buffer resident both copy identical data, so either offset is valid.
        VkDeviceSize EnsureUniformResident(BufferResource &resource)
        {
            auto &arena = uniformArenas[activeFrameIndex];
            std::atomic_ref persistentOffset(resource.persistentOffset);
            if (!resource.immutable && persistentOffset.load(std::memory_order_acquire) == VK_WHOLE_SIZE)
                TryPromoteUniform(resource);
            const auto persistentAt = persistentOffset.load(std::memory_order_acquire);
            const bool persistent = persistentAt != VK_WHOLE_SIZE;
            const auto epoch = persistent ? std::uint64_t{1} : arena.epoch;
            std::atomic_ref residentEpoch(resource.uniformEpochs[activeFrameIndex]);
            std::atomic_ref residentOffset(resource.uniformOffsets[activeFrameIndex]);
            if (residentEpoch.load(std::memory_order_acquire) == epoch)
                return residentOffset.load(std::memory_order_relaxed);
            VkDeviceSize aligned = persistentAt;
            if (!persistent)
            {
                auto cursor = arena.cursor.load(std::memory_order_relaxed);
                do
                {
                    aligned = (cursor + uniformAlignment - 1) & ~(uniformAlignment - 1);
                    if (aligned + resource.size > TransientUniformSize)
                        throw std::runtime_error("Vulkan per-frame uniform arena exhausted (" + UniformArenaReport() + ")");
                } while (!arena.cursor.compare_exchange_weak(cursor, aligned + resource.size, std::memory_order_relaxed));
            }
            std::memcpy(static_cast<std::byte *>(arena.mapped) + aligned,
                        resource.uniformData.data(), resource.size);
            arena.MarkDirty(aligned, resource.size);
            residentOffset.store(aligned, std::memory_order_relaxed);
            residentEpoch.store(epoch, std::memory_order_release);
            uniformBytesUploaded.fetch_add(resource.size, std::memory_order_relaxed);
            if (persistent) persistentUniformBytesUploaded.fetch_add(resource.size, std::memory_order_relaxed);
            return aligned;
        }

        // The largest consumers of this frame's uniform arena, by buffer debug name: which uniforms were copied into it
        // this frame (not living in the persistent region), how many and how many bytes. Built only when the arena is
        // exhausted, so it costs nothing otherwise.
        std::string UniformArenaReport()
        {
            const auto epoch = uniformArenas[activeFrameIndex].epoch;
            std::unordered_map<std::string, std::pair<std::size_t, std::size_t>> byName; // count, bytes
            std::size_t persistentFallbacks = 0;
            buffers.ForEachLocked([&](const BufferResource &resource)
            {
                if (resource.usage != BufferUsage::Uniform) return;
                if (std::atomic_ref(const_cast<VkDeviceSize &>(resource.persistentOffset)).load(std::memory_order_relaxed) != VK_WHOLE_SIZE)
                    return;
                if (std::atomic_ref(const_cast<std::uint64_t &>(resource.uniformEpochs[activeFrameIndex])).load(std::memory_order_relaxed) != epoch)
                    return;
                auto &entry = byName[resource.debugName.empty() ? std::string("unnamed") : resource.debugName];
                ++entry.first;
                entry.second += AlignUniform(resource.size);
                persistentFallbacks += resource.immutable ? 1 : 0;
            });
            std::vector<std::pair<std::string, std::pair<std::size_t, std::size_t>>> rows(byName.begin(), byName.end());
            std::ranges::sort(rows, [](const auto &a, const auto &b) { return a.second.second > b.second.second; });
            std::string report = std::to_string(TransientUniformSize >> 20) + " MiB; largest:";
            for (std::size_t row = 0; row < std::min<std::size_t>(rows.size(), 6); ++row)
                report += " " + rows[row].first + " x" + std::to_string(rows[row].second.first) + " = " +
                          std::to_string(rows[row].second.second >> 10) + " KiB;";
            report += " " + std::to_string(persistentFallbacks) + " immutable uniforms fell back from a full persistent region";
            return report;
        }

        // Moves a buffer that has stopped changing into the persistent region. Its copy in each frame slot is then
        // made once, on that slot's next bind (the epochs reset to 0, which no frame uses). A freshly allocated range is
        // read by no frame in flight, so writing it while other slots render is safe.
        void TryPromoteUniform(BufferResource &resource)
        {
            if (resource.size > MaxPromotedUniformSize)
                return;
            const auto lastWrite = std::atomic_ref(resource.lastUniformWrite).load(std::memory_order_acquire);
            if (uniformFrame.load(std::memory_order_relaxed) - lastWrite < UniformPromotionFrames)
                return;
            std::lock_guard lock(persistentUniformMutex);
            std::atomic_ref persistentOffset(resource.persistentOffset);
            if (persistentOffset.load(std::memory_order_acquire) != VK_WHOLE_SIZE)
                return;
            const auto offset = AllocateUniformRangeLocked(AlignUniform(resource.size));
            if (offset == VK_WHOLE_SIZE)
                return;
            for (auto &slotEpoch : resource.uniformEpochs)
                std::atomic_ref(slotEpoch).store(0, std::memory_order_relaxed);
            persistentOffset.store(offset, std::memory_order_release);
        }

        // Moves an updated buffer back to the transient arena. Frames still in flight may read its persistent copy,
        // so the range is freed once they retire.
        void DemoteUniform(BufferResource &resource, std::uint64_t retireAfterSubmission)
        {
            std::atomic_ref(resource.lastUniformWrite).store(uniformFrame.load(std::memory_order_relaxed), std::memory_order_release);
            if (resource.immutable)
                return;
            std::atomic_ref persistentOffset(resource.persistentOffset);
            if (persistentOffset.load(std::memory_order_acquire) == VK_WHOLE_SIZE)
                return;
            std::lock_guard lock(persistentUniformMutex);
            const auto offset = persistentOffset.load(std::memory_order_acquire);
            if (offset == VK_WHOLE_SIZE)
                return;
            retiredUniformRanges.push_back({retireAfterSubmission, {offset, AlignUniform(resource.size)}});
            for (auto &slotEpoch : resource.uniformEpochs)
                std::atomic_ref(slotEpoch).store(0, std::memory_order_relaxed);
            persistentOffset.store(VK_WHOLE_SIZE, std::memory_order_release);
        }

        void FlushUniformArena()
        {
            auto &arena = uniformArenas[activeFrameIndex];
            const auto start = arena.dirtyStart.load(std::memory_order_relaxed);
            const auto end = arena.dirtyEnd.load(std::memory_order_relaxed);
            if (start == VK_WHOLE_SIZE || end <= start)
                return;
            vmaFlushAllocation(allocator, arena.allocation, start, end - start);
        }

        // Uniform upload counters are atomic (parallel recorders upload); they are folded into the frame's stats.
        std::atomic<std::uint64_t> uniformBytesUploaded{0};
        std::atomic<std::uint64_t> persistentUniformBytesUploaded{0};
        std::atomic<std::uint64_t> uniformUploadNanoseconds{0};
        // PLUTO_VULKAN_MEMORY_REPORT=1 logs, once after kMemoryReportFrame frames, each heap's usage against its budget
        // and how much the device allocated from each memory type. On integrated GPUs a device-local heap past its
        // budget sends further allocations to slower system memory, which shows here and nowhere else.
        static constexpr std::uint64_t kMemoryReportFrame = 200;
        std::uint64_t memoryReportFrames = 0;
        void ReportMemoryOnce()
        {
            if (++memoryReportFrames != kMemoryReportFrame || !allocator) return;
            const char *setting = std::getenv("PLUTO_VULKAN_MEMORY_REPORT");
            if (!setting || std::string_view(setting) != "1") return;
            const VkPhysicalDeviceMemoryProperties *properties = nullptr;
            vmaGetMemoryProperties(allocator, &properties);
            std::vector<VmaBudget> budgets(properties->memoryHeapCount);
            vmaGetHeapBudgets(allocator, budgets.data());
            VmaTotalStatistics statistics{};
            vmaCalculateStatistics(allocator, &statistics);
            constexpr double MiB = 1024.0 * 1024.0;
            for (std::uint32_t heap = 0; heap < properties->memoryHeapCount; ++heap)
                std::cerr << "Vulkan memory heap " << heap
                          << ((properties->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ? " (device local)" : "")
                          << ": " << budgets[heap].usage / MiB << " of " << budgets[heap].budget / MiB << " MiB budget, size "
                          << properties->memoryHeaps[heap].size / MiB << " MiB\n";
            for (std::uint32_t type = 0; type < properties->memoryTypeCount; ++type)
            {
                const auto &bytes = statistics.memoryType[type].statistics.allocationBytes;
                if (bytes == 0) continue;
                const auto flags = properties->memoryTypes[type].propertyFlags;
                std::cerr << "Vulkan memory type " << type << " (heap " << properties->memoryTypes[type].heapIndex
                          << ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? ", device local" : "")
                          << ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? ", host visible" : "")
                          << ((flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? ", host cached" : "") << "): "
                          << bytes / MiB << " MiB in " << statistics.memoryType[type].statistics.allocationCount
                          << " allocations\n";
            }
        }

        void PublishUniformStats()
        {
            timingStats.uniformBytesUploaded = uniformBytesUploaded.load(std::memory_order_relaxed);
            timingStats.persistentUniformBytesUploaded = persistentUniformBytesUploaded.load(std::memory_order_relaxed);
            timingStats.uniformUploadCpuMs = static_cast<float>(uniformUploadNanoseconds.load(std::memory_order_relaxed)) * 1.0e-6f;
        }
        void ResetUniformStats()
        {
            uniformBytesUploaded.store(0, std::memory_order_relaxed);
            persistentUniformBytesUploaded.store(0, std::memory_order_relaxed);
            uniformUploadNanoseconds.store(0, std::memory_order_relaxed);
        }

        void CollectDeferredResources(std::uint64_t completedSubmission)
        {
            const auto collect = [completedSubmission](auto &resources, const auto &destroy)
            {
                resources.erase(std::remove_if(resources.begin(), resources.end(),
                                               [&](auto &entry)
                                               {
                                                   if (entry.retireAfterSubmission > completedSubmission)
                                                       return false;
                                                   destroy(entry.resource);
                                                   return true;
                                               }),
                                resources.end());
            };
            collect(deferredPipelines, [&](auto &resource)
                    {
                        if (const auto pipeline = PipelineToDestroy(resource)) vkDestroyPipeline(device, pipeline, nullptr);
                        layoutCache.Release(device, resource);
                    });
            collect(deferredSamplers, [&](auto &resource)
                    { if (resource.sampler) vkDestroySampler(device, resource.sampler, nullptr); });
            collect(deferredTextures, [&](auto &resource)
                    {
                        for (const auto view : resource.storageViews)
                            vkDestroyImageView(device, view, nullptr);
                        if (resource.view) vkDestroyImageView(device, resource.view, nullptr);
                        if (resource.image) vmaDestroyImage(allocator, resource.image, resource.allocation);
                    });
            // Before buffers: bottom levels reference geometry buffers destroyed in the same collection.
            collect(deferredAccelerationStructures, [&](auto &resource) { DestroyAccelerationStructureResource(resource); });
            collect(deferredBuffers, [&](auto &resource)
                    { FreePersistentUniform(resource); if (resource.buffer) vmaDestroyBuffer(allocator, resource.buffer, resource.allocation); });
            {
                std::lock_guard lock(persistentUniformMutex);
                std::erase_if(retiredUniformRanges, [&](const RetiredUniformRange &retired)
                {
                    if (retired.retireAfterSubmission > completedSubmission)
                        return false;
                    FreeUniformRangeLocked(retired.range);
                    return true;
                });
            }
#if PLUTO_HAS_FSR2
            collect(deferredFsr2Contexts, [](auto &context)
                    {
                        if (context)
                            context->Shutdown(false);
                        context.reset();
                    });
#endif
#if PLUTO_HAS_FSR3
            collect(deferredFsr3Contexts, [](auto &context)
                    {
                        if (context)
                            context->Shutdown(false);
                        context.reset();
                    });
#endif
        }

        VkResult SubmitWithMemoryRetry(const VkSubmitInfo &submit, VkFence fence)
        {
            std::lock_guard queueLock(queueMutex);
            VkResult result = vkQueueSubmit(queue, 1, &submit, fence);
            if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY && result != VK_ERROR_OUT_OF_HOST_MEMORY)
                return result;
            // Allocation failures leave the submission unqueued. Drain prior
            // work and collect only resources retired by completed submissions.
            const VkResult idle = vkDeviceWaitIdle(device);
            if (idle != VK_SUCCESS) return idle;
            completedSubmission = lastSubmittedSubmission;
            CollectDeferredResources(completedSubmission);
            return vkQueueSubmit(queue, 1, &submit, fence);
        }

        void Immediate(const auto &record)
        {
            // Holds the queue across submit and wait: the shared command buffer is reused by the next call.
            std::lock_guard queueLock(queueMutex);
            Check(vkResetCommandBuffer(commandBuffer, 0), "vkResetCommandBuffer");
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(vkBeginCommandBuffer(commandBuffer, &begin), "vkBeginCommandBuffer");
            record(commandBuffer);
            Check(vkEndCommandBuffer(commandBuffer), "vkEndCommandBuffer");
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &commandBuffer;
            Check(SubmitWithMemoryRetry(submit, VK_NULL_HANDLE), "vkQueueSubmit");
            Check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
        }

        // ---- uploads into new resources ----------------------------------------------------------------------------
        // Filling a resource nothing has used yet (a texture or buffer just created) need not wait for the queue, as
        // Immediate does: every later submission on the queue comes after the copy, and the copy's barriers make its
        // writes visible to them. Waiting stalled the caller for whatever frames the GPU still had queued (tens of
        // milliseconds when GPU-bound) every time a mesh or texture streamed in. Each upload has its own command buffer
        // and fence; its staging buffer is freed once the fence signals. Without a frame context (tools, tests),
        // destroyed resources are not retired by frame, so uploads there still wait.
        struct PendingUpload
        {
            VkCommandBuffer command = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
            VkBuffer staging = VK_NULL_HANDLE;
            VmaAllocation stagingAllocation = VK_NULL_HANDLE;
            VkDeviceSize stagingBytes = 0;
        };
        std::deque<PendingUpload> pendingUploads; // submitted, oldest first
        std::vector<PendingUpload> idleUploads;   // command buffers and fences to reuse
        VkDeviceSize pendingUploadBytes = 0;
        // A frame submission whose completion covers every upload submitted so far: the first frame submitted after
        // the latest upload (a fence covers all earlier submissions on its queue). See RetirementSubmission.
        std::atomic<std::uint64_t> uploadRetirement{0};
        static constexpr std::size_t MaxPendingUploads = 64;
        static constexpr VkDeviceSize MaxPendingUploadBytes = VkDeviceSize(256) << 20;

        // Frees the oldest upload's staging if it finished (with `wait`, once it has). Holds queueMutex.
        bool RetireOldestUploadLocked(bool wait)
        {
            if (pendingUploads.empty())
                return false;
            auto &oldest = pendingUploads.front();
            const VkResult status = wait ? vkWaitForFences(device, 1, &oldest.fence, VK_TRUE, UINT64_MAX)
                                         : vkGetFenceStatus(device, oldest.fence);
            if (status == VK_NOT_READY || status == VK_TIMEOUT)
                return false;
            Check(status, "vkGetFenceStatus(upload)");
            vmaDestroyBuffer(allocator, oldest.staging, oldest.stagingAllocation);
            pendingUploadBytes -= oldest.stagingBytes;
            Check(vkResetFences(device, 1, &oldest.fence), "vkResetFences(upload)");
            idleUploads.push_back({oldest.command, oldest.fence});
            pendingUploads.pop_front();
            return true;
        }

        // Whether any submitted upload may still be running (finished ones are retired first). Takes queueMutex.
        bool UploadsInFlight() noexcept
        {
            try
            {
                std::lock_guard queueLock(queueMutex);
                while (RetireOldestUploadLocked(false)) {}
                return !pendingUploads.empty();
            }
            catch (...)
            {
                return true; // unknown (a lost device): assume running, the conservative retirement
            }
        }

        // Records and submits an upload that copies from `staging`, which it takes (and frees once the GPU is done).
        template <typename Record>
        void Upload(BufferResource staging, const Record &record)
        {
            std::lock_guard queueLock(queueMutex);
            ScopeExit releaseStaging([&] { vmaDestroyBuffer(allocator, staging.buffer, staging.allocation); });
            if (!context)
            {
                Immediate(record);
                return;
            }
            while (RetireOldestUploadLocked(false)) {}
            while (pendingUploads.size() >= MaxPendingUploads || pendingUploadBytes > MaxPendingUploadBytes)
                if (!RetireOldestUploadLocked(true))
                    break;
            PendingUpload upload;
            if (!idleUploads.empty())
            {
                upload = idleUploads.back();
                idleUploads.pop_back();
            }
            else
            {
                VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                allocate.commandPool = commandPool;
                allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                allocate.commandBufferCount = 1;
                Check(vkAllocateCommandBuffers(device, &allocate, &upload.command), "vkAllocateCommandBuffers(upload)");
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                if (const VkResult created = vkCreateFence(device, &fence, nullptr, &upload.fence); created != VK_SUCCESS)
                {
                    vkFreeCommandBuffers(device, commandPool, 1, &upload.command);
                    Check(created, "vkCreateFence(upload)");
                }
            }
            // Back to the idle list unless it is submitted.
            ScopeExit keepIdle([&] { idleUploads.push_back({upload.command, upload.fence}); });
            Check(vkResetCommandBuffer(upload.command, 0), "vkResetCommandBuffer(upload)");
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(vkBeginCommandBuffer(upload.command, &begin), "vkBeginCommandBuffer(upload)");
            record(upload.command);
            Check(vkEndCommandBuffer(upload.command), "vkEndCommandBuffer(upload)");
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &upload.command;
            Check(SubmitWithMemoryRetry(submit, upload.fence), "vkQueueSubmit(upload)");
            keepIdle.Dismiss();
            releaseStaging.Dismiss();
            VmaAllocationInfo stagingInfo{};
            vmaGetAllocationInfo(allocator, staging.allocation, &stagingInfo);
            upload.staging = staging.buffer;
            upload.stagingAllocation = staging.allocation;
            upload.stagingBytes = stagingInfo.size;
            pendingUploadBytes += upload.stagingBytes;
            pendingUploads.push_back(upload);
            // Read after the submit: a frame given a serial before this point but submitted after it only makes the
            // retirement later than it needs to be.
            const auto covering = std::atomic_ref(lastSubmittedSubmission).load(std::memory_order_acquire) + 1;
            for (auto current = uploadRetirement.load(); current < covering && !uploadRetirement.compare_exchange_weak(current, covering);) {}
        }

        // Rebuilds levels 1.. of `layerCount` layers from level 0 with linear blits. The image must be in
        // TRANSFER_DST_OPTIMAL (as after an upload); it is left there, so the caller's final transition still applies.
        void GenerateMipmaps(VkCommandBuffer command, const TextureResource &texture, std::uint32_t firstLayer, std::uint32_t layerCount)
        {
            const auto &descriptor = texture.descriptor;
            for (std::uint32_t level = 1; level < texture.mipLevels; ++level)
            {
                VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = texture.image;
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 1, firstLayer, layerCount};
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &barrier);
                VkImageBlit blit{};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, firstLayer, layerCount};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, firstLayer, layerCount};
                blit.srcOffsets[1] = {static_cast<int>(std::max(1u, descriptor.width >> (level - 1))),
                                      static_cast<int>(std::max(1u, descriptor.height >> (level - 1))), 1};
                blit.dstOffsets[1] = {static_cast<int>(std::max(1u, descriptor.width >> level)),
                                      static_cast<int>(std::max(1u, descriptor.height >> level)), 1};
                vkCmdBlitImage(command, texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                // Restore a uniform layout for the whole-image tracker and its final shader-read transition.
                std::swap(barrier.oldLayout, barrier.newLayout);
                std::swap(barrier.srcAccessMask, barrier.dstAccessMask);
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &barrier);
            }
        }

        // Whether linear blits can build `format`'s mips on this device.
        bool CanBlitMipmaps(VkFormat format) const
        {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &properties);
            constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            return (properties.optimalTilingFeatures & required) == required;
        }

        void Transition(VkCommandBuffer command, TextureResource &texture, VkImageLayout next,
                        VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess)
        {
            RecordTransition(command, texture, texture.layout, next, SourceStages(texture.accessStages),
                             destinationStage, destinationAccess);
            texture.layout = next;
            texture.accessStages = destinationStage;
        }

        void CreateBindlessTable(std::uint32_t capacity)
        {
            if (capacity == 0)
                return;
            // Compute too: ray-traced GI hits sample materials' textures (DDGIRayQueryTrace.slang).
            VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity,
                                                 VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
                                                     VK_SHADER_STAGE_COMPUTE_BIT,
                                                 nullptr};
            const VkDescriptorBindingFlags bindingFlags =
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
            VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
            flags.bindingCount = 1;
            flags.pBindingFlags = &bindingFlags;
            VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            layout.pNext = &flags;
            layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
            layout.bindingCount = 1;
            layout.pBindings = &binding;
            Check(vkCreateDescriptorSetLayout(device, &layout, nullptr, &bindless.layout), "vkCreateDescriptorSetLayout(bindless)");
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity};
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
            pool.maxSets = 1;
            pool.poolSizeCount = 1;
            pool.pPoolSizes = &size;
            Check(vkCreateDescriptorPool(device, &pool, nullptr, &bindless.pool), "vkCreateDescriptorPool(bindless)");
            VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            allocation.descriptorPool = bindless.pool;
            allocation.descriptorSetCount = 1;
            allocation.pSetLayouts = &bindless.layout;
            Check(vkAllocateDescriptorSets(device, &allocation, &bindless.set), "vkAllocateDescriptorSets(bindless)");
            bindless.capacity = capacity;
            bindless.textures.resize(capacity);
        }

        // The source scope of a barrier after accesses in `accessed` stages.
        [[nodiscard]] VkPipelineStageFlags SourceStages(VkPipelineStageFlags accessed) const noexcept
        {
            return conservativeBarriers || accessed == 0 ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : accessed;
        }

        // Records a whole-image transition from `previous`, after accesses in `sourceStages`, without touching the
        // tracked layout (parallel recorders track layouts themselves).
        static void RecordTransition(VkCommandBuffer command, const TextureResource &texture, VkImageLayout previous,
                                     VkImageLayout next, VkPipelineStageFlags sourceStages,
                                     VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess)
        {
            if (texture.bindlessReferences)
            {
                sourceStages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                if (next == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                {
                    destinationStage |= ShaderStages;
                    destinationAccess |= VK_ACCESS_SHADER_READ_BIT;
                }
            }
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.dstAccessMask = destinationAccess;
            barrier.oldLayout = previous;
            barrier.newLayout = next;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = texture.image;
            barrier.subresourceRange = {Aspect(texture), 0, texture.mipLevels, 0, texture.arrayLayers};
            barrier.srcAccessMask = previous == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : previous == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL   ? VK_ACCESS_TRANSFER_WRITE_BIT
                                                                                  : previous == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL     ? VK_ACCESS_TRANSFER_READ_BIT
                                                                                  : previous == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ? VK_ACCESS_SHADER_READ_BIT
                                                                                  : previous == VK_IMAGE_LAYOUT_GENERAL                  ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                                                                                  : texture.descriptor.format == Format::D32Float              ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                                                                                                                               : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            const VkPipelineStageFlags sourceStage = previous == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : sourceStages;
            vkCmdPipelineBarrier(command, sourceStage, destinationStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        }
    };

    // One GPU timestamp scope: its query pair and the CPU time spent recording it.
    struct VulkanTimestampScope
    {
        std::string name;
        std::uint32_t start = 0;
        std::uint32_t end = 0;
        float cpuMs = 0.0f;
    };

    // What a frame provides to every recorder writing into it. All members are safe to call from parallel
    // recorders on other threads.
    class VulkanFrameServices
    {
    public:
        struct Staging
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            std::size_t offset = 0;
            std::byte *mapped = nullptr;   // Already offset; `size` bytes are writable.
        };
        virtual ~VulkanFrameServices() = default;
        [[nodiscard]] virtual bool TimestampsEnabled() const noexcept = 0;
        [[nodiscard]] virtual VkQueryPool TimestampPool() const noexcept = 0;
        // Two consecutive query slots; false when the frame's pool is full.
        virtual bool ReserveTimestampPair(std::uint32_t &first) = 0;
        // Host-visible staging space, recycled once the frame's fence completes.
        virtual Staging ReserveStaging(std::size_t size) = 0;
        // A host-readable buffer of `size` bytes whose contents reach `callback` once the frame completes.
        virtual VkBuffer ReserveReadback(std::size_t size, ICommandContext::BufferReadbackCallback callback) = 0;
    };

    class VulkanRecorder;
    namespace
    {
        struct BarrierScope
        {
            VkPipelineStageFlags stages = 0;
            VkAccessFlags reads = 0, writes = 0;
        };

        BarrierScope TranslateBarrierAccess(BarrierAccess access)
        {
            BarrierScope scope;
            const auto add = [&](BarrierAccess flag, VkPipelineStageFlags stages, VkAccessFlags reads, VkAccessFlags writes)
            {
                if (!HasAny(access, flag))
                    return;
                scope.stages |= stages;
                scope.reads |= reads;
                scope.writes |= writes;
            };
            constexpr VkAccessFlags shaderReads = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
            add(BarrierAccess::IndirectCommandRead, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT, 0);
            add(BarrierAccess::VertexInputRead, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT, 0);
            add(BarrierAccess::VertexShaderRead, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, shaderReads, 0);
            add(BarrierAccess::FragmentShaderRead, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, shaderReads, 0);
            add(BarrierAccess::FragmentShaderWrite, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_ACCESS_SHADER_WRITE_BIT);
            add(BarrierAccess::ComputeShaderRead, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, shaderReads, 0);
            add(BarrierAccess::ComputeShaderWrite, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_ACCESS_SHADER_WRITE_BIT);
            add(BarrierAccess::TransferRead, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0);
            add(BarrierAccess::TransferWrite, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
            return scope;
        }

        // The recorder that device calls on this thread record into (buffer uploads); null means the frame context.
        thread_local VulkanRecorder *t_threadRecorder = nullptr;
    }

    // Records RHI commands into one Vulkan command buffer: binding and descriptor-set state, draws, dispatches,
    // barriers, uploads and GPU timestamp scopes. The frame context and parallel segment contexts share it; they
    // differ in where the command buffer, descriptor pool and cache come from, and in how image layouts are tracked.
    class VulkanRecorder : public ICommandContext
    {
    public:
        VulkanRecorder(VulkanDevice::Impl &impl, RenderDeviceTimingStats &stats, VulkanFrameServices &frame)
            : m_impl(impl), m_stats(stats), m_frameServices(frame)
        {
        }

        void BeginRendering(const RenderingInfo &info) override
        {
            if (m_rendering)
                throw std::logic_error("Vulkan rendering is already active");
            m_colors.clear();
            for (const auto handle : info.colorAttachments)
            {
                auto *color = m_impl.textures.Get(handle);
                if (!color)
                    throw std::invalid_argument("Invalid Vulkan color attachment");
                m_colors.push_back(color);
            }
            m_depth = m_impl.textures.Get(info.depthAttachment);
            if ((!info.attachmentless && m_colors.empty() && !m_depth) ||
                (info.depthAttachment && !m_depth))
                throw std::invalid_argument("Invalid Vulkan render attachments");
            if (!m_recording)
                throw std::logic_error("Vulkan rendering requires an open recording (BeginFrame, or a parallel context)");
            FlushBufferUploads();
            for (auto *color : m_colors)
                TransitionImage(*color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
            if (m_depth)
                TransitionImage(*m_depth, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

            std::vector<VkRenderingAttachmentInfo> colors(m_colors.size());
            for (std::size_t index = 0; index < m_colors.size(); ++index)
            {
                colors[index] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                colors[index].imageView = m_colors[index]->view;
                colors[index].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                colors[index].loadOp = info.clearColor ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
                colors[index].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                const float *clearValue = index < info.clearColorValues.size()
                                              ? info.clearColorValues[index].data()
                                              : info.clearColorValue;
                std::memcpy(colors[index].clearValue.color.float32, clearValue,
                            sizeof(info.clearColorValue));
            }
            VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            depth.imageView = m_depth ? m_depth->view : VK_NULL_HANDLE;
            depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depth.loadOp = info.clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depth.clearValue.depthStencil.depth = info.clearDepthValue;
            VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
            rendering.renderArea.extent = {info.width, info.height};
            rendering.layerCount = 1;
            rendering.colorAttachmentCount = static_cast<std::uint32_t>(colors.size());
            rendering.pColorAttachments = colors.data();
            rendering.pDepthAttachment = m_depth ? &depth : nullptr;
            vkCmdBeginRendering(CommandBuffer(), &rendering);
            SetViewport({0, 0, static_cast<float>(info.width), static_cast<float>(info.height), 0, 1});
            SetScissor({0, 0, info.width, info.height});
            m_rendering = true;
        }

        void EndRendering() override
        {
            if (!m_rendering)
                throw std::logic_error("Vulkan rendering is not active");
            vkCmdEndRendering(CommandBuffer());
            m_rendering = false;
        }

        void BeginGpuScope(std::string_view name) override
        {
            if (!m_recording || !m_frameServices.TimestampsEnabled())
                return;
            // Reserve both queries now, so a nested scope cannot consume its parent's end query.
            std::uint32_t first = 0;
            const bool available = m_frameServices.ReserveTimestampPair(first);
            m_activeScopes.push_back({std::string(name), first, first + 1, std::chrono::steady_clock::now(), available});
            if (available)
            {
                // Use completion timestamps at both boundaries. TOP-to-BOTTOM
                // scopes also charge unfinished preceding passes to every child.
                vkCmdWriteTimestamp(CommandBuffer(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_frameServices.TimestampPool(), first);
            }
        }

        void EndGpuScope() override
        {
            if (m_activeScopes.empty())
                return;
            const auto scope = std::move(m_activeScopes.back());
            m_activeScopes.pop_back();
            if (!scope.available)
                return;
            vkCmdWriteTimestamp(CommandBuffer(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_frameServices.TimestampPool(), scope.end);
            const float cpuMs = std::chrono::duration<float, std::milli>(
                                      std::chrono::steady_clock::now() - scope.cpuStart)
                                      .count();
            FinishTimestampScope({scope.name, scope.start, scope.end, cpuMs});
        }

        void SetViewport(const Viewport &v) override
        {
            VkViewport viewport{v.x, v.y + v.height, v.width, -v.height, v.minDepth, v.maxDepth};
            vkCmdSetViewport(CommandBuffer(), 0, 1, &viewport);
        }
        void SetScissor(const Scissor &s) override
        {
            VkRect2D scissor{{s.x, s.y}, {s.width, s.height}};
            vkCmdSetScissor(CommandBuffer(), 0, 1, &scissor);
        }
        // Vulkan 1.3 makes vkCmdSetCullMode core. Applied at the draw, after the deferred pipeline bind.
        void SetCullMode(CullMode mode) override { m_requestedCull = mode; }
        bool SupportsDynamicCullMode() const noexcept override { return true; }
        bool SupportsDepthRegionClear() const noexcept override { return true; }
        void ClearDepthRegion(const Scissor &region, float depth) override
        {
            if (!m_rendering || !m_depth) throw std::logic_error("Depth region clear requires a depth attachment");
            VkClearAttachment attachment{};
            attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            attachment.clearValue.depthStencil.depth = depth;
            VkClearRect rect{{{region.x, region.y}, {region.width, region.height}}, 0, 1};
            vkCmdClearAttachments(CommandBuffer(), 1, &attachment, 1, &rect);
        }

        bool SupportsColorRegionClear() const noexcept override { return true; }
        void ClearColorRegion(const Scissor &region, std::uint32_t index, const std::array<float, 4> &color) override
        {
            if (!m_rendering || index >= m_colors.size()) throw std::logic_error("Color region clear requires an active color attachment");
            VkClearAttachment attachment{};
            attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            attachment.colorAttachment = index;
            std::copy(color.begin(), color.end(), attachment.clearValue.color.float32);
            VkClearRect rect{{{region.x, region.y}, {region.width, region.height}}, 0, 1};
            vkCmdClearAttachments(CommandBuffer(), 1, &attachment, 1, &rect);
        }

        void BindPipeline(PipelineHandle handle) override
        {
            auto *pipeline = m_impl.pipelines.Get(handle);
            if (!pipeline)
                throw std::invalid_argument("Invalid or stale Vulkan pipeline");
            m_requestedCull.reset();
            if (m_pipeline != pipeline)
            {
                if (!m_pipeline || m_pipeline->layout != pipeline->layout || m_pipeline->compute != pipeline->compute)
                {
                    m_boundDescriptorSets.fill(VK_NULL_HANDLE);
                    m_boundBindlessLayout = VK_NULL_HANDLE;
                    m_boundDynamicOffsetCounts.fill(0);
                    m_boundPipelineLayout = pipeline->layout;
                    m_descriptorBindingsDirty = true;
                    m_descriptorSetsDirty.fill(true);
                }
                else
                {
                    // Shared layout: sets bound for the previous pipeline stay valid
                    // wherever both pipelines read the same RHI slots.
                    for (std::size_t set = 0; set < m_descriptorSetsDirty.size(); ++set)
                        if (!SameSetBindings(*m_pipeline, *pipeline, set))
                        {
                            m_descriptorSetsDirty[set] = true;
                            m_descriptorBindingsDirty = true;
                        }
                }
                m_pipeline = pipeline;
                // The driver pipeline binds with the first draw or dispatch: a pipeline bound only for its resource
                // layout (resources bind before draws choose their own pipelines) never waits for its compile.
                m_pipelineBindPending = true;
            }
        }
        void BindVertexBuffer(BufferHandle handle, std::size_t offset) override
        {
            auto *resource = m_impl.buffers.Get(handle);
            if (!resource || (resource->usage != BufferUsage::Vertex && resource->usage != BufferUsage::VertexStorage))
                throw std::invalid_argument("Invalid Vulkan vertex buffer (index=" +
                    std::to_string(handle.index) + ", generation=" + std::to_string(handle.generation) +
                    ", pipeline='" + (m_pipeline ? m_pipeline->descriptor.debugName : std::string("none")) +
                    "', " + (resource ? "wrong buffer usage" : "missing or expired handle") + ")");
            if (m_boundVertexBuffer == handle && m_boundVertexOffset == offset)
                return;
            const VkDeviceSize vkOffset = offset;
            vkCmdBindVertexBuffers(CommandBuffer(), 0, 1, &resource->buffer, &vkOffset);
            m_boundVertexBuffer = handle;
            m_boundVertexOffset = offset;
        }
        void BindIndexBuffer(BufferHandle handle, Format format, std::size_t offset) override
        {
            auto *resource = m_impl.buffers.Get(handle);
            if (!resource || resource->usage != BufferUsage::Index || format != Format::R32Uint)
                throw std::invalid_argument("Invalid Vulkan index buffer");
            if (m_boundIndexBuffer == handle && m_boundIndexOffset == offset)
                return;
            vkCmdBindIndexBuffer(CommandBuffer(), resource->buffer, offset, VK_INDEX_TYPE_UINT32);
            m_boundIndexBuffer = handle;
            m_boundIndexOffset = offset;
        }
        void BindUniformBuffer(std::uint32_t slot, BufferHandle handle) override
        {
            auto *resource = m_impl.buffers.Get(handle);
            if (slot >= MaxResourceSlots)
                throw std::invalid_argument("Vulkan uniform binding slot is out of range");
            if (!resource)
                throw std::invalid_argument("Invalid or stale Vulkan uniform buffer");
            if (resource->usage != BufferUsage::Uniform)
                throw std::invalid_argument("Vulkan buffer was not created for uniform usage");
            auto *previous = m_impl.buffers.Get(m_uniformBuffers[slot]);
            // Dynamic offsets select the individual buffer contents. The descriptor itself only
            // changes when its range changes, so equally-sized per-draw buffers can share a set.
            if (!previous || previous->size != resource->size)
                MarkDescriptorBindingDirty(ResourceBindingType::UniformBuffer, slot);
            m_uniformBuffers[slot] = handle;
            const auto offset = m_impl.EnsureUniformResident(*resource);
            if (offset > std::numeric_limits<std::uint32_t>::max())
                throw std::runtime_error("Vulkan dynamic uniform offset exceeds uint32 range");
            m_uniformDynamicOffsets[slot] = static_cast<std::uint32_t>(offset);
        }
        void BindTexture(std::uint32_t slot, TextureHandle textureHandle, SamplerHandle samplerHandle) override
        {
            auto *texture = m_impl.textures.Get(textureHandle);
            auto *sampler = m_impl.samplers.Get(samplerHandle);
            if (slot >= MaxResourceSlots || !texture || !sampler)
                throw std::invalid_argument("Invalid Vulkan texture binding (slot " + std::to_string(slot) + ": " +
                    (!texture ? "missing texture" : !sampler ? "missing sampler" : "out of range") + ", texture " +
                    std::to_string(textureHandle.index) + "/" + std::to_string(textureHandle.generation) + ", pipeline " +
                    (m_pipeline ? m_pipeline->descriptor.debugName : std::string("none")) + ")");
            if (texture->descriptor.usage != TextureUsage::Sampled && !texture->descriptor.sampled)
                throw std::invalid_argument("Vulkan texture was not created with sampled usage");
            RequireImageLayout(*texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, ShaderReadStages(),
                                  VK_ACCESS_SHADER_READ_BIT);
            if (m_sampledTextures[slot] != textureHandle || m_samplers[slot] != samplerHandle)
                MarkDescriptorBindingDirty(ResourceBindingType::SampledTexture, slot);
            m_sampledTextures[slot] = textureHandle;
            m_samplers[slot] = samplerHandle;
        }
        void BindStorageImage(std::uint32_t slot, TextureHandle textureHandle, std::uint32_t mipLevel) override
        {
            auto *texture = m_impl.textures.Get(textureHandle);
            if (slot >= MaxResourceSlots || !texture || !texture->descriptor.storage ||
                mipLevel >= texture->mipLevels)
                throw std::invalid_argument("Invalid Vulkan storage image binding");
            RequireImageLayout(*texture, VK_IMAGE_LAYOUT_GENERAL, ShaderStages,
                                  VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            if (m_storageImages[slot] != textureHandle || m_storageMipLevels[slot] != mipLevel)
                MarkDescriptorBindingDirty(ResourceBindingType::StorageImage, slot);
            m_storageImages[slot] = textureHandle;
            m_storageMipLevels[slot] = mipLevel;
        }
        void Draw(std::uint32_t count, std::uint32_t firstVertex) override
        {
            PrepareDraw();
            vkCmdDraw(CommandBuffer(), count, 1, firstVertex, 0);
            ++m_stats.drawCalls;
        }

        void DrawIndexed(std::uint32_t count, std::uint32_t firstIndex, std::int32_t vertexOffset) override
        {
            PrepareDraw();
            vkCmdDrawIndexed(CommandBuffer(), count, 1, firstIndex, vertexOffset, 0);
            ++m_stats.indexedDrawCalls;
        }
        void DrawIndexedInstanced(std::uint32_t count, std::uint32_t instanceCount,
                                  std::uint32_t firstIndex, std::int32_t vertexOffset, std::uint32_t firstInstance) override
        {
            PrepareDraw();
            vkCmdDrawIndexed(CommandBuffer(), count, instanceCount, firstIndex, vertexOffset, firstInstance);
            ++m_stats.indexedDrawCalls;
        }
        bool SupportsFirstInstance() const noexcept override { return true; }
        bool SupportsGpuOcclusionCulling() const noexcept override
        {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(m_impl.physicalDevice, &properties);
            return properties.limits.maxPerStageDescriptorStorageBuffers >= 4;
        }
        bool SupportsGpuDrivenShadows() const noexcept override
        {
            VkPhysicalDeviceFeatures features{};
            vkGetPhysicalDeviceFeatures(m_impl.physicalDevice, &features);
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(m_impl.physicalDevice, &properties);
            return features.shaderClipDistance == VK_TRUE && properties.limits.maxClipDistances >= 4 &&
                   properties.limits.maxPerStageDescriptorStorageBuffers >= 6;
        }
        void BindAccelerationStructure(std::uint32_t slot, AccelerationStructureHandle handle) override
        {
            auto *structure = m_impl.accelerationStructures.Get(handle);
            if (slot >= MaxResourceSlots || !structure || !structure->topLevel)
                throw std::invalid_argument("Invalid Vulkan top-level acceleration structure");
            if (m_accelerationStructures[slot] != handle)
                MarkDescriptorBindingDirty(ResourceBindingType::AccelerationStructure, slot);
            m_accelerationStructures[slot] = handle;
        }
        // Orders acceleration structure builds against everything that may touch their inputs or results: uploads
        // and compute writes to geometry before, ray queries and further builds after. Coarse, as builds are rare.
        void AccelerationStructureBarrier()
        {
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                                    VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                                    VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            const VkPipelineStageFlags stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            vkCmdPipelineBarrier(CommandBuffer(), stages, stages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }
        void BuildBottomLevelAccelerationStructure(AccelerationStructureHandle handle) override
        {
            auto *structure = m_impl.accelerationStructures.Get(handle);
            if (m_rendering || !structure || structure->topLevel)
                throw std::logic_error("Vulkan bottom-level builds need a bottom-level structure outside rendering");
            FlushBufferUploads();
            std::vector<VkAccelerationStructureGeometryKHR> geometries;
            std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
            for (const auto &source : structure->geometries)
            {
                auto *vertices = m_impl.buffers.Get(source.vertices);
                auto *indices = m_impl.buffers.Get(source.indices);
                if (!vertices || !indices)
                    throw std::logic_error("Vulkan bottom-level geometry buffer was destroyed");
                VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
                geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                geometry.flags = source.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
                auto &triangles = geometry.geometry.triangles;
                triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
                triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
                triangles.vertexData.deviceAddress = m_impl.BufferAddress(vertices->buffer) + source.vertexOffset;
                triangles.vertexStride = source.vertexStride;
                triangles.maxVertex = source.vertexCount > 0 ? source.vertexCount - 1 : 0;
                triangles.indexType = VK_INDEX_TYPE_UINT32;
                triangles.indexData.deviceAddress = m_impl.BufferAddress(indices->buffer) + source.indexOffset;
                geometries.push_back(geometry);
                ranges.push_back({source.indexCount / 3, 0, 0, 0});
            }
            VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
            build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            build.dstAccelerationStructure = structure->structure;
            build.geometryCount = static_cast<std::uint32_t>(geometries.size());
            build.pGeometries = geometries.data();
            build.scratchData.deviceAddress = structure->scratch.address;
            const auto *rangePointer = ranges.data();
            AccelerationStructureBarrier();
            vkCmdBuildAccelerationStructuresKHR(CommandBuffer(), 1, &build, &rangePointer);
            AccelerationStructureBarrier();
        }
        void BuildTopLevelAccelerationStructure(AccelerationStructureHandle handle,
                                                std::span<const AccelerationStructureInstance> instances) override
        {
            auto *structure = m_impl.accelerationStructures.Get(handle);
            if (m_rendering || !structure || !structure->topLevel || instances.size() > structure->maxInstances)
                throw std::logic_error("Vulkan top-level builds need a top-level structure large enough, outside rendering");
            FlushBufferUploads();
            const auto region = static_cast<VkDeviceSize>(m_impl.activeFrameIndex % AccelerationInstanceFrames) * structure->maxInstances;
            auto *written = static_cast<VkAccelerationStructureInstanceKHR *>(structure->instances.mapped) + region;
            // Instances arrive in runs of one bottom level (a foliage cell's thousands); resolve each run once.
            AccelerationStructureHandle resolved{};
            VkDeviceAddress reference = 0;
            for (std::size_t index = 0; index < instances.size(); ++index)
            {
                const auto &instance = instances[index];
                if (index == 0 || instance.bottomLevel != resolved)
                {
                    auto *bottom = m_impl.accelerationStructures.Get(instance.bottomLevel);
                    if (!bottom || bottom->topLevel)
                        throw std::logic_error("Vulkan top-level instance names no bottom-level structure");
                    resolved = instance.bottomLevel;
                    reference = bottom->address;
                }
                VkAccelerationStructureInstanceKHR record{};
                std::memcpy(record.transform.matrix, instance.transform.data(), sizeof(record.transform.matrix));
                record.instanceCustomIndex = instance.customIndex & 0xFFFFFFu;
                record.mask = instance.mask;
                record.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
                record.accelerationStructureReference = reference;
                written[index] = record;
            }
            vmaFlushAllocation(m_impl.allocator, structure->instances.allocation,
                               region * sizeof(VkAccelerationStructureInstanceKHR),
                               instances.size() * sizeof(VkAccelerationStructureInstanceKHR));
            VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
            geometry.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
            geometry.geometry.instances.data.deviceAddress =
                structure->instances.address + region * sizeof(VkAccelerationStructureInstanceKHR);
            VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
            build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
            build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            build.dstAccelerationStructure = structure->structure;
            build.geometryCount = 1;
            build.pGeometries = &geometry;
            build.scratchData.deviceAddress = structure->scratch.address;
            const VkAccelerationStructureBuildRangeInfoKHR range{static_cast<std::uint32_t>(instances.size()), 0, 0, 0};
            const auto *rangePointer = &range;
            AccelerationStructureBarrier();
            vkCmdBuildAccelerationStructuresKHR(CommandBuffer(), 1, &build, &rangePointer);
            AccelerationStructureBarrier();
        }
        void BindStorageBuffer(std::uint32_t slot, BufferHandle handle) override
        {
            auto *buffer = m_impl.buffers.Get(handle);
            if (slot >= MaxResourceSlots || !buffer ||
                (buffer->usage != BufferUsage::Storage && buffer->usage != BufferUsage::VertexStorage))
                throw std::invalid_argument("Invalid Vulkan storage buffer");
            if (m_storageBuffers[slot] != handle) MarkDescriptorBindingDirty(ResourceBindingType::StorageBuffer, slot);
            m_storageBuffers[slot] = handle;
        }
        void DrawIndexedIndirect(BufferHandle handle, std::size_t offset) override
        {
            auto *buffer = m_impl.buffers.Get(handle);
            if (!buffer || buffer->usage != BufferUsage::Storage || offset % 4 ||
                offset > buffer->size || buffer->size - offset < sizeof(VkDrawIndexedIndirectCommand))
                throw std::invalid_argument("Invalid Vulkan indexed indirect draw");
            PrepareDraw();
            vkCmdDrawIndexedIndirect(CommandBuffer(), buffer->buffer, offset, 1, sizeof(VkDrawIndexedIndirectCommand));
            ++m_stats.indexedDrawCalls;
        }

        std::uint32_t MaxIndexedIndirectBatchSize() const noexcept override
        { return m_impl.maxIndexedIndirectBatchSize; }

        void DrawIndexedIndirectBatch(BufferHandle handle, std::size_t offset, std::uint32_t count) override
        {
            auto *buffer = m_impl.buffers.Get(handle);
            if (!count || count > MaxIndexedIndirectBatchSize() || !buffer || buffer->usage != BufferUsage::Storage ||
                offset % 4 || offset > buffer->size || count > (buffer->size - offset) / sizeof(VkDrawIndexedIndirectCommand))
                throw std::invalid_argument("Invalid Vulkan indexed indirect batch");
            PrepareDraw();
            vkCmdDrawIndexedIndirect(CommandBuffer(), buffer->buffer, offset, count, sizeof(VkDrawIndexedIndirectCommand));
            ++m_stats.indexedDrawCalls;
        }

        bool SupportsIndirectCount() const noexcept override { return m_impl.indirectCount; }

        void DrawIndexedIndirectCount(BufferHandle handle, std::size_t offset, BufferHandle countHandle,
                                      std::size_t countOffset, std::uint32_t maxCount) override
        {
            auto *buffer = m_impl.buffers.Get(handle);
            auto *counts = m_impl.buffers.Get(countHandle);
            if (!m_impl.indirectCount || !maxCount || maxCount > MaxIndexedIndirectBatchSize() || !buffer || !counts ||
                buffer->usage != BufferUsage::Storage || counts->usage != BufferUsage::Storage || offset % 4 ||
                countOffset % 4 || offset > buffer->size ||
                maxCount > (buffer->size - offset) / sizeof(VkDrawIndexedIndirectCommand) ||
                countOffset > counts->size || counts->size - countOffset < sizeof(std::uint32_t))
                throw std::invalid_argument("Invalid Vulkan indexed indirect-count draw");
            PrepareDraw();
            vkCmdDrawIndexedIndirectCount(CommandBuffer(), buffer->buffer, offset, counts->buffer, countOffset, maxCount,
                                          sizeof(VkDrawIndexedIndirectCommand));
            ++m_stats.indexedDrawCalls;
        }

        [[nodiscard]] bool CanRecordUploads() const noexcept { return m_recording && !m_rendering; }

        // Queues a buffer update recorded outside rendering. Consecutive updates record together, between one
        // barrier pair, before the next command that could read them (FlushBufferUploads); an update overlapping a
        // queued one records the queue first, so writes keep their order.
        void QueueBufferUpload(VkBuffer destination, std::size_t offset, std::span<const std::byte> data)
        {
            if (!CanRecordUploads())
                throw std::logic_error("Recorded buffer uploads require frame recording outside rendering");
            if (data.empty())
                return;
            for (const auto &queued : m_pendingUploads)
                if (queued.destination == destination && offset < queued.offset + queued.size &&
                    queued.offset < offset + data.size())
                {
                    FlushBufferUploads();
                    break;
                }
            PendingUpload upload{destination, offset, data.size()};
            // Large inline updates copy megabytes into the driver's command pool and make both recording and
            // its next reset expensive. Keep small updates inline; stream large payloads through staging, which
            // is frame-local and append-only so CPU writes never reach data an earlier frame still reads.
            if (data.size() > MaxInlineUploadBytes)
            {
                const auto staging = m_frameServices.ReserveStaging(data.size());
                std::memcpy(staging.mapped, data.data(), data.size());
                upload.staging = staging.buffer;
                upload.source = staging.offset;
            }
            else
            {
                upload.source = m_pendingUploadBytes.size();
                m_pendingUploadBytes.insert(m_pendingUploadBytes.end(), data.begin(), data.end());
            }
            m_pendingUploads.push_back(upload);
        }

        // Records queued buffer uploads. Earlier reads and writes of any buffer finish before the copies, which
        // finish before anything later reads them.
        void FlushBufferUploads()
        {
            if (m_pendingUploads.empty())
                return;
            const VkCommandBuffer commandBuffer = CommandBuffer();
            constexpr VkAccessFlags consumers = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &before, 0, nullptr, 0, nullptr);
            for (const auto &upload : m_pendingUploads)
            {
                if (upload.staging)
                {
                    const VkBufferCopy copy{upload.source, upload.offset, upload.size};
                    vkCmdCopyBuffer(commandBuffer, upload.staging, upload.destination, 1, &copy);
                }
                else
                    vkCmdUpdateBuffer(commandBuffer, upload.destination, upload.offset, upload.size,
                                      m_pendingUploadBytes.data() + upload.source);
            }
            VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            after.dstAccessMask = consumers;
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0, 1, &after, 0, nullptr, 0, nullptr);
            m_stats.bufferUploads += m_pendingUploads.size();
            ++m_stats.bufferUploadBatches;
            m_pendingUploads.clear();
            m_pendingUploadBytes.clear();
        }

        bool QueueBufferReadback(BufferHandle source, std::size_t size, BufferReadbackCallback callback) override
        {
            auto *buffer = m_impl.buffers.Get(source);
            if (!m_recording || m_rendering || !buffer ||
                (buffer->usage != BufferUsage::Storage && buffer->usage != BufferUsage::VertexStorage) || size > buffer->size || !size)
                return false;
            FlushBufferUploads();
            const VkBuffer destination = m_frameServices.ReserveReadback(size, std::move(callback));
            VkBufferCopy copy{0, 0, size};
            vkCmdCopyBuffer(CommandBuffer(), buffer->buffer, destination, 1, &copy);
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(CommandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &barrier, 0, nullptr, 0, nullptr);
            return true;
        }

        void Dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z) override
        {
            if (m_rendering || !m_pipeline || !m_pipeline->compute)
                throw std::logic_error("Vulkan compute dispatch requires a compute pipeline outside rendering");
            FlushBufferUploads();
            PrepareDraw();
            vkCmdDispatch(CommandBuffer(), x, y, z);
            ++m_stats.dispatchCalls;
        }
        void PipelineBarrier(BarrierAccess before, BarrierAccess after) override
        {
            if (m_impl.conservativeBarriers)
            {
                ShaderMemoryBarrier();
                return;
            }
            FlushBufferUploads();
            const auto source = TranslateBarrierAccess(before);
            const auto destination = TranslateBarrierAccess(after);
            // Reads need only an execution dependency; writes must also become available to the later accesses.
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = source.writes;
            barrier.dstAccessMask = source.writes ? destination.reads | destination.writes : 0;
            vkCmdPipelineBarrier(CommandBuffer(), source.stages ? source.stages : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 destination.stages ? destination.stages : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                                 barrier.srcAccessMask ? 1u : 0u, &barrier, 0, nullptr, 0, nullptr);
        }
        void ShaderMemoryBarrier() override
        {
            FlushBufferUploads();
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                                    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                    VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
            vkCmdPipelineBarrier(CommandBuffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }
        void ComputeImageBarrier(std::span<const TextureHandle> images) override
        {
            FlushBufferUploads();
            std::array<VkImageMemoryBarrier, 16> barriers{};
            while (!images.empty())
            {
                const auto count = std::min(images.size(), barriers.size());
                for (std::size_t index = 0; index < count; ++index)
                {
                    auto *texture = m_impl.textures.Get(images[index]);
                    if (!texture || !texture->descriptor.storage)
                        throw std::invalid_argument("Invalid Vulkan compute barrier image");
                    auto &barrier = barriers[index];
                    barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                    barrier.oldLayout = barrier.newLayout = ImageLayout(*texture);
                    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = texture->image;
                    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, texture->mipLevels, 0, 1};
                }
                vkCmdPipelineBarrier(CommandBuffer(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    0, 0, nullptr, 0, nullptr, static_cast<std::uint32_t>(count), barriers.data());
                images = images.subspan(count);
            }
        }
        [[nodiscard]] bool SupportsTextureLayerCopy() const noexcept override { return true; }
        void CopyTextureToLayer(TextureHandle sourceHandle, TextureHandle destinationHandle, std::uint32_t layer) override
        {
            auto *source = m_impl.textures.Get(sourceHandle);
            auto *destination = m_impl.textures.Get(destinationHandle);
            const auto colour = [](const TextureResource &texture) {
                return texture.descriptor.format != Format::D32Float && texture.descriptor.depth == 1;
            };
            if (!source || !destination || source == destination || !colour(*source) || !colour(*destination) ||
                layer >= std::max(destination->arrayLayers, 1u) || source->descriptor.width > destination->descriptor.width ||
                source->descriptor.height > destination->descriptor.height)
                throw std::invalid_argument("Invalid Vulkan texture layer copy");
            FlushBufferUploads();
            TransitionImage(*source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            TransitionImage(*destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_ACCESS_TRANSFER_WRITE_BIT);
            // A blit at the same size: an exact copy that may convert the format (RGBA32F and RGBA16F both blit).
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = {static_cast<std::int32_t>(source->descriptor.width),
                                  static_cast<std::int32_t>(source->descriptor.height), 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1};
            blit.dstOffsets[1] = blit.srcOffsets[1];
            vkCmdBlitImage(CommandBuffer(), source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        }
        void ClearStorageImageUint(TextureHandle textureHandle, std::uint32_t value) override
        {
            auto *texture = m_impl.textures.Get(textureHandle);
            if (!texture || !texture->descriptor.storage || texture->descriptor.format != Format::R32Uint)
                throw std::invalid_argument("Vulkan uint clear requires an R32Uint storage image");
            FlushBufferUploads();
            TransitionImage(*texture, VK_IMAGE_LAYOUT_GENERAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkClearColorValue clear{};
            clear.uint32[0] = value;
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, texture->mipLevels, 0, 1};
            vkCmdClearColorImage(CommandBuffer(), texture->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                    VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(CommandBuffer(), VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }

        // For commands recorded outside the RHI; queued uploads record first, keeping their order.
        [[nodiscard]] VkCommandBuffer NativeCommandBuffer()
        {
            if (!m_recording || m_rendering)
                return VK_NULL_HANDLE;
            FlushBufferUploads();
            return CommandBuffer();
        }

        void InvalidateAfterExternalCommands()
        {
            m_pipeline = nullptr;
            m_boundPipelineLayout = VK_NULL_HANDLE;
            m_boundDescriptorSets.fill(VK_NULL_HANDLE);
            m_boundBindlessLayout = VK_NULL_HANDLE;
            m_boundDynamicOffsetCounts.fill(0);
            m_lastDescriptorKeyValid.fill(false);
            m_descriptorBindingsDirty = true;
            m_descriptorSetsDirty.fill(true);
        }

        // A new command buffer continues the recording: slot bindings persist, but the pipeline (rebind it) and
        // every Vulkan binding must be recorded again.
        void ForgetCommandBufferState()
        {
            InvalidateAfterExternalCommands();
            m_boundVertexBuffer = {};
            m_boundIndexBuffer = {};
        }

        void BindToCurrentThread() override { t_threadRecorder = this; }
        void UnbindFromCurrentThread() override
        {
            if (t_threadRecorder == this)
                t_threadRecorder = nullptr;
        }

    protected:
        static constexpr std::size_t FrameCount = 3;
        static constexpr std::size_t MaxDescriptorSets = 32;
        // Bindings in one pipeline across all sets (translucent lit pipelines, with forward DDGI, use about 50).
        static constexpr std::size_t MaxDescriptorBindings = 64;
        // Slots 0..31 cover existing lighting; slot 32 is glass's opaque SSR snapshot; 33 onwards the lit
        // pipelines' optional surface textures (BasicRenderer::SurfaceTextureSlot) and area-light tables.
        static constexpr std::size_t MaxResourceSlots = 64;
        static constexpr std::size_t MaxCachedDescriptorSetsPerFrame = 8192;
        static constexpr std::uint32_t MaxTimestampQueries = 256;
        static constexpr std::size_t MaxInlineUploadBytes = 65536; // vkCmdUpdateBuffer's limit
        struct PendingUpload
        {
            VkBuffer destination = VK_NULL_HANDLE;
            VkDeviceSize offset = 0, size = 0;
            VkBuffer staging = VK_NULL_HANDLE; // else the bytes start at `source` in m_pendingUploadBytes
            VkDeviceSize source = 0;
        };
        std::vector<PendingUpload> m_pendingUploads;
        std::vector<std::byte> m_pendingUploadBytes;
        // Image layouts as this recorder sees them, and transitions recorded into its command buffer.
        virtual VkImageLayout ImageLayout(TextureResource &texture) = 0;
        virtual void TransitionImage(TextureResource &texture, VkImageLayout next,
                                     VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) = 0;
        // Ensures `layout`, recording a transition only when the image is in another one (a parallel recorder
        // turns its first use into an entry requirement instead, so it never records one inside rendering).
        virtual void RequireImageLayout(TextureResource &texture, VkImageLayout layout,
                                        VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) = 0;
        virtual void FinishTimestampScope(VulkanTimestampScope scope) = 0;

        // Shader stages that may read a sampled texture bound now (see ShaderStages).
        [[nodiscard]] static constexpr VkPipelineStageFlags ShaderReadStages() noexcept { return ShaderStages; }

        // Forgets every bound pipeline, descriptor set and buffer: a new command buffer starts with none.
        void ResetBindingState()
        {
            m_lastDescriptorKeyValid.fill(false);
            m_boundDescriptorSets.fill(VK_NULL_HANDLE);
            m_boundBindlessLayout = VK_NULL_HANDLE;
            m_boundDynamicOffsetCounts.fill(0);
            m_boundPipelineLayout = VK_NULL_HANDLE;
            m_descriptorBindingsDirty = true;
            m_descriptorSetsDirty.fill(true);
            m_boundVertexBuffer = {};
            m_boundIndexBuffer = {};
            m_boundVertexOffset = 0;
            m_boundIndexOffset = 0;
            m_pipeline = nullptr;
        }

        struct DescriptorSetKey
        {
            VkDescriptorSetLayout layout = VK_NULL_HANDLE;
            // Each of the 32 supported bindings may contribute a texture and sampler.
            std::array<std::uint64_t, 80> resources{};
            std::uint8_t resourceCount = 0;
            // Entries past resourceCount are unused and excluded, matching the hash.
            bool operator==(const DescriptorSetKey &other) const noexcept
            {
                return layout == other.layout && resourceCount == other.resourceCount &&
                       std::equal(resources.begin(), resources.begin() + resourceCount, other.resources.begin());
            }
        };
        struct DescriptorSetKeyHash
        {
            std::size_t operator()(const DescriptorSetKey &key) const noexcept
            {
                std::size_t hash = std::hash<VkDescriptorSetLayout>{}(key.layout);
                for (std::uint8_t index = 0; index < key.resourceCount; ++index)
                    hash ^= std::hash<std::uint64_t>{}(key.resources[index]) + 0x9e3779b9u + (hash << 6u) + (hash >> 2u);
                return hash;
            }
        };
        template <typename Tag>
        static std::uint64_t EncodeHandle(Handle<Tag> handle) noexcept
        {
            return (static_cast<std::uint64_t>(handle.generation) << 32u) | handle.index;
        }

        // Resources bind to slots whether or not a pipeline is bound (after a parallel section none is): the next
        // BindPipeline marks every set dirty, and a draw still requires a pipeline.
        void MarkDescriptorBindingDirty(ResourceBindingType type, std::uint32_t slot)
        {
            if (!m_pipeline)
                return;
            // Slots are a typed RHI namespace (texture 16 and uniform 16 are
            // distinct). A pipeline change invalidates every set separately.
            for (std::size_t set = 0; set < std::min(m_pipeline->bindingsBySet.size(), m_descriptorSetsDirty.size()); ++set)
                for (const auto &binding : m_pipeline->bindingsBySet[set])
                    if (binding.type == type && binding.slot == slot)
                    {
                        m_descriptorSetsDirty[set] = true;
                        m_descriptorBindingsDirty = true;
                        break;
                    }
        }

        void PrepareDraw()
        {
            if (!m_pipeline || (!m_pipeline->compute && !m_rendering))
                throw std::logic_error("Vulkan draw requires active rendering and pipeline");
            if (m_pipelineBindPending)
            {
                vkCmdBindPipeline(CommandBuffer(), m_pipeline->compute ? VK_PIPELINE_BIND_POINT_COMPUTE
                                                                       : VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  ResolvePipeline(*m_pipeline));
                m_pipelineBindPending = false;
                m_appliedCull.reset(); // a bound pipeline's dynamic cull mode is unset until set
            }
            if (!m_pipeline->compute && m_pipeline->descriptor.dynamicCullMode)
            {
                const auto cull = m_requestedCull.value_or(m_pipeline->descriptor.cullMode);
                if (m_appliedCull != cull)
                {
                    vkCmdSetCullMode(CommandBuffer(), cull == CullMode::None    ? VK_CULL_MODE_NONE
                                                      : cull == CullMode::Front ? VK_CULL_MODE_FRONT_BIT
                                                                                : VK_CULL_MODE_BACK_BIT);
                    m_appliedCull = cull;
                }
            }
            const auto setCount = m_pipeline->descriptorSetCount;
            if (setCount > MaxDescriptorSets || m_pipeline->resourceBindings.size() > MaxDescriptorBindings)
                throw std::logic_error("Vulkan pipeline exceeds fixed descriptor scratch capacity");
            // Clean draws only rebind changed dynamic offsets; timing them would
            // cost more clock reads than the work itself, so only set preparation is timed.
            if (!m_descriptorBindingsDirty)
            {
                BindPreparedDescriptorSets();
                return;
            }
            const auto descriptorStart = std::chrono::steady_clock::now();
            std::array<VkDescriptorSet, MaxDescriptorSets> sets{};
            std::array<bool, MaxDescriptorSets> newlyAllocated{};
            std::array<DescriptorSetKey, MaxDescriptorSets> keys{};
            std::array<std::uint32_t, MaxDescriptorBindings> dynamicOffsets{};
            std::array<std::size_t, MaxDescriptorSets> dynamicOffsetStarts{};
            std::array<std::size_t, MaxDescriptorSets> dynamicOffsetCounts{};
            std::size_t dynamicOffsetCount = 0;
            std::array<VkDescriptorSetLayout, MaxDescriptorSets> layoutsToAllocate{};
            std::array<std::size_t, MaxDescriptorSets> allocatedSetIndices{};
            std::size_t allocationCount = 0;
            for (std::size_t setIndex = 0; setIndex < setCount; ++setIndex)
            {
                const auto layout = m_pipeline->setLayouts[setIndex];
                auto &key = keys[setIndex];
                key.layout = layout;
                dynamicOffsetStarts[setIndex] = dynamicOffsetCount;
                if (!m_descriptorSetsDirty[setIndex])
                {
                    sets[setIndex] = m_preparedDescriptorSets[setIndex];
                    for (const auto slot : m_pipeline->dynamicUniformSlotsBySet[setIndex])
                        dynamicOffsets[dynamicOffsetCount++] = m_uniformDynamicOffsets[slot];
                    dynamicOffsetCounts[setIndex] = dynamicOffsetCount - dynamicOffsetStarts[setIndex];
                    continue;
                }
                for (const auto &binding : m_pipeline->bindingsBySet[setIndex])
                {
                    if (binding.type == ResourceBindingType::UniformBuffer)
                    {
                        auto *buffer = binding.slot < MaxResourceSlots
                                           ? m_impl.buffers.Get(m_uniformBuffers[binding.slot])
                                           : nullptr;
                        if (!buffer)
                            throw std::logic_error("Vulkan draw has an incomplete uniform binding (slot " +
                                                   std::to_string(binding.slot) + ", pipeline '" +
                                                   m_pipeline->descriptor.debugName + "')");
                        dynamicOffsets[dynamicOffsetCount++] = m_uniformDynamicOffsets[binding.slot];
                        key.resources[key.resourceCount++] = buffer->size;
                    }
                    else if (binding.type == ResourceBindingType::StorageBuffer)
                    {
                        if (binding.slot >= MaxResourceSlots || !m_storageBuffers[binding.slot])
                            throw std::logic_error("Vulkan draw has an incomplete storage buffer binding (slot " +
                                                   std::to_string(binding.slot) + ", pipeline '" +
                                                   m_pipeline->descriptor.debugName + "')");
                        key.resources[key.resourceCount++] = EncodeHandle(m_storageBuffers[binding.slot]);
                    }
                    else if (binding.type == ResourceBindingType::AccelerationStructure)
                    {
                        if (binding.slot >= MaxResourceSlots || !m_accelerationStructures[binding.slot])
                            throw std::logic_error("Vulkan draw has an incomplete acceleration structure binding (slot " +
                                                   std::to_string(binding.slot) + ", pipeline '" +
                                                   m_pipeline->descriptor.debugName + "')");
                        key.resources[key.resourceCount++] = EncodeHandle(m_accelerationStructures[binding.slot]);
                    }
                    else if (binding.type == ResourceBindingType::SampledTexture)
                    {
                        if (binding.slot >= MaxResourceSlots || !m_sampledTextures[binding.slot] || !m_samplers[binding.slot])
                            throw std::logic_error("Vulkan draw has an incomplete texture binding (slot " +
                                                   std::to_string(binding.slot) + ", pipeline '" +
                                                   m_pipeline->descriptor.debugName + "')");
                        if (key.resourceCount + 2 > key.resources.size())
                            throw std::logic_error("Vulkan descriptor set exceeds fixed cache key capacity");
                        key.resources[key.resourceCount++] = EncodeHandle(m_sampledTextures[binding.slot]);
                        key.resources[key.resourceCount++] = EncodeHandle(m_samplers[binding.slot]);
                    }
                    else
                    {
                        if (binding.slot >= MaxResourceSlots || !m_storageImages[binding.slot])
                            throw std::logic_error("Vulkan command has an incomplete storage image binding at slot " +
                                                   std::to_string(binding.slot));
                        key.resources[key.resourceCount++] = EncodeHandle(m_storageImages[binding.slot]);
                        key.resources[key.resourceCount++] = m_storageMipLevels[binding.slot];
                    }
                }
                dynamicOffsetCounts[setIndex] = dynamicOffsetCount - dynamicOffsetStarts[setIndex];
                if (m_lastDescriptorKeyValid[setIndex] && m_lastDescriptorKeys[setIndex] == key)
                {
                    sets[setIndex] = m_lastDescriptorSets[setIndex];
                    continue;
                }
                if (const auto found = m_descriptorSetCache->find(key); found != m_descriptorSetCache->end())
                {
                    sets[setIndex] = found->second;
                    m_lastDescriptorKeys[setIndex] = key;
                    m_lastDescriptorSets[setIndex] = found->second;
                    m_lastDescriptorKeyValid[setIndex] = true;
                    continue;
                }
                layoutsToAllocate[allocationCount] = layout;
                allocatedSetIndices[allocationCount++] = setIndex;
            }
            if (allocationCount != 0)
            {
                std::array<VkDescriptorSet, MaxDescriptorSets> allocatedSets{};
                VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                allocation.descriptorSetCount = static_cast<std::uint32_t>(allocationCount);
                allocation.pSetLayouts = layoutsToAllocate.data();
                Check(DescriptorPools().Allocate(m_impl.device, allocation, allocatedSets.data()),
                      "vkAllocateDescriptorSets(draw)");
                ++m_stats.descriptorAllocationCalls;
                m_stats.descriptorSetsAllocated += allocationCount;
                for (std::size_t allocationIndex = 0; allocationIndex < allocationCount; ++allocationIndex)
                {
                    const auto setIndex = allocatedSetIndices[allocationIndex];
                    sets[setIndex] = allocatedSets[allocationIndex];
                    newlyAllocated[setIndex] = true;
                    m_descriptorSetCache->emplace(keys[setIndex], allocatedSets[allocationIndex]);
                    m_lastDescriptorKeys[setIndex] = keys[setIndex];
                    m_lastDescriptorSets[setIndex] = allocatedSets[allocationIndex];
                    m_lastDescriptorKeyValid[setIndex] = true;
                }
            }
            std::array<VkDescriptorBufferInfo, MaxDescriptorBindings> buffers{};
            std::array<VkDescriptorImageInfo, MaxDescriptorBindings> images{};
            std::array<VkWriteDescriptorSet, MaxDescriptorBindings> writes{};
            std::array<VkWriteDescriptorSetAccelerationStructureKHR, MaxDescriptorBindings> structureWrites{};
            std::array<VkAccelerationStructureKHR, MaxDescriptorBindings> structures{};
            std::size_t bufferCount = 0, imageCount = 0, writeCount = 0, structureCount = 0;
            for (std::size_t setIndex = 0; setIndex < setCount; ++setIndex)
            {
                if (!newlyAllocated[setIndex])
                    continue;
                for (const auto &binding : m_pipeline->bindingsBySet[setIndex])
                {
                    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    write.dstSet = sets[setIndex];
                    write.dstBinding = binding.binding;
                    write.descriptorCount = 1;
                    if (binding.type == ResourceBindingType::UniformBuffer)
                    {
                        auto *buffer = m_impl.buffers.Get(m_uniformBuffers[binding.slot]);
                        buffers[bufferCount] = {m_impl.uniformArenas[m_impl.activeFrameIndex].buffer, 0, buffer->size};
                        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                        write.pBufferInfo = &buffers[bufferCount++];
                    }
                    else if (binding.type == ResourceBindingType::StorageBuffer)
                    {
                        auto *buffer = m_impl.buffers.Get(m_storageBuffers[binding.slot]);
                        buffers[bufferCount] = {buffer->buffer, 0, buffer->size};
                        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                        write.pBufferInfo = &buffers[bufferCount++];
                    }
                    else if (binding.type == ResourceBindingType::AccelerationStructure)
                    {
                        structures[structureCount] = m_impl.accelerationStructures.Get(m_accelerationStructures[binding.slot])->structure;
                        auto &structureWrite = structureWrites[structureCount];
                        structureWrite = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
                        structureWrite.accelerationStructureCount = 1;
                        structureWrite.pAccelerationStructures = &structures[structureCount++];
                        write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
                        write.pNext = &structureWrite;
                    }
                    else if (binding.type == ResourceBindingType::SampledTexture)
                    {
                        auto *texture = m_impl.textures.Get(m_sampledTextures[binding.slot]);
                        auto *sampler = m_impl.samplers.Get(m_samplers[binding.slot]);
                        images[imageCount] = {sampler->sampler, texture->view, ImageLayout(*texture)};
                        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                        write.pImageInfo = &images[imageCount++];
                    }
                    else
                    {
                        auto *texture = m_impl.textures.Get(m_storageImages[binding.slot]);
                        images[imageCount] = {VK_NULL_HANDLE,
                                             texture->storageViews[m_storageMipLevels[binding.slot]],
                                             VK_IMAGE_LAYOUT_GENERAL};
                        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                        write.pImageInfo = &images[imageCount++];
                    }
                    writes[writeCount++] = write;
                }
            }
            if (writeCount != 0)
                vkUpdateDescriptorSets(m_impl.device, static_cast<std::uint32_t>(writeCount), writes.data(), 0, nullptr);
            m_stats.descriptorWrites += writeCount;
            for (std::size_t setIndex = 0; setIndex < setCount; ++setIndex)
            {
                const auto offsetStart = dynamicOffsetStarts[setIndex];
                const auto offsetCount = dynamicOffsetCounts[setIndex];
                const bool offsetsMatch = m_boundDynamicOffsetCounts[setIndex] == offsetCount &&
                                          std::equal(dynamicOffsets.begin() + offsetStart,
                                                     dynamicOffsets.begin() + offsetStart + offsetCount,
                                                     m_boundDynamicOffsets[setIndex].begin());
                if (m_boundPipelineLayout == m_pipeline->layout &&
                    m_boundDescriptorSets[setIndex] == sets[setIndex] && offsetsMatch)
                    continue;
                vkCmdBindDescriptorSets(CommandBuffer(), m_pipeline->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline->layout,
                                        static_cast<std::uint32_t>(setIndex), 1, &sets[setIndex],
                                        static_cast<std::uint32_t>(offsetCount), dynamicOffsets.data() + offsetStart);
                ++m_stats.descriptorBindCalls;
                ++m_descriptorBindGeneration;
                m_boundDescriptorSets[setIndex] = sets[setIndex];
                m_boundDynamicOffsetCounts[setIndex] = offsetCount;
                std::copy_n(dynamicOffsets.begin() + offsetStart, offsetCount,
                            m_boundDynamicOffsets[setIndex].begin());
            }
            m_boundPipelineLayout = m_pipeline->layout;
            BindBindlessTextures();
            std::copy_n(sets.begin(), setCount, m_preparedDescriptorSets.begin());
            m_descriptorBindingsDirty = false;
            m_descriptorSetsDirty.fill(false);
            m_stats.descriptorCpuMs += std::chrono::duration<float, std::milli>(
                                                      std::chrono::steady_clock::now() - descriptorStart)
                                                      .count();
        }

        void BindPreparedDescriptorSets()
        {
            std::array<std::uint32_t, MaxDescriptorBindings> dynamicOffsets{};
            std::size_t dynamicOffsetCount = 0;
            for (std::size_t setIndex = 0; setIndex < m_pipeline->descriptorSetCount; ++setIndex)
            {
                const auto offsetStart = dynamicOffsetCount;
                for (const auto slot : m_pipeline->dynamicUniformSlotsBySet[setIndex])
                {
                    dynamicOffsets[dynamicOffsetCount++] = m_uniformDynamicOffsets[slot];
                }
                const auto offsetCount = dynamicOffsetCount - offsetStart;
                const bool offsetsMatch = m_boundDynamicOffsetCounts[setIndex] == offsetCount &&
                                          std::equal(dynamicOffsets.begin() + offsetStart,
                                                     dynamicOffsets.begin() + dynamicOffsetCount,
                                                     m_boundDynamicOffsets[setIndex].begin());
                if (m_boundPipelineLayout == m_pipeline->layout &&
                    m_boundDescriptorSets[setIndex] == m_preparedDescriptorSets[setIndex] && offsetsMatch)
                    continue;
                vkCmdBindDescriptorSets(CommandBuffer(), m_pipeline->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline->layout,
                                        static_cast<std::uint32_t>(setIndex), 1, &m_preparedDescriptorSets[setIndex],
                                        static_cast<std::uint32_t>(offsetCount), dynamicOffsets.data() + offsetStart);
                ++m_stats.descriptorBindCalls;
                ++m_descriptorBindGeneration;
                m_boundDescriptorSets[setIndex] = m_preparedDescriptorSets[setIndex];
                m_boundDynamicOffsetCounts[setIndex] = offsetCount;
                std::copy_n(dynamicOffsets.begin() + offsetStart, offsetCount,
                            m_boundDynamicOffsets[setIndex].begin());
            }
            m_boundPipelineLayout = m_pipeline->layout;
            BindBindlessTextures();
        }

        // Binds the bindless table for a pipeline that reads it. Binding any lower set with another layout may
        // disturb it, so it is rebound whenever the per-draw sets were.
        void BindBindlessTextures()
        {
            if (!m_pipeline->bindlessTextures || (m_boundBindlessLayout == m_pipeline->layout &&
                                                  m_boundBindlessSetsGeneration == m_descriptorBindGeneration))
                return;
            vkCmdBindDescriptorSets(CommandBuffer(),
                                    m_pipeline->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_pipeline->layout, BindlessTextureSet, 1, &m_impl.bindless.set, 0, nullptr);
            ++m_stats.descriptorBindCalls;
            m_boundBindlessLayout = m_pipeline->layout;
            m_boundBindlessSetsGeneration = m_descriptorBindGeneration;
        }
        using DescriptorSetCache = std::unordered_map<DescriptorSetKey, VkDescriptorSet, DescriptorSetKeyHash>;

        [[nodiscard]] VkCommandBuffer CommandBuffer() const { return m_commandBuffer; }
        [[nodiscard]] DescriptorPoolChain &DescriptorPools() const { return *m_descriptorPools; }

        VulkanDevice::Impl &m_impl;
        RenderDeviceTimingStats &m_stats;
        VulkanFrameServices &m_frameServices;
        VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
        DescriptorPoolChain *m_descriptorPools = nullptr;
        PipelineResource *m_pipeline = nullptr;
        // m_pipeline's driver pipeline is not bound to the command buffer yet (BindPipeline, PrepareDraw).
        bool m_pipelineBindPending = false;
        std::optional<CullMode> m_requestedCull, m_appliedCull;
        VkPipelineLayout m_boundBindlessLayout = VK_NULL_HANDLE;
        std::uint64_t m_descriptorBindGeneration = 0, m_boundBindlessSetsGeneration = 0;
        std::vector<TextureResource *> m_colors;
        TextureResource *m_depth = nullptr;
        std::array<BufferHandle, MaxResourceSlots> m_uniformBuffers{};
        std::array<std::uint32_t, MaxResourceSlots> m_uniformDynamicOffsets{};
        std::array<TextureHandle, MaxResourceSlots> m_sampledTextures{};
        std::array<BufferHandle, MaxResourceSlots> m_storageBuffers{};
        std::array<AccelerationStructureHandle, MaxResourceSlots> m_accelerationStructures{};
        std::array<TextureHandle, MaxResourceSlots> m_storageImages{};
        std::array<std::uint32_t, MaxResourceSlots> m_storageMipLevels{};
        std::array<SamplerHandle, MaxResourceSlots> m_samplers{};
        DescriptorSetCache *m_descriptorSetCache = nullptr;
        std::array<DescriptorSetKey, MaxDescriptorSets> m_lastDescriptorKeys{};
        std::array<VkDescriptorSet, MaxDescriptorSets> m_lastDescriptorSets{};
        std::array<bool, MaxDescriptorSets> m_lastDescriptorKeyValid{};
        std::array<VkDescriptorSet, MaxDescriptorSets> m_boundDescriptorSets{};
        std::array<VkDescriptorSet, MaxDescriptorSets> m_preparedDescriptorSets{};
        std::array<std::array<std::uint32_t, MaxDescriptorBindings>, MaxDescriptorSets> m_boundDynamicOffsets{};
        std::array<std::size_t, MaxDescriptorSets> m_boundDynamicOffsetCounts{};
        BufferHandle m_boundVertexBuffer{};
        BufferHandle m_boundIndexBuffer{};
        std::size_t m_boundVertexOffset = 0;
        std::size_t m_boundIndexOffset = 0;
        VkPipelineLayout m_boundPipelineLayout = VK_NULL_HANDLE;
        bool m_descriptorBindingsDirty = true;
        std::array<bool, MaxDescriptorSets> m_descriptorSetsDirty{};
        bool m_recording = false;
        bool m_rendering = false;
        struct ActiveScope
        {
            std::string name;
            std::uint32_t start, end;
            std::chrono::steady_clock::time_point cpuStart;
            bool available;
        };
        std::vector<ActiveScope> m_activeScopes;
    };

    // A parallel recording context: a secondary command buffer recorded on a worker thread and executed by the frame
    // context, in order, when the parallel section ends. Image layouts are tracked locally, starting from each image's
    // layout when the section began (or the layout its first transition asks for); before executing the segment the
    // frame context transitions every image into the layout the segment assumed, then adopts its final layouts.
    class VulkanSegmentContext final : public VulkanRecorder
    {
    public:
        struct LayoutUse
        {
            VkImageLayout assumed = VK_IMAGE_LAYOUT_UNDEFINED;   // At the segment's start.
            VkImageLayout current = VK_IMAGE_LAYOUT_UNDEFINED;   // At its end.
            VkPipelineStageFlags stages = 0;                     // Accesses since the segment's last barrier on it.
        };

        VulkanSegmentContext(VulkanDevice::Impl &impl, VulkanFrameServices &frame)
            : VulkanRecorder(impl, m_ownStats, frame)
        {
            for (auto &slot : m_slots)
            {
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                pool.queueFamilyIndex = m_impl.queueFamily;
                Check(vkCreateCommandPool(m_impl.device, &pool, nullptr, &slot.commandPool), "vkCreateCommandPool(segment)");
                slot.descriptorPools.Create(m_impl.device, "vkCreateDescriptorPool(segment)", m_impl.rayTracing);
            }
        }

        ~VulkanSegmentContext() override
        {
            UnbindFromCurrentThread();
            for (auto &slot : m_slots)
            {
                slot.descriptorPools.Destroy(m_impl.device);
                if (slot.commandPool)
                    vkDestroyCommandPool(m_impl.device, slot.commandPool, nullptr);
            }
        }

        VulkanSegmentContext(const VulkanSegmentContext &) = delete;
        VulkanSegmentContext &operator=(const VulkanSegmentContext &) = delete;

        // Starts recording one parallel section of frame `frameSerial` in frame slot `slot`, whose previous use the
        // frame context has already waited for. A frame may hold several sections (a camera stack renders each
        // camera with its own): the pools are recycled only by a frame's first section, and every section records
        // into a command buffer of its own, since earlier ones are still pending in the frame's primary.
        void Begin(std::size_t slot, std::uint64_t frameSerial)
        {
            auto &resources = m_slots[slot];
            if (resources.frameSerial != frameSerial)
            {
                resources.frameSerial = frameSerial;
                resources.nextCommandBuffer = 0;
                Check(vkResetCommandPool(m_impl.device, resources.commandPool, 0), "vkResetCommandPool(segment)");
                if (resources.resetRequested.exchange(false) ||
                    resources.descriptorCache.size() >= MaxCachedDescriptorSetsPerFrame)
                {
                    resources.descriptorPools.Reset(m_impl.device, "vkResetDescriptorPool(segment)");
                    resources.descriptorCache.clear();
                }
            }
            if (resources.nextCommandBuffer == resources.commandBuffers.size())
            {
                VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                command.commandPool = resources.commandPool;
                command.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
                command.commandBufferCount = 1;
                VkCommandBuffer buffer = VK_NULL_HANDLE;
                Check(vkAllocateCommandBuffers(m_impl.device, &command, &buffer), "vkAllocateCommandBuffers(segment)");
                resources.commandBuffers.push_back(buffer);
            }
            m_ownStats = {};
            m_layouts.clear();
            m_scopes.clear();
            m_activeScopes.clear();
            ResetBindingState();
            m_descriptorSetCache = &resources.descriptorCache;
            m_descriptorPools = &resources.descriptorPools;
            m_commandBuffer = resources.commandBuffers[resources.nextCommandBuffer++];
            VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            begin.pInheritanceInfo = &inheritance;
            Check(vkBeginCommandBuffer(m_commandBuffer, &begin), "vkBeginCommandBuffer(segment)");
            m_rendering = false;
            m_recording = true;
        }

        // Closes open rendering and scopes and ends the command buffer, ready for the frame context to execute.
        void Finish()
        {
            if (!m_recording)
                return;
            if (m_rendering)
                EndRendering();
            while (!m_activeScopes.empty())
                EndGpuScope();
            FlushBufferUploads();
            Check(vkEndCommandBuffer(m_commandBuffer), "vkEndCommandBuffer(segment)");
            m_recording = false;
            UnbindFromCurrentThread();
        }

        void RequestDescriptorReset() noexcept
        {
            for (auto &slot : m_slots)
                slot.resetRequested.store(true);
        }

        [[nodiscard]] VkCommandBuffer RecordedCommands() const noexcept { return m_commandBuffer; }
        [[nodiscard]] const std::unordered_map<TextureResource *, LayoutUse> &Layouts() const noexcept { return m_layouts; }
        [[nodiscard]] std::vector<VulkanTimestampScope> &Scopes() noexcept { return m_scopes; }
        [[nodiscard]] const RenderDeviceTimingStats &RecordedStats() const noexcept { return m_ownStats; }

    protected:
        VkImageLayout ImageLayout(TextureResource &texture) override
        {
            // Nothing writes tracked layouts while a parallel section records.
            return m_layouts.try_emplace(&texture, LayoutUse{texture.layout, texture.layout, 0}).first->second.current;
        }

        void TransitionImage(TextureResource &texture, VkImageLayout next,
                             VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) override
        {
            const auto found = m_layouts.find(&texture);
            if (found == m_layouts.end())
            {
                // First use: the frame context transitions the image before the segment runs.
                m_layouts.emplace(&texture, LayoutUse{next, next, destinationStage});
                return;
            }
            // The segment's entry barrier orders accesses before it; only the segment's own count here. A layout
            // only read so far (ImageLayout) has no recorded stages and stays conservative.
            VulkanDevice::Impl::RecordTransition(CommandBuffer(), texture, found->second.current, next,
                                                 m_impl.SourceStages(found->second.stages), destinationStage,
                                                 destinationAccess);
            found->second.current = next;
            found->second.stages = destinationStage;
        }

        void RequireImageLayout(TextureResource &texture, VkImageLayout layout,
                                VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) override
        {
            const auto found = m_layouts.find(&texture);
            if (found == m_layouts.end())
                m_layouts.emplace(&texture, LayoutUse{layout, layout, destinationStage});
            else if (found->second.current != layout)
                TransitionImage(texture, layout, destinationStage, destinationAccess);
            else
                found->second.stages |= destinationStage;
        }

        void FinishTimestampScope(VulkanTimestampScope scope) override { m_scopes.push_back(std::move(scope)); }

    private:
        struct Slot
        {
            VkCommandPool commandPool = VK_NULL_HANDLE;
            std::vector<VkCommandBuffer> commandBuffers;   // One per parallel section of the frame.
            std::size_t nextCommandBuffer = 0;
            std::uint64_t frameSerial = 0;                // The frame these resources were last recycled for.
            DescriptorPoolChain descriptorPools;
            DescriptorSetCache descriptorCache;
            std::atomic<bool> resetRequested{false};
        };
        std::array<Slot, FrameCount> m_slots;
        RenderDeviceTimingStats m_ownStats;
        std::unordered_map<TextureResource *, LayoutUse> m_layouts;
        std::vector<VulkanTimestampScope> m_scopes;
    };

    // Owns the frame: its command buffer, fence, descriptor pools, staging and timestamp queries, its submission,
    // and the parallel recording sections that execute inside it.
    // Records async compute (ICommandContext::BeginAsyncCompute) into primary command buffers of the async queue's
    // family, one frame slot at a time. It binds buffers only, so images never need a layout or ownership change on
    // this queue, and leaves GPU timestamps to the graphics frame.
    class VulkanAsyncComputeContext final : public VulkanRecorder
    {
    public:
        VulkanAsyncComputeContext(VulkanDevice::Impl &impl, VulkanFrameServices &frame)
            : VulkanRecorder(impl, m_ownStats, frame)
        {
            for (auto &slot : m_slots)
            {
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                pool.queueFamilyIndex = m_impl.sharedQueueFamilies[1];
                Check(vkCreateCommandPool(m_impl.device, &pool, nullptr, &slot.commandPool), "vkCreateCommandPool(async compute)");
                slot.descriptorPools.Create(m_impl.device, "vkCreateDescriptorPool(async compute)", m_impl.rayTracing);
            }
        }

        ~VulkanAsyncComputeContext() override
        {
            for (auto &slot : m_slots)
            {
                slot.descriptorPools.Destroy(m_impl.device);
                if (slot.commandPool)
                    vkDestroyCommandPool(m_impl.device, slot.commandPool, nullptr);
            }
        }

        VulkanAsyncComputeContext(const VulkanAsyncComputeContext &) = delete;
        VulkanAsyncComputeContext &operator=(const VulkanAsyncComputeContext &) = delete;

        // Starts recording async work of frame `frameSerial` in frame slot `slot` (whose previous use completed),
        // to run once graphics timeline value `after` is reached.
        void Begin(std::size_t slot, std::uint64_t frameSerial, std::uint64_t after)
        {
            auto &resources = m_slots[slot];
            if (resources.frameSerial != frameSerial)
            {
                resources.frameSerial = frameSerial;
                resources.nextCommandBuffer = 0;
                Check(vkResetCommandPool(m_impl.device, resources.commandPool, 0), "vkResetCommandPool(async compute)");
                if (resources.descriptorCache.size() >= MaxCachedDescriptorSetsPerFrame)
                {
                    resources.descriptorPools.Reset(m_impl.device, "vkResetDescriptorPool(async compute)");
                    resources.descriptorCache.clear();
                }
            }
            if (resources.nextCommandBuffer == resources.commandBuffers.size())
            {
                VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                command.commandPool = resources.commandPool;
                command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                command.commandBufferCount = 1;
                VkCommandBuffer buffer = VK_NULL_HANDLE;
                Check(vkAllocateCommandBuffers(m_impl.device, &command, &buffer), "vkAllocateCommandBuffers(async compute)");
                resources.commandBuffers.push_back(buffer);
            }
            m_ownStats = {};
            m_after = after;
            ForgetCommandBufferState();
            m_descriptorSetCache = &resources.descriptorCache;
            m_descriptorPools = &resources.descriptorPools;
            m_commandBuffer = resources.commandBuffers[resources.nextCommandBuffer++];
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(vkBeginCommandBuffer(m_commandBuffer, &begin), "vkBeginCommandBuffer(async compute)");
            m_rendering = false;
            m_recording = true;
        }

        // Ends and submits the recording. Returns the compute timeline value signalled when it completes.
        std::uint64_t SubmitRecording()
        {
            FlushBufferUploads();
            Check(vkEndCommandBuffer(m_commandBuffer), "vkEndCommandBuffer(async compute)");
            m_recording = false;
            // Uniform contents bound while recording live in the frame's host-written arena.
            m_impl.FlushUniformArena();
            const std::uint64_t signal = ++m_impl.computeTimelineValue;
            const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
            timeline.waitSemaphoreValueCount = m_after ? 1u : 0u;
            timeline.pWaitSemaphoreValues = &m_after;
            timeline.signalSemaphoreValueCount = 1;
            timeline.pSignalSemaphoreValues = &signal;
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.pNext = &timeline;
            submit.waitSemaphoreCount = m_after ? 1u : 0u;
            submit.pWaitSemaphores = &m_impl.graphicsTimeline;
            submit.pWaitDstStageMask = &waitStage;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &m_commandBuffer;
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &m_impl.computeTimeline;
            std::lock_guard queueLock(m_impl.queueMutex);
            Check(vkQueueSubmit(m_impl.asyncQueue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit(async compute)");
            return signal;
        }

        [[nodiscard]] const RenderDeviceTimingStats &RecordedStats() const noexcept { return m_ownStats; }

        // Graphics stages do not exist on this queue; the graphics timeline orders work against them.
        void PipelineBarrier(BarrierAccess before, BarrierAccess after) override
        {
            constexpr auto queueAccess = BarrierAccess::Compute | BarrierAccess::Transfer;
            before = before & queueAccess;
            after = after & queueAccess;
            if (before != BarrierAccess::None && after != BarrierAccess::None)
                VulkanRecorder::PipelineBarrier(before, after);
        }
        void BeginGpuScope(std::string_view) override {}
        void EndGpuScope() override {}
        void BeginRendering(const RenderingInfo &) override { throw std::logic_error(ImagesUnsupported); }
        void BindTexture(std::uint32_t, TextureHandle, SamplerHandle) override { throw std::logic_error(ImagesUnsupported); }
        void BindStorageImage(std::uint32_t, TextureHandle, std::uint32_t) override { throw std::logic_error(ImagesUnsupported); }
        void ComputeImageBarrier(std::span<const TextureHandle>) override { throw std::logic_error(ImagesUnsupported); }
        void ClearStorageImageUint(TextureHandle, std::uint32_t) override { throw std::logic_error(ImagesUnsupported); }
        [[nodiscard]] bool SupportsTextureLayerCopy() const noexcept override { return false; }
        void CopyTextureToLayer(TextureHandle, TextureHandle, std::uint32_t) override { throw std::logic_error(ImagesUnsupported); }
        bool QueueBufferReadback(BufferHandle, std::size_t, BufferReadbackCallback) override { return false; }

    protected:
        VkImageLayout ImageLayout(TextureResource &) override { throw std::logic_error(ImagesUnsupported); }
        void TransitionImage(TextureResource &, VkImageLayout, VkPipelineStageFlags, VkAccessFlags) override
        { throw std::logic_error(ImagesUnsupported); }
        void RequireImageLayout(TextureResource &, VkImageLayout, VkPipelineStageFlags, VkAccessFlags) override
        { throw std::logic_error(ImagesUnsupported); }
        void FinishTimestampScope(VulkanTimestampScope) override {}

    private:
        static constexpr const char *ImagesUnsupported = "Vulkan async compute records buffers only";
        struct Slot
        {
            VkCommandPool commandPool = VK_NULL_HANDLE;
            std::vector<VkCommandBuffer> commandBuffers;   // One per async section of the frame.
            std::size_t nextCommandBuffer = 0;
            std::uint64_t frameSerial = 0;
            DescriptorPoolChain descriptorPools;
            DescriptorSetCache descriptorCache;
        };
        std::array<Slot, FrameCount> m_slots;
        RenderDeviceTimingStats m_ownStats;
        std::uint64_t m_after = 0;
    };

    class VulkanCommandContext final : private VulkanFrameServices, public VulkanRecorder
    {
    public:
        explicit VulkanCommandContext(VulkanDevice::Impl &impl) : VulkanRecorder(impl, impl.timingStats, *this)
        {
            for (auto &frame : m_frames)
            {
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                pool.queueFamilyIndex = m_impl.queueFamily;
                Check(vkCreateCommandPool(m_impl.device, &pool, nullptr, &frame.commandPool), "vkCreateCommandPool(frame)");
                VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                command.commandPool = frame.commandPool;
                command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                command.commandBufferCount = 1;
                Check(vkAllocateCommandBuffers(m_impl.device, &command, &frame.commandBuffer), "vkAllocateCommandBuffers(frame)");
                frame.descriptorPools.Create(m_impl.device, "vkCreateDescriptorPool(frame)", m_impl.rayTracing);
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
                Check(vkCreateFence(m_impl.device, &fence, nullptr, &frame.fence), "vkCreateFence(frame)");
                VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
                queries.queryCount = MaxTimestampQueries;
                Check(vkCreateQueryPool(m_impl.device, &queries, nullptr, &frame.queryPool), "vkCreateQueryPool(frame)");
            }
            if (m_impl.asyncQueue)
                m_async = std::make_unique<VulkanAsyncComputeContext>(m_impl, static_cast<VulkanFrameServices &>(*this));
        }

        ~VulkanCommandContext() override
        {
            m_segments.clear();
            m_async.reset();
            for (auto &frame : m_frames)
            {
                for (auto &readback : frame.readbacks)
                    vmaDestroyBuffer(m_impl.allocator, readback.buffer, readback.allocation);
                for (auto &upload : frame.uploads)
                    if (upload.buffer) vmaDestroyBuffer(m_impl.allocator, upload.buffer, upload.allocation);
                if (frame.fence)
                    vkDestroyFence(m_impl.device, frame.fence, nullptr);
                if (frame.queryPool)
                    vkDestroyQueryPool(m_impl.device, frame.queryPool, nullptr);
                frame.descriptorPools.Destroy(m_impl.device);
                if (frame.commandPool)
                    vkDestroyCommandPool(m_impl.device, frame.commandPool, nullptr);
            }
        }

        void BeginFrame(std::string_view submissionLabel = {}) override
        {
            if (m_frameOpen)
                throw std::logic_error("Vulkan frame is already recording");
            auto &frame = m_frames[m_frameIndex];
            const auto waitStart = std::chrono::steady_clock::now();
            core::CpuScope fenceScope("Scene fence wait", core::CpuCategory::Wait);
            Check(vkWaitForFences(m_impl.device, 1, &frame.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(frame)");
            fenceScope.End();
            m_impl.timingStats.frameFenceWaitMs = std::chrono::duration<float, std::milli>(
                                                      std::chrono::steady_clock::now() - waitStart)
                                                      .count();
            for (auto &readback : frame.readbacks)
            {
                if (!readback.callback) continue;
                vmaInvalidateAllocation(m_impl.allocator, readback.allocation, 0, readback.size);
                readback.callback({static_cast<const std::byte *>(readback.mapped), readback.size});
                readback.callback = {};
            }
            frame.readbackCursor = 0;
            frame.uploadCursor = 0;
            for (auto &upload : frame.uploads) upload.used = 0;
            ResolveTimestamps(frame);
            if (frame.submissionSerial != 0)
                m_impl.completedSubmission = std::max(m_impl.completedSubmission, frame.submissionSerial);
            m_impl.timingStats.descriptorAllocationCalls = 0;
            m_impl.timingStats.descriptorSetsAllocated = 0;
            m_impl.timingStats.descriptorWrites = 0;
            m_impl.timingStats.descriptorBindCalls = 0;
            m_impl.timingStats.drawCalls = 0;
            m_impl.timingStats.indexedDrawCalls = 0;
            m_impl.timingStats.dispatchCalls = 0;
            m_impl.timingStats.bufferUploads = 0;
            m_impl.timingStats.bufferUploadBatches = 0;
            m_impl.timingStats.uniformBytesUploaded = 0;
            m_impl.timingStats.persistentUniformBytesUploaded = 0;
            m_impl.timingStats.descriptorCpuMs = 0.0f;
            m_impl.timingStats.uniformUploadCpuMs = 0.0f;
            m_impl.ResetUniformStats();
            {
                core::CpuScope resetScope("Vulkan command pool reset", core::CpuCategory::Rendering);
                Check(vkResetCommandPool(m_impl.device, frame.commandPool, 0), "vkResetCommandPool(frame)");
            }
            auto &descriptorCache = m_descriptorSetCaches[m_frameIndex];
            if (m_descriptorPoolResetPending[m_frameIndex] ||
                descriptorCache.size() >= MaxCachedDescriptorSetsPerFrame)
            {
                frame.descriptorPools.Reset(m_impl.device, "vkResetDescriptorPool(cache capacity)");
                descriptorCache.clear();
                m_descriptorPoolResetPending[m_frameIndex] = false;
            }
            {
                std::lock_guard lock(m_impl.sharedMutex);
                m_impl.CollectDeferredResources(m_impl.completedSubmission);
            }
            m_impl.BeginUniformFrame(m_frameIndex);
            // Descriptor sets are owned by the corresponding in-flight frame pool.
            // Retaining each frame's cache across fence-protected reuse avoids rebuilding
            // identical material and pass sets every frame. Dynamic uniform offsets remain
            // frame-local and are supplied when the cached sets are bound.
            ResetBindingState();
            m_descriptorSetCache = &descriptorCache;
            m_descriptorPools = &frame.descriptorPools;
            m_commandBuffer = frame.commandBuffer;
            frame.nextSplitCommandBuffer = 0;
            m_pendingWaits.clear();
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(vkBeginCommandBuffer(frame.commandBuffer, &begin), "vkBeginCommandBuffer(frame)");
            frame.profilingEnabled = m_gpuProfilingEnabled;
            if (frame.profilingEnabled)
            {
                vkCmdResetQueryPool(frame.commandBuffer, frame.queryPool, 0, MaxTimestampQueries);
                vkCmdWriteTimestamp(frame.commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, frame.queryPool, 0);
            }
            frame.nextQuery.store(2, std::memory_order_relaxed);
            frame.scopes.clear();
            frame.hasTimestamps = false;
            frame.submissionLabel = submissionLabel.empty() ? "Unlabelled" : std::string(submissionLabel);
            m_impl.activeFrameIndex = m_frameIndex;
            m_executable = false;
            m_recording = true;
            m_frameOpen = true;
            ++m_frameSerial;
            // Updates and destruction other threads requested while the last frame recorded apply before this one.
            m_impl.RunDeferredWork();
        }

        void InvalidateDescriptorCaches()
        {
            for (std::size_t index = 0; index < FrameCount; ++index)
            {
                m_descriptorSetCaches[index].clear();
                // A pool may still be referenced by its frame-slot command
                // buffer. Recycle it only after BeginFrame has waited for that
                // slot's fence.
                m_descriptorPoolResetPending[index] = true;
            }
            if (!m_frameOpen)
                m_descriptorSetCache = nullptr;
            m_lastDescriptorKeyValid.fill(false);
            m_boundDescriptorSets.fill(VK_NULL_HANDLE);
            m_boundBindlessLayout = VK_NULL_HANDLE;
            // Parallel contexts may be recording on other threads: they reset when they next begin.
            for (auto &segment : m_segments)
                segment->RequestDescriptorReset();
        }

        void SetGpuProfilingEnabled(bool enabled) override { m_gpuProfilingEnabled = enabled; }

        void Submit() override
        {
            core::CpuScope submitScope("Vulkan scene submission", core::CpuCategory::Rendering);
            if (m_rendering)
                throw std::logic_error("Cannot submit while Vulkan rendering is active");
            if (m_parallel)
                throw std::logic_error("Cannot submit during parallel recording");
            if (!m_frameOpen)
                return;
            // The frame's fence must cover its async work.
            if (m_asyncOpen)
                EndAsyncCompute(BarrierAccess::All);
            auto &frame = m_frames[m_frameIndex];
            while (!m_activeScopes.empty())
                EndGpuScope();
            if (!m_executable)
            {
                if (m_recording)
                    FlushBufferUploads();
                FlushHostWrites();
                if (frame.profilingEnabled)
                {
                    vkCmdWriteTimestamp(m_commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, frame.queryPool, 1);
                    frame.hasTimestamps = true;
                }
                { core::CpuScope scope("Vulkan end command buffer", core::CpuCategory::Rendering);
                  Check(vkEndCommandBuffer(m_commandBuffer), "vkEndCommandBuffer"); }
                m_executable = true;
            }
            { core::CpuScope scope("Vulkan queue submit", core::CpuCategory::Rendering);
              // Frame setup can allocate and throw before m_recording is set.
              // Leave its fence signalled until work is ready to be queued.
              Check(vkResetFences(m_impl.device, 1, &frame.fence), "vkResetFences(frame)");
              SubmitGraphics(m_commandBuffer, frame.fence); }
            frame.submissionSerial = ++m_impl.lastSubmittedSubmission;
            if (!frame.profilingEnabled)
            {
                m_impl.timingStats.frameGpuMs = 0.0f;
                m_impl.timingStats.hasGpuResult = false;
                m_impl.timingStats.gpuScopes.clear();
            }
            m_impl.PublishUniformStats();
            m_impl.ReportMemoryOnce();
            std::unique_lock timingLock(m_impl.timingMutex);
            auto &published = m_impl.timingStatsBySubmission[frame.submissionLabel];
            const float resolvedGpuMs = published.frameGpuMs;
            const bool hasResolvedGpu = published.hasGpuResult;
            const auto resolvedObservation = published.gpuObservationId;
            auto resolvedGpuScopes = std::move(published.gpuScopes);
            published = m_impl.timingStats;
            published.frameGpuMs = frame.profilingEnabled ? resolvedGpuMs : 0.0f;
            published.hasGpuResult = frame.profilingEnabled && hasResolvedGpu;
            published.gpuObservationId = published.hasGpuResult ? resolvedObservation : 0;
            published.gpuScopes = frame.profilingEnabled ? std::move(resolvedGpuScopes) : std::vector<RenderDeviceTimingStats::GpuScope>{};
            timingLock.unlock();
            m_recording = false;
            m_frameOpen = false;
            m_frameIndex = (m_frameIndex + 1) % m_frames.size();
        }

        void RecoverInterruptedFrame() override
        {
            // Submit the valid prefix instead of discarding it: tracked image
            // layouts already include its transitions, and BeginFrame reset the
            // slot fence. Submission completes that fence and retires resources.
            if (!m_frameOpen) return;
            if (m_parallel) EndParallelRecording();
            if (m_rendering) EndRendering();
            Submit();
            InvalidateDescriptorCaches();
        }

        [[nodiscard]] std::uint64_t RetirementSubmission() const noexcept
        {
            const auto frames = m_impl.lastSubmittedSubmission + (m_frameOpen ? 1u : 0u);
            // A resource destroyed while an upload into it may still run waits for the frame that covers the upload;
            // once every upload has finished, the frames alone decide.
            return m_impl.UploadsInFlight() ? (std::max)(frames, m_impl.uploadRetirement.load(std::memory_order_acquire)) : frames;
        }

        [[nodiscard]] bool SupportsAsyncCompute() const noexcept override { return m_async != nullptr; }

        ICommandContext &BeginAsyncCompute() override
        {
            if (!m_async)
                return *this;
            if (!m_frameOpen || !m_recording || m_rendering || m_parallel || m_asyncOpen)
                throw std::logic_error("Vulkan async compute begins in an open frame, outside rendering and parallel recording");
            // Async work follows everything recorded so far, which is submitted now.
            const auto fork = SubmitRecordedSegment();
            m_async->Begin(m_frameIndex, m_frameSerial, fork);
            m_asyncOpen = true;
            return *m_async;
        }

        void EndAsyncCompute(BarrierAccess consumers) override
        {
            if (!m_asyncOpen)
            {
                ICommandContext::EndAsyncCompute(consumers);
                return;
            }
            m_asyncOpen = false;
            const auto completed = m_async->SubmitRecording();
            AddStats(m_async->RecordedStats());
            // Graphics recorded while it ran need not wait; what follows waits at the consumers' stages.
            SubmitRecordedSegment();
            const auto stages = TranslateBarrierAccess(consumers).stages;
            m_pendingWaits.push_back({m_impl.computeTimeline, completed, stages ? stages : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT});
        }

        [[nodiscard]] std::uint32_t MaxParallelRecordingContexts() const noexcept override { return MaxParallelContexts; }

        std::span<ICommandContext *const> BeginParallelRecording(std::uint32_t count) override
        {
            if (!m_frameOpen || !m_recording || m_rendering || m_parallel)
                throw std::logic_error("Parallel recording requires an open Vulkan frame outside rendering");
            if (count == 0 || count > MaxParallelContexts)
                throw std::invalid_argument("Unsupported Vulkan parallel recording context count");
            FlushBufferUploads();
            while (m_segments.size() < count)
                m_segments.push_back(std::make_unique<VulkanSegmentContext>(m_impl, static_cast<VulkanFrameServices &>(*this)));
            m_segmentViews.clear();
            for (std::uint32_t index = 0; index < count; ++index)
            {
                m_segments[index]->Begin(m_frameIndex, m_frameSerial);
                m_segmentViews.push_back(m_segments[index].get());
            }
            m_activeSegments = count;
            m_parallel = true;
            m_recording = false;   // Nothing records here until the section ends.
            return m_segmentViews;
        }

        void EndParallelRecording() override
        {
            if (!m_parallel)
                return;
            m_parallel = false;
            m_recording = true;
            auto &frame = m_frames[m_frameIndex];
            for (std::uint32_t index = 0; index < m_activeSegments; ++index)
            {
                auto &segment = *m_segments[index];
                segment.Finish();
                EnterSegment(segment);
                const VkCommandBuffer commands = segment.RecordedCommands();
                vkCmdExecuteCommands(CommandBuffer(), 1, &commands);
                for (const auto &[texture, use] : segment.Layouts())
                {
                    texture->layout = use.current;
                    texture->accessStages = use.stages ? use.stages : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                }
                AddStats(segment.RecordedStats());
                for (auto &scope : segment.Scopes())
                    frame.scopes.push_back(std::move(scope));
            }
            m_activeSegments = 0;
            // Executed secondaries leave the primary's bindings undefined.
            ResetBindingState();
        }

        // Buffer uploads made by device calls on a thread go to the context bound there, else to the frame.
        [[nodiscard]] VulkanRecorder &ThreadRecorder() noexcept { return t_threadRecorder ? *t_threadRecorder : *this; }

    protected:
        VkImageLayout ImageLayout(TextureResource &texture) override { return texture.layout; }

        void TransitionImage(TextureResource &texture, VkImageLayout next,
                             VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) override
        {
            m_impl.Transition(CommandBuffer(), texture, next, destinationStage, destinationAccess);
        }

        void RequireImageLayout(TextureResource &texture, VkImageLayout layout,
                                VkPipelineStageFlags destinationStage, VkAccessFlags destinationAccess) override
        {
            if (texture.layout != layout)
                m_impl.Transition(CommandBuffer(), texture, layout, destinationStage, destinationAccess);
            else
                texture.accessStages |= destinationStage;
        }

        void FinishTimestampScope(VulkanTimestampScope scope) override { m_frames[m_frameIndex].scopes.push_back(std::move(scope)); }

    private:
        static constexpr std::uint32_t MaxParallelContexts = 8;

        // VulkanFrameServices: parallel recorders call these from worker threads.
        [[nodiscard]] bool TimestampsEnabled() const noexcept override { return m_frames[m_frameIndex].profilingEnabled; }
        [[nodiscard]] VkQueryPool TimestampPool() const noexcept override { return m_frames[m_frameIndex].queryPool; }

        bool ReserveTimestampPair(std::uint32_t &first) override
        {
            auto &next = m_frames[m_frameIndex].nextQuery;
            auto current = next.load(std::memory_order_relaxed);
            do
            {
                if (current + 1 >= MaxTimestampQueries)
                    return false;
            } while (!next.compare_exchange_weak(current, current + 2, std::memory_order_relaxed));
            first = current;
            return true;
        }

        Staging ReserveStaging(std::size_t size) override
        {
            std::lock_guard lock(m_frameServicesMutex);
            auto &frame = m_frames[m_frameIndex];
            while (frame.uploadCursor < frame.uploads.size() &&
                   size > frame.uploads[frame.uploadCursor].capacity - frame.uploads[frame.uploadCursor].used)
                ++frame.uploadCursor;
            if (frame.uploadCursor == frame.uploads.size())
            {
                FrameResources::Upload upload;
                upload.capacity = std::max(std::size_t{16 * 1024 * 1024}, size);
                VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                info.size = upload.capacity;
                info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
                VmaAllocationCreateInfo allocation{};
                allocation.usage = VMA_MEMORY_USAGE_AUTO;
                allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
                VmaAllocationInfo mapped{};
                // Reserve before allocating so vector growth cannot leak a Vulkan allocation.
                frame.uploads.reserve(frame.uploads.size() + 1);
                m_impl.ShareBuffer(info);
                Check(vmaCreateBuffer(m_impl.allocator, &info, &allocation, &upload.buffer, &upload.allocation, &mapped),
                      "vmaCreateBuffer(upload arena)");
                upload.mapped = mapped.pMappedData;
                frame.uploads.push_back(upload);
            }
            auto &upload = frame.uploads[frame.uploadCursor];
            Staging staging{upload.buffer, upload.used, static_cast<std::byte *>(upload.mapped) + upload.used};
            upload.used += size; // UpdateBuffer requires four-byte aligned sizes.
            return staging;
        }

        VkBuffer ReserveReadback(std::size_t size, BufferReadbackCallback callback) override
        {
            std::lock_guard lock(m_frameServicesMutex);
            auto &frame = m_frames[m_frameIndex];
            if (frame.readbackCursor == frame.readbacks.size()) frame.readbacks.emplace_back();
            auto &readback = frame.readbacks[frame.readbackCursor++];
            if (readback.size != size)
            {
                if (readback.buffer) vmaDestroyBuffer(m_impl.allocator, readback.buffer, readback.allocation);
                VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                info.size = size; info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                VmaAllocationCreateInfo allocation{};
                allocation.usage = VMA_MEMORY_USAGE_AUTO;
                allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
                VmaAllocationInfo mapped{};
                m_impl.ShareBuffer(info);
                Check(vmaCreateBuffer(m_impl.allocator, &info, &allocation, &readback.buffer, &readback.allocation, &mapped),
                      "vmaCreateBuffer(diagnostic readback)");
                readback.mapped = mapped.pMappedData; readback.size = size;
            }
            readback.callback = std::move(callback);
            return readback.buffer;
        }

        // Moves every image a segment uses into the layout it assumed, and orders its commands after everything
        // before it (consecutive render passes over the same attachments need that dependency).
        void EnterSegment(const VulkanSegmentContext &segment)
        {
            m_entryBarriers.clear();
            for (const auto &[texture, use] : segment.Layouts())
            {
                if (texture->layout == use.assumed)
                    continue;
                VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                barrier.srcAccessMask = texture->layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_MEMORY_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                barrier.oldLayout = texture->layout;
                barrier.newLayout = use.assumed;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = texture->image;
                barrier.subresourceRange = {Aspect(*texture), 0, texture->mipLevels, 0, texture->arrayLayers};
                m_entryBarriers.push_back(barrier);
                texture->layout = use.assumed;
            }
            VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            memory.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            memory.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            vkCmdPipelineBarrier(CommandBuffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                                 1, &memory, 0, nullptr, static_cast<std::uint32_t>(m_entryBarriers.size()), m_entryBarriers.data());
        }

        // Makes host writes the frame's submitted work reads visible: uniforms and staged uploads.
        void FlushHostWrites()
        {
            auto &frame = m_frames[m_frameIndex];
            m_impl.FlushUniformArena();
            for (auto &upload : frame.uploads)
                if (upload.used)
                    Check(vmaFlushAllocation(m_impl.allocator, upload.allocation, 0, upload.used),
                          "vmaFlushAllocation(buffer uploads)");
        }

        // Submits a frame command buffer to the graphics queue, after the pending async waits. Returns the graphics
        // timeline value signalled on completion (zero without async compute).
        std::uint64_t SubmitGraphics(VkCommandBuffer commandBuffer, VkFence fence)
        {
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &commandBuffer;
            if (!m_impl.asyncQueue)
            {
                Check(m_impl.SubmitWithMemoryRetry(submit, fence), "vkQueueSubmit(frame)");
                return 0;
            }
            std::vector<VkSemaphore> waitSemaphores;
            std::vector<std::uint64_t> waitValues;
            std::vector<VkPipelineStageFlags> waitStages;
            for (const auto &wait : m_pendingWaits)
            {
                waitSemaphores.push_back(wait.semaphore);
                waitValues.push_back(wait.value);
                waitStages.push_back(wait.stages);
            }
            m_pendingWaits.clear();
            const std::uint64_t signal = ++m_impl.graphicsTimelineValue;
            VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
            timeline.waitSemaphoreValueCount = static_cast<std::uint32_t>(waitValues.size());
            timeline.pWaitSemaphoreValues = waitValues.data();
            timeline.signalSemaphoreValueCount = 1;
            timeline.pSignalSemaphoreValues = &signal;
            submit.pNext = &timeline;
            submit.waitSemaphoreCount = static_cast<std::uint32_t>(waitSemaphores.size());
            submit.pWaitSemaphores = waitSemaphores.data();
            submit.pWaitDstStageMask = waitStages.data();
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &m_impl.graphicsTimeline;
            Check(m_impl.SubmitWithMemoryRetry(submit, fence), "vkQueueSubmit(frame)");
            return signal;
        }

        // Submits what the frame recorded so far and continues it in a new command buffer. Returns the graphics
        // timeline value signalled when the submitted part completes.
        std::uint64_t SubmitRecordedSegment()
        {
            auto &frame = m_frames[m_frameIndex];
            FlushBufferUploads();
            FlushHostWrites();
            Check(vkEndCommandBuffer(m_commandBuffer), "vkEndCommandBuffer(frame segment)");
            const auto signal = SubmitGraphics(m_commandBuffer, VK_NULL_HANDLE);
            if (frame.nextSplitCommandBuffer == frame.splitCommandBuffers.size())
            {
                VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                command.commandPool = frame.commandPool;
                command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                command.commandBufferCount = 1;
                VkCommandBuffer buffer = VK_NULL_HANDLE;
                Check(vkAllocateCommandBuffers(m_impl.device, &command, &buffer), "vkAllocateCommandBuffers(frame segment)");
                frame.splitCommandBuffers.push_back(buffer);
            }
            m_commandBuffer = frame.splitCommandBuffers[frame.nextSplitCommandBuffer++];
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(vkBeginCommandBuffer(m_commandBuffer, &begin), "vkBeginCommandBuffer(frame segment)");
            ForgetCommandBufferState();
            return signal;
        }

        void AddStats(const RenderDeviceTimingStats &recorded)
        {
            m_stats.descriptorAllocationCalls += recorded.descriptorAllocationCalls;
            m_stats.descriptorSetsAllocated += recorded.descriptorSetsAllocated;
            m_stats.descriptorWrites += recorded.descriptorWrites;
            m_stats.descriptorBindCalls += recorded.descriptorBindCalls;
            m_stats.drawCalls += recorded.drawCalls;
            m_stats.indexedDrawCalls += recorded.indexedDrawCalls;
            m_stats.dispatchCalls += recorded.dispatchCalls;
            m_stats.bufferUploads += recorded.bufferUploads;
            m_stats.bufferUploadBatches += recorded.bufferUploadBatches;
            m_stats.descriptorCpuMs += recorded.descriptorCpuMs;
        }

        struct FrameResources
        {
            VkCommandPool commandPool = VK_NULL_HANDLE;
            VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
            // Where recording continues after a submission splits the frame (async compute fork and join).
            std::vector<VkCommandBuffer> splitCommandBuffers;
            std::size_t nextSplitCommandBuffer = 0;
            DescriptorPoolChain descriptorPools;
            VkFence fence = VK_NULL_HANDLE;
            VkQueryPool queryPool = VK_NULL_HANDLE;
            std::vector<VulkanTimestampScope> scopes;
            // Reserved by every recorder of the frame, including parallel ones.
            std::atomic<std::uint32_t> nextQuery{2};
            bool hasTimestamps = false;
            bool profilingEnabled = true;
            std::string submissionLabel = "Unlabelled";
            std::uint64_t submissionSerial = 0;
            struct Readback
            {
                VkBuffer buffer = VK_NULL_HANDLE;
                VmaAllocation allocation = VK_NULL_HANDLE;
                void *mapped = nullptr;
                std::size_t size = 0;
                BufferReadbackCallback callback;
            };
            std::vector<Readback> readbacks;
            std::size_t readbackCursor = 0;
            struct Upload
            {
                VkBuffer buffer = VK_NULL_HANDLE;
                VmaAllocation allocation = VK_NULL_HANDLE;
                void *mapped = nullptr;
                std::size_t capacity = 0, used = 0;
            };
            std::vector<Upload> uploads;
            std::size_t uploadCursor = 0;
        };

        void ResolveTimestamps(FrameResources &frame)
        {
            if (!frame.hasTimestamps)
                return;
            std::array<std::uint64_t, MaxTimestampQueries> values{};
            Check(vkGetQueryPoolResults(m_impl.device, frame.queryPool, 0, frame.nextQuery.load(std::memory_order_relaxed),
                                        sizeof(values), values.data(), sizeof(std::uint64_t),
                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                  "vkGetQueryPoolResults(frame)");
            const auto milliseconds = [&](std::uint32_t start, std::uint32_t end)
            {
                return static_cast<float>(values[end] - values[start]) * m_impl.timestampPeriodNs * 1.0e-6f;
            };
            std::lock_guard timingLock(m_impl.timingMutex);
            auto &timing = m_impl.timingStatsBySubmission[frame.submissionLabel];
            timing.frameGpuMs = milliseconds(0, 1);
            timing.gpuScopes.clear();
            for (const auto &scope : frame.scopes)
                timing.gpuScopes.push_back({scope.name, milliseconds(scope.start, scope.end), scope.cpuMs});
            timing.hasGpuResult = true;
            timing.gpuObservationId = frame.submissionSerial;
        }

        bool m_gpuProfilingEnabled = true;
        std::array<FrameResources, FrameCount> m_frames;
        std::size_t m_frameIndex = 0;
        std::array<DescriptorSetCache, FrameCount> m_descriptorSetCaches;
        std::array<bool, FrameCount> m_descriptorPoolResetPending{};
        bool m_executable = false;
        // Async compute: its recorder, whether a section is open, and the waits the next graphics submission makes.
        std::unique_ptr<VulkanAsyncComputeContext> m_async;
        bool m_asyncOpen = false;
        struct PendingWait
        {
            VkSemaphore semaphore = VK_NULL_HANDLE;
            std::uint64_t value = 0;
            VkPipelineStageFlags stages = 0;
        };
        std::vector<PendingWait> m_pendingWaits;
        bool m_frameOpen = false;   // Between BeginFrame and Submit (m_recording is off during parallel sections).
        std::uint64_t m_frameSerial = 0;
        bool m_parallel = false;
        std::mutex m_frameServicesMutex;
        std::vector<std::unique_ptr<VulkanSegmentContext>> m_segments;
        std::vector<ICommandContext *> m_segmentViews;
        std::uint32_t m_activeSegments = 0;
        std::vector<VkImageMemoryBarrier> m_entryBarriers;
    };

    class VulkanSwapchain final : public ISwapchain
    {
    public:
        VulkanSwapchain(VulkanDevice::Impl &impl, const SwapchainDescriptor &descriptor)
            : m_impl(impl), m_width(descriptor.width), m_height(descriptor.height), m_vSync(descriptor.vSync),
              m_requestedMode(descriptor.outputMode), m_luminance(descriptor.luminance)
        {
            if (!m_impl.surface)
                throw std::logic_error("Vulkan device was not created for presentation");
            for (auto &frame : m_frames)
            {
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                pool.queueFamilyIndex = m_impl.queueFamily;
                Check(vkCreateCommandPool(m_impl.device, &pool, nullptr, &frame.commandPool), "vkCreateCommandPool(presentation)");
                VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                allocation.commandPool = frame.commandPool;
                allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                allocation.commandBufferCount = 1;
                Check(vkAllocateCommandBuffers(m_impl.device, &allocation, &frame.commandBuffer), "vkAllocateCommandBuffers(presentation)");
                VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                Check(vkCreateSemaphore(m_impl.device, &semaphore, nullptr, &frame.imageAvailable), "vkCreateSemaphore(image available)");
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
                Check(vkCreateFence(m_impl.device, &fence, nullptr, &frame.fence), "vkCreateFence(presentation)");
            }
            if (!Recreate())
                throw std::runtime_error("Could not create initial Vulkan swapchain");
        }

        ~VulkanSwapchain() override
        {
            m_impl.WaitIdle();
            DestroySwapchain();
            for (auto &frame : m_frames)
            {
                if (frame.fence)
                    vkDestroyFence(m_impl.device, frame.fence, nullptr);
                if (frame.imageAvailable)
                    vkDestroySemaphore(m_impl.device, frame.imageAvailable, nullptr);
                if (frame.commandPool)
                    vkDestroyCommandPool(m_impl.device, frame.commandPool, nullptr);
            }
        }

        [[nodiscard]] Format GetFormat() const noexcept override { return m_format; }
        [[nodiscard]] std::uint32_t GetWidth() const noexcept override { return m_width; }
        [[nodiscard]] std::uint32_t GetHeight() const noexcept override { return m_height; }
        [[nodiscard]] bool IsVSyncEnabled() const noexcept override { return m_vSync; }

        bool SetVSyncEnabled(bool enabled) override
        {
            if (m_vSync == enabled)
                return true;
            const bool previous = m_vSync;
            m_vSync = enabled;
            try
            {
                if (!Recreate())
                {
                    m_vSync = previous;
                    return false;
                }
            }
            catch (...)
            {
                m_vSync = previous;
                throw;
            }
            return true;
        }

        void SetOverlayRecorder(OverlayRecorder recorder) override
        {
            m_overlayRecorder = std::move(recorder);
        }

        [[nodiscard]] DisplayOutputMode GetOutputMode() const noexcept override { return m_activeMode; }
        [[nodiscard]] bool SupportsOutputMode(DisplayOutputMode mode) const override
        {
            if (mode == DisplayOutputMode::Sdr)
                return true;
            std::uint32_t count = 0;
            if (vkGetPhysicalDeviceSurfaceFormatsKHR(m_impl.physicalDevice, m_impl.surface, &count, nullptr) != VK_SUCCESS)
                return false;
            std::vector<VkSurfaceFormatKHR> formats(count);
            if (vkGetPhysicalDeviceSurfaceFormatsKHR(m_impl.physicalDevice, m_impl.surface, &count, formats.data()) != VK_SUCCESS)
                return false;
            return vulkan::FindSurfaceFormat(formats, mode).has_value();
        }
        bool SetOutputMode(DisplayOutputMode mode) override
        {
            if (mode == m_requestedMode)
                return m_activeMode == mode;
            const auto previous = m_requestedMode;
            m_requestedMode = mode;
            m_reportedModeFallback = false;
            try
            {
                if (!Recreate())
                {
                    m_requestedMode = previous;
                    return false;
                }
            }
            catch (...)
            {
                m_requestedMode = previous;
                throw;
            }
            return m_activeMode == mode;
        }
        [[nodiscard]] DisplayOutputLuminance GetOutputLuminance() const noexcept override { return m_luminance; }
        void SetOutputLuminance(const DisplayOutputLuminance &luminance) override { m_luminance = luminance; }

        void SetOverlayPreparation(OverlayRecorder recorder) override
        {
            m_overlayPreparation = std::move(recorder);
        }

        void SetJoinedPresenter(VulkanJoinedPresenter presenter)
        {
            m_joinedPresenter = std::move(presenter);
        }

        [[nodiscard]] VkFormat GetNativeFormat() const noexcept { return m_nativeFormat; }
        [[nodiscard]] std::uint32_t GetImageCount() const noexcept { return static_cast<std::uint32_t>(m_images.size()); }

        bool Resize(std::uint32_t width, std::uint32_t height) override
        {
            if (width == 0 || height == 0)
                return false;
            if (m_swapchain && width == m_width && height == m_height)
                return true;
            m_width = width;
            m_height = height;
            return Recreate();
        }

        bool Present(TextureHandle sourceHandle, bool flipY = false) override
        {
            auto *source = m_impl.textures.Get(sourceHandle);
            if (!source || source->descriptor.usage != TextureUsage::ColorAttachment)
                return false;
            if (m_interruptedPresent)
            {
                // Acquire succeeded but its wait was never submitted. Retire
                // the acquired image and its signalled semaphore before reuse.
                {
                    std::lock_guard queueLock(m_impl.queueMutex);
                    Check(vkDeviceWaitIdle(m_impl.device), "vkDeviceWaitIdle(interrupted presentation)");
                }
                auto &frame = m_frames[m_frameIndex];
                VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                VkSemaphore replacement = VK_NULL_HANDLE;
                Check(vkCreateSemaphore(m_impl.device, &info, nullptr, &replacement),
                      "vkCreateSemaphore(presentation recovery)");
                vkDestroySemaphore(m_impl.device, frame.imageAvailable, nullptr);
                frame.imageAvailable = replacement;
                DestroySwapchain();
                m_interruptedPresent = false;
            }
            // Resize allocation failures retire the old swapchain. Skip this
            // frame and retry once on the next frame instead of ending the game.
            if (!m_swapchain && !Recreate())
                return true;

            using Clock = std::chrono::steady_clock;
            const auto elapsedMs = [](const auto start, const auto end)
            {
                return std::chrono::duration<float, std::milli>(end - start).count();
            };
            // Published under the timing lock however presentation ends.
            RenderDeviceTimingStats timing;
            ScopeExit publishTiming([&]
            {
                std::lock_guard timingLock(m_impl.timingMutex);
                m_impl.timingStatsBySubmission["Presentation"] = timing;
            });
            const auto totalStart = Clock::now();
            auto &frame = m_frames[m_frameIndex];
            const auto fenceStart = Clock::now();
            core::CpuScope fenceScope("Presentation fence wait", core::CpuCategory::Wait);
            if (frame.pending)
                Check(vkWaitForFences(m_impl.device, 1, &frame.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(presentation)");
            frame.pending = false;
            fenceScope.End();
            timing.presentFenceWaitMs = elapsedMs(fenceStart, Clock::now());
            if (frame.submissionSerial != 0)
                m_impl.completedSubmission = std::max(m_impl.completedSubmission, frame.submissionSerial);
            std::uint32_t imageIndex = 0;
            const auto acquireStart = Clock::now();
            core::CpuScope acquireScope("Acquire swapchain image", core::CpuCategory::Wait);
            VkResult acquired = vkAcquireNextImageKHR(m_impl.device, m_swapchain, UINT64_MAX, frame.imageAvailable, VK_NULL_HANDLE, &imageIndex);
            acquireScope.End();
            timing.presentAcquireMs = elapsedMs(acquireStart, Clock::now());
            if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
            {
                Recreate();
                timing.presentTotalMs = elapsedMs(totalStart, Clock::now());
                return true;
            }
            if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
                Check(acquired, "vkAcquireNextImageKHR");

            const auto previousSourceLayout = source->layout;
            ScopeExit interrupted([&]
            {
                source->layout = previousSourceLayout;
                m_interruptedPresent = true;
            });

            // A submission fence does not guarantee that presentation has
            // consumed its wait semaphore. Reuse only the semaphore belonging
            // to the acquired image; the acquire wait below orders that reuse
            // after the previous presentation of this same image.
            const VkSemaphore renderFinished = m_renderFinished[imageIndex];

            const auto recordStart = Clock::now();
            Check(vkResetCommandPool(m_impl.device, frame.commandPool, 0), "vkResetCommandPool(presentation)");
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(vkBeginCommandBuffer(frame.commandBuffer, &begin), "vkBeginCommandBuffer(presentation)");
            m_impl.Transition(frame.commandBuffer, *source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);

            VkImageMemoryBarrier destination{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            destination.oldLayout = m_presented[imageIndex] ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED;
            destination.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            destination.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            destination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            destination.image = m_images[imageIndex];
            destination.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            destination.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(frame.commandBuffer,
                                 m_presented[imageIndex] ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &destination);

            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = {static_cast<std::int32_t>(source->descriptor.width), static_cast<std::int32_t>(source->descriptor.height), 1};
            if (flipY)
            {
                blit.srcOffsets[0].y = static_cast<std::int32_t>(source->descriptor.height);
                blit.srcOffsets[1].y = 0;
            }
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.dstOffsets[1] = {static_cast<std::int32_t>(m_width), static_cast<std::int32_t>(m_height), 1};
            vkCmdBlitImage(frame.commandBuffer, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           m_images[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

            destination.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            destination.newLayout = m_overlayRecorder ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            destination.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            destination.dstAccessMask = m_overlayRecorder ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0;
            vkCmdPipelineBarrier(frame.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 m_overlayRecorder ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &destination);
            if (m_overlayRecorder)
            {
                if (m_overlayPreparation)
                    m_overlayPreparation(frame.commandBuffer);
                VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                color.imageView = m_imageViews[imageIndex];
                color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
                rendering.renderArea.extent = {m_width, m_height};
                rendering.layerCount = 1;
                rendering.colorAttachmentCount = 1;
                rendering.pColorAttachments = &color;
                vkCmdBeginRendering(frame.commandBuffer, &rendering);
                m_overlayRecorder(frame.commandBuffer);
                vkCmdEndRendering(frame.commandBuffer);

                destination.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                destination.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                destination.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                destination.dstAccessMask = 0;
                vkCmdPipelineBarrier(frame.commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &destination);
            }
            // Joined swapchains share this submission and present call; see
            // VulkanJoinedPresentation.
            m_joined.clear();
            if (m_joinedPresenter.record)
                m_joinedPresenter.record(frame.commandBuffer, m_joined);
            Check(vkEndCommandBuffer(frame.commandBuffer), "vkEndCommandBuffer(presentation)");
            timing.presentRecordMs = elapsedMs(recordStart, Clock::now());

            const auto submitStart = Clock::now();
            m_waitSemaphores.assign(1, frame.imageAvailable);
            m_waitStages.assign(1, VK_PIPELINE_STAGE_TRANSFER_BIT);
            m_presentWaits.assign(1, renderFinished);
            m_presentSwapchains.assign(1, m_swapchain);
            m_presentImages.assign(1, imageIndex);
            for (const auto &joined : m_joined)
            {
                m_waitSemaphores.push_back(joined.acquired);
                m_waitStages.push_back(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                m_presentWaits.push_back(joined.rendered);
                m_presentSwapchains.push_back(joined.swapchain);
                m_presentImages.push_back(joined.imageIndex);
            }
            m_presentResults.assign(m_presentSwapchains.size(), VK_SUCCESS);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.waitSemaphoreCount = static_cast<std::uint32_t>(m_waitSemaphores.size());
            submit.pWaitSemaphores = m_waitSemaphores.data();
            submit.pWaitDstStageMask = m_waitStages.data();
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &frame.commandBuffer;
            // The host's renderFinished is first, as present expects.
            submit.signalSemaphoreCount = static_cast<std::uint32_t>(m_presentWaits.size());
            submit.pSignalSemaphores = m_presentWaits.data();
            Check(vkResetFences(m_impl.device, 1, &frame.fence), "vkResetFences(presentation)");
            Check(m_impl.SubmitWithMemoryRetry(submit, frame.fence), "vkQueueSubmit(presentation)");
            frame.pending = true;
            interrupted.Dismiss();
            frame.submissionSerial = ++m_impl.lastSubmittedSubmission;
            timing.presentSubmitMs = elapsedMs(submitStart, Clock::now());

            VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            present.waitSemaphoreCount = static_cast<std::uint32_t>(m_presentWaits.size());
            present.pWaitSemaphores = m_presentWaits.data();
            present.swapchainCount = static_cast<std::uint32_t>(m_presentSwapchains.size());
            present.pSwapchains = m_presentSwapchains.data();
            present.pImageIndices = m_presentImages.data();
            present.pResults = m_presentResults.data();
            const auto presentStart = Clock::now();
            VkResult result;
            {
                std::lock_guard queueLock(m_impl.queueMutex);
                result = vkQueuePresentKHR(m_impl.presentQueue, &present);
            }
            timing.presentQueueMs = elapsedMs(presentStart, Clock::now());
            if (!m_joined.empty())
            {
                // The call reports the worst result of any swapchain. A joined
                // window going out of date must not recreate the host swapchain.
                if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR ||
                    result == VK_ERROR_SURFACE_LOST_KHR)
                    result = m_presentResults[0];
                for (std::size_t index = 0; index < m_joined.size(); ++index)
                    m_joined[index].result = m_presentResults[index + 1];
                if (m_joinedPresenter.presented)
                    m_joinedPresenter.presented(m_joined);
            }
            m_presented[imageIndex] = true;
            if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
            {
                Recreate();
                timing.presentTotalMs = elapsedMs(totalStart, Clock::now());
                return true;
            }
            Check(result, "vkQueuePresentKHR");
            m_frameIndex = (m_frameIndex + 1) % m_frames.size();
            timing.presentTotalMs = elapsedMs(totalStart, Clock::now());
            return true;
        }

    private:
        void DestroySwapchain()
        {
            for (const VkSemaphore semaphore : m_renderFinished)
                vkDestroySemaphore(m_impl.device, semaphore, nullptr);
            m_renderFinished.clear();
            for (const VkImageView imageView : m_imageViews)
                vkDestroyImageView(m_impl.device, imageView, nullptr);
            m_imageViews.clear();
            if (m_swapchain)
                vkDestroySwapchainKHR(m_impl.device, m_swapchain, nullptr);
            m_swapchain = VK_NULL_HANDLE;
            m_images.clear();
            m_presented.clear();
        }

        bool Recreate()
        {
            {
                std::lock_guard queueLock(m_impl.queueMutex);
                Check(vkDeviceWaitIdle(m_impl.device), "vkDeviceWaitIdle(swapchain)");
            }
            m_impl.completedSubmission = m_impl.lastSubmittedSubmission;
            // Resizing can retire many large render targets between command
            // submissions. They are safe to free after the idle wait.
            {
                std::lock_guard lock(m_impl.sharedMutex);
                m_impl.CollectDeferredResources(m_impl.completedSubmission);
            }
            VkSurfaceCapabilitiesKHR capabilities{};
            Check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_impl.physicalDevice, m_impl.surface, &capabilities), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
            std::uint32_t formatCount = 0;
            Check(vkGetPhysicalDeviceSurfaceFormatsKHR(m_impl.physicalDevice, m_impl.surface, &formatCount, nullptr), "vkGetPhysicalDeviceSurfaceFormatsKHR");
            if (!formatCount)
                throw std::runtime_error("Vulkan surface has no supported formats");
            std::vector<VkSurfaceFormatKHR> formats(formatCount);
            Check(vkGetPhysicalDeviceSurfaceFormatsKHR(m_impl.physicalDevice, m_impl.surface, &formatCount, formats.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR");
            if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
                throw std::runtime_error("Vulkan surface images do not support transfer destinations");
            if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
                throw std::runtime_error("Vulkan surface images do not support color attachments");
            const auto choice = vulkan::SelectSurfaceFormat(formats, m_requestedMode);
            const auto selected = choice.format;
            // Say once why an HDR request presents in SDR: the display, driver or OS does not offer it.
            if (choice.mode != m_requestedMode && !m_reportedModeFallback)
            {
                std::cerr << "HDR output: the display does not offer "
                          << (m_requestedMode == DisplayOutputMode::Hdr10 ? "HDR10" : "scRGB")
                          << " (on Windows, turn on Use HDR in Display settings); presenting in SDR." << std::endl;
                m_reportedModeFallback = true;
            }
            m_activeMode = choice.mode;
            // HDR frames arrive encoded in 16-bit float (DisplayOutputEncoder.h) and blit into the surface format.
            m_format = choice.mode != DisplayOutputMode::Sdr ? Format::R16G16B16A16Float
                       : selected.format == VK_FORMAT_R8G8B8A8_SRGB || selected.format == VK_FORMAT_B8G8R8A8_SRGB
                           ? Format::R8G8B8A8Srgb
                           : Format::R8G8B8A8Unorm;

            VkExtent2D extent = capabilities.currentExtent;
            if (extent.width == UINT32_MAX)
            {
                extent.width = std::clamp(m_width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
                extent.height = std::clamp(m_height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
            }
            if (extent.width == 0 || extent.height == 0)
                return false;
            m_width = extent.width;
            m_height = extent.height;
            std::uint32_t presentModeCount = 0;
            Check(vkGetPhysicalDeviceSurfacePresentModesKHR(m_impl.physicalDevice, m_impl.surface, &presentModeCount, nullptr), "vkGetPhysicalDeviceSurfacePresentModesKHR");
            std::vector<VkPresentModeKHR> presentModes(presentModeCount);
            Check(vkGetPhysicalDeviceSurfacePresentModesKHR(m_impl.physicalDevice, m_impl.surface, &presentModeCount, presentModes.data()), "vkGetPhysicalDeviceSurfacePresentModesKHR");
            VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
            if (!m_vSync)
            {
                if (std::ranges::find(presentModes, VK_PRESENT_MODE_MAILBOX_KHR) != presentModes.end())
                    presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
                else if (std::ranges::find(presentModes, VK_PRESENT_MODE_IMMEDIATE_KHR) != presentModes.end())
                    presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            }
            VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
            constexpr std::array compositeCandidates{
                VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR};
            for (const auto candidate : compositeCandidates)
                if (capabilities.supportedCompositeAlpha & candidate)
                {
                    compositeAlpha = candidate;
                    break;
                }
            const std::uint32_t imageCount = std::min(capabilities.minImageCount + 1,
                                                      capabilities.maxImageCount ? capabilities.maxImageCount : UINT32_MAX);
            VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
            info.surface = m_impl.surface;
            info.minImageCount = imageCount;
            info.imageFormat = selected.format;
            info.imageColorSpace = selected.colorSpace;
            info.imageExtent = extent;
            info.imageArrayLayers = 1;
            info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            const std::array queueFamilies{m_impl.queueFamily, m_impl.presentQueueFamily};
            if (queueFamilies[0] != queueFamilies[1])
            {
                info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
                info.queueFamilyIndexCount = 2;
                info.pQueueFamilyIndices = queueFamilies.data();
            }
            else
                info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
            info.preTransform = capabilities.currentTransform;
            info.compositeAlpha = compositeAlpha;
            info.presentMode = presentMode;
            info.clipped = VK_TRUE;
            info.oldSwapchain = m_swapchain;
            VkSwapchainKHR replacement = VK_NULL_HANDLE;
            VkResult created = vkCreateSwapchainKHR(m_impl.device, &info, nullptr, &replacement);
            if (created == VK_ERROR_OUT_OF_DEVICE_MEMORY && m_swapchain)
            {
                // Even a failed creation retires oldSwapchain. Release its
                // allocations before retrying to avoid the old/new memory peak.
                DestroySwapchain();
                info.oldSwapchain = VK_NULL_HANDLE;
                created = vkCreateSwapchainKHR(m_impl.device, &info, nullptr, &replacement);
            }
            if (created != VK_SUCCESS)
            {
                DestroySwapchain();
                if (created == VK_ERROR_OUT_OF_DEVICE_MEMORY || created == VK_ERROR_OUT_OF_DATE_KHR)
                {
                    if (!m_recreateFailureReported)
                        std::cerr << "Vulkan swapchain recreation deferred (VkResult " << created << ")\n";
                    m_recreateFailureReported = true;
                    return false;
                }
                Check(created, "vkCreateSwapchainKHR");
            }
            // Retire all image-owned resources, including views. Merely
            // replacing their vector entries leaked views on every recreation.
            DestroySwapchain();
            m_swapchain = replacement;
            std::uint32_t actualImageCount = 0;
            Check(vkGetSwapchainImagesKHR(m_impl.device, m_swapchain, &actualImageCount, nullptr), "vkGetSwapchainImagesKHR");
            m_images.resize(actualImageCount);
            Check(vkGetSwapchainImagesKHR(m_impl.device, m_swapchain, &actualImageCount, m_images.data()), "vkGetSwapchainImagesKHR");
            m_nativeFormat = selected.format;
            m_imageViews.resize(actualImageCount);
            m_renderFinished.resize(actualImageCount, VK_NULL_HANDLE);
            for (std::uint32_t index = 0; index < actualImageCount; ++index)
            {
                VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                Check(vkCreateSemaphore(m_impl.device, &semaphore, nullptr, &m_renderFinished[index]), "vkCreateSemaphore(present image)");
                VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                view.image = m_images[index];
                view.viewType = VK_IMAGE_VIEW_TYPE_2D;
                view.format = selected.format;
                view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                Check(vkCreateImageView(m_impl.device, &view, nullptr, &m_imageViews[index]), "vkCreateImageView(swapchain)");
            }
            m_presented.assign(actualImageCount, false);
            m_recreateFailureReported = false;
            return true;
        }

        VulkanDevice::Impl &m_impl;
        VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
        struct FrameResources
        {
            VkCommandPool commandPool = VK_NULL_HANDLE;
            VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
            VkSemaphore imageAvailable = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
            std::uint64_t submissionSerial = 0;
            bool pending = false;
        };
        std::array<FrameResources, 2> m_frames;
        std::size_t m_frameIndex = 0;
        std::vector<VkImage> m_images;
        std::vector<VkImageView> m_imageViews;
        std::vector<VkSemaphore> m_renderFinished;
        VkFormat m_nativeFormat = VK_FORMAT_UNDEFINED;
        OverlayRecorder m_overlayRecorder;
        OverlayRecorder m_overlayPreparation;
        VulkanJoinedPresenter m_joinedPresenter;
        // Per-present scratch, kept to avoid reallocating every frame.
        std::vector<VulkanJoinedPresentation> m_joined;
        std::vector<VkSemaphore> m_waitSemaphores;
        std::vector<VkPipelineStageFlags> m_waitStages;
        std::vector<VkSemaphore> m_presentWaits;
        std::vector<VkSwapchainKHR> m_presentSwapchains;
        std::vector<std::uint32_t> m_presentImages;
        std::vector<VkResult> m_presentResults;
        std::vector<bool> m_presented;
        Format m_format = Format::R8G8B8A8Srgb;
        std::uint32_t m_width = 0;
        std::uint32_t m_height = 0;
        bool m_vSync = true;
        // Display output (docs/HDR_OUTPUT.md): what the application asked for and what the surface gave.
        DisplayOutputMode m_requestedMode = DisplayOutputMode::Sdr;
        DisplayOutputMode m_activeMode = DisplayOutputMode::Sdr;
        DisplayOutputLuminance m_luminance;
        bool m_reportedModeFallback = false;
        bool m_recreateFailureReported = false;
        bool m_interruptedPresent = false;
    };

    VulkanDevice::VulkanDevice() : VulkanDevice(SwapchainDescriptor{}) {}

    VulkanDevice::VulkanDevice(const SwapchainDescriptor &presentation) : m_impl(std::make_unique<Impl>())
    {
#if PLUTO_HAS_STREAMLINE
        // Streamline must be initialized before the first Vulkan API call. The
        // integration remains optional at runtime so missing/incompatible
        // plugins never prevent the Vulkan fallback renderer from starting.
        m_impl->streamline = std::make_unique<StreamlineVulkan>();
        if (const auto proxy = m_impl->streamline->GetInstanceProcAddrProxy())
            volkInitializeCustom(proxy);
        else
            Check(volkInitialize(), "volkInitialize");
#else
        Check(volkInitialize(), "volkInitialize");
#endif
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "PlutoGE";
        app.pEngineName = "PlutoGE";
        app.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        instanceInfo.pApplicationInfo = &app;
        std::vector<const char *> enabledInstanceExtensions;
        if (presentation.nativeWindow)
        {
            std::uint32_t instanceExtensionCount = 0;
            const char **instanceExtensions = glfwGetRequiredInstanceExtensions(&instanceExtensionCount);
            if (!instanceExtensions || instanceExtensionCount == 0)
                throw std::runtime_error("GLFW did not provide Vulkan surface extensions");
            enabledInstanceExtensions.assign(instanceExtensions, instanceExtensions + instanceExtensionCount);
            m_impl->presentation = true;
            // HDR10 and scRGB surface color spaces (rhi::DisplayOutputMode), where the loader offers them.
            std::uint32_t available = 0;
            if (vkEnumerateInstanceExtensionProperties(nullptr, &available, nullptr) == VK_SUCCESS)
            {
                std::vector<VkExtensionProperties> properties(available);
                if (vkEnumerateInstanceExtensionProperties(nullptr, &available, properties.data()) == VK_SUCCESS &&
                    std::ranges::any_of(properties, [](const VkExtensionProperties &extension)
                                        { return std::strcmp(extension.extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0; }))
                    enabledInstanceExtensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
            }
        }
#if PLUTO_HAS_STREAMLINE
        for (const auto *extension : m_impl->streamline->InstanceExtensions())
            if (std::ranges::none_of(enabledInstanceExtensions, [extension](const char *existing)
                                     { return std::strcmp(existing, extension) == 0; }))
                enabledInstanceExtensions.push_back(extension);
#endif
        instanceInfo.enabledExtensionCount = static_cast<std::uint32_t>(enabledInstanceExtensions.size());
        instanceInfo.ppEnabledExtensionNames = enabledInstanceExtensions.data();
        Check(vkCreateInstance(&instanceInfo, nullptr, &m_impl->instance), "vkCreateInstance");
        volkLoadInstance(m_impl->instance);
        if (presentation.nativeWindow)
            Check(glfwCreateWindowSurface(m_impl->instance, static_cast<GLFWwindow *>(presentation.nativeWindow), nullptr, &m_impl->surface), "glfwCreateWindowSurface");
        std::uint32_t count = 0;
        Check(vkEnumeratePhysicalDevices(m_impl->instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        if (!count)
            throw std::runtime_error("No Vulkan physical device is available");
        std::vector<VkPhysicalDevice> devices(count);
        Check(vkEnumeratePhysicalDevices(m_impl->instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
#if PLUTO_HAS_STREAMLINE
        std::stable_sort(devices.begin(), devices.end(), [this](VkPhysicalDevice lhs, VkPhysicalDevice rhs)
                         { return m_impl->streamline->SupportsAdapter(lhs) &&
                                  !m_impl->streamline->SupportsAdapter(rhs); });
#endif
        for (auto device : devices)
        {
            std::uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, families.data());
            for (std::uint32_t graphicsFamily = 0; graphicsFamily < familyCount; ++graphicsFamily)
            {
                if (!(families[graphicsFamily].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                    continue;
                if (!m_impl->surface)
                {
                    m_impl->physicalDevice = device;
                    m_impl->queueFamily = graphicsFamily;
                    m_impl->presentQueueFamily = graphicsFamily;
                    break;
                }
                for (std::uint32_t presentFamily = 0; presentFamily < familyCount; ++presentFamily)
                {
                    VkBool32 supportsPresentation = VK_TRUE;
                    if (m_impl->surface)
                        Check(vkGetPhysicalDeviceSurfaceSupportKHR(device, presentFamily, m_impl->surface, &supportsPresentation), "vkGetPhysicalDeviceSurfaceSupportKHR");
                    if (!supportsPresentation)
                        continue;
                    m_impl->physicalDevice = device;
                    m_impl->queueFamily = graphicsFamily;
                    m_impl->presentQueueFamily = presentFamily;
                    break;
                }
                if (m_impl->physicalDevice)
                    break;
            }
            if (m_impl->physicalDevice)
                break;
        }
        if (!m_impl->physicalDevice)
            throw std::runtime_error("No Vulkan graphics queue is available");
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(m_impl->physicalDevice, &properties);
        m_impl->deviceName = properties.deviceName;
        m_impl->timestampPeriodNs = properties.limits.timestampPeriod;
        {
            // Crash reports name the GPU and driver: many crashes are one vendor's or one driver release's.
            const std::uint32_t driver = properties.driverVersion;
            std::string driverText;
            if (properties.vendorID == 0x10DE) // NVIDIA: 10.8.8.6 bits.
                driverText = std::to_string(driver >> 22) + "." + std::to_string((driver >> 14) & 0xFFu);
            else if (properties.vendorID == 0x8086) // Intel on Windows: 18.14 bits.
                driverText = std::to_string(driver >> 14) + "." + std::to_string(driver & 0x3FFFu);
            else
                driverText = std::to_string(VK_API_VERSION_MAJOR(driver)) + "." + std::to_string(VK_API_VERSION_MINOR(driver)) +
                             "." + std::to_string(VK_API_VERSION_PATCH(driver));
            PlutoGE::core::SetCrashContext("GPU", m_impl->deviceName);
            PlutoGE::core::SetCrashContext("GPU driver", driverText);
            PlutoGE::core::SetCrashContext("Vulkan", std::to_string(VK_API_VERSION_MAJOR(properties.apiVersion)) + "." +
                                                std::to_string(VK_API_VERSION_MINOR(properties.apiVersion)) + "." +
                                                std::to_string(VK_API_VERSION_PATCH(properties.apiVersion)));
        }
        const float priority = 1.0f;
        // A compute-only family runs async compute beside graphics.
        std::optional<std::uint32_t> asyncFamily;
        if (const char *setting = std::getenv("PLUTO_VULKAN_ASYNC_COMPUTE"); !setting || std::string_view(setting) != "0")
        {
            std::uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(m_impl->physicalDevice, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(m_impl->physicalDevice, &familyCount, families.data());
            for (std::uint32_t family = 0; family < familyCount && !asyncFamily; ++family)
                if ((families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                    families[family].queueCount > 0)
                    asyncFamily = family;
        }
        std::array<VkDeviceQueueCreateInfo, 3> queues{};
        queues[0] = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queues[0].queueFamilyIndex = m_impl->queueFamily;
        queues[0].queueCount = 1;
        queues[0].pQueuePriorities = &priority;
        std::uint32_t queueCount = 1;
        if (m_impl->surface && m_impl->presentQueueFamily != m_impl->queueFamily)
        {
            queues[1] = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queues[1].queueFamilyIndex = m_impl->presentQueueFamily;
            queues[1].queueCount = 1;
            queues[1].pQueuePriorities = &priority;
            queueCount = 2;
        }
        if (asyncFamily)
        {
            queues[queueCount] = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queues[queueCount].queueFamilyIndex = *asyncFamily;
            queues[queueCount].queueCount = 1;
            queues[queueCount].pQueuePriorities = &priority;
            ++queueCount;
        }
#if PLUTO_HAS_STREAMLINE
        const bool enableStreamlineForAdapter = m_impl->streamline->SupportsAdapter(m_impl->physicalDevice);
#endif
        std::vector<const char *> enabledDeviceExtensions;
        if (m_impl->surface)
            enabledDeviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        // PLUTO_VULKAN_SHADER_STATS=1 logs each graphics pipeline's register and scratch use where the driver reports
        // it (VK_AMD_shader_info). Registers set how many waves a SIMD runs, so they explain latency-bound shaders.
        bool memoryBudgetSupported = false;
        {
            // VK_EXT_memory_budget lets VMA report the driver's live budget (GetMemoryBudget, texture streaming).
            std::uint32_t count = 0;
            vkEnumerateDeviceExtensionProperties(m_impl->physicalDevice, nullptr, &count, nullptr);
            std::vector<VkExtensionProperties> extensions(count);
            vkEnumerateDeviceExtensionProperties(m_impl->physicalDevice, nullptr, &count, extensions.data());
            memoryBudgetSupported = std::ranges::any_of(extensions, [](const VkExtensionProperties &extension)
                { return std::strcmp(extension.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0; });
            if (memoryBudgetSupported) enabledDeviceExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        }
        if (const char *setting = std::getenv("PLUTO_VULKAN_SHADER_STATS"); setting && std::string_view(setting) == "1")
        {
            std::uint32_t count = 0;
            vkEnumerateDeviceExtensionProperties(m_impl->physicalDevice, nullptr, &count, nullptr);
            std::vector<VkExtensionProperties> extensions(count);
            vkEnumerateDeviceExtensionProperties(m_impl->physicalDevice, nullptr, &count, extensions.data());
            m_impl->shaderStatistics = std::ranges::any_of(extensions, [](const VkExtensionProperties &extension)
                { return std::strcmp(extension.extensionName, VK_AMD_SHADER_INFO_EXTENSION_NAME) == 0; });
            if (m_impl->shaderStatistics) enabledDeviceExtensions.push_back(VK_AMD_SHADER_INFO_EXTENSION_NAME);
            std::cerr << "Vulkan shader statistics: " << (m_impl->shaderStatistics ? "on" : "unavailable (needs VK_AMD_shader_info)") << '\n';
        }
#if PLUTO_HAS_STREAMLINE
        if (enableStreamlineForAdapter)
            for (const auto *extension : m_impl->streamline->DeviceExtensions())
                if (std::ranges::none_of(enabledDeviceExtensions, [extension](const char *existing)
                                         { return std::strcmp(existing, extension) == 0; }))
                    enabledDeviceExtensions.push_back(extension);
#endif

        // Hardware ray tracing needs acceleration structures, ray queries and hit triangle positions (normals at
        // hits come from them), all of which are optional extensions.
        VkPhysicalDeviceAccelerationStructureFeaturesKHR supportedStructures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        VkPhysicalDeviceRayQueryFeaturesKHR supportedRayQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR supportedPositionFetch{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR};
        bool rayTracingRequested = true;
        {
            std::uint32_t extensionCount = 0;
            vkEnumerateDeviceExtensionProperties(m_impl->physicalDevice, nullptr, &extensionCount, nullptr);
            std::vector<VkExtensionProperties> extensions(extensionCount);
            vkEnumerateDeviceExtensionProperties(m_impl->physicalDevice, nullptr, &extensionCount, extensions.data());
            const auto has = [&](const char *name)
            {
                return std::ranges::any_of(extensions, [name](const auto &extension)
                                           { return std::strcmp(extension.extensionName, name) == 0; });
            };
            if (const char *setting = std::getenv("PLUTO_VULKAN_RAY_TRACING"); setting && std::string_view(setting) == "0")
            {
                rayTracingRequested = false;
                m_impl->rayTracingReason = "Disabled by PLUTO_VULKAN_RAY_TRACING=0";
            }
            else if (!has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) || !has(VK_KHR_RAY_QUERY_EXTENSION_NAME) ||
                     !has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME))
            {
                rayTracingRequested = false;
                m_impl->rayTracingReason = "The Vulkan device has no acceleration structure or ray query extension";
            }
            else if (!has(VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME))
            {
                rayTracingRequested = false;
                m_impl->rayTracingReason = "The Vulkan device cannot fetch hit triangle positions "
                                           "(VK_KHR_ray_tracing_position_fetch)";
            }
            if (rayTracingRequested)
            {
                supportedStructures.pNext = &supportedRayQuery;
                supportedRayQuery.pNext = &supportedPositionFetch;
                VkPhysicalDeviceFeatures2 rayTracingFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                rayTracingFeatures.pNext = &supportedStructures;
                vkGetPhysicalDeviceFeatures2(m_impl->physicalDevice, &rayTracingFeatures);
                if (!supportedStructures.accelerationStructure || !supportedRayQuery.rayQuery ||
                    !supportedPositionFetch.rayTracingPositionFetch)
                {
                    rayTracingRequested = false;
                    m_impl->rayTracingReason = "The Vulkan device lacks a ray tracing feature";
                }
            }
        }
        VkPhysicalDeviceVulkan12Features requested12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceVulkan13Features requested13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
#if PLUTO_HAS_STREAMLINE
        if (enableStreamlineForAdapter)
            if (const auto *requirements = m_impl->streamline->Requirements())
        {
            requested12 = sl::getVkPhysicalDeviceVulkan12Features(requirements->vkNumFeatures12,
                                                                  requirements->vkFeatures12);
            requested13 = sl::getVkPhysicalDeviceVulkan13Features(requirements->vkNumFeatures13,
                                                                  requirements->vkFeatures13);
        }
#endif
        requested13.dynamicRendering = VK_TRUE;
        VkPhysicalDeviceVulkan12Features supported12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceVulkan12Properties properties12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties2.pNext = &properties12;
        vkGetPhysicalDeviceProperties2(m_impl->physicalDevice, &properties2);
        VkPhysicalDeviceVulkan13Features supported13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        supported12.pNext = &supported13;
        VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        supported.pNext = &supported12;
        vkGetPhysicalDeviceFeatures2(m_impl->physicalDevice, &supported);
        VkPhysicalDeviceFeatures enabledFeatures{};
        enabledFeatures.samplerAnisotropy = supported.features.samplerAnisotropy;
        enabledFeatures.textureCompressionBC = supported.features.textureCompressionBC;
        m_impl->textureCompressionBC = enabledFeatures.textureCompressionBC == VK_TRUE;
        enabledFeatures.shaderClipDistance = supported.features.shaderClipDistance;
        enabledFeatures.multiDrawIndirect = supported.features.multiDrawIndirect;
        enabledFeatures.drawIndirectFirstInstance = supported.features.drawIndirectFirstInstance;
        m_impl->maxIndexedIndirectBatchSize = enabledFeatures.multiDrawIndirect && enabledFeatures.drawIndirectFirstInstance
            ? properties.limits.maxDrawIndirectCount : 0;
        m_impl->maxSamplerAnisotropy = enabledFeatures.samplerAnisotropy
            ? properties.limits.maxSamplerAnisotropy : 1.0f;
#if PLUTO_HAS_STREAMLINE
        sl::getMergedSupportedVkPhysicalDeviceVulkanFeatures(
            reinterpret_cast<VkBaseOutStructure *>(&requested12), nullptr,
            reinterpret_cast<const VkBaseOutStructure *>(&supported12));
        sl::getMergedSupportedVkPhysicalDeviceVulkanFeatures(
            reinterpret_cast<VkBaseOutStructure *>(&requested13), nullptr,
            reinterpret_cast<const VkBaseOutStructure *>(&supported13));
#else
        requested13.dynamicRendering = supported13.dynamicRendering;
#endif
#if PLUTO_HAS_FSR2 || PLUTO_HAS_FSR3
        // AMD's FidelityFX Vulkan backends choose FP16 and wave64 shader permutations from what the adapter
        // supports, so the device must enable those features for the permutations they pick.
        enabledFeatures.shaderInt16 = supported.features.shaderInt16;
        requested12.shaderFloat16 = requested12.shaderFloat16 || supported12.shaderFloat16;
        requested13.subgroupSizeControl = requested13.subgroupSizeControl || supported13.subgroupSizeControl;
        requested13.computeFullSubgroups = requested13.computeFullSubgroups || supported13.computeFullSubgroups;
#endif
        if (!requested13.dynamicRendering)
            throw std::runtime_error("The selected Vulkan device does not support dynamic rendering");
        // Bindless textures need a runtime, partially bound, update-after-bind sampled-image array indexed
        // non-uniformly. Without all of it pipelines bind textures to slots.
        const bool bindlessSupported = supported12.runtimeDescriptorArray && supported12.descriptorBindingPartiallyBound &&
            supported12.descriptorBindingSampledImageUpdateAfterBind && supported12.shaderSampledImageArrayNonUniformIndexing;
        // Async compute orders its submissions with timeline semaphores.
        if (asyncFamily && !supported12.timelineSemaphore)
        {
            asyncFamily.reset();
            --queueCount;
        }
        if (asyncFamily)
            requested12.timelineSemaphore = VK_TRUE;
        // Count-buffer multi-draws (GpuDrivenOpaque's compacted commands).
        m_impl->indirectCount = m_impl->maxIndexedIndirectBatchSize != 0 && supported12.drawIndirectCount;
        if (m_impl->indirectCount)
            requested12.drawIndirectCount = VK_TRUE;
        if (bindlessSupported)
        {
            requested12.runtimeDescriptorArray = VK_TRUE;
            requested12.descriptorBindingPartiallyBound = VK_TRUE;
            requested12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
            requested12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        }
        requested12.pNext = &requested13;
        VkPhysicalDeviceAccelerationStructureFeaturesKHR requestedStructures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        VkPhysicalDeviceRayQueryFeaturesKHR requestedRayQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR requestedPositionFetch{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR};
        if (rayTracingRequested && supported12.bufferDeviceAddress)
        {
            requested12.bufferDeviceAddress = VK_TRUE;
            requestedStructures.accelerationStructure = VK_TRUE;
            requestedRayQuery.rayQuery = VK_TRUE;
            requestedPositionFetch.rayTracingPositionFetch = VK_TRUE;
            requestedStructures.pNext = &requestedRayQuery;
            requestedRayQuery.pNext = &requestedPositionFetch;
            requestedPositionFetch.pNext = requested13.pNext;
            requested13.pNext = &requestedStructures;
            for (const char *extension : {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                          VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
                                          VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME})
                if (std::ranges::none_of(enabledDeviceExtensions, [extension](const char *existing)
                                         { return std::strcmp(existing, extension) == 0; }))
                    enabledDeviceExtensions.push_back(extension);
            m_impl->rayTracing = true;
            m_impl->rayTracingReason.clear();
            // Textured hits read UVs by buffer address (64-bit) and sample materials through the bindless table.
            if (supported.features.shaderInt64 && bindlessSupported)
            {
                enabledFeatures.shaderInt64 = VK_TRUE;
                m_impl->rayTracedTextures = true;
            }
        }
        else if (rayTracingRequested)
            m_impl->rayTracingReason = "The Vulkan device has no buffer device addresses";
        VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        deviceInfo.pNext = &requested12;
        deviceInfo.pEnabledFeatures = &enabledFeatures;
        deviceInfo.queueCreateInfoCount = queueCount;
        deviceInfo.pQueueCreateInfos = queues.data();
        deviceInfo.enabledExtensionCount = static_cast<std::uint32_t>(enabledDeviceExtensions.size());
        deviceInfo.ppEnabledExtensionNames = enabledDeviceExtensions.data();
        Check(vkCreateDevice(m_impl->physicalDevice, &deviceInfo, nullptr, &m_impl->device), "vkCreateDevice");
        volkLoadDevice(m_impl->device);
#if PLUTO_HAS_FSR2
        m_impl->fsr2Contexts.clear();
#endif
#if PLUTO_HAS_STREAMLINE
        if (enableStreamlineForAdapter)
            m_impl->streamline->ConfigureDevice(m_impl->instance, m_impl->physicalDevice,
                                                m_impl->device, m_impl->queueFamily);
#endif
        vkGetDeviceQueue(m_impl->device, m_impl->queueFamily, 0, &m_impl->queue);
        vkGetDeviceQueue(m_impl->device, m_impl->presentQueueFamily, 0, &m_impl->presentQueue);
        if (asyncFamily)
        {
            vkGetDeviceQueue(m_impl->device, *asyncFamily, 0, &m_impl->asyncQueue);
            m_impl->sharedQueueFamilies = {m_impl->queueFamily, *asyncFamily};
            VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
            timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            semaphore.pNext = &timeline;
            Check(vkCreateSemaphore(m_impl->device, &semaphore, nullptr, &m_impl->graphicsTimeline), "vkCreateSemaphore(graphics timeline)");
            Check(vkCreateSemaphore(m_impl->device, &semaphore, nullptr, &m_impl->computeTimeline), "vkCreateSemaphore(compute timeline)");
        }
        VmaVulkanFunctions functions{};
        functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        VmaAllocatorCreateInfo allocator{};
        // Only with the extension enabled; without it VMA estimates the budget from heap sizes.
        allocator.flags = memoryBudgetSupported ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0;
        if (m_impl->rayTracing)
        {
            allocator.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
            VkPhysicalDeviceAccelerationStructurePropertiesKHR structureProperties{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
            VkPhysicalDeviceProperties2 rayTracingProperties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            rayTracingProperties.pNext = &structureProperties;
            vkGetPhysicalDeviceProperties2(m_impl->physicalDevice, &rayTracingProperties);
            m_impl->accelerationScratchAlignment =
                std::max<VkDeviceSize>(structureProperties.minAccelerationStructureScratchOffsetAlignment, 1);
        }
        allocator.vulkanApiVersion = VK_API_VERSION_1_3;
        allocator.instance = m_impl->instance;
        allocator.physicalDevice = m_impl->physicalDevice;
        allocator.device = m_impl->device;
        allocator.pVulkanFunctions = &functions;
        Check(vmaCreateAllocator(&allocator, &m_impl->allocator), "vmaCreateAllocator");
        if (bindlessSupported)
            m_impl->CreateBindlessTable(std::min({MaxBindlessTextures,
                properties12.maxDescriptorSetUpdateAfterBindSampledImages,
                properties12.maxPerStageDescriptorUpdateAfterBindSampledImages}));
        m_impl->uniformAlignment = std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 1);
        for (auto &arena : m_impl->uniformArenas)
        {
            VkBufferCreateInfo uniformBuffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            uniformBuffer.size = Impl::UniformArenaSize;
            uniformBuffer.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            VmaAllocationCreateInfo uniformAllocation{};
            uniformAllocation.usage = VMA_MEMORY_USAGE_AUTO;
            uniformAllocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                      VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo allocationInfo{};
            m_impl->ShareBuffer(uniformBuffer);
            Check(vmaCreateBuffer(m_impl->allocator, &uniformBuffer, &uniformAllocation,
                                  &arena.buffer, &arena.allocation, &allocationInfo),
                  "vmaCreateBuffer(uniform arena)");
            arena.mapped = allocationInfo.pMappedData;
        }
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = m_impl->queueFamily;
        Check(vkCreateCommandPool(m_impl->device, &pool, nullptr, &m_impl->commandPool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        command.commandPool = m_impl->commandPool;
        command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        command.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(m_impl->device, &command, &m_impl->commandBuffer), "vkAllocateCommandBuffers");
        std::array<VkDescriptorPoolSize, 2> sizes{{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 16384}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384}}};
        VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        descriptors.maxSets = 32768;
        descriptors.poolSizeCount = sizes.size();
        descriptors.pPoolSizes = sizes.data();
        Check(vkCreateDescriptorPool(m_impl->device, &descriptors, nullptr, &m_impl->descriptorPool), "vkCreateDescriptorPool");
        m_impl->pipelineCache = std::make_unique<VulkanPipelineCacheFile>(m_impl->device, properties, VulkanPipelineCacheFile::DefaultPath());
        m_impl->pipelineCompiler = std::make_unique<VulkanPipelineCompiler>(VulkanPipelineCompiler::DefaultWorkerCount());
        // Persist new pipelines once a batch of compiles finishes, not only at a clean exit.
        m_impl->pipelineCompiler->SetIdleCallback([cache = m_impl->pipelineCache.get()] { (void)cache->Save(); });
        m_impl->context = std::make_unique<VulkanCommandContext>(*m_impl);
    }

    VulkanDevice::~VulkanDevice()
    {
        if (!m_impl)
            return;
        if (m_impl->device)
            m_impl->WaitIdle();
#if PLUTO_HAS_STREAMLINE
        if (m_impl->streamline)
            m_impl->streamline->Shutdown();
#endif
#if PLUTO_HAS_FSR2
        m_impl->fsr2Contexts.clear();
#endif
#if PLUTO_HAS_FSR3
        m_impl->fsr3Contexts.clear();
#endif
        m_impl->context.reset();
        // Finishes every compile still running or queued: its pipeline (and shader modules) belong to the device.
        m_impl->pipelineCompiler.reset();
        m_impl->CollectDeferredResources(UINT64_MAX);
        // The device is idle: every upload finished. Command buffers go with their pool.
        for (auto &upload : m_impl->pendingUploads)
        {
            vmaDestroyBuffer(m_impl->allocator, upload.staging, upload.stagingAllocation);
            vkDestroyFence(m_impl->device, upload.fence, nullptr);
        }
        for (auto &upload : m_impl->idleUploads)
            vkDestroyFence(m_impl->device, upload.fence, nullptr);
        m_impl->pendingUploads.clear();
        m_impl->idleUploads.clear();
        for (auto &slot : m_impl->readbacks)
        {
            // VMA_ALLOCATION_CREATE_MAPPED_BIT owns the persistent mapping.
            // No matching vmaMapMemory call was made, so destroying the
            // allocation is also responsible for releasing that mapping.
            if (slot.buffer)
                vmaDestroyBuffer(m_impl->allocator, slot.buffer, slot.allocation);
            if (slot.fence)
                vkDestroyFence(m_impl->device, slot.fence, nullptr);
            if (slot.commandPool)
                vkDestroyCommandPool(m_impl->device, slot.commandPool, nullptr);
        }
        // Every compile has finished (the compiler is gone); the cache then holds all of them.
        m_impl->pipelines.ForEach([&](auto &r)
                                  { vkDestroyPipeline(m_impl->device, PipelineToDestroy(r), nullptr); m_impl->layoutCache.Release(m_impl->device, r); });
        if (m_impl->pipelineCache)
        {
            std::string cacheError;
            if (!m_impl->pipelineCache->Save(&cacheError))
                std::cerr << cacheError << std::endl;
            m_impl->pipelineCache.reset();
        }
        m_impl->samplers.ForEach([&](auto &r)
                                 { vkDestroySampler(m_impl->device, r.sampler, nullptr); });
        m_impl->textures.ForEach([&](auto &r)
                                 { vkDestroyImageView(m_impl->device, r.view, nullptr); vmaDestroyImage(m_impl->allocator, r.image, r.allocation); });
        m_impl->accelerationStructures.ForEach([&](auto &r) { m_impl->DestroyAccelerationStructureResource(r); });
        m_impl->buffers.ForEach([&](auto &r)
                                {
            if (r.buffer)
                vmaDestroyBuffer(m_impl->allocator, r.buffer, r.allocation); });
        for (auto &arena : m_impl->uniformArenas)
            if (arena.buffer)
                vmaDestroyBuffer(m_impl->allocator, arena.buffer, arena.allocation);
        if (m_impl->descriptorPool)
            vkDestroyDescriptorPool(m_impl->device, m_impl->descriptorPool, nullptr);
        if (m_impl->bindless.pool)
            vkDestroyDescriptorPool(m_impl->device, m_impl->bindless.pool, nullptr);
        if (m_impl->graphicsTimeline)
            vkDestroySemaphore(m_impl->device, m_impl->graphicsTimeline, nullptr);
        if (m_impl->computeTimeline)
            vkDestroySemaphore(m_impl->device, m_impl->computeTimeline, nullptr);
        if (m_impl->bindless.layout)
            vkDestroyDescriptorSetLayout(m_impl->device, m_impl->bindless.layout, nullptr);
        if (m_impl->commandPool)
            vkDestroyCommandPool(m_impl->device, m_impl->commandPool, nullptr);
        if (m_impl->allocator)
            vmaDestroyAllocator(m_impl->allocator);
        if (m_impl->device)
            vkDestroyDevice(m_impl->device, nullptr);
        if (m_impl->surface)
            vkDestroySurfaceKHR(m_impl->instance, m_impl->surface, nullptr);
        if (m_impl->instance)
            vkDestroyInstance(m_impl->instance, nullptr);
    }

    std::unique_ptr<ISwapchain> VulkanDevice::CreateSwapchain(const SwapchainDescriptor &descriptor)
    {
        return std::make_unique<VulkanSwapchain>(*m_impl, descriptor);
    }

    BufferHandle VulkanDevice::CreateBuffer(const BufferDescriptor &descriptor, std::span<const std::byte> data)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        if (descriptor.immutable && data.size() != descriptor.size)
            throw std::invalid_argument("Immutable buffers require complete initial data");
        if (!descriptor.size || data.size() > descriptor.size)
            throw std::invalid_argument("Invalid Vulkan buffer size/data");
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = descriptor.size;
        info.usage = BufferUsageFlags(descriptor.usage) | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        // Geometry may feed acceleration structure builds, which read it by device address.
        if (m_impl->rayTracing && (descriptor.usage == BufferUsage::Vertex || descriptor.usage == BufferUsage::Index ||
                                   descriptor.usage == BufferUsage::VertexStorage))
            info.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO;
        allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        BufferResource resource;
        // Immutable data is never written by the CPU again. Host-visible memory
        // would make every GPU read take the slower coherent path (or PCIe), so
        // place it in device memory and upload once through staging.
        const bool deviceUpload = descriptor.immutable && !data.empty() && descriptor.usage != BufferUsage::Uniform;
        if ((descriptor.usage == BufferUsage::VertexStorage && data.empty()) || deviceUpload)
        {
            allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            allocation.flags = 0;
        }
        resource.size = descriptor.size;
        resource.usage = descriptor.usage;
        resource.immutable = descriptor.immutable;
        if (descriptor.usage == BufferUsage::Uniform)
        {
            resource.debugName = descriptor.debugName;
            resource.uniformData.resize(descriptor.size);
            resource.lastUniformWrite = m_impl->uniformFrame.load(std::memory_order_relaxed);
            if (descriptor.immutable) resource.persistentOffset = m_impl->AllocatePersistentUniform(descriptor.size);
            if (!data.empty())
                std::memcpy(resource.uniformData.data(), data.data(), data.size());
            return m_impl->buffers.Insert(std::move(resource));
        }
        for (std::size_t frame = 0; frame < 1; ++frame)
        {
            VmaAllocationInfo allocationInfo{};
            VkBuffer *buffer = &resource.buffer;
            VmaAllocation *memory = &resource.allocation;
            m_impl->ShareBuffer(info);
            Check(vmaCreateBuffer(m_impl->allocator, &info, &allocation, buffer, memory, &allocationInfo), "vmaCreateBuffer");
            if (!data.empty() && !deviceUpload)
            {
                std::memcpy(allocationInfo.pMappedData, data.data(), data.size());
                vmaFlushAllocation(m_impl->allocator, *memory, 0, data.size());
            }
        }
        if (deviceUpload)
        {
            const BufferHandle stagingHandle = CreateBuffer({data.size(), BufferUsage::Vertex, "Buffer staging"}, data);
            auto staging = std::move(*m_impl->buffers.Remove(stagingHandle));
            const VkBuffer source = staging.buffer;
            m_impl->Upload(std::move(staging), [&](VkCommandBuffer command)
            {
                const VkBufferCopy region{0, 0, data.size()};
                vkCmdCopyBuffer(command, source, resource.buffer, 1, &region);
                VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                visible.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                     0, 1, &visible, 0, nullptr, 0, nullptr);
            });
        }
        return m_impl->buffers.Insert(std::move(resource));
    }

    TextureHandle VulkanDevice::CreateTexture(const TextureDescriptor &descriptor, std::span<const std::byte> data)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        if (descriptor.normalMipmapsProvided && !descriptor.normalMap)
            throw std::invalid_argument("Packed normal mipmaps require normalMap");
        if (descriptor.normalMap && (descriptor.depth != 1 || descriptor.format != Format::R8G8B8A8Unorm))
            throw std::invalid_argument("Normal mipmaps require a linear RGBA8 2D texture");
        if (!descriptor.width || !descriptor.height || !descriptor.depth)
            throw std::invalid_argument("Invalid Vulkan texture dimensions");
        const bool blockCompressed = IsBlockCompressed(descriptor.format);
        if (blockCompressed && (descriptor.usage != TextureUsage::Sampled || descriptor.storage || descriptor.depth != 1 ||
                                descriptor.arrayLayers > 0 || descriptor.normalMap || !descriptor.mipmapsProvided))
            throw std::invalid_argument("Block-compressed textures are sampled 2D textures with provided mipmaps");
        if (blockCompressed && !SupportsSampledFormat(descriptor.format))
            throw std::invalid_argument("The Vulkan device cannot sample this block-compressed format");
        if (descriptor.mipmapsProvided && (descriptor.depth != 1 || descriptor.arrayLayers > 0 || descriptor.normalMap))
            throw std::invalid_argument("Provided mipmaps require an ordinary 2D texture");
        if (descriptor.arrayLayers > 0)
            return CreateTextureArray(descriptor, data);
        TextureResource resource;
        resource.descriptor = descriptor;
        TextureHandle handle;
        ScopeExit failedTexture([&]
        {
            if (handle.IsValid())
            {
                auto removed = m_impl->textures.Remove(handle);
                if (!removed) return;
                resource = std::move(*removed);
            }
            for (const auto storageView : resource.storageViews)
                if (storageView) vkDestroyImageView(m_impl->device, storageView, nullptr);
            if (resource.view) vkDestroyImageView(m_impl->device, resource.view, nullptr);
            if (resource.image) vmaDestroyImage(m_impl->allocator, resource.image, resource.allocation);
        });
        const auto maximumDimension = (std::max)({descriptor.width, descriptor.height, descriptor.depth});
        const std::uint32_t fullMipCount = 1u + static_cast<std::uint32_t>(
                                                      std::floor(std::log2(static_cast<double>(maximumDimension))));
        resource.mipLevels = descriptor.mipLevels != 0 ? descriptor.mipLevels
                              : descriptor.usage == TextureUsage::Sampled ? fullMipCount : 1u;
        if (descriptor.normalMipmapsProvided)
            ValidateNormalMipChain(data, descriptor.width, descriptor.height, resource.mipLevels);
        if (descriptor.mipmapsProvided &&
            data.size() != TextureChainByteSize(descriptor.format, descriptor.width, descriptor.height, resource.mipLevels))
            throw std::invalid_argument("Provided mip chain does not match the texture's format and levels");
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = descriptor.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        image.extent = {descriptor.width, descriptor.height, descriptor.depth};
        image.mipLevels = resource.mipLevels;
        image.arrayLayers = 1;
        image.format = ToVkFormat(descriptor.format);
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                      (descriptor.usage == TextureUsage::Sampled ? VK_IMAGE_USAGE_SAMPLED_BIT : descriptor.usage == TextureUsage::ColorAttachment ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                                                                                                                                  : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        if (descriptor.sampled)
            image.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        if (descriptor.storage)
            image.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        Check(vmaCreateImage(m_impl->allocator, &image, &allocation, &resource.image, &resource.allocation, nullptr), "vmaCreateImage");
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = resource.image;
        view.viewType = descriptor.depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
        view.format = image.format;
        view.subresourceRange = {Aspect(resource), 0, resource.mipLevels, 0, 1};
        Check(vkCreateImageView(m_impl->device, &view, nullptr, &resource.view), "vkCreateImageView");
        if (descriptor.storage)
        {
            resource.storageViews.resize(resource.mipLevels);
            for (std::uint32_t level = 0; level < resource.mipLevels; ++level)
            {
                view.subresourceRange.baseMipLevel = level;
                view.subresourceRange.levelCount = 1;
                Check(vkCreateImageView(m_impl->device, &view, nullptr, &resource.storageViews[level]),
                      "vkCreateImageView(storage mip)");
            }
        }
        handle = m_impl->textures.Insert(std::move(resource));
        auto *stored = m_impl->textures.Get(handle);
        if (!data.empty() && descriptor.mipmapsProvided)
        {
            // Every level is supplied: copy each one, packed from level 0 down.
            std::vector<VkBufferImageCopy> copies;
            copies.reserve(stored->mipLevels);
            std::size_t offset = 0;
            for (std::uint32_t level = 0, width = descriptor.width, height = descriptor.height; level < stored->mipLevels; ++level)
            {
                copies.push_back(VkBufferImageCopy{offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1}, {0, 0, 0}, {width, height, 1}});
                offset += TextureLevelByteSize(descriptor.format, width, height);
                width = (std::max)(1u, width / 2);
                height = (std::max)(1u, height / 2);
            }
            const BufferHandle stagingHandle = CreateBuffer({data.size(), BufferUsage::Vertex, "Texture staging"}, data);
            auto staging = std::move(*m_impl->buffers.Remove(stagingHandle));
            const VkBuffer source = staging.buffer;
            // Not waited for: later frames' reads, in any stage, come after this barrier.
            m_impl->Upload(std::move(staging), [&](VkCommandBuffer command)
            {
                m_impl->Transition(command, *stored, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                vkCmdCopyBufferToImage(command, source, stored->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    static_cast<std::uint32_t>(copies.size()), copies.data());
                m_impl->Transition(command, *stored, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT);
            });
        }
        else if (!data.empty())
        {
            VkFormatProperties formatProperties{};
            vkGetPhysicalDeviceFormatProperties(m_impl->physicalDevice, image.format, &formatProperties);
            constexpr VkFormatFeatureFlags blitFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            const bool gpuMips = !descriptor.normalMap && descriptor.depth == 1 && stored->mipLevels > 1 &&
                (descriptor.format == Format::R8G8B8A8Srgb || descriptor.format == Format::R8G8B8A8Unorm ||
                 descriptor.format == Format::R16G16B16A16Float || descriptor.format == Format::R32G32B32A32Float) &&
                (formatProperties.optimalTilingFeatures & blitFeatures) == blitFeatures;
            // Only CPU-built levels need a copy of the data: normal maps' (built here) and the box-filtered ones the loop
            // below appends. Otherwise the data is staged as given; copying it first cost a large texture (a 32 MB sun
            // occlusion layer) several milliseconds.
            const bool cpuNormalMips = descriptor.normalMap && !descriptor.normalMipmapsProvided;
            const bool cpuBoxMips = !descriptor.normalMap && !gpuMips && descriptor.depth == 1 && stored->mipLevels > 1;
            core::CpuScope mipScope("CPU normal mipmaps", core::CpuCategory::Rendering);
            std::vector<std::byte> mipData;
            if (cpuNormalMips)
                mipData = BuildNormalMipmaps(data, descriptor.width, descriptor.height, stored->mipLevels);
            else if (cpuBoxMips)
                mipData.assign(data.begin(), data.end());
            mipScope.End();
            std::vector<VkBufferImageCopy> copies;
            copies.reserve(stored->mipLevels);
            std::uint32_t mipWidth = descriptor.width;
            std::uint32_t mipHeight = descriptor.height;
            const auto texelBytes = BytesPerPixel(descriptor.format);
            std::size_t levelOffset = 0;
            copies.push_back(VkBufferImageCopy{levelOffset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {mipWidth, mipHeight, descriptor.depth}});
            for (std::uint32_t level = 1; !gpuMips && descriptor.depth == 1 && level < stored->mipLevels; ++level)
            {
                const std::uint32_t nextWidth = (std::max)(1u, mipWidth / 2u);
                const std::uint32_t nextHeight = (std::max)(1u, mipHeight / 2u);
                const std::size_t sourceOffset = levelOffset;
                levelOffset += static_cast<std::size_t>(mipWidth) * mipHeight * texelBytes;
                if (!descriptor.normalMap)
                {
                    mipData.resize(levelOffset + static_cast<std::size_t>(nextWidth) * nextHeight * texelBytes);
                    for (std::uint32_t y = 0; y < nextHeight; ++y)
                    {
                        for (std::uint32_t x = 0; x < nextWidth; ++x)
                        {
                            for (std::uint32_t channel = 0; channel < 4; ++channel)
                            {
                                if (descriptor.format == Format::R16G16B16A16Float || descriptor.format == Format::R32G32B32A32Float)
                                {
                                    float sum = 0;
                                    const bool half = descriptor.format == Format::R16G16B16A16Float;
                                    for (std::uint32_t oy = 0; oy < 2; ++oy)
                                        for (std::uint32_t ox = 0; ox < 2; ++ox)
                                        {
                                            const auto sx = (std::min)(mipWidth - 1, x * 2 + ox);
                                            const auto sy = (std::min)(mipHeight - 1, y * 2 + oy);
                                            const auto offset = sourceOffset + (static_cast<std::size_t>(sy) * mipWidth + sx) * texelBytes;
                                            if (half)
                                            {
                                                std::uint16_t value;
                                                std::memcpy(&value, mipData.data() + offset + channel * sizeof(value), sizeof(value));
                                                sum += glm::unpackHalf1x16(value);
                                            }
                                            else
                                            {
                                                float value;
                                                std::memcpy(&value, mipData.data() + offset + channel * sizeof(value), sizeof(value));
                                                sum += value;
                                            }
                                        }
                                    const auto offset = levelOffset + (static_cast<std::size_t>(y) * nextWidth + x) * texelBytes;
                                    if (half)
                                    {
                                        const auto value = glm::packHalf1x16(sum * 0.25f);
                                        std::memcpy(mipData.data() + offset + channel * sizeof(value), &value, sizeof(value));
                                    }
                                    else
                                    {
                                        const float value = sum * 0.25f;
                                        std::memcpy(mipData.data() + offset + channel * sizeof(value), &value, sizeof(value));
                                    }
                                    continue;
                                }
                                unsigned int sum = 0;
                                float linearSum = 0.0f;
                                for (std::uint32_t oy = 0; oy < 2; ++oy)
                                    for (std::uint32_t ox = 0; ox < 2; ++ox)
                                    {
                                        const auto sx = (std::min)(mipWidth - 1, x * 2 + ox);
                                        const auto sy = (std::min)(mipHeight - 1, y * 2 + oy);
                                        const auto sample = std::to_integer<std::uint8_t>(
                                            mipData[sourceOffset + (static_cast<std::size_t>(sy) * mipWidth + sx) * 4 + channel]);
                                        sum += sample;
                                        if (descriptor.format == Format::R8G8B8A8Srgb && channel < 3)
                                            linearSum += SrgbToLinear(sample);
                                    }
                                mipData[levelOffset + (static_cast<std::size_t>(y) * nextWidth + x) * 4 + channel] =
                                    descriptor.format == Format::R8G8B8A8Srgb && channel < 3
                                        ? LinearToSrgb(linearSum * 0.25f)
                                        : static_cast<std::byte>(sum / 4);
                            }
                        }
                    }
                }
                copies.push_back(VkBufferImageCopy{levelOffset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1}, {0, 0, 0}, {nextWidth, nextHeight, 1}});
                mipWidth = nextWidth;
                mipHeight = nextHeight;
            }
            const std::span<const std::byte> staged = cpuNormalMips || cpuBoxMips ? std::span<const std::byte>(mipData) : data;
            const BufferHandle stagingHandle = CreateBuffer({staged.size(), BufferUsage::Vertex, "Texture staging"}, staged);
            // The upload owns the staging from here, even while an unrelated scene frame is still being recorded.
            auto staging = std::move(*m_impl->buffers.Remove(stagingHandle));
            const VkBuffer source = staging.buffer;
            // Not waited for: later frames' reads, in any stage, come after this barrier.
            m_impl->Upload(std::move(staging), [&](VkCommandBuffer command)
            {
                m_impl->Transition(command, *stored, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                vkCmdCopyBufferToImage(command, source, stored->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    static_cast<std::uint32_t>(copies.size()), copies.data());
                // Hardware filtering handles sRGB decode/encode and avoids
                // millions of CPU colour conversions on first visibility.
                if (gpuMips)
                    m_impl->GenerateMipmaps(command, *stored, 0, 1);
                m_impl->Transition(command, *stored, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT);
            });
        }
        failedTexture.Dismiss();
        return handle;
    }

    bool VulkanDevice::UpdateTexture(TextureHandle handle, const TextureRegion &region, std::span<const std::byte> data)
    {
        if (DefersToRecordingThread())
        {
            const auto *texture = m_impl->textures.Get(handle);
            if (!texture || !IsValidTextureUpdate(texture->descriptor, region, data))
                return false;
            Defer([this, handle, region, bytes = std::vector<std::byte>(data.begin(), data.end())]
                  { UpdateTexture(handle, region, bytes); });
            return true;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        auto *texture = m_impl->textures.Get(handle);
        if (!texture || !IsValidTextureUpdate(texture->descriptor, region, data) || texture->descriptor.normalMap ||
            (texture->mipLevels > 1 && !m_impl->CanBlitMipmaps(ToVkFormat(texture->descriptor.format))))
            return false;
        const BufferHandle stagingHandle = CreateBuffer({data.size(), BufferUsage::Vertex, "Texture update staging"}, data);
        auto *staging = m_impl->buffers.Get(stagingHandle);
        ScopeExit releaseStaging([&]
        {
            if (auto removed = m_impl->buffers.Remove(stagingHandle))
                vmaDestroyBuffer(m_impl->allocator, removed->buffer, removed->allocation);
        });
        // Immediate waits for the queue: earlier frames have finished reading, later ones see the new texels.
        m_impl->Immediate([&](VkCommandBuffer command)
        {
            m_impl->Transition(command, *texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, region.layer, 1},
                {static_cast<std::int32_t>(region.x), static_cast<std::int32_t>(region.y), 0}, {region.width, region.height, 1}};
            vkCmdCopyBufferToImage(command, staging->buffer, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            m_impl->GenerateMipmaps(command, *texture, region.layer, 1);
            m_impl->Transition(command, *texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        });
        return true;
    }

    bool VulkanDevice::WriteTextureRows(TextureHandle handle, std::uint32_t firstRow, std::uint32_t rowCount,
                                        std::span<const std::byte> rows)
    {
        if (const auto *texture = m_impl->textures.Get(handle); texture && texture->arrayLayers > 1)
            return false;
        return WriteTextureLayerRows(handle, 0, firstRow, rowCount, rows);
    }

    bool VulkanDevice::WriteTextureLayerRows(TextureHandle handle, std::uint32_t layer, std::uint32_t firstRow,
                                             std::uint32_t rowCount, std::span<const std::byte> rows)
    {
        const auto valid = [&](const TextureResource &texture)
        {
            const auto &descriptor = texture.descriptor;
            const bool sampled = descriptor.usage == TextureUsage::Sampled || descriptor.sampled;
            const bool uncompressed = descriptor.format == Format::R8G8B8A8Unorm || descriptor.format == Format::R8G8B8A8Srgb ||
                descriptor.format == Format::R32Float || descriptor.format == Format::R32Uint || descriptor.format == Format::R32G32Float ||
                descriptor.format == Format::R16G16Float || descriptor.format == Format::R16G16B16A16Float || descriptor.format == Format::R32G32B32A32Float;
            return sampled && uncompressed && texture.mipLevels == 1 && descriptor.depth == 1 && layer < std::max(texture.arrayLayers, 1u) &&
                   !descriptor.storage && rowCount > 0 && firstRow < descriptor.height && rowCount <= descriptor.height - firstRow &&
                   rows.size() == std::size_t(descriptor.width) * rowCount * BytesPerPixel(descriptor.format);
        };
        if (DefersToRecordingThread())
        {
            const auto *texture = m_impl->textures.Get(handle);
            if (!texture || !valid(*texture))
                return false;
            Defer([this, handle, layer, firstRow, rowCount, bytes = std::vector<std::byte>(rows.begin(), rows.end())]
                  { WriteTextureLayerRows(handle, layer, firstRow, rowCount, bytes); });
            return true;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        auto *texture = m_impl->textures.Get(handle);
        if (!texture || !valid(*texture))
            return false;
        const BufferHandle stagingHandle = CreateBuffer({rows.size(), BufferUsage::Vertex, "Texture rows staging"}, rows);
        auto staging = std::move(*m_impl->buffers.Remove(stagingHandle));
        const VkBuffer source = staging.buffer;
        // Not waited for, as a new texture's upload (Upload): the copy runs after every frame submitted so far, its
        // first barrier waits for their reads, and every later frame sees the rows.
        m_impl->Upload(std::move(staging), [&](VkCommandBuffer command)
        {
            m_impl->Transition(command, *texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1},
                {0, static_cast<std::int32_t>(firstRow), 0}, {texture->descriptor.width, rowCount, 1}};
            vkCmdCopyBufferToImage(command, source, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            m_impl->Transition(command, *texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT);
        });
        return true;
    }

    TextureHandle VulkanDevice::CreateTextureArray(const TextureDescriptor &descriptor, std::span<const std::byte> data)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        // Half-float arrays (lightmap pages) carry their base level only: blitting float mips is not required of devices.
        const bool halfFloat = descriptor.format == Format::R16G16B16A16Float;
        if (descriptor.depth != 1 || descriptor.storage || descriptor.normalMipmapsProvided ||
            (descriptor.format != Format::R8G8B8A8Unorm && descriptor.format != Format::R8G8B8A8Srgb && !halfFloat))
            throw std::invalid_argument("RHI texture arrays are 2D RGBA8 or RGBA16F sampled textures");
        if (halfFloat && descriptor.mipLevels != 1)
            throw std::invalid_argument("RGBA16F texture arrays have one mip level");
        const std::size_t layerBytes = TextureLevelByteSize(descriptor.format, descriptor.width, descriptor.height);
        if (!data.empty() && data.size() != layerBytes * descriptor.arrayLayers)
            throw std::invalid_argument("RHI texture array data must hold every layer's base level");
        TextureResource resource;
        resource.descriptor = descriptor;
        resource.arrayLayers = descriptor.arrayLayers;
        resource.mipLevels = descriptor.mipLevels != 0 ? descriptor.mipLevels
            : 1u + static_cast<std::uint32_t>(std::floor(std::log2(static_cast<double>((std::max)(descriptor.width, descriptor.height)))));
        TextureHandle handle;
        ScopeExit failedTexture([&]
        {
            if (handle.IsValid())
            {
                auto removed = m_impl->textures.Remove(handle);
                if (!removed) return;
                resource = std::move(*removed);
            }
            if (resource.view) vkDestroyImageView(m_impl->device, resource.view, nullptr);
            if (resource.image) vmaDestroyImage(m_impl->allocator, resource.image, resource.allocation);
        });
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.extent = {descriptor.width, descriptor.height, 1};
        image.mipLevels = resource.mipLevels;
        image.arrayLayers = descriptor.arrayLayers;
        image.format = ToVkFormat(descriptor.format);
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        Check(vmaCreateImage(m_impl->allocator, &image, &allocation, &resource.image, &resource.allocation, nullptr), "vmaCreateImage(array)");
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = resource.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.format = image.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, resource.mipLevels, 0, descriptor.arrayLayers};
        Check(vkCreateImageView(m_impl->device, &view, nullptr, &resource.view), "vkCreateImageView(array)");
        handle = m_impl->textures.Insert(std::move(resource));
        auto *stored = m_impl->textures.Get(handle);
        if (!data.empty())
        {
            if (stored->mipLevels > 1 && !m_impl->CanBlitMipmaps(image.format))
                throw std::runtime_error("Vulkan texture arrays need linear blits to build mipmaps");
            const BufferHandle stagingHandle = CreateBuffer({data.size(), BufferUsage::Vertex, "Texture array staging"}, data);
            auto staging = std::move(*m_impl->buffers.Remove(stagingHandle));
            const VkBuffer source = staging.buffer;
            // Not waited for: later frames' reads, in any stage, come after this barrier.
            m_impl->Upload(std::move(staging), [&](VkCommandBuffer command)
            {
                m_impl->Transition(command, *stored, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                // The layers' base levels are contiguous in the staging buffer.
                const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, descriptor.arrayLayers},
                    {0, 0, 0}, {descriptor.width, descriptor.height, 1}};
                vkCmdCopyBufferToImage(command, source, stored->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                // Each level is blitted from the previous one for every layer at once.
                m_impl->GenerateMipmaps(command, *stored, 0, descriptor.arrayLayers);
                m_impl->Transition(command, *stored, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT);
            });
        }
        failedTexture.Dismiss();
        return handle;
    }

    SamplerHandle VulkanDevice::CreateSampler(const SamplerDescriptor &descriptor)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = info.minFilter = descriptor.linearFiltering ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = info.addressModeV = info.addressModeW = descriptor.repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.mipLodBias = descriptor.mipLodBias;
        info.minLod = std::max(descriptor.minLod, 0.0f);
        info.maxLod = VK_LOD_CLAMP_NONE;
        info.maxAnisotropy = descriptor.linearFiltering && descriptor.mipFiltering
            ? std::clamp(descriptor.maxAnisotropy, 1.0f, m_impl->maxSamplerAnisotropy)
            : 1.0f;
        info.anisotropyEnable = info.maxAnisotropy > 1.0f ? VK_TRUE : VK_FALSE;
        SamplerResource resource;
        Check(vkCreateSampler(m_impl->device, &info, nullptr, &resource.sampler), "vkCreateSampler");
        return m_impl->samplers.Insert(resource);
    }

    PipelineHandle VulkanDevice::CreateGraphicsPipeline(const GraphicsPipelineDescriptor &descriptor)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        if (descriptor.vertexShader.spirv.empty() || descriptor.fragmentShader.spirv.empty())
            throw std::invalid_argument("Vulkan pipeline requires SPIR-V shaders");
        auto module = [&](const auto &code)
        { VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; info.codeSize = code.size() * sizeof(std::uint32_t); info.pCode = code.data(); VkShaderModule result{}; Check(vkCreateShaderModule(m_impl->device, &info, nullptr, &result), "vkCreateShaderModule"); return result; };
        VkShaderModule vertex = module(descriptor.vertexShader.spirv), fragment = module(descriptor.fragmentShader.spirv);
        VkShaderModule geometry = descriptor.geometryShader.spirv.empty() ? VK_NULL_HANDLE
                                                                          : module(descriptor.geometryShader.spirv);
        PipelineResource resource;
        resource.descriptor = descriptor;
        resource.resourceBindings = descriptor.resourceBindings;
        if (descriptor.resourceBindings.empty())
            throw std::invalid_argument("Vulkan pipeline requires declared shader resource bindings");
        std::uint32_t maximumSet = 0;
        for (const auto &binding : descriptor.resourceBindings)
            maximumSet = (std::max)(maximumSet, binding.set);
        std::vector<std::vector<VkDescriptorSetLayoutBinding>> bindingsBySet(maximumSet + 1);
        for (const auto &binding : descriptor.resourceBindings)
        {
            const VkShaderStageFlags stages = binding.stages == ShaderStageMask::Vertex ? VK_SHADER_STAGE_VERTEX_BIT
                                               : binding.stages == ShaderStageMask::Fragment ? VK_SHADER_STAGE_FRAGMENT_BIT
                                               : binding.stages == ShaderStageMask::Compute ? VK_SHADER_STAGE_COMPUTE_BIT
                                               : binding.stages == ShaderStageMask::Geometry ? VK_SHADER_STAGE_GEOMETRY_BIT
                                                                                           : VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_GEOMETRY_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
            bindingsBySet[binding.set].push_back({binding.binding,
                                                  binding.type == ResourceBindingType::UniformBuffer
                                                      ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                                      : binding.type == ResourceBindingType::SampledTexture
                                                            ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                            : binding.type == ResourceBindingType::StorageBuffer ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                            : binding.type == ResourceBindingType::AccelerationStructure ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                                            : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                  1, stages, nullptr});
        }
        resource.setLayouts.resize(bindingsBySet.size());
        resource.populatedSets.resize(bindingsBySet.size());
        resource.bindingsBySet.resize(bindingsBySet.size());
        resource.dynamicUniformSlotsBySet.resize(bindingsBySet.size());
        for (const auto &binding : descriptor.resourceBindings)
        {
            resource.bindingsBySet[binding.set].push_back(binding);
        }
        for (std::size_t set = 0; set < bindingsBySet.size(); ++set)
        {
            std::ranges::sort(resource.bindingsBySet[set], {}, &GraphicsPipelineDescriptor::ResourceBinding::binding);
            for (const auto &binding : resource.bindingsBySet[set])
                if (binding.type == ResourceBindingType::UniformBuffer)
                    resource.dynamicUniformSlotsBySet[set].push_back(binding.slot);
            resource.populatedSets[set] = !bindingsBySet[set].empty();
            resource.setLayouts[set] = m_impl->layoutCache.AcquireSetLayout(m_impl->device, bindingsBySet[set],
                                                                            "vkCreateDescriptorSetLayout");
        }
        resource.descriptorSetCount = resource.setLayouts.size();
        if (descriptor.bindlessTextures)
        {
            if (!m_impl->bindless.set)
                throw std::invalid_argument("Vulkan pipeline '" + descriptor.debugName + "' requires bindless textures");
            if (resource.descriptorSetCount > BindlessTextureSet)
                throw std::invalid_argument("Bindless pipelines keep their sets below BindlessTextureSet");
            // Sets between the per-draw ones and the table stay empty.
            while (resource.setLayouts.size() < BindlessTextureSet)
                resource.setLayouts.push_back(m_impl->layoutCache.AcquireSetLayout(m_impl->device, {}, "vkCreateDescriptorSetLayout"));
            resource.descriptorSetCount = resource.setLayouts.size();
            resource.setLayouts.push_back(m_impl->bindless.layout);
            resource.bindingsBySet.resize(resource.descriptorSetCount);
            resource.dynamicUniformSlotsBySet.resize(resource.descriptorSetCount);
            resource.populatedSets.resize(resource.descriptorSetCount);
            resource.bindlessTextures = true;
        }
        resource.layout = m_impl->layoutCache.AcquirePipelineLayout(m_impl->device, resource.setLayouts,
                                                                    "vkCreatePipelineLayout");
        // The create info lives in storage the compile owns: it runs later, on a compiler worker.
        struct Build
        {
            VkDevice device = VK_NULL_HANDLE;
            const VulkanPipelineCacheFile *cache = nullptr;
            VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE, geometry = VK_NULL_HANDLE;
            std::vector<VkPipelineShaderStageCreateInfo> stages;
            std::vector<GraphicsPipelineDescriptor::SpecializationConstant> specializationConstants;
            std::vector<VkSpecializationMapEntry> specializationEntries;
            VkSpecializationInfo specialization{};
            std::vector<VkVertexInputAttributeDescription> attributes;
            VkVertexInputBindingDescription binding{};
            VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            std::vector<VkPipelineColorBlendAttachmentState> blendAttachments;
            VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            std::vector<VkDynamicState> dynamicStates{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            std::vector<VkFormat> colorFormats;
            VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            // PLUTO_VULKAN_SHADER_STATS: logged once compiled.
            std::optional<GraphicsPipelineDescriptor> statistics;
            // The compile destroys the modules once it is done with them; a compile that never runs (abandoned,
            // VulkanPipelineCompiler::Job::Abandon) leaves them to this.
            void DestroyModules() noexcept
            {
                for (auto *module : {&vertex, &fragment, &geometry})
                    if (*module)
                    {
                        vkDestroyShaderModule(device, *module, nullptr);
                        *module = VK_NULL_HANDLE;
                    }
            }
            ~Build() { DestroyModules(); }
        };
        const auto build = std::make_shared<Build>();
        build->device = m_impl->device;
        build->cache = m_impl->pipelineCache.get();
        build->vertex = vertex;
        build->fragment = fragment;
        build->geometry = geometry;
        // Slang emits the selected entry point as SPIR-V's canonical `main`.
        auto &stages = build->stages;
        stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main"});
        if (geometry)
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                              VK_SHADER_STAGE_GEOMETRY_BIT, geometry, "main"});
        stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                          VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main"});
        build->specializationConstants = descriptor.specializationConstants;
        for (std::size_t index = 0; index < build->specializationConstants.size(); ++index)
            build->specializationEntries.push_back({build->specializationConstants[index].id,
                static_cast<std::uint32_t>(index * sizeof(GraphicsPipelineDescriptor::SpecializationConstant) +
                    offsetof(GraphicsPipelineDescriptor::SpecializationConstant, value)), sizeof(std::uint32_t)});
        build->specialization = {static_cast<std::uint32_t>(build->specializationEntries.size()),
            build->specializationEntries.data(), build->specializationConstants.size() * sizeof(GraphicsPipelineDescriptor::SpecializationConstant),
            build->specializationConstants.data()};
        if (!build->specializationEntries.empty())
            for (auto &stage : stages) stage.pSpecializationInfo = &build->specialization;
        for (const auto &a : descriptor.vertexLayout.attributes)
            build->attributes.push_back({a.location, 0, ToVkFormat(a.format), a.offset});
        build->binding = {0, descriptor.vertexLayout.stride, VK_VERTEX_INPUT_RATE_VERTEX};
        auto &vertexInput = build->vertexInput;
        vertexInput.vertexBindingDescriptionCount = build->attributes.empty() ? 0u : 1u;
        vertexInput.pVertexBindingDescriptions = build->attributes.empty() ? nullptr : &build->binding;
        vertexInput.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(build->attributes.size());
        vertexInput.pVertexAttributeDescriptions = build->attributes.data();
        build->assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        build->viewport.viewportCount = 1;
        build->viewport.scissorCount = 1;
        auto &raster = build->raster;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = descriptor.cullMode == CullMode::None ? VK_CULL_MODE_NONE : descriptor.cullMode == CullMode::Front ? VK_CULL_MODE_FRONT_BIT
                                                                                                                             : VK_CULL_MODE_BACK_BIT;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1;
        build->multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        auto &depth = build->depth;
        depth.depthTestEnable = descriptor.depthTest;
        depth.depthWriteEnable = descriptor.depthWrite;
        depth.depthCompareOp = ToVkCompare(descriptor.depthCompare);
        const std::size_t colorAttachmentCount = descriptor.colorFormats.empty()
                                                     ? (descriptor.colorFormat == Format::Undefined ? 0u : 1u)
                                                     : descriptor.colorFormats.size();
        build->blendAttachments.resize(colorAttachmentCount);
        for (auto &blend : build->blendAttachments)
        {
            blend.colorWriteMask = 0xf;
            blend.blendEnable = descriptor.blend.enabled;
            blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend.colorBlendOp = VK_BLEND_OP_ADD;
            blend.srcAlphaBlendFactor = descriptor.blend.preserveDestinationAlpha ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
            blend.dstAlphaBlendFactor = descriptor.blend.preserveDestinationAlpha ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        build->blending.attachmentCount = static_cast<std::uint32_t>(build->blendAttachments.size());
        build->blending.pAttachments = build->blendAttachments.data();
        if (descriptor.dynamicCullMode)
            build->dynamicStates.push_back(VK_DYNAMIC_STATE_CULL_MODE);
        build->dynamicState.dynamicStateCount = static_cast<std::uint32_t>(build->dynamicStates.size());
        build->dynamicState.pDynamicStates = build->dynamicStates.data();
        if (descriptor.colorFormats.empty() && descriptor.colorFormat != Format::Undefined)
            build->colorFormats.push_back(ToVkFormat(descriptor.colorFormat));
        else
            for (const auto format : descriptor.colorFormats)
                build->colorFormats.push_back(ToVkFormat(format));
        auto &rendering = build->rendering;
        rendering.colorAttachmentCount = static_cast<std::uint32_t>(build->colorFormats.size());
        rendering.pColorAttachmentFormats = build->colorFormats.data();
        rendering.depthAttachmentFormat = descriptor.depthFormat == Format::Undefined ? VK_FORMAT_UNDEFINED : ToVkFormat(descriptor.depthFormat);
        auto &info = build->info;
        info.pNext = &build->rendering;
        info.stageCount = static_cast<std::uint32_t>(stages.size());
        info.pStages = stages.data();
        info.pVertexInputState = &build->vertexInput;
        info.pInputAssemblyState = &build->assembly;
        info.pViewportState = &build->viewport;
        info.pRasterizationState = &build->raster;
        info.pMultisampleState = &build->multisample;
        info.pDepthStencilState = &build->depth;
        info.pColorBlendState = &build->blending;
        info.pDynamicState = &build->dynamicState;
        info.layout = resource.layout;
        if (m_impl->shaderStatistics)
            build->statistics = descriptor;
        resource.compile = m_impl->pipelineCompiler->Submit([build](VkPipeline &pipeline)
        {
            const auto use = build->cache->Use();
            const VkResult result = vkCreateGraphicsPipelines(build->device, build->cache->Get(), 1, &build->info, nullptr, &pipeline);
            if (build->statistics && result == VK_SUCCESS)
                LogShaderStatistics(build->device, pipeline, *build->statistics);
            build->DestroyModules();
            return result;
        }, descriptor.debugName, descriptor.compileTiming == GraphicsPipelineDescriptor::CompileTiming::OnFirstUse
            ? VulkanPipelineCompiler::Start::OnFirstUse
            : descriptor.compileTiming == GraphicsPipelineDescriptor::CompileTiming::Idle
            ? VulkanPipelineCompiler::Start::Idle : VulkanPipelineCompiler::Start::Background);
        // A serial compiler has already compiled it: report a failure now, as the device always did.
        if (m_impl->pipelineCompiler->IsSerial() && !CompiledPipeline(resource))
        {
            m_impl->layoutCache.Release(m_impl->device, resource);
            (void)ResolvePipeline(resource);
        }
        return m_impl->pipelines.Insert(std::move(resource));
    }

    PipelineHandle VulkanDevice::CreateComputePipeline(const ComputePipelineDescriptor &descriptor)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        if (descriptor.computeShader.spirv.empty() || descriptor.resourceBindings.empty())
            throw std::invalid_argument("Vulkan compute pipeline requires SPIR-V and declared resources");

        PipelineResource resource;
        resource.resourceBindings.assign(descriptor.resourceBindings.begin(), descriptor.resourceBindings.end());
        resource.compute = true;
        std::uint32_t maximumSet = 0;
        for (const auto &binding : descriptor.resourceBindings)
            maximumSet = (std::max)(maximumSet, binding.set);
        std::vector<std::vector<VkDescriptorSetLayoutBinding>> nativeBindings(maximumSet + 1);
        resource.setLayouts.resize(maximumSet + 1);
        resource.populatedSets.resize(maximumSet + 1);
        resource.bindingsBySet.resize(maximumSet + 1);
        resource.dynamicUniformSlotsBySet.resize(maximumSet + 1);
        for (const auto &binding : descriptor.resourceBindings)
        {
            const auto descriptorType = binding.type == ResourceBindingType::UniformBuffer
                                            ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                        : binding.type == ResourceBindingType::SampledTexture
                                            ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                            : binding.type == ResourceBindingType::StorageBuffer ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                            : binding.type == ResourceBindingType::AccelerationStructure ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                                            : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            nativeBindings[binding.set].push_back(
                {binding.binding, descriptorType, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            resource.bindingsBySet[binding.set].push_back(binding);
        }
        for (std::size_t set = 0; set < nativeBindings.size(); ++set)
        {
            std::ranges::sort(resource.bindingsBySet[set], {},
                              &GraphicsPipelineDescriptor::ResourceBinding::binding);
            for (const auto &binding : resource.bindingsBySet[set])
                if (binding.type == ResourceBindingType::UniformBuffer)
                    resource.dynamicUniformSlotsBySet[set].push_back(binding.slot);
            resource.populatedSets[set] = !nativeBindings[set].empty();
            resource.setLayouts[set] = m_impl->layoutCache.AcquireSetLayout(m_impl->device, nativeBindings[set],
                                                                            "vkCreateDescriptorSetLayout(compute)");
        }
        resource.descriptorSetCount = resource.setLayouts.size();
        if (descriptor.bindlessTextures)
        {
            // As graphics pipelines: empty sets up to the table, which binds last (BindBindlessTextures).
            if (!m_impl->bindless.set)
                throw std::invalid_argument("Vulkan compute pipeline '" + descriptor.debugName + "' requires bindless textures");
            if (resource.descriptorSetCount > BindlessTextureSet)
                throw std::invalid_argument("Bindless pipelines keep their sets below BindlessTextureSet");
            while (resource.setLayouts.size() < BindlessTextureSet)
                resource.setLayouts.push_back(
                    m_impl->layoutCache.AcquireSetLayout(m_impl->device, {}, "vkCreateDescriptorSetLayout(compute)"));
            resource.descriptorSetCount = resource.setLayouts.size();
            resource.setLayouts.push_back(m_impl->bindless.layout);
            resource.bindingsBySet.resize(resource.descriptorSetCount);
            resource.dynamicUniformSlotsBySet.resize(resource.descriptorSetCount);
            resource.populatedSets.resize(resource.descriptorSetCount);
            resource.bindlessTextures = true;
        }
        resource.layout = m_impl->layoutCache.AcquirePipelineLayout(m_impl->device, resource.setLayouts,
                                                                    "vkCreatePipelineLayout(compute)");
        VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        moduleInfo.codeSize = descriptor.computeShader.spirv.size() * sizeof(std::uint32_t);
        moduleInfo.pCode = descriptor.computeShader.spirv.data();
        VkShaderModule module = VK_NULL_HANDLE;
        Check(vkCreateShaderModule(m_impl->device, &moduleInfo, nullptr, &module),
              "vkCreateShaderModule(compute)");
        resource.descriptor.debugName = descriptor.debugName;
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                      VK_SHADER_STAGE_COMPUTE_BIT, module, "main"};
        info.layout = resource.layout;
        // The create info holds no pointers into this frame (the entry point is a literal): it is copied to the compile.
        // The module goes with the compile, compiled or abandoned (VulkanPipelineCompiler::Job::Abandon).
        struct ComputeBuild
        {
            VkDevice device = VK_NULL_HANDLE;
            VkShaderModule module = VK_NULL_HANDLE;
            ~ComputeBuild() { if (module) vkDestroyShaderModule(device, module, nullptr); }
        };
        auto build = std::make_shared<ComputeBuild>();
        build->device = m_impl->device;
        build->module = module;
        resource.compile = m_impl->pipelineCompiler->Submit(
            [build, cache = m_impl->pipelineCache.get(), info](VkPipeline &pipeline)
            {
                const auto use = cache->Use();
                const VkResult result = vkCreateComputePipelines(build->device, cache->Get(), 1, &info, nullptr, &pipeline);
                vkDestroyShaderModule(build->device, build->module, nullptr);
                build->module = VK_NULL_HANDLE;
                return result;
            }, descriptor.debugName);
        if (m_impl->pipelineCompiler->IsSerial() && !CompiledPipeline(resource))
        {
            m_impl->layoutCache.Release(m_impl->device, resource);
            (void)ResolvePipeline(resource);
        }
        return m_impl->pipelines.Insert(std::move(resource));
    }

    bool VulkanDevice::SupportsRecordingThread() const noexcept { return true; }

    std::uint64_t VulkanDevice::PendingSubmission() const noexcept
    {
        return m_impl->context ? m_impl->context->RetirementSubmission() : 0;
    }

    std::uint64_t VulkanDevice::CompletedSubmission() const noexcept
    {
        return std::atomic_ref(m_impl->completedSubmission).load(std::memory_order_acquire);
    }

    std::uint32_t VulkanDevice::BindlessTextureCapacity() const noexcept { return m_impl->bindless.capacity; }

    std::uint32_t VulkanDevice::RegisterBindlessTexture(TextureHandle textureHandle, SamplerHandle samplerHandle)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        auto &table = m_impl->bindless;
        auto *texture = m_impl->textures.Get(textureHandle);
        auto *sampler = m_impl->samplers.Get(samplerHandle);
        // Only images that stay shader-readable qualify: nothing transitions them on a bindless read.
        if (!table.set || !texture || !sampler || texture->descriptor.usage != TextureUsage::Sampled ||
            texture->descriptor.storage || texture->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            return InvalidBindlessIndex;
        const auto completed = std::atomic_ref(m_impl->completedSubmission).load(std::memory_order_acquire);
        std::erase_if(table.retiring, [&](const auto &retiring)
        {
            if (retiring.first > completed)
                return false;
            table.free.push_back(retiring.second);
            return true;
        });
        std::uint32_t index = InvalidBindlessIndex;
        if (!table.free.empty())
        {
            index = table.free.back();
            table.free.pop_back();
        }
        else if (table.used < table.capacity)
            index = table.used++;
        else
            return InvalidBindlessIndex;
        const VkDescriptorImageInfo image{sampler->sampler, texture->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = table.set;
        write.dstArrayElement = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        vkUpdateDescriptorSets(m_impl->device, 1, &write, 0, nullptr);
        ++texture->bindlessReferences;
        table.textures[index] = textureHandle;
        return index;
    }

    void VulkanDevice::ReleaseBindlessTexture(std::uint32_t index)
    {
        std::lock_guard lock(m_impl->sharedMutex);
        auto &table = m_impl->bindless;
        if (index >= table.used)
            return;
        if (auto *texture = m_impl->textures.Get(table.textures[index]); texture && texture->bindlessReferences)
            --texture->bindlessReferences;
        table.textures[index] = {};
        // Frames recorded so far may still sample the slot.
        table.retiring.emplace_back(m_impl->context ? m_impl->context->RetirementSubmission() : 0, index);
    }

    void VulkanDevice::SetRecordingThread(std::thread::id thread)
    {
        m_impl->recordingThread.store(thread, std::memory_order_release);
    }

    // Whether a call must be left for the next frame to apply (see SetRecordingThread): it comes from another thread
    // while a render thread records, or it has to stay behind calls still waiting from then. Threads bound to a
    // parallel recording context record for the render thread and apply calls at once.
    bool VulkanDevice::DefersToRecordingThread() const
    {
        if (t_threadRecorder)
            return false;
        const auto recorder = m_impl->recordingThread.load(std::memory_order_acquire);
        if (recorder == std::this_thread::get_id())
            return false;
        if (recorder != std::thread::id{})
            return true;
        std::lock_guard lock(m_impl->deferredWorkMutex);
        return !m_impl->deferredWork.empty();
    }

    void VulkanDevice::Defer(std::function<void()> work)
    {
        std::lock_guard lock(m_impl->deferredWorkMutex);
        m_impl->deferredWork.push_back(std::move(work));
    }

    void VulkanDevice::UpdateBuffer(BufferHandle handle, std::size_t offset, std::span<const std::byte> data)
    {
        auto *resource = m_impl->buffers.Get(handle);
        if (!resource || offset > resource->size || data.size() > resource->size - offset)
            throw std::invalid_argument("Invalid Vulkan buffer update");
        if (resource->immutable) throw std::invalid_argument("Cannot update an immutable buffer");
        if (DefersToRecordingThread())
        {
            Defer([this, handle, offset, bytes = std::vector<std::byte>(data.begin(), data.end())]
                  { UpdateBuffer(handle, offset, bytes); });
            return;
        }
        if (resource->usage == BufferUsage::Uniform)
        {
            // Lock-free (see EnsureUniformResident): each buffer is updated by one thread at a time.
            const auto uploadStart = std::chrono::steady_clock::now();
            m_impl->DemoteUniform(*resource, m_impl->context ? m_impl->context->RetirementSubmission() : 0);
            auto &arena = m_impl->uniformArenas[m_impl->activeFrameIndex];
            const bool wasResident = std::atomic_ref(resource->uniformEpochs[m_impl->activeFrameIndex])
                                         .load(std::memory_order_acquire) == arena.epoch;
            std::memcpy(resource->uniformData.data() + offset, data.data(), data.size());
            const auto arenaOffset = m_impl->EnsureUniformResident(*resource);
            if (wasResident && !data.empty())
            {
                const auto dirtyStart = arenaOffset + offset;
                std::memcpy(static_cast<std::byte *>(arena.mapped) + dirtyStart, data.data(), data.size());
                arena.MarkDirty(dirtyStart, data.size());
                m_impl->uniformBytesUploaded.fetch_add(data.size(), std::memory_order_relaxed);
            }
            m_impl->uniformUploadNanoseconds.fetch_add(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - uploadStart).count()),
                std::memory_order_relaxed);
            return;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        if (resource->usage == BufferUsage::Storage || resource->usage == BufferUsage::VertexStorage ||
            ((resource->usage == BufferUsage::Vertex || resource->usage == BufferUsage::Index) &&
             m_impl->context->ThreadRecorder().CanRecordUploads()))
        {
            // Recorded into the context bound on this thread (a parallel one), else the frame's. GPU copies keep
            // the update ordered with earlier and later GPU reads of the buffer.
            if (offset % 4 || data.size() % 4)
                throw std::logic_error("Recorded buffer uploads require four-byte alignment");
            m_impl->context->ThreadRecorder().QueueBufferUpload(resource->buffer, offset, data);
            return;
        }
        const auto allocation = resource->allocation;
        void *mapped = nullptr;
        Check(vmaMapMemory(m_impl->allocator, allocation, &mapped), "vmaMapMemory");
        std::memcpy(static_cast<std::byte *>(mapped) + offset, data.data(), data.size());
        vmaFlushAllocation(m_impl->allocator, allocation, offset, data.size());
        vmaUnmapMemory(m_impl->allocator, allocation);
    }
    void VulkanDevice::DestroyBuffer(BufferHandle h)
    {
        if (DefersToRecordingThread())
        {
            Defer([this, h] { DestroyBuffer(h); });
            return;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        if (auto r = m_impl->buffers.Remove(h))
        {
            const auto retireAfter = m_impl->context ? m_impl->context->RetirementSubmission() : 0u;
            m_impl->deferredBuffers.push_back({retireAfter, std::move(*r)});
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
    }
    std::optional<DeviceMemoryBudget> VulkanDevice::GetMemoryBudget() const
    {
        if (!m_impl->allocator)
            return std::nullopt;
        const VkPhysicalDeviceMemoryProperties *properties = nullptr;
        vmaGetMemoryProperties(m_impl->allocator, &properties);
        std::vector<VmaBudget> budgets(properties->memoryHeapCount);
        // With VK_EXT_memory_budget (requested at allocator creation) these follow the driver; otherwise VMA estimates
        // them from heap sizes and its own allocations.
        vmaGetHeapBudgets(m_impl->allocator, budgets.data());
        DeviceMemoryBudget total;
        for (std::uint32_t heap = 0; heap < properties->memoryHeapCount; ++heap)
            if (properties->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            {
                total.budgetBytes += budgets[heap].budget;
                total.usageBytes += budgets[heap].usage;
            }
        return total;
    }

    RayTracingSupport VulkanDevice::GetRayTracingSupport() const
    {
        return {m_impl->rayTracing, m_impl->rayTracingReason, m_impl->rayTracedTextures && m_impl->bindless.capacity != 0};
    }

    std::uint64_t VulkanDevice::GetBufferDeviceAddress(BufferHandle handle) const
    {
        // Only geometry buffers get the address usage, and only with ray tracing (CreateBuffer).
        const auto *resource = m_impl->buffers.Get(handle);
        if (!m_impl->rayTracing || !resource || !resource->buffer ||
            (resource->usage != BufferUsage::Vertex && resource->usage != BufferUsage::Index &&
             resource->usage != BufferUsage::VertexStorage))
            return 0;
        return m_impl->BufferAddress(resource->buffer);
    }

    AccelerationStructureHandle VulkanDevice::CreateBottomLevelAccelerationStructure(
        const BottomLevelAccelerationStructureDescriptor &descriptor)
    {
        if (!m_impl->rayTracing || descriptor.geometries.empty())
            return {};
        std::lock_guard lock(m_impl->sharedMutex);
        // Sizes only depend on counts and formats; addresses are filled at build time.
        std::vector<VkAccelerationStructureGeometryKHR> geometries;
        std::vector<std::uint32_t> primitiveCounts;
        for (const auto &source : descriptor.geometries)
        {
            if (!m_impl->buffers.Get(source.vertices) || !m_impl->buffers.Get(source.indices) || source.indexCount < 3 ||
                source.vertexStride < 12)
                throw std::invalid_argument("Invalid Vulkan bottom-level geometry");
            VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            geometry.flags = source.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
            geometry.geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
            geometry.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            geometry.geometry.triangles.vertexStride = source.vertexStride;
            geometry.geometry.triangles.maxVertex = source.vertexCount > 0 ? source.vertexCount - 1 : 0;
            geometry.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
            geometries.push_back(geometry);
            primitiveCounts.push_back(source.indexCount / 3);
        }
        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.geometryCount = static_cast<std::uint32_t>(geometries.size());
        build.pGeometries = geometries.data();
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(m_impl->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build,
                                                primitiveCounts.data(), &sizes);
        AccelerationStructureResource resource;
        resource.geometries = descriptor.geometries;
        resource.debugName = descriptor.debugName;
        resource.storage = m_impl->CreateAddressedBuffer(sizes.accelerationStructureSize,
                                                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
        resource.scratch = m_impl->CreateAddressedBuffer(sizes.buildScratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false,
                                                         m_impl->accelerationScratchAlignment);
        VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        create.buffer = resource.storage.buffer;
        create.size = sizes.accelerationStructureSize;
        create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(m_impl->device, &create, nullptr, &resource.structure) != VK_SUCCESS)
        {
            m_impl->DestroyAccelerationStructureResource(resource);
            throw std::runtime_error("vkCreateAccelerationStructureKHR(bottom level) failed");
        }
        VkAccelerationStructureDeviceAddressInfoKHR addressInfo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addressInfo.accelerationStructure = resource.structure;
        resource.address = vkGetAccelerationStructureDeviceAddressKHR(m_impl->device, &addressInfo);
        return m_impl->accelerationStructures.Insert(std::move(resource));
    }

    AccelerationStructureHandle VulkanDevice::CreateTopLevelAccelerationStructure(
        const TopLevelAccelerationStructureDescriptor &descriptor)
    {
        if (!m_impl->rayTracing || descriptor.maxInstances == 0)
            return {};
        std::lock_guard lock(m_impl->sharedMutex);
        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
        VkAccelerationStructureBuildGeometryInfoKHR build{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.geometryCount = 1;
        build.pGeometries = &geometry;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(m_impl->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build,
                                                &descriptor.maxInstances, &sizes);
        AccelerationStructureResource resource;
        resource.topLevel = true;
        resource.maxInstances = descriptor.maxInstances;
        resource.debugName = descriptor.debugName;
        resource.storage = m_impl->CreateAddressedBuffer(sizes.accelerationStructureSize,
                                                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
        resource.scratch = m_impl->CreateAddressedBuffer(sizes.buildScratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false,
                                                         m_impl->accelerationScratchAlignment);
        resource.instances = m_impl->CreateAddressedBuffer(
            VkDeviceSize(AccelerationInstanceFrames) * descriptor.maxInstances * sizeof(VkAccelerationStructureInstanceKHR),
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true, 16);
        VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        create.buffer = resource.storage.buffer;
        create.size = sizes.accelerationStructureSize;
        create.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(m_impl->device, &create, nullptr, &resource.structure) != VK_SUCCESS)
        {
            m_impl->DestroyAccelerationStructureResource(resource);
            throw std::runtime_error("vkCreateAccelerationStructureKHR(top level) failed");
        }
        return m_impl->accelerationStructures.Insert(std::move(resource));
    }

    void VulkanDevice::DestroyAccelerationStructure(AccelerationStructureHandle h)
    {
        if (DefersToRecordingThread())
        {
            Defer([this, h] { DestroyAccelerationStructure(h); });
            return;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        if (auto r = m_impl->accelerationStructures.Remove(h))
        {
            const auto retireAfter = m_impl->context ? m_impl->context->RetirementSubmission() : 0u;
            m_impl->deferredAccelerationStructures.push_back({retireAfter, std::move(*r)});
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
    }

    void VulkanDevice::DestroyTexture(TextureHandle h)
    {
        if (DefersToRecordingThread())
        {
            Defer([this, h] { DestroyTexture(h); });
            return;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        // Resizing an editor target may retire an image while its buffered
        // readback is still queued. Wait only for slots that reference this
        // image rather than idling the whole device.
        for (auto &slot : m_impl->readbacks)
            if (slot.pending && slot.source == h)
            {
                vkWaitForFences(m_impl->device, 1, &slot.fence, VK_TRUE, UINT64_MAX);
                slot.pending = false;
            }
        if (auto r = m_impl->textures.Remove(h))
        {
            if (r->bindlessReferences)
                std::ranges::replace(m_impl->bindless.textures, h, TextureHandle{});
            m_impl->context->InvalidateDescriptorCaches();
            const auto retireAfter = m_impl->context->RetirementSubmission();
            m_impl->deferredTextures.push_back({retireAfter, std::move(*r)});
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
    }
    void VulkanDevice::DestroySampler(SamplerHandle h)
    {
        if (DefersToRecordingThread())
        {
            Defer([this, h] { DestroySampler(h); });
            return;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        if (auto r = m_impl->samplers.Remove(h))
        {
            m_impl->context->InvalidateDescriptorCaches();
            const auto retireAfter = m_impl->context->RetirementSubmission();
            m_impl->deferredSamplers.push_back({retireAfter, std::move(*r)});
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
    }
    bool VulkanDevice::IsPipelineReady(PipelineHandle h) const
    {
        std::lock_guard lock(m_impl->sharedMutex);
        const auto *resource = m_impl->pipelines.Get(h);
        return resource && (!resource->compile || resource->compile->IsDone());
    }

    void VulkanDevice::DestroyPipeline(PipelineHandle h)
    {
        if (DefersToRecordingThread())
        {
            Defer([this, h] { DestroyPipeline(h); });
            return;
        }
        std::lock_guard lock(m_impl->sharedMutex);
        if (auto r = m_impl->pipelines.Remove(h))
        {
            m_impl->context->InvalidateDescriptorCaches();
            const auto retireAfter = m_impl->context->RetirementSubmission();
            m_impl->deferredPipelines.push_back({retireAfter, std::move(*r)});
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
    }
    ICommandContext &VulkanDevice::GetImmediateContext() { return *m_impl->context; }
    RenderDeviceTimingStats VulkanDevice::GetTimingStats(std::string_view submissionLabel) const
    {
        if (!submissionLabel.empty())
        {
            std::lock_guard timingLock(m_impl->timingMutex);
            const auto found = m_impl->timingStatsBySubmission.find(std::string(submissionLabel));
            if (found != m_impl->timingStatsBySubmission.end())
                return found->second;
            return {};
        }
        return m_impl->timingStats;
    }
    bool VulkanDevice::SupportsSampledFormat(Format format) const noexcept
    {
        if (IsBlockCompressed(format) && !m_impl->textureCompressionBC)
            return false;
        VkFormat native = VK_FORMAT_UNDEFINED;
        try { native = ToVkFormat(format); }
        catch (const std::invalid_argument &) { return false; }
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(m_impl->physicalDevice, native, &properties);
        constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        return (properties.optimalTilingFeatures & required) == required;
    }

    TemporalUpscalerSupport VulkanDevice::GetTemporalUpscalerSupport(TemporalUpscaler upscaler) const
    {
        if (upscaler == TemporalUpscaler::Fsr2)
        {
#if PLUTO_HAS_FSR2
            return m_impl->device ? TemporalUpscalerSupport{true, {}}
                                  : TemporalUpscalerSupport{false, "AMD FSR2 was not initialized"};
#else
            return {false, "PlutoGE was built without AMD FSR2 (PLUTO_ENABLE_FSR2=OFF)"};
#endif
        }
        if (upscaler == TemporalUpscaler::Fsr3)
        {
#if PLUTO_HAS_FSR3
            return m_impl->device ? m_impl->Fsr3Api().Support()
                                  : TemporalUpscalerSupport{false, "AMD FSR 3.1 was not initialized"};
#else
            return {false, "PlutoGE was built without AMD FSR 3.1 (PLUTO_ENABLE_FSR3=OFF)"};
#endif
        }
        if (upscaler != TemporalUpscaler::Dlss)
            return {false, "The requested Vulkan temporal upscaler is not implemented"};
#if PLUTO_HAS_STREAMLINE
        return m_impl->streamline ? m_impl->streamline->Support()
                                  : TemporalUpscalerSupport{false, "Streamline was not initialized"};
#else
        return {false, "PlutoGE was built without Streamline (PLUTO_ENABLE_STREAMLINE=OFF)"};
#endif
    }

    std::string VulkanDevice::GetTemporalUpscalerFailureReason(TemporalUpscaler upscaler) const
    {
#if PLUTO_HAS_FSR2
        if (upscaler == TemporalUpscaler::Fsr2) return m_impl->fsr2FailureReason;
#endif
#if PLUTO_HAS_FSR3
        if (upscaler == TemporalUpscaler::Fsr3) return m_impl->fsr3FailureReason;
#endif
#if PLUTO_HAS_STREAMLINE
        if (upscaler == TemporalUpscaler::Dlss && m_impl->streamline)
            return m_impl->streamline->EvaluationFailureReason();
#endif
        return {};
    }

    Extent2D VulkanDevice::GetOptimalRenderSize(const TemporalUpscalerOptions &options,
                                                Extent2D outputSize) const
    {
#if PLUTO_HAS_STREAMLINE
        if (options.technology == TemporalUpscaler::Dlss && m_impl->streamline)
            return m_impl->streamline->OptimalSize(options, outputSize);
#endif
#if PLUTO_HAS_FSR2
        if (options.technology == TemporalUpscaler::Fsr2 && m_impl->device)
            return Fsr2Vulkan::OptimalSize(options, outputSize);
#endif
#if PLUTO_HAS_FSR3
        if (options.technology == TemporalUpscaler::Fsr3 && m_impl->device)
            return AmdQualityRenderSize(options, outputSize);
#endif
        return outputSize;
    }

    bool VulkanDevice::EvaluateTemporalUpscaler(const TemporalUpscalerOptions &options,
                                                const TemporalUpscalerFrame &frame)
    {
        if (!m_impl->context)
            return false;
        auto *color = m_impl->textures.Get(frame.color);
        auto *depth = m_impl->textures.Get(frame.depth);
        auto *motion = m_impl->textures.Get(frame.motionVectors);
        auto *output = m_impl->textures.Get(frame.output);
        if (!color || !depth || !motion || !output || !output->descriptor.storage)
            return false;
        const auto commandBuffer = m_impl->context->NativeCommandBuffer();
        if (!commandBuffer)
            return false;
        m_impl->Transition(commandBuffer, *color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        // FSR 3.1 samples depth through its own views and expects every input in SHADER_READ_ONLY_OPTIMAL.
        m_impl->Transition(commandBuffer, *depth,
                           options.technology == TemporalUpscaler::Fsr3 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                                        : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        m_impl->Transition(commandBuffer, *motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        m_impl->Transition(commandBuffer, *output, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        auto *opaque = m_impl->textures.Get(frame.opaqueColor);
        auto *reactive = m_impl->textures.Get(frame.reactiveMask);
        if (!opaque || !reactive || !reactive->descriptor.storage)
            opaque = reactive = nullptr;
        if (opaque)
        {
            m_impl->Transition(commandBuffer, *opaque, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            m_impl->Transition(commandBuffer, *reactive, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        }
        bool result = false;
#if PLUTO_HAS_STREAMLINE
        if (options.technology == TemporalUpscaler::Dlss && m_impl->streamline)
        {
            result = m_impl->streamline->Evaluate(options, frame, commandBuffer,
                                                   {color, depth, motion, output});
        }
#endif
#if PLUTO_HAS_FSR2
        if (options.technology == TemporalUpscaler::Fsr2 && m_impl->device)
        {
            auto &context = m_impl->fsr2Contexts[frame.contextId];
            if (context && context->RequiresRecreation(options, frame))
            {
                const auto retireAfter = m_impl->context->RetirementSubmission();
                m_impl->deferredFsr2Contexts.push_back({retireAfter, std::move(context)});
            }
            if (!context)
                context = std::make_unique<Fsr2Vulkan>(m_impl->physicalDevice, m_impl->device);
            result = context->Evaluate(options, frame, commandBuffer,
                                       {color, depth, motion, output}, {opaque, reactive});
            m_impl->fsr2FailureReason = result ? std::string{} : context->Support().reason;
        }
#endif
#if PLUTO_HAS_FSR3
        if (options.technology == TemporalUpscaler::Fsr3 && m_impl->device && m_impl->Fsr3Api().Support().supported)
        {
            auto &context = m_impl->fsr3Contexts[frame.contextId];
            if (context && context->RequiresRecreation(options, frame))
            {
                const auto retireAfter = m_impl->context->RetirementSubmission();
                m_impl->deferredFsr3Contexts.push_back({retireAfter, std::move(context)});
            }
            if (!context)
                context = std::make_unique<Fsr3Vulkan>(m_impl->Fsr3Api(), m_impl->device);
            result = context->Evaluate(options, frame, commandBuffer,
                                       {color, depth, motion, output}, {opaque, reactive});
            m_impl->fsr3FailureReason = result ? std::string{} : context->Support().reason;
        }
#endif
        m_impl->context->InvalidateAfterExternalCommands();
        return result;
    }

    void VulkanDevice::ReleaseTemporalUpscalerContext(std::uint64_t contextId)
    {
#if PLUTO_HAS_STREAMLINE
        if (m_impl->streamline && m_impl->streamline->HasViewport(contextId))
        {
            // Streamline requires all pending feature evaluations to finish
            // before slFreeResources. Reconstruction changes are infrequent,
            // so an explicit idle here is preferable to leaking old viewport
            // contexts until device shutdown.
            if (m_impl->device)
                m_impl->WaitIdle();
            m_impl->streamline->ReleaseViewport(contextId);
        }
#endif
#if PLUTO_HAS_FSR2
        const auto found = m_impl->fsr2Contexts.find(contextId);
        if (found != m_impl->fsr2Contexts.end())
        {
            const auto retireAfter = m_impl->context
                                         ? m_impl->context->RetirementSubmission()
                                         : 0u;
            m_impl->deferredFsr2Contexts.push_back({retireAfter, std::move(found->second)});
            m_impl->fsr2Contexts.erase(found);
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
#endif
#if PLUTO_HAS_FSR3
        if (const auto fsr3 = m_impl->fsr3Contexts.find(contextId); fsr3 != m_impl->fsr3Contexts.end())
        {
            const auto retireAfter = m_impl->context ? m_impl->context->RetirementSubmission() : 0u;
            m_impl->deferredFsr3Contexts.push_back({retireAfter, std::move(fsr3->second)});
            m_impl->fsr3Contexts.erase(fsr3);
            if (retireAfter == 0)
                m_impl->CollectDeferredResources(0);
        }
#else
        static_cast<void>(contextId);
#endif
    }
    const std::string &VulkanDevice::GetDeviceName() const noexcept { return m_impl->deviceName; }

    std::optional<VulkanEditorContext> VulkanDevice::GetEditorContext(const ISwapchain &swapchain) const noexcept
    {
        const auto *vulkanSwapchain = dynamic_cast<const VulkanSwapchain *>(&swapchain);
        if (!vulkanSwapchain)
            return std::nullopt;
        return VulkanEditorContext{
            m_impl->instance, m_impl->physicalDevice, m_impl->device, m_impl->queueFamily, m_impl->queue,
            vulkanSwapchain->GetNativeFormat(), vulkanSwapchain->GetImageCount()};
    }

    std::optional<VulkanEditorContext> VulkanDevice::GetPresentationContext() const noexcept
    {
        if (!m_impl->presentation)
            return std::nullopt;
        return VulkanEditorContext{
            m_impl->instance, m_impl->physicalDevice, m_impl->device, m_impl->queueFamily, m_impl->queue};
    }

    std::unique_lock<std::recursive_mutex> VulkanDevice::LockQueue() const
    {
        return std::unique_lock(m_impl->queueMutex);
    }

    bool VulkanDevice::SetJoinedPresenter(ISwapchain &swapchain, VulkanJoinedPresenter presenter)
    {
        auto *vulkanSwapchain = dynamic_cast<VulkanSwapchain *>(&swapchain);
        if (!vulkanSwapchain)
            return false;
        vulkanSwapchain->SetJoinedPresenter(std::move(presenter));
        return true;
    }

    VkImageView VulkanDevice::GetTextureImageView(TextureHandle texture) const noexcept
    {
        const auto *resource = m_impl->textures.Get(texture);
        return resource ? resource->view : VK_NULL_HANDLE;
    }

    void VulkanDevice::PrepareTextureForEditorSampling(void *nativeCommandContext, TextureHandle texture)
    {
        auto *resource = m_impl->textures.Get(texture);
        const auto commandBuffer = static_cast<VkCommandBuffer>(nativeCommandContext);
        if (!resource || !commandBuffer || resource->descriptor.format == Format::D32Float)
            return;
        m_impl->Transition(commandBuffer, *resource, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    std::vector<std::byte> VulkanDevice::ReadTextureRgba8(TextureHandle handle)
    {
        auto *texture = m_impl->textures.Get(handle);
        if (!texture || texture->descriptor.format == Format::D32Float)
            throw std::invalid_argument("Invalid Vulkan color texture readback");
        const std::size_t pixelCount = static_cast<std::size_t>(texture->descriptor.width) * texture->descriptor.height;
        const std::size_t byteCount = pixelCount * BytesPerPixel(texture->descriptor.format);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = byteCount;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO;
        allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
        VkBuffer buffer{};
        VmaAllocation memory{};
        m_impl->ShareBuffer(info);
        Check(vmaCreateBuffer(m_impl->allocator, &info, &allocation, &buffer, &memory, nullptr), "vmaCreateBuffer(readback)");
        ScopeExit releaseReadback([&] { vmaDestroyBuffer(m_impl->allocator, buffer, memory); });
        const auto previousLayout = texture->layout;
        ScopeExit failedReadback([&] { texture->layout = previousLayout; });
        m_impl->Immediate([&](VkCommandBuffer command)
                          { m_impl->Transition(command, *texture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.imageExtent = {texture->descriptor.width, texture->descriptor.height, 1}; vkCmdCopyImageToBuffer(command, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy); });
        failedReadback.Dismiss();
        void *mapped = nullptr;
        Check(vmaMapMemory(m_impl->allocator, memory, &mapped), "vmaMapMemory(readback)");
        vmaInvalidateAllocation(m_impl->allocator, memory, 0, byteCount);
        auto pixels = ConvertToRgba8(mapped, pixelCount, texture->descriptor.format);
        vmaUnmapMemory(m_impl->allocator, memory);
        return pixels;
    }

    std::vector<float> VulkanDevice::ReadTextureRgbaFloat(TextureHandle handle)
    {
        auto *texture = m_impl->textures.Get(handle);
        if (!texture || (texture->descriptor.format != Format::R16G16B16A16Float && texture->descriptor.format != Format::R32G32B32A32Float &&
                         texture->descriptor.format != Format::R32G32Float && texture->descriptor.format != Format::R16G16Float &&
                         texture->descriptor.format != Format::R32Float))
            throw std::invalid_argument("Invalid Vulkan color texture readback");
        const std::size_t pixelCount = static_cast<std::size_t>(texture->descriptor.width) * texture->descriptor.height;
        const std::size_t byteCount = pixelCount * BytesPerPixel(texture->descriptor.format);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = byteCount;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO;
        allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
        VkBuffer buffer{};
        VmaAllocation memory{};
        m_impl->ShareBuffer(info);
        Check(vmaCreateBuffer(m_impl->allocator, &info, &allocation, &buffer, &memory, nullptr), "vmaCreateBuffer(readback)");
        ScopeExit releaseReadback([&] { vmaDestroyBuffer(m_impl->allocator, buffer, memory); });
        const auto previousLayout = texture->layout;
        ScopeExit failedReadback([&] { texture->layout = previousLayout; });
        m_impl->Immediate([&](VkCommandBuffer command)
                          { m_impl->Transition(command, *texture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.imageExtent = {texture->descriptor.width, texture->descriptor.height, 1}; vkCmdCopyImageToBuffer(command, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy); });
        failedReadback.Dismiss();
        void *mapped = nullptr;
        Check(vmaMapMemory(m_impl->allocator, memory, &mapped), "vmaMapMemory(readback)");
        vmaInvalidateAllocation(m_impl->allocator, memory, 0, byteCount);
        std::vector<float> pixels(pixelCount * 4);
        if (texture->descriptor.format == Format::R16G16B16A16Float)
        {
            const auto *halves = static_cast<const std::uint16_t *>(mapped);
            for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = glm::unpackHalf1x16(halves[i]);
        }
        else if (texture->descriptor.format == Format::R32Float)
        {
            // One-channel targets (shadow depth) expand to (r, 0, 0, 1).
            const auto *values = static_cast<const float *>(mapped);
            for (std::size_t i = 0; i < pixelCount; ++i)
            {
                pixels[i * 4] = values[i];
                pixels[i * 4 + 3] = 1.0f;
            }
        }
        else if (texture->descriptor.format == Format::R16G16Float)
        {
            // Two-channel half targets (motion) expand like R32G32Float below.
            const auto *pairs = static_cast<const std::uint16_t *>(mapped);
            for (std::size_t i = 0; i < pixelCount; ++i)
            {
                pixels[i * 4] = glm::unpackHalf1x16(pairs[i * 2]);
                pixels[i * 4 + 1] = glm::unpackHalf1x16(pairs[i * 2 + 1]);
                pixels[i * 4 + 3] = 1.0f;
            }
        }
        else if (texture->descriptor.format == Format::R32G32Float)
        {
            // Two-channel targets (motion) expand to RGBA with z = 0, w = 1.
            const auto *pairs = static_cast<const float *>(mapped);
            for (std::size_t i = 0; i < pixelCount; ++i)
            {
                pixels[i * 4] = pairs[i * 2];
                pixels[i * 4 + 1] = pairs[i * 2 + 1];
                pixels[i * 4 + 3] = 1.0f;
            }
        }
        else std::memcpy(pixels.data(), mapped, pixels.size() * sizeof(float));
        vmaUnmapMemory(m_impl->allocator, memory);
        return pixels;
    }

    std::optional<std::vector<std::byte>> VulkanDevice::ReadTextureRgba8Buffered(TextureHandle handle)
    {
        auto *texture = m_impl->textures.Get(handle);
        if (!texture || texture->descriptor.format == Format::D32Float)
            throw std::invalid_argument("Invalid Vulkan color texture readback");

        const std::size_t pixelCount = static_cast<std::size_t>(texture->descriptor.width) * texture->descriptor.height;
        const std::size_t byteCount = pixelCount * BytesPerPixel(texture->descriptor.format);
        std::optional<std::vector<std::byte>> completed;
        std::uint64_t completedSequence = 0;
        for (auto &slot : m_impl->readbacks)
        {
            if (!slot.pending || vkGetFenceStatus(m_impl->device, slot.fence) != VK_SUCCESS)
                continue;
            vmaInvalidateAllocation(m_impl->allocator, slot.allocation, 0, slot.byteCount);
            if (slot.pixelCount == pixelCount && slot.sequence >= completedSequence)
            {
                completed = ConvertToRgba8(slot.mapped, slot.pixelCount, slot.format);
                completedSequence = slot.sequence;
            }
            slot.pending = false;
        }

        auto available = std::find_if(m_impl->readbacks.begin(), m_impl->readbacks.end(),
                                      [](const auto &slot)
                                      { return !slot.pending; });
        if (available == m_impl->readbacks.end())
            return completed;

        auto &slot = *available;
        if (!slot.commandPool)
        {
            VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            pool.queueFamilyIndex = m_impl->queueFamily;
            Check(vkCreateCommandPool(m_impl->device, &pool, nullptr, &slot.commandPool),
                  "vkCreateCommandPool(readback)");
            VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            command.commandPool = slot.commandPool;
            command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            command.commandBufferCount = 1;
            Check(vkAllocateCommandBuffers(m_impl->device, &command, &slot.commandBuffer),
                  "vkAllocateCommandBuffers(readback)");
            VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            Check(vkCreateFence(m_impl->device, &fence, nullptr, &slot.fence), "vkCreateFence(readback)");
        }
        if (slot.byteCount != byteCount)
        {
            if (slot.buffer)
                vmaDestroyBuffer(m_impl->allocator, slot.buffer, slot.allocation);
            slot.buffer = VK_NULL_HANDLE;
            slot.allocation = VK_NULL_HANDLE;
            slot.mapped = nullptr;
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = byteCount;
            info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VmaAllocationCreateInfo allocation{};
            allocation.usage = VMA_MEMORY_USAGE_AUTO;
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                               VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo allocationInfo{};
            m_impl->ShareBuffer(info);
            Check(vmaCreateBuffer(m_impl->allocator, &info, &allocation, &slot.buffer,
                                  &slot.allocation, &allocationInfo),
                  "vmaCreateBuffer(buffered readback)");
            slot.mapped = allocationInfo.pMappedData;
            slot.byteCount = byteCount;
        }
        slot.format = texture->descriptor.format;
        slot.pixelCount = pixelCount;

        Check(vkResetFences(m_impl->device, 1, &slot.fence), "vkResetFences(readback)");
        Check(vkResetCommandPool(m_impl->device, slot.commandPool, 0), "vkResetCommandPool(readback)");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Check(vkBeginCommandBuffer(slot.commandBuffer, &begin), "vkBeginCommandBuffer(readback)");
        m_impl->Transition(slot.commandBuffer, *texture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {texture->descriptor.width, texture->descriptor.height, 1};
        vkCmdCopyImageToBuffer(slot.commandBuffer, texture->image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.buffer, 1, &copy);
        Check(vkEndCommandBuffer(slot.commandBuffer), "vkEndCommandBuffer(readback)");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &slot.commandBuffer;
        {
            std::lock_guard queueLock(m_impl->queueMutex);
            Check(vkQueueSubmit(m_impl->queue, 1, &submit, slot.fence), "vkQueueSubmit(readback)");
        }
        slot.pending = true;
        slot.sequence = m_impl->nextReadbackSequence++;
        slot.source = handle;
        return completed;
    }
}
