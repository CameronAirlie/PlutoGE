#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace PlutoGE::render::rhi
{
    // Vulkan is the only backend. The value stays 1 (OpenGL was 0) so stored values keep their meaning.
    enum class GraphicsApi : std::uint8_t
    {
        Vulkan = 1
    };
    enum class Format : std::uint8_t
    {
        Undefined,
        R8G8B8A8Unorm,
        R8G8B8A8Srgb,
        R16G16B16A16Float,
        R32Float,
        D32Float,
        R32Uint,
        R32G32Float,
        R32G32B32Float,
        R32G32B32A32Float,
        // Block-compressed sampled formats (4x4 texel blocks; see FormatInfo.h). Textures in these formats are
        // sampled only, and are created with their complete mip chain (TextureDescriptor::mipmapsProvided).
        // Query IRenderDevice::SupportsSampledFormat before use.
        BC1RgbaUnorm,
        BC1RgbaSrgb,
        BC3RgbaUnorm,
        BC3RgbaSrgb,
        BC4RUnorm,
        BC5RgUnorm,
        BC7RgbaUnorm,
        BC7RgbaSrgb,
        // Two-channel half float (motion vectors, BasicRenderer::MotionVectorFormat). Appended to keep values stable.
        R16G16Float
    };
    enum class BufferUsage : std::uint8_t
    {
        Vertex,
        Index,
        Uniform,
        // Shader storage with indirect-command and transfer usage. Updates are
        // recorded outside render passes, so in-flight GPU reads remain valid.
        Storage,
        // Compute-written geometry consumed directly by vertex fetch.
        VertexStorage
    };
    enum class TextureUsage : std::uint8_t
    {
        Sampled,
        ColorAttachment,
        DepthStencilAttachment
    };
    enum class ShaderStageMask : std::uint8_t
    {
        Vertex = 1,
        Fragment = 2,
        Compute = 4,
        Geometry = 8,
        AllGraphics = 11
    };
    enum class ResourceBindingType : std::uint8_t
    {
        UniformBuffer,
        SampledTexture,
        StorageImage,
        StorageBuffer,
        // A top-level acceleration structure for ray queries (IRenderDevice::GetRayTracingSupport).
        AccelerationStructure
    };
    enum class PrimitiveTopology : std::uint8_t
    {
        TriangleList
    };
    enum class CullMode : std::uint8_t
    {
        None,
        Front,
        Back
    };
    enum class CompareOperation : std::uint8_t
    {
        Never,
        Less,
        Equal,
        LessOrEqual,
        Greater,
        NotEqual,
        GreaterOrEqual,
        Always
    };

    // GPU work a pipeline barrier orders, by stage and what it does with memory. Combine with |. A barrier's
    // `before` scope must include every earlier access the later work conflicts with: writes it reads, and reads
    // of memory it overwrites.
    enum class BarrierAccess : std::uint32_t
    {
        None = 0,
        IndirectCommandRead = 1u << 0,
        VertexInputRead = 1u << 1, // vertex and index buffers
        VertexShaderRead = 1u << 2,
        FragmentShaderRead = 1u << 3,
        FragmentShaderWrite = 1u << 4,
        ComputeShaderRead = 1u << 5,
        ComputeShaderWrite = 1u << 6,
        TransferRead = 1u << 7,
        TransferWrite = 1u << 8,
        GraphicsShaders = VertexShaderRead | FragmentShaderRead | FragmentShaderWrite,
        Graphics = IndirectCommandRead | VertexInputRead | GraphicsShaders,
        Compute = ComputeShaderRead | ComputeShaderWrite,
        Transfer = TransferRead | TransferWrite,
        All = Graphics | Compute | Transfer
    };
    [[nodiscard]] constexpr BarrierAccess operator|(BarrierAccess left, BarrierAccess right) noexcept
    {
        return static_cast<BarrierAccess>(static_cast<std::uint32_t>(left) | static_cast<std::uint32_t>(right));
    }
    [[nodiscard]] constexpr BarrierAccess operator&(BarrierAccess left, BarrierAccess right) noexcept
    {
        return static_cast<BarrierAccess>(static_cast<std::uint32_t>(left) & static_cast<std::uint32_t>(right));
    }
    [[nodiscard]] constexpr bool HasAny(BarrierAccess value, BarrierAccess mask) noexcept
    {
        return (value & mask) != BarrierAccess::None;
    }

    enum class TemporalUpscaler : std::uint8_t
    {
        None,
        Dlss,
        Fsr2,
        // AMD FidelityFX Super Resolution 3.1, through AMD's signed FidelityFX API DLLs (docs/FSR3.md).
        Fsr3
    };

    // Whether the technology reconstructs orthographic views. FSR 3.1's API has no orthographic camera
    // description, so the scene renderer resolves those views with native TAA instead.
    [[nodiscard]] constexpr bool SupportsOrthographicProjection(TemporalUpscaler technology) noexcept
    {
        return technology != TemporalUpscaler::Fsr3;
    }

    enum class UpscalerQuality : std::uint8_t
    {
        Performance,
        Balanced,
        Quality,
        UltraPerformance,
        Dlaa
    };

    struct Extent2D
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        auto operator<=>(const Extent2D &) const = default;
    };

    struct TemporalUpscalerSupport
    {
        bool supported = false;
        std::string reason;
    };

    struct TemporalUpscalerOptions
    {
        TemporalUpscaler technology = TemporalUpscaler::None;
        UpscalerQuality quality = UpscalerQuality::Quality;
        bool hdr = true;
        bool autoExposure = true;
        // 0-1. Applied by the renderer after reconstruction for every
        // technology (UpscalerSharpening), not by the SDK.
        float sharpness = 0.25f;
        auto operator<=>(const TemporalUpscalerOptions &) const = default;
    };

    // The part of the temporal upscaler a player's settings choose (scripts: GraphicsSettings.Upscaler): the
    // technology, its quality mode and the sharpening. The rest of TemporalUpscalerOptions (HDR input, exposure)
    // describes the host's frames, so ApplyTo keeps it from the host's options.
    struct TemporalUpscalerChoice
    {
        TemporalUpscaler technology = TemporalUpscaler::None;
        UpscalerQuality quality = UpscalerQuality::Quality;
        float sharpness = 0.25f;

        [[nodiscard]] bool IsValid() const noexcept
        {
            return technology <= TemporalUpscaler::Fsr3 && quality <= UpscalerQuality::Dlaa &&
                   std::isfinite(sharpness) && sharpness >= 0.0f && sharpness <= 1.0f;
        }
        [[nodiscard]] TemporalUpscalerOptions ApplyTo(TemporalUpscalerOptions options) const noexcept
        {
            options.technology = technology;
            options.quality = quality;
            options.sharpness = sharpness;
            return options;
        }
        [[nodiscard]] static TemporalUpscalerChoice From(const TemporalUpscalerOptions &options) noexcept
        {
            return {options.technology, options.quality, options.sharpness};
        }
        auto operator<=>(const TemporalUpscalerChoice &) const = default;
    };

    template <typename Tag>
    struct Handle
    {
        static constexpr std::uint32_t InvalidIndex = ~std::uint32_t{0};
        std::uint32_t index = InvalidIndex;
        std::uint32_t generation = 0;
        [[nodiscard]] constexpr bool IsValid() const noexcept { return index != InvalidIndex; }
        constexpr explicit operator bool() const noexcept { return IsValid(); }
        auto operator<=>(const Handle &) const = default;
    };

    using BufferHandle = Handle<struct BufferTag>;
    using TextureHandle = Handle<struct TextureTag>;
    using SamplerHandle = Handle<struct SamplerTag>;
    using PipelineHandle = Handle<struct PipelineTag>;
    using AccelerationStructureHandle = Handle<struct AccelerationStructureTag>;

    // Bindless textures: a device-wide table of sampled textures that shaders index directly (see
    // IRenderDevice::RegisterBindlessTexture). Shaders declare it as `Sampler2D[]` in this descriptor set.
    inline constexpr std::uint32_t BindlessTextureSet = 4;
    inline constexpr std::uint32_t InvalidBindlessIndex = ~std::uint32_t{0};

    // Backend-neutral inputs for temporal reconstruction. Matrices are stored
    // row-major so SDK adapters do not depend on the engine's math library.
    struct TemporalUpscalerFrame
    {
        TextureHandle color;
        TextureHandle depth;
        TextureHandle motionVectors;
        TextureHandle output;
        // Optional reactive inputs: scene colour before translucent surfaces and
        // particles (render resolution), and an R32Float storage target that an
        // upscaler may fill with a reactive mask from the difference with color.
        // Translucent content has no motion vectors; marking it reactive keeps
        // history from smearing it. Ignored unless both are set.
        TextureHandle opaqueColor;
        TextureHandle reactiveMask;
        Extent2D renderSize;
        Extent2D outputSize;
        // The largest renderSize frames of this history may use (dynamic resolution). Zero means renderSize.
        // Upscalers that support it keep one context and history while renderSize varies below this.
        Extent2D maxRenderSize;
        std::array<float, 2> jitterPixels{};
        std::array<float, 2> motionVectorScale{1.0f, 1.0f};
        std::array<float, 16> cameraViewToClip{};
        std::array<float, 16> clipToCameraView{};
        std::array<float, 16> clipToPreviousClip{};
        std::array<float, 16> previousClipToClip{};
        std::array<float, 3> cameraPosition{};
        std::array<float, 3> cameraUp{};
        std::array<float, 3> cameraRight{};
        std::array<float, 3> cameraForward{};
        float cameraNear = 0.1f;
        float cameraFar = 1000.0f;
        float cameraVerticalFovRadians = 1.0f;
        float cameraAspectRatio = 1.0f;
        float preExposure = 1.0f;
        // Separates temporal history for independent views sharing one device.
        std::uint64_t contextId = 0;
        std::uint64_t frameIndex = 0;
        bool resetHistory = false;
        bool orthographicProjection = false;
        float orthographicViewWidth = 0.0f, orthographicViewHeight = 0.0f;
        bool depthInverted = true;
        bool motionVectorsIncludeCamera = true;
        bool motionVectorsJittered = false;
    };

    struct Viewport
    {
        float x = 0;
        float y = 0;
        float width = 0;
        float height = 0;
        float minDepth = 0;
        float maxDepth = 1;
    };
    struct Scissor
    {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };
    struct BlendState
    {
        bool enabled = false;
        bool preserveDestinationAlpha = false;
    };

    struct VertexAttribute
    {
        std::uint32_t location = 0;
        Format format = Format::R32G32B32Float;
        std::uint32_t offset = 0;
    };

    struct VertexLayout
    {
        std::uint32_t stride = 0;
        std::vector<VertexAttribute> attributes;
    };

    struct BufferDescriptor
    {
        std::size_t size = 0;
        BufferUsage usage = BufferUsage::Vertex;
        std::string debugName;
        // Initialized once; backends may retain GPU residency across frames.
        // Updating an immutable buffer is an error. Create a replacement instead.
        bool immutable = false;
    };

    struct TextureDescriptor
    {
        std::uint32_t width = 1;
        std::uint32_t height = 1;
        Format format = Format::R8G8B8A8Unorm;
        TextureUsage usage = TextureUsage::Sampled;
        std::string debugName;
        bool sampled = false;
        // A depth greater than one creates a true 3D image. It is deliberately
        // appended so existing aggregate descriptors retain their ABI/source meaning.
        std::uint32_t depth = 1;
        bool storage = false;
        // Zero requests the full chain for sampled textures; one disables mips.
        std::uint32_t mipLevels = 0;
        // Linear RGBA8 tangent normals on repeating material textures.
        bool normalMap = false;
        // Data contains the complete packed RGBA8 normal mip chain.
        bool normalMipmapsProvided = false;
        // Non-zero creates a sampled 2D array (Sampler2DArray in shaders) with this many
        // layers; zero is an ordinary texture. Data is the layers' base levels in order,
        // and mips are generated per layer. Arrays are 2D and never storage images: RGBA8, or RGBA16F with
        // mipLevels 1 (lightmap pages).
        std::uint32_t arrayLayers = 0;
        // Data contains every mip level, packed from level 0 down, each level sized by TextureLevelByteSize for
        // `format`; the device uploads them as given instead of generating mips. Required for block-compressed
        // formats, which cannot be filtered or rendered to by the device.
        bool mipmapsProvided = false;
    };

    // A rectangle of a texture's base level (texels), and the array layer for texture arrays.
    struct TextureRegion
    {
        std::uint32_t x = 0, y = 0, width = 0, height = 0;
        std::uint32_t layer = 0;
    };

    struct GraphicsPipelineDescriptor
    {
        struct ShaderCode
        {
            std::vector<std::uint32_t> spirv;
        };
        ShaderCode vertexShader;
        ShaderCode geometryShader;
        ShaderCode fragmentShader;
        Format colorFormat = Format::R8G8B8A8Srgb;
        // Empty preserves the single-target colorFormat compatibility path.
        std::vector<Format> colorFormats;
        Format depthFormat = Format::D32Float;
        struct ResourceBinding
        {
            // slot is the backend-neutral command binding. set/binding mirror
            // the declarations emitted by Slang for Vulkan.
            std::uint32_t slot = 0;
            std::uint32_t set = 0;
            std::uint32_t binding = 0;
            ResourceBindingType type = ResourceBindingType::UniformBuffer;
            ShaderStageMask stages = ShaderStageMask::AllGraphics;
        };
        std::vector<ResourceBinding> resourceBindings;
        VertexLayout vertexLayout;
        PrimitiveTopology topology = PrimitiveTopology::TriangleList;
        CullMode cullMode = CullMode::Back;
        // ICommandContext::SetCullMode may change cullMode per draw (shadow casters of closed meshes). Each bind of
        // the pipeline starts at cullMode.
        bool dynamicCullMode = false;
        CompareOperation depthCompare = CompareOperation::GreaterOrEqual;
        bool depthTest = true;
        bool depthWrite = true;
        BlendState blend;
        std::string debugName;
        std::uint32_t clipDistanceCount = 0;
        // Also binds the device's bindless texture table at BindlessTextureSet. Requires
        // IRenderDevice::BindlessTextureCapacity() != 0.
        bool bindlessTextures = false;
        // Values for the shaders' specialisation constants (SPIR-V SpecId), applied to every stage.
        struct SpecializationConstant
        {
            std::uint32_t id = 0;
            std::uint32_t value = 0; // a bool is 0 or 1
        };
        std::vector<SpecializationConstant> specializationConstants;
        // When a device that compiles pipelines asynchronously (Vulkan) compiles this one. Background starts at
        // creation, so a pipeline needed soon is ready by its first draw. OnFirstUse waits for the first draw that
        // needs it, and never compiles a pipeline that is only bound for its resource layout or never drawn with.
        // Idle starts on a worker only once no Background compile is waiting, for pipelines prepared ahead of need
        // (a stand-in for variants still to come) that must not delay the ones frames are waiting for.
        // Devices that compile at creation ignore it.
        enum class CompileTiming : std::uint8_t { Background, OnFirstUse, Idle };
        CompileTiming compileTiming = CompileTiming::Background;
    };

    struct ComputePipelineDescriptor
    {
        using ShaderCode = GraphicsPipelineDescriptor::ShaderCode;
        using ResourceBinding = GraphicsPipelineDescriptor::ResourceBinding;
        ShaderCode computeShader;
        std::vector<ResourceBinding> resourceBindings;
        std::string debugName;
        // Also binds the device's bindless texture table at BindlessTextureSet, as for graphics pipelines.
        bool bindlessTextures = false;
    };

    // Hardware ray tracing: inline ray queries against acceleration structures, from compute and fragment shaders
    // (Slang RayQuery, compiled to SPIR-V 1.4), with the committed hit's triangle positions readable
    // (CommittedGetIntersectionTriangleVertexPositions). Devices without it report why.
    struct RayTracingSupport
    {
        bool supported = false;
        std::string reason;
        // Shaders can read hit geometry by address (IRenderDevice::GetBufferDeviceAddress, 64-bit integers) and sample
        // the bindless texture table from compute, so ray-traced hits can be textured.
        bool texturedHits = false;
    };

    // One triangle mesh of a bottom-level acceleration structure. Positions are three floats at the start of each
    // `vertexStride`-byte vertex from `vertexOffset`; indices are 32-bit from `indexOffset` (bytes) and relative to
    // the first vertex. The buffers are Vertex, Index or VertexStorage buffers of a device that supports ray tracing,
    // and stay alive while the structure exists.
    struct AccelerationStructureGeometry
    {
        BufferHandle vertices;
        std::size_t vertexOffset = 0;
        std::uint32_t vertexStride = 0;
        std::uint32_t vertexCount = 0;
        BufferHandle indices;
        std::size_t indexOffset = 0;
        std::uint32_t indexCount = 0;
        // Opaque geometry skips any-hit processing; ray queries see every triangle as a hit.
        bool opaque = true;
    };

    struct BottomLevelAccelerationStructureDescriptor
    {
        std::vector<AccelerationStructureGeometry> geometries;
        std::string debugName;
    };

    struct TopLevelAccelerationStructureDescriptor
    {
        std::uint32_t maxInstances = 0;
        std::string debugName;
    };

    // A bottom-level structure placed in a top-level one. `transform` is the object-to-world matrix's top three rows,
    // row-major. Shaders read `customIndex` (24 bits) as the hit's instance ID.
    struct AccelerationStructureInstance
    {
        AccelerationStructureHandle bottomLevel;
        std::array<float, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        std::uint32_t customIndex = 0;
        std::uint8_t mask = 0xFF;
    };

    struct SamplerDescriptor
    {
        bool linearFiltering = true;
        bool repeat = true;
        std::string debugName;
        bool mipFiltering = false;
        float mipLodBias = 0.0f;
        // Requested filtering ratio; backends clamp to supported limits.
        float maxAnisotropy = 1.0f;
        // The finest mip level sampled (0 is the full-resolution level).
        float minLod = 0.0f;
    };

    // How presented frames are encoded for the display (docs/HDR_OUTPUT.md). HDR modes need a display, driver and
    // OS that offer them (Windows: "Use HDR" on); a swapchain that cannot falls back to Sdr.
    enum class DisplayOutputMode : std::uint8_t
    {
        Sdr,   // 8-bit, display gamma
        Hdr10, // 10-bit Rec. 2020 with the ST 2084 (PQ) curve
        ScRgb, // 16-bit float linear Rec. 709, 1.0 = 80 nits
    };

    // HDR brightness: paper white is where UI and the SDR range sit; peak is the brightest highlight the tone
    // mapping reaches. Both in nits (cd/m2).
    struct DisplayOutputLuminance
    {
        float paperWhiteNits = 200.0f;
        float peakNits = 1000.0f;
        bool operator==(const DisplayOutputLuminance &) const = default;
    };
}
