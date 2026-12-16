#pragma once
#include "PlutoGE/render/RenderObjectIdentity.h"

#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/render/TerrainLayers.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace PlutoGE::render
{
    enum class TextureChannel
    {
        Red = 0,
        Green = 1,
        Blue = 2,
        Alpha = 3,
    };

    enum class AlphaMode
    {
        Opaque = 0,
        Mask = 1,
        Blend = 2,
    };

    enum class MaterialSurfaceType
    {
        Standard = 0,
        Glass = 1,
    };

    class Texture;
    struct CameraData;
    class Material;
    // Diffuse transmission for leaves without an authored value: vegetation imports (MeshImportOptions::vegetationLods)
    // and impostors. About what Poly Haven's leaf scans publish (0.2 to 0.45).
    inline constexpr float VegetationDiffuseTransmission = 0.35f;

    struct MaterialConfig
    {
        glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f}; // Base color (default to white)
        MaterialSurfaceType surfaceType = MaterialSurfaceType::Standard;
        Texture *albedoTexture = nullptr;        // Pointer to an albedo texture (if any)
        glm::vec2 uvScale{1.0f, 1.0f};
        AlphaMode alphaMode = AlphaMode::Opaque;
        float alphaCutoff = 0.5f;
        bool castsShadow = true;
        bool twoSided = false;                 // Render both front and back faces
        // Blend materials only: drawn without a depth test, so the whole surface shows through whatever is in
        // front of it (gameplay gizmos such as a dig preview volume). Ignored by opaque, masked and glass materials.
        bool seeThrough = false;

        Texture *normalTexture = nullptr; // Pointer to a normal map texture (if any)
        bool flipNormalY = false;         // Flip green channel for DirectX-style normal maps

        float metallic = 0.0f;              // Metallic factor (0.0 = non-metal, 1.0 = metal)
        Texture *metallicTexture = nullptr; // Pointer to a metallic texture (if any)
        TextureChannel metallicTextureChannel = TextureChannel::Red;

        float roughness = 1.0f;              // Roughness factor (0.0 = smooth, 1.0 = rough)
        Texture *roughnessTexture = nullptr; // Pointer to a roughness texture (if any)
        TextureChannel roughnessTextureChannel = TextureChannel::Red;

        glm::vec3 emission{0.0f}; // HDR emission factor; legacy materials without a map use albedo.
        Texture *emissionTexture = nullptr;
        int emissionTexCoord = 0; // 0: primary UVs, 1: secondary UVs
        bool emissionChannelMask = false;
        // RGB selects output colour; W is independent channel intensity.
        std::array<glm::vec4, 3> emissionChannels{{{1,0,0,1}, {0,1,0,1}, {0,0,1,1}}};

        // Ambient occlusion authored into the surface (cavities, crevices): darkens indirect light and
        // micro-shadows direct light. Strength 0 ignores the map.
        Texture *occlusionTexture = nullptr;
        TextureChannel occlusionTextureChannel = TextureChannel::Red;
        float occlusionStrength = 1.0f;

        // Clear coat: a thin, smooth dielectric layer over the base (lacquer, car paint, varnish); 0 leaves none.
        // Each texture scales its factor (glTF packs the coat in red and its roughness in green).
        float clearCoat = 0.0f;
        Texture *clearCoatTexture = nullptr;
        TextureChannel clearCoatTextureChannel = TextureChannel::Red;
        float clearCoatRoughness = 0.0f;
        Texture *clearCoatRoughnessTexture = nullptr;
        TextureChannel clearCoatRoughnessTextureChannel = TextureChannel::Green;

        // Anisotropy (KHR_materials_anisotropy): highlights stretched along one direction, as on brushed metal, hair
        // or spun pans. 0 is round; 1 stretches them fully along the direction, which is the mesh's UV tangent turned
        // by the rotation (radians, counter-clockwise). Shader graphs can drive both per pixel.
        float anisotropy = 0.0f;
        float anisotropyRotation = 0.0f;

        // Sheen: back-scattering fibres over the base (cloth, velvet, dust); black leaves none. The colour texture
        // (sRGB) and the roughness texture (glTF: alpha) scale their factors.
        glm::vec3 sheenColor{0.0f};
        Texture *sheenColorTexture = nullptr;
        float sheenRoughness = 0.5f;
        Texture *sheenRoughnessTexture = nullptr;
        TextureChannel sheenRoughnessTextureChannel = TextureChannel::Alpha;

        float subsurface = 0.0f;                         // Approximate diffuse subsurface scattering strength
        glm::vec3 subsurfaceColor{1.0f, 0.35f, 0.2f};    // Color of light scattered through the surface
        float subsurfaceRadius = 1.0f;                   // Relative scattering distance/profile width

        // Thin translucent surfaces such as leaves (KHR_materials_diffuse_transmission, docs/FOLIAGE_TRANSMISSION.md):
        // the share of the diffuse light that leaves the far side, tinted by the colour. Global illumination also
        // treats these surfaces as partly see-through.
        float diffuseTransmission = 0.0f;
        glm::vec3 diffuseTransmissionColor{1.0f};
        // How far the colour follows the surface's albedo instead of being a constant, for materials without an
        // authored one: 1 uses a brightened albedo, which keeps a leaf's veins and autumn colours.
        float diffuseTransmissionAlbedoTint = 0.0f;
        Texture *diffuseTransmissionTexture = nullptr; // Multiplies diffuseTransmission
        TextureChannel diffuseTransmissionTextureChannel = TextureChannel::Alpha;

        float transmission = 0.0f;                        // Transmitted light amount for glass-like materials
        float ior = 1.45f;                                // Index of refraction; common window glass is around 1.45-1.52
        float thickness = 0.01f;                          // Approximate material thickness in scene units
        glm::vec3 attenuationColor{1.0f, 1.0f, 1.0f};     // Color retained after passing through the material
        float attenuationDistance = 1.0f;                 // Distance at which attenuationColor is reached

        ShaderGraphOutline outline; // Resolved from the shader asset, not serialized in the material.
        std::string shaderGraphReference;
        std::shared_ptr<const ShaderGraphProgram> shaderGraphProgram;
        std::vector<ShaderGraphVariable> shaderGraphVariables;
        std::vector<ShaderGraphTextureParameter> shaderGraphTextures;
        std::array<Texture *,4> graphTextures{};
        std::array<std::uint32_t,4> graphSamplers{};
        std::vector<std::shared_ptr<Material>> additionalPasses;
        unsigned graphPassOrder = 0;
        // Set on a terrain's own material: the RHI renderer then draws it with the terrain layer shader, and
        // albedoTexture serves as the low-detail colour for GI, baking and renderers without that shader.
        std::shared_ptr<const TerrainLayerSet> terrainLayers;
    };

    class Material
    {
    public:
        Material() = default;
        Material(const MaterialConfig &config) : m_config(config) {}
        Material(const Material &) = default;
        Material &operator=(const Material &other)
        {
            if (this != &other)
            {
                m_config = other.m_config;
                Touch(); // Existing escaped references still require validation.
            }
            return *this;
        }
        ~Material() { s_changeEpoch.fetch_add(1, std::memory_order_relaxed); }

        void SetColor(const glm::vec4 &color) { if (m_config.color != (color)) { m_config.color = color; Touch(); } }
        void SetSurfaceType(MaterialSurfaceType surfaceType) { if (m_config.surfaceType != (surfaceType)) { m_config.surfaceType = surfaceType; Touch(); } }
        void SetAlbedoTexture(Texture *texture) { if (m_config.albedoTexture != (texture)) { m_config.albedoTexture = texture; Touch(); } }
        void SetUvScale(const glm::vec2 &uvScale) { if (m_config.uvScale != (uvScale)) { m_config.uvScale = uvScale; Touch(); } }
        void SetAlphaMode(AlphaMode alphaMode) { if (m_config.alphaMode != (alphaMode)) { m_config.alphaMode = alphaMode; Touch(); } }
        void SetAlphaCutoff(float alphaCutoff) { if (m_config.alphaCutoff != (alphaCutoff)) { m_config.alphaCutoff = alphaCutoff; Touch(); } }
        void SetCastsShadow(bool castsShadow) { if (m_config.castsShadow != (castsShadow)) { m_config.castsShadow = castsShadow; Touch(); } }
        void SetTwoSided(bool twoSided) { if (m_config.twoSided != (twoSided)) { m_config.twoSided = twoSided; Touch(); } }
        void SetSeeThrough(bool seeThrough) { if (m_config.seeThrough != (seeThrough)) { m_config.seeThrough = seeThrough; Touch(); } }
        void SetNormalTexture(Texture *texture) { if (m_config.normalTexture != (texture)) { m_config.normalTexture = texture; Touch(); } }
        void SetFlipNormalY(bool flipNormalY) { if (m_config.flipNormalY != (flipNormalY)) { m_config.flipNormalY = flipNormalY; Touch(); } }
        void SetMetallic(float metallic) { if (m_config.metallic != (metallic)) { m_config.metallic = metallic; Touch(); } }
        void SetMetallicTexture(Texture *texture) { if (m_config.metallicTexture != (texture)) { m_config.metallicTexture = texture; Touch(); } }
        void SetMetallicTextureChannel(TextureChannel channel) { if (m_config.metallicTextureChannel != (channel)) { m_config.metallicTextureChannel = channel; Touch(); } }
        void SetRoughness(float roughness) { if (m_config.roughness != (roughness)) { m_config.roughness = roughness; Touch(); } }
        void SetRoughnessTexture(Texture *texture) { if (m_config.roughnessTexture != (texture)) { m_config.roughnessTexture = texture; Touch(); } }
        void SetRoughnessTextureChannel(TextureChannel channel) { if (m_config.roughnessTextureChannel != (channel)) { m_config.roughnessTextureChannel = channel; Touch(); } }
        void SetEmissionTexture(Texture *texture) { if (m_config.emissionTexture != (texture)) { m_config.emissionTexture = texture; Touch(); } }
        void SetEmissionTexCoord(int texCoord) { if (m_config.emissionTexCoord != (texCoord == 1 ? 1 : 0)) { m_config.emissionTexCoord = texCoord == 1 ? 1 : 0; Touch(); } }
        void SetEmission(const glm::vec3 &emission) { if (m_config.emission != (emission)) { m_config.emission = emission; Touch(); } }
        void SetOcclusionTexture(Texture *texture) { if (m_config.occlusionTexture != (texture)) { m_config.occlusionTexture = texture; Touch(); } }
        void SetOcclusionTextureChannel(TextureChannel channel) { if (m_config.occlusionTextureChannel != (channel)) { m_config.occlusionTextureChannel = channel; Touch(); } }
        void SetOcclusionStrength(float strength) { if (m_config.occlusionStrength != (strength)) { m_config.occlusionStrength = strength; Touch(); } }
        void SetClearCoat(float clearCoat) { if (m_config.clearCoat != (clearCoat)) { m_config.clearCoat = clearCoat; Touch(); } }
        void SetClearCoatRoughness(float roughness) { if (m_config.clearCoatRoughness != (roughness)) { m_config.clearCoatRoughness = roughness; Touch(); } }
        void SetAnisotropy(float anisotropy) { if (m_config.anisotropy != (anisotropy)) { m_config.anisotropy = anisotropy; Touch(); } }
        void SetAnisotropyRotation(float radians) { if (m_config.anisotropyRotation != (radians)) { m_config.anisotropyRotation = radians; Touch(); } }
        void SetSheenColor(const glm::vec3 &color) { if (m_config.sheenColor != (color)) { m_config.sheenColor = color; Touch(); } }
        void SetSheenRoughness(float roughness) { if (m_config.sheenRoughness != (roughness)) { m_config.sheenRoughness = roughness; Touch(); } }
        void SetSubsurface(float subsurface) { if (m_config.subsurface != (subsurface)) { m_config.subsurface = subsurface; Touch(); } }
        void SetSubsurfaceColor(const glm::vec3 &color) { if (m_config.subsurfaceColor != (color)) { m_config.subsurfaceColor = color; Touch(); } }
        void SetSubsurfaceRadius(float radius) { if (m_config.subsurfaceRadius != (radius)) { m_config.subsurfaceRadius = radius; Touch(); } }
        void SetDiffuseTransmission(float value) { if (m_config.diffuseTransmission != (value)) { m_config.diffuseTransmission = value; Touch(); } }
        void SetDiffuseTransmissionColor(const glm::vec3 &color) { if (m_config.diffuseTransmissionColor != (color)) { m_config.diffuseTransmissionColor = color; Touch(); } }
        void SetDiffuseTransmissionAlbedoTint(float value) { if (m_config.diffuseTransmissionAlbedoTint != (value)) { m_config.diffuseTransmissionAlbedoTint = value; Touch(); } }
        void SetDiffuseTransmissionTexture(Texture *texture) { if (m_config.diffuseTransmissionTexture != (texture)) { m_config.diffuseTransmissionTexture = texture; Touch(); } }
        void SetTransmission(float transmission) { if (m_config.transmission != (transmission)) { m_config.transmission = transmission; Touch(); } }
        void SetIor(float ior) { if (m_config.ior != (ior)) { m_config.ior = ior; Touch(); } }
        void SetThickness(float thickness) { if (m_config.thickness != (thickness)) { m_config.thickness = thickness; Touch(); } }
        void SetAttenuationColor(const glm::vec3 &color) { if (m_config.attenuationColor != (color)) { m_config.attenuationColor = color; Touch(); } }
        void SetAttenuationDistance(float distance) { if (m_config.attenuationDistance != (distance)) { m_config.attenuationDistance = distance; Touch(); } }
        void SetTerrainLayers(std::shared_ptr<const TerrainLayerSet> layers) { if (m_config.terrainLayers != layers) { m_config.terrainLayers = std::move(layers); Touch(); } }
        // Legacy mutable references can outlive a call. Never trust revisions after
        // one escapes; those materials retain value-based validation.
        MaterialConfig &GetConfig() { if (!m_untrackedEdits) { m_untrackedEdits = true; Touch(); } return m_config; }
        const MaterialConfig &ReadConfig() const { return m_config; }
        void SetConfig(MaterialConfig config) { m_config = std::move(config); Touch(); }
        static std::uint64_t ChangeEpoch() { return s_changeEpoch.load(std::memory_order_relaxed); }
        std::uint64_t GetRevision() const { return m_untrackedEdits ? 0 : m_revision; }
        std::uint64_t GetIdentity() const { return m_identity.Value(); }
        const MaterialConfig &GetConfig() const { return m_config; }

    private:
        void Touch() { ++m_revision; s_changeEpoch.fetch_add(1, std::memory_order_relaxed); }
        inline static std::atomic<std::uint64_t> s_changeEpoch{1};
        RenderObjectIdentity m_identity;
        std::uint64_t m_revision = 1;
        bool m_untrackedEdits = false;
        MaterialConfig m_config; // Material configuration data
    };
}
