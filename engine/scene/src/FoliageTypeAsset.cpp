#include "PlutoGE/platform/ContentPack.h"
#include "PlutoGE/scene/FoliageTypeAsset.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <ostream>
#include <sstream>

namespace PlutoGE::scene
{
    namespace
    {
        constexpr std::string_view kHeaderPrefix = "PLUTOFOLIAGE\t";
        constexpr int kCurrentVersion = 2;

        void SetError(std::string *error, std::string value) { if (error) *error = std::move(value); }

        float Finite(float value, float fallback) { return std::isfinite(value) ? value : fallback; }

        // A reference holds no tabs or line breaks, so a record's value is the rest of its line.
        std::string RestOfLine(std::stringstream &stream)
        {
            std::string value;
            std::getline(stream, value);
            if (!value.empty() && value.back() == '\r') value.pop_back();
            return value;
        }

        std::vector<int> ParseIndices(std::stringstream &stream)
        {
            std::vector<int> indices;
            int value = 0;
            while (stream >> value) indices.push_back(value);
            return indices;
        }

        // Prototype and placement records only exist from version 2.
        void CopyPrototypeAndPlacement(const FoliageTypeAsset &from, FoliageTypeAsset &to)
        {
            to.sourceMeshPath = from.sourceMeshPath;
            to.modelAssetId = from.modelAssetId;
            to.modelObjectId = from.modelObjectId;
            to.materialAssetReference = from.materialAssetReference;
            to.submeshIndex = from.submeshIndex;
            to.submeshIndices = from.submeshIndices;
            to.useGeneratedLods = from.useGeneratedLods;
            to.minScale = from.minScale;
            to.maxScale = from.maxScale;
            to.alignToTerrainNormal = from.alignToTerrainNormal;
            to.waterHabitat = from.waterHabitat;
        }
    }

    std::string_view FoliageShadowModeName(FoliageShadowMode mode)
    {
        switch (mode)
        {
        case FoliageShadowMode::On: return "On";
        case FoliageShadowMode::Off: return "Off";
        case FoliageShadowMode::Inherit: break;
        }
        return "Inherit";
    }

    FoliageShadowMode ParseFoliageShadowMode(std::string_view name)
    {
        if (name == "On") return FoliageShadowMode::On;
        if (name == "Off") return FoliageShadowMode::Off;
        return FoliageShadowMode::Inherit;
    }

    std::string_view FoliageCollisionShapeName(FoliageCollisionShape shape)
    {
        return shape == FoliageCollisionShape::Box ? "Box" : "Capsule";
    }

    FoliageCollisionShape ParseFoliageCollisionShape(std::string_view name)
    {
        return name == "Box" ? FoliageCollisionShape::Box : FoliageCollisionShape::Capsule;
    }

    void SanitizeFoliageTypeAsset(FoliageTypeAsset &asset)
    {
        const float minScale = (std::max)(Finite(asset.minScale, 1.0f), 0.0001f);
        const float maxScale = (std::max)(Finite(asset.maxScale, 1.0f), 0.0001f);
        asset.minScale = (std::min)(minScale, maxScale);
        asset.maxScale = (std::max)(minScale, maxScale);
        asset.cellSize = (std::max)(Finite(asset.cellSize, 32.0f), 1.0f);
        // Zero (follow the cell size) or a size of at least a metre.
        asset.renderClusterSize = Finite(asset.renderClusterSize, 0.0f) > 0.0f ? (std::max)(asset.renderClusterSize, 1.0f) : 0.0f;
        asset.maxDrawDistance = (std::max)(Finite(asset.maxDrawDistance, 0.0f), 0.0f);
        asset.lodDistanceScale = render::SanitizeLodDistanceScale(asset.lodDistanceScale);
        asset.impostorDistanceScale = std::clamp(Finite(asset.impostorDistanceScale, 1.0f), 0.1f, 10.0f);
        if (asset.shadows != FoliageShadowMode::On && asset.shadows != FoliageShadowMode::Off)
            asset.shadows = FoliageShadowMode::Inherit;
        asset.maxShadowDistance = (std::max)(Finite(asset.maxShadowDistance, 0.0f), 0.0f);
        asset.collisionRadius = (std::max)(Finite(asset.collisionRadius, 0.35f), 0.01f);
        asset.collisionHeight = (std::max)(Finite(asset.collisionHeight, 2.0f), asset.collisionRadius * 2.0f);
        if (asset.collisionShape != FoliageCollisionShape::Box)
            asset.collisionShape = FoliageCollisionShape::Capsule;
        for (int axis = 0; axis < 3; ++axis)
            asset.collisionBoxSize[axis] = (std::max)(Finite(asset.collisionBoxSize[axis], 1.0f), 0.01f);
        asset.wind = asset.wind.Sanitized();
        asset.crownNormals = std::clamp(Finite(asset.crownNormals, 0.0f), 0.0f, 1.0f);
        SanitizeWaterHabitat(asset.waterHabitat);
        asset.interactionTags = ParseFoliageInteractionTags(JoinFoliageInteractionTags(asset.interactionTags));
    }

    std::string JoinFoliageInteractionTags(const std::vector<std::string> &tags)
    {
        std::string text;
        for (const auto &tag : tags)
        {
            if (!text.empty()) text += ',';
            text += tag;
        }
        return text;
    }

    std::vector<std::string> ParseFoliageInteractionTags(std::string_view text)
    {
        std::vector<std::string> tags;
        std::string tag;
        const auto flush = [&]
        {
            if (!tag.empty() && std::find(tags.begin(), tags.end(), tag) == tags.end()) tags.push_back(tag);
            tag.clear();
        };
        for (const char character : text)
        {
            if (character == ',' || std::isspace(static_cast<unsigned char>(character))) flush();
            else tag += character;
        }
        flush();
        return tags;
    }

    bool HasFoliageInteractionTag(const FoliageTypeAsset &asset, std::string_view tag)
    {
        return !tag.empty() && std::find(asset.interactionTags.begin(), asset.interactionTags.end(), tag) != asset.interactionTags.end();
    }

    std::vector<std::string_view> ChangedFoliageTypeProperties(const FoliageTypeAsset &before, const FoliageTypeAsset &after)
    {
        std::vector<std::string_view> changed;
        const auto add = [&](bool differs, std::initializer_list<std::string_view> names)
        {
            if (differs) changed.insert(changed.end(), names);
        };
        add(before.assetReference != after.assetReference, {"AssetReference"});
        add(before.sourceMeshPath != after.sourceMeshPath || before.modelAssetId != after.modelAssetId ||
                before.modelObjectId != after.modelObjectId,
            {"SourceMesh", "ModelAssetId", "ModelObjectId"});
        add(before.materialAssetReference != after.materialAssetReference, {"MaterialAsset"});
        add(before.submeshIndex != after.submeshIndex || before.submeshIndices != after.submeshIndices,
            {"SubmeshIndex", "SubmeshIndices"});
        add(before.useGeneratedLods != after.useGeneratedLods, {"UseGeneratedLods"});
        add(before.minScale != after.minScale, {"MinScale"});
        add(before.maxScale != after.maxScale, {"MaxScale"});
        add(before.alignToTerrainNormal != after.alignToTerrainNormal, {"AlignToTerrainNormal"});
        add(before.waterHabitat != after.waterHabitat, {"WaterHabitat", "WaterMinDepth", "WaterMaxDepth"});
        add(before.cellSize != after.cellSize, {"CellSize"});
        add(before.renderClusterSize != after.renderClusterSize, {"RenderClusterSize"});
        add(before.maxDrawDistance != after.maxDrawDistance, {"MaxDrawDistance"});
        add(before.lodDistanceScale != after.lodDistanceScale, {"LodDistanceScale"});
        add(before.impostorDistanceScale != after.impostorDistanceScale, {"ImpostorDistanceScale"});
        add(before.shadows != after.shadows, {"Shadows"});
        add(before.maxShadowDistance != after.maxShadowDistance, {"MaxShadowDistance"});
        add(before.collisionEnabled != after.collisionEnabled, {"CollisionEnabled"});
        add(before.collisionCenter != after.collisionCenter, {"CollisionCenter"});
        add(before.collisionRadius != after.collisionRadius, {"CollisionRadius"});
        add(before.collisionHeight != after.collisionHeight, {"CollisionHeight"});
        add(before.collisionShape != after.collisionShape, {"CollisionShape"});
        add(before.collisionBoxSize != after.collisionBoxSize, {"CollisionBoxSize"});
        add(before.wind.enabled != after.wind.enabled, {"WindEnabled"});
        add(before.wind.stiffness != after.wind.stiffness, {"WindStiffness"});
        add(before.wind.flutter != after.wind.flutter, {"WindFlutter"});
        add(before.wind.bendHeight != after.wind.bendHeight, {"WindBendHeight"});
        add(before.wind.pivotHeight != after.wind.pivotHeight, {"WindPivotHeight"});
        add(before.crownNormals != after.crownNormals, {"CrownNormals"});
        add(before.proxyPrefabReference != after.proxyPrefabReference, {"ProxyPrefab"});
        add(before.interactionTags != after.interactionTags, {"InteractionTags"});
        return changed;
    }

    bool WriteFoliageTypeAsset(std::ostream &output, const FoliageTypeAsset &asset)
    {
        output << kHeaderPrefix << kCurrentVersion << '\n';
        if (!asset.sourceMeshPath.empty()) output << "MESH\t" << asset.sourceMeshPath << '\n';
        if (!asset.modelAssetId.empty())
            output << "MODEL_OBJECT\t" << asset.modelObjectId << '\t' << asset.modelAssetId << '\n';
        if (!asset.materialAssetReference.empty()) output << "MATERIAL\t" << asset.materialAssetReference << '\n';
        if (!asset.submeshIndices.empty())
        {
            output << "SUBMESHES";
            for (const int index : asset.submeshIndices) output << '\t' << index;
            output << '\n';
        }
        else if (asset.submeshIndex >= 0)
        {
            output << "SUBMESHES\t" << asset.submeshIndex << '\n';
        }
        output << "GENERATED_LODS\t" << (asset.useGeneratedLods ? 1 : 0) << '\n'
               << "SCALE_RANGE\t" << asset.minScale << '\t' << asset.maxScale << '\n'
               << "ALIGN_TO_NORMAL\t" << (asset.alignToTerrainNormal ? 1 : 0) << '\n'
               // Readers that predate habitats skip the record; files without it grow anywhere.
               << "WATER_HABITAT\t" << WaterHabitatModeName(asset.waterHabitat.mode) << '\t' << asset.waterHabitat.minDepth
               << '\t' << asset.waterHabitat.maxDepth << '\n'
               << "CELL_SIZE\t" << asset.cellSize << '\n'
               // Readers that predate it skip the record; files without it draw in cells.
               << "RENDER_CLUSTER_SIZE\t" << asset.renderClusterSize << '\n'
               << "MAX_DRAW_DISTANCE\t" << asset.maxDrawDistance << '\n'
               << "LOD_DISTANCE_SCALE\t" << asset.lodDistanceScale << '\n'
               // Readers that predate it skip the record; files without it switch where the import placed the cards.
               << "IMPOSTOR_DISTANCE_SCALE\t" << asset.impostorDistanceScale << '\n'
               // Readers that predate shadows skip the record; files without it follow the component.
               << "SHADOWS\t" << FoliageShadowModeName(asset.shadows) << '\t' << asset.maxShadowDistance << '\n'
               << "COLLISION_ENABLED\t" << (asset.collisionEnabled ? 1 : 0) << '\n'
               << "COLLISION_CENTER\t" << asset.collisionCenter.x << '\t' << asset.collisionCenter.y << '\t' << asset.collisionCenter.z << '\n'
               << "COLLISION_CAPSULE\t" << asset.collisionRadius << '\t' << asset.collisionHeight << '\n'
               // Readers that predate it skip the record and keep the capsule.
               << "COLLISION_BOX\t" << FoliageCollisionShapeName(asset.collisionShape) << '\t' << asset.collisionBoxSize.x << '\t'
               << asset.collisionBoxSize.y << '\t' << asset.collisionBoxSize.z << '\n'
               << "WIND_ENABLED\t" << (asset.wind.enabled ? 1 : 0) << '\n'
               << "WIND_RESPONSE\t" << asset.wind.stiffness << '\t' << asset.wind.flutter << '\t'
               << asset.wind.bendHeight << '\t' << asset.wind.pivotHeight << '\n'
               // Readers that predate it skip the record; files without it keep each leaf's normal.
               << "CROWN_NORMALS\t" << asset.crownNormals << '\n';
        // Readers that predate proxies skip the record, so it needs no new version.
        if (!asset.proxyPrefabReference.empty()) output << "PROXY_PREFAB\t" << asset.proxyPrefabReference << '\n';
        // Likewise for tags: older readers skip the record and the type is found only by rays.
        if (!asset.interactionTags.empty())
        {
            output << "INTERACTION_TAGS";
            for (const auto &tag : asset.interactionTags) output << '\t' << tag;
            output << '\n';
        }
        return output.good();
    }

    bool ReadFoliageTypeAsset(std::istream &input, FoliageTypeAsset &asset, std::string *errorMessage)
    {
        std::string line;
        if (!std::getline(input, line))
        {
            SetError(errorMessage, "Empty foliage type asset.");
            return false;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        int version = 0;
        if (line.rfind(kHeaderPrefix, 0) == 0)
        {
            std::stringstream header(line.substr(kHeaderPrefix.size()));
            header >> version;
        }
        if (version < 1 || version > kCurrentVersion)
        {
            SetError(errorMessage, "Unsupported foliage type asset header: " + line);
            return false;
        }

        FoliageTypeAsset loaded;
        if (version == 1) CopyPrototypeAndPlacement(asset, loaded);
        while (std::getline(input, line))
        {
            std::stringstream stream(line);
            std::string key;
            std::getline(stream, key, '\t');
            if (key == "MESH") loaded.sourceMeshPath = RestOfLine(stream);
            else if (key == "MODEL_OBJECT")
            {
                stream >> loaded.modelObjectId;
                stream.ignore(1);
                loaded.modelAssetId = RestOfLine(stream);
            }
            else if (key == "MATERIAL") loaded.materialAssetReference = RestOfLine(stream);
            else if (key == "SUBMESHES")
            {
                loaded.submeshIndices = ParseIndices(stream);
                loaded.submeshIndex = loaded.submeshIndices.size() == 1 ? loaded.submeshIndices.front() : -1;
            }
            else if (key == "GENERATED_LODS") { int enabled = 0; stream >> enabled; loaded.useGeneratedLods = enabled != 0; }
            else if (key == "SCALE_RANGE") stream >> loaded.minScale >> loaded.maxScale;
            else if (key == "ALIGN_TO_NORMAL") { int enabled = 0; stream >> enabled; loaded.alignToTerrainNormal = enabled != 0; }
            else if (key == "WATER_HABITAT")
            {
                std::string mode;
                stream >> mode >> loaded.waterHabitat.minDepth >> loaded.waterHabitat.maxDepth;
                loaded.waterHabitat.mode = ParseWaterHabitatMode(mode);
            }
            else if (key == "CELL_SIZE") stream >> loaded.cellSize;
            else if (key == "RENDER_CLUSTER_SIZE") stream >> loaded.renderClusterSize;
            else if (key == "MAX_DRAW_DISTANCE") stream >> loaded.maxDrawDistance;
            // Version 1 files written before LOD distance scales have no record and load with the default.
            else if (key == "LOD_DISTANCE_SCALE") stream >> loaded.lodDistanceScale;
            else if (key == "IMPOSTOR_DISTANCE_SCALE") stream >> loaded.impostorDistanceScale;
            else if (key == "SHADOWS")
            {
                std::string mode;
                stream >> mode >> loaded.maxShadowDistance;
                loaded.shadows = ParseFoliageShadowMode(mode);
            }
            else if (key == "COLLISION_ENABLED") { int enabled = 0; stream >> enabled; loaded.collisionEnabled = enabled != 0; }
            else if (key == "COLLISION_CENTER") stream >> loaded.collisionCenter.x >> loaded.collisionCenter.y >> loaded.collisionCenter.z;
            else if (key == "COLLISION_CAPSULE") stream >> loaded.collisionRadius >> loaded.collisionHeight;
            else if (key == "COLLISION_BOX")
            {
                std::string shape;
                stream >> shape >> loaded.collisionBoxSize.x >> loaded.collisionBoxSize.y >> loaded.collisionBoxSize.z;
                loaded.collisionShape = ParseFoliageCollisionShape(shape);
            }
            // Version 1 files written before wind have neither record and load with wind off.
            else if (key == "WIND_ENABLED") { int enabled = 0; stream >> enabled; loaded.wind.enabled = enabled != 0; }
            else if (key == "WIND_RESPONSE")
                stream >> loaded.wind.stiffness >> loaded.wind.flutter >> loaded.wind.bendHeight >> loaded.wind.pivotHeight;
            else if (key == "CROWN_NORMALS") stream >> loaded.crownNormals;
            else if (key == "PROXY_PREFAB") loaded.proxyPrefabReference = RestOfLine(stream);
            else if (key == "INTERACTION_TAGS") loaded.interactionTags = ParseFoliageInteractionTags(RestOfLine(stream));
        }
        loaded.assetReference = asset.assetReference;
        SanitizeFoliageTypeAsset(loaded);
        asset = std::move(loaded);
        return true;
    }

    bool SaveFoliageTypeAsset(const std::string &path, const FoliageTypeAsset &asset, std::string *errorMessage)
    {
        // Serialize first, so an invalid asset cannot truncate the file that is already there.
        std::ostringstream serialized;
        if (!WriteFoliageTypeAsset(serialized, asset))
        {
            SetError(errorMessage, "Failed to serialize foliage type asset: " + path);
            return false;
        }
        std::ofstream output(path, std::ios::trunc);
        if (!output) { SetError(errorMessage, "Failed to create foliage type asset: " + path); return false; }
        output << serialized.str();
        output.close();
        if (!output) { SetError(errorMessage, "Failed to write foliage type asset: " + path); return false; }
        return true;
    }

    bool LoadFoliageTypeAsset(const std::string &path, FoliageTypeAsset &asset, std::string *errorMessage)
    {
        PlutoGE::content::InputFile input(path);
        if (!input)
        {
            SetError(errorMessage, "Could not open foliage type asset: " + path);
            return false;
        }
        std::string error;
        if (!ReadFoliageTypeAsset(input, asset, &error))
        {
            SetError(errorMessage, "Invalid foliage type asset " + path + ": " + error);
            return false;
        }
        return true;
    }
}
