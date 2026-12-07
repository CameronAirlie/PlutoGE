#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/scene/components/FoliageComponent.h"

#include <iostream>
#include <memory>
#include <limits>
#include <algorithm>
#include <glm/gtc/matrix_transform.hpp>
#include "PlutoGE/scene/components/TerrainComponent.h"

int main()
{
    using namespace PlutoGE::scene;

    Scene scene;
    auto storage = std::make_unique<Entity>(EntityConfig{.name = "Forest"});
    auto *owner = scene.AddEntity(std::move(storage));
    auto *foliage = owner->CreateComponent<FoliageComponent>();
    auto &type = foliage->AddType("Tree");
    type.asset.cellSize = 16.0f;
    type.asset.collisionEnabled = true;
    type.asset.collisionCenter = {0, 1, 0};
    type.asset.collisionRadius = 0.5f;
    type.asset.collisionHeight = 2.0f;
    type.instances.push_back(FoliageInstance{.id = 1});

    foliage->SetSelectedTypeIndex(static_cast<int>(foliage->GetTypeCount() - 1));
    if (foliage->GetInstances().size() != 1 || foliage->GetInstances().front().id == 0)
    {
        std::cerr << "Foliage instance did not retain its stable ID.\n";
        return 1;
    }
    if (foliage->BuildCollisionCells().size() != 1)
    {
        std::cerr << "Foliage collision was not partitioned into one cell.\n";
        return 1;
    }

    PhysicsRaycastHit hit;
    if (!scene.Raycast({0, 1, 5}, {0, 0, -1}, 10, hit) || hit.entityId != owner->GetID() || hit.foliageInstanceId != 1)
    {
        std::cerr << "Raycast did not hit the foliage capsule.\n";
        return 1;
    }

    {
        // Box collision: sized in the mesh's units, scaled and turned with each instance (buildings).
        auto *townEntity = scene.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Town"}));
        townEntity->SetPosition({0, 0, 100});
        auto *town = townEntity->CreateComponent<FoliageComponent>();
        auto &row = town->AddType("Terrace");
        row.asset.collisionEnabled = true;
        row.asset.collisionShape = FoliageCollisionShape::Box;
        row.asset.collisionCenter = {0, 5, 0};
        row.asset.collisionBoxSize = {30, 10, 12};
        row.instances.push_back(FoliageInstance{.id = 1, .rotationDegrees = {0, 90, 0}, .scale = {0.5f, 1, 1}});
        town->RestoreInstanceSnapshot(town->CaptureInstanceSnapshot());
        // Turned a quarter, its 30 m frontage (15 m at half scale) runs along z, and its 12 m depth along x.
        PhysicsRaycastHit boxHit;
        if (!scene.Raycast({20, 5, 106}, {-1, 0, 0}, 40, boxHit) || boxHit.entityId != townEntity->GetID() ||
            std::abs(boxHit.point.x - 6.0f) > 0.05f)
        {
            std::cerr << "Raycast did not hit the side of the foliage box (at x " << boxHit.point.x << ").\n";
            return 1;
        }
        if (scene.Raycast({20, 5, 109}, {-1, 0, 0}, 40, boxHit) || scene.Raycast({20, 10.5f, 100}, {-1, 0, 0}, 40, boxHit))
        {
            std::cerr << "The foliage box did not take the instance's scale, or reached above its height.\n";
            return 1;
        }
        Scene copyScene;
        auto *copyEntity = copyScene.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Copy"}));
        auto *copy = copyEntity->CreateComponent<FoliageComponent>();
        copy->Deserialize(town->Serialize());
        if (copy->GetTypeCount() != 1 || copy->GetType(0)->asset.collisionShape != FoliageCollisionShape::Box ||
            copy->GetType(0)->asset.collisionBoxSize != glm::vec3(30, 10, 12))
        {
            std::cerr << "The foliage box did not round-trip through the component.\n";
            return 1;
        }
        townEntity->SetActive(false);
    }

    owner->SetPosition({10, 0, 0});
    if (!scene.Raycast({10, 1, 5}, {0, 0, -1}, 10, hit) || hit.entityId != owner->GetID())
    {
        std::cerr << "Foliage collision cache did not follow its owner transform.\n";
        return 1;
    }

    owner->SetScale({10, 5, 10});
    type.instances.front().position = {1, 0, 0};
    type.instances.front().scale = {2, 2, 2};
    foliage->SetSelectedTypeInstanceTransform(0, {1, 0, 0}, {0, 0, 0}, {2, 2, 2});
    const auto &scaledOwnerCells = foliage->BuildCollisionCells();
    if (scaledOwnerCells.empty() || scaledOwnerCells.front().instances.empty())
    {
        std::cerr << "Foliage collision was not rebuilt after scaling its owner.\n";
        return 1;
    }
    const glm::mat4 &instanceTransform = scaledOwnerCells.front().instances.front().worldTransform;
    if (glm::distance(glm::vec3(instanceTransform[3]), glm::vec3(20, 0, 0)) > 0.001f ||
        std::abs(glm::length(glm::vec3(instanceTransform[0])) - 1.0f) > 0.001f)
    {
        std::cerr << "Foliage collision inherited render or owner scale.\n";
        return 1;
    }

    type.instances.front().position = {2.0f, -4.0f, 3.0f};
    type.instances.front().rotationDegrees = {1.0f, 2.0f, 3.0f};
    type.instances.front().scale = {0.5f, 0.75f, 1.0f};
    const std::uint64_t revisionBeforeSelectedSnap = foliage->GetRevision();
    const std::size_t selectedSnapCount = foliage->SnapSelectedTypeInstancesToSurface(
        [](float x, float z)
        {
            return x + z;
        });
    if (selectedSnapCount != 1 || type.instances.front().position != glm::vec3(2.0f, 5.0f, 3.0f) ||
        type.instances.front().rotationDegrees != glm::vec3(1.0f, 2.0f, 3.0f) ||
        type.instances.front().scale != glm::vec3(0.5f, 0.75f, 1.0f) ||
        foliage->GetRevision() == revisionBeforeSelectedSnap)
    {
        std::cerr << "Selected foliage type did not snap vertically to the sampled surface.\n";
        return 1;
    }

    const std::size_t treeTypeIndex = static_cast<std::size_t>(foliage->GetSelectedTypeIndex());
    auto &secondType = foliage->AddType("Bush");
    secondType.instances.push_back(FoliageInstance{.id = 2, .position = {-2.0f, 10.0f, 1.0f}});
    const std::size_t allSnapCount = foliage->SnapAllInstancesToSurface(
        [](float x, float z)
        {
            return x * z;
        });
    const auto *snappedTreeType = foliage->GetType(treeTypeIndex);
    const auto *snappedBushType = foliage->GetSelectedType();
    if (allSnapCount != 2 || !snappedTreeType || !snappedBushType ||
        snappedTreeType->instances.front().position.y != 6.0f || snappedBushType->instances.front().position.y != -2.0f)
    {
        std::cerr << "All foliage types did not snap to the sampled surface.\n";
        return 1;
    }
    {
        // Rescaling placed instances: scope, modes, unchanged positions, undo through snapshots.
        auto *scaleOwner = scene.AddEntity(std::make_unique<Entity>(EntityConfig{.name = "Foliage Rescale"}));
        auto *scaling = scaleOwner->CreateComponent<FoliageComponent>();
        scaling->AddType("First").instances = {FoliageInstance{.id = 1, .position = {1, 2, 3}, .scale = {2, 2, 2}},
                                               FoliageInstance{.id = 2, .scale = {1, 3, 1}}};
        scaling->AddType("Second").instances = {FoliageInstance{.id = 3, .scale = {4, 4, 4}}};
        const std::size_t firstIndex = scaling->GetTypeCount() - 2;
        const auto &firstType = *scaling->GetType(firstIndex);
        const auto &secondType = *scaling->GetType(firstIndex + 1);
        const auto original = scaling->CaptureInstanceSnapshot();

        const auto revision = scaling->GetRevision();
        FoliageScaleEdit edit;
        edit.factor = 0.5f;
        if (scaling->ApplyInstanceScaleEdit(edit, firstIndex) != 2 ||
            firstType.instances[0].scale != glm::vec3(1.0f) || firstType.instances[1].scale != glm::vec3(0.5f, 1.5f, 0.5f) ||
            firstType.instances[0].position != glm::vec3(1, 2, 3) || secondType.instances[0].scale != glm::vec3(4.0f) ||
            scaling->GetRevision() == revision)
        {
            std::cerr << "Multiplying one foliage type's scales did not keep its variation or its scope.\n";
            return 1;
        }
        if (scaling->ApplyInstanceScaleEdit(FoliageScaleEdit{}) != 0)
        {
            std::cerr << "A factor of 1 reported changed foliage instances.\n";
            return 1;
        }
        edit.mode = FoliageScaleMode::Set;
        edit.scale = 3.0f;
        if (scaling->ApplyInstanceScaleEdit(edit) != 3 || firstType.instances[1].scale != glm::vec3(3.0f) ||
            secondType.instances[0].scale != glm::vec3(3.0f))
        {
            std::cerr << "Setting every foliage type's scale did not reach all instances.\n";
            return 1;
        }
        edit.mode = FoliageScaleMode::Randomize;
        edit.minScale = 2.0f; // Reversed on purpose: a dragged range may arrive either way round.
        edit.maxScale = 1.0f;
        scaling->ApplyInstanceScaleEdit(edit);
        const glm::vec3 randomized = firstType.instances[0].scale;
        if (randomized.x < 1.0f || randomized.x > 2.0f || randomized.x != randomized.y || randomized.x != randomized.z ||
            firstType.instances[0].scale == firstType.instances[1].scale ||
            scaling->ApplyInstanceScaleEdit(edit) != 0)
        {
            std::cerr << "Randomized foliage scales were not uniform, in range, varied and repeatable.\n";
            return 1;
        }
        edit.mode = FoliageScaleMode::Multiply;
        edit.factor = std::numeric_limits<float>::quiet_NaN();
        if (scaling->ApplyInstanceScaleEdit(edit) != 0 || scaling->ApplyInstanceScaleEdit(edit, 1000u) != 0)
        {
            std::cerr << "An invalid factor or type index changed foliage scales.\n";
            return 1;
        }
        scaling->RestoreInstanceSnapshot(original);
        if (scaling->CaptureInstanceSnapshot() != original)
        {
            std::cerr << "Restoring the snapshot did not undo the rescale.\n";
            return 1;
        }
    }

    // Paint candidates are independently sampled and rejected. Exercise this
    // without a graphics device using an uninitialized mesh prototype.
    PlutoGE::render::Mesh prototype(PlutoGE::render::MeshConfig{});
    // Earlier collision fixtures edited the public type arrays directly. Use
    // the normal restore path to normalize IDs before testing authored paint.
    foliage->RestoreInstanceSnapshot(foliage->CaptureInstanceSnapshot());
    foliage->SetMesh(&prototype);
    const FoliageBrush brush{.mode = FoliageBrushMode::Add, .radius = 5.0f, .density = 100};
    const auto beforePaint = foliage->GetSelectedTypeInstanceCount();
    const auto rejectedRevision = foliage->GetRevision();
    if (foliage->ApplyBrush(brush, {10, 0, 0},
        [](float, float) -> std::optional<FoliageSurfaceSample> { return std::nullopt; }) ||
        foliage->GetRevision() != rejectedRevision)
    {
        std::cerr << "Rejected candidates modified foliage.\n";
        return 1;
    }
    foliage->SetTypeAlignToTerrainNormal(static_cast<std::size_t>(foliage->GetSelectedTypeIndex()), true);
    const glm::vec3 slope = glm::normalize(glm::vec3(-1, 1, -.25f));
    const glm::vec3 worldSlope = glm::normalize(glm::transpose(glm::inverse(glm::mat3(owner->GetWorldTransform()))) * slope);
    if (!foliage->ApplyBrush(brush, {10, 0, 0},
        [&](float x, float z) -> std::optional<FoliageSurfaceSample>
        {
            if (x < 0 || z < 0) return std::nullopt;
            return FoliageSurfaceSample{x + z * .25f, slope};
        }) || foliage->GetSelectedTypeInstanceCount() <= beforePaint)
    {
        std::cerr << "Valid surface candidates were not painted.\n";
        return 1;
    }
    const auto &painted = foliage->GetInstances();
    for (std::size_t i = beforePaint; i < painted.size(); ++i)
    {
        const auto &instance = painted[i];
        glm::mat4 tilt(1);
        tilt = glm::rotate(tilt, glm::radians(instance.rotationDegrees.y), glm::vec3(0, 1, 0));
        tilt = glm::rotate(tilt, glm::radians(instance.rotationDegrees.x), glm::vec3(1, 0, 0));
        tilt = glm::rotate(tilt, glm::radians(instance.rotationDegrees.z), glm::vec3(0, 0, 1));
        if (instance.position.x < 0 || instance.position.z < 0 || instance.id == 0 ||
            std::abs(instance.position.y - instance.position.x - instance.position.z * .25f) > .0001f ||
            glm::distance(glm::normalize(glm::mat3(owner->GetWorldTransform()) * glm::vec3(tilt[1])), worldSlope) > .0001f)
        {
            std::cerr << "Paint ignored bounds, sampled height, stable ID or slope alignment.\n";
            return 1;
        }
    }
    if (foliage->ApplyBrush(brush, {10, 0, 0},
        [](float, float) -> std::optional<FoliageSurfaceSample>
        { return FoliageSurfaceSample{std::numeric_limits<float>::quiet_NaN(), {0, 1, 0}}; }))
    {
        std::cerr << "Non-finite surface heights were accepted.\n";
        return 1;
    }
    const auto paintSnapshot = foliage->CaptureInstanceSnapshot();
    foliage->ClearSelectedTypeInstances();
    foliage->RestoreInstanceSnapshot(paintSnapshot);
    if (foliage->CaptureInstanceSnapshot() != paintSnapshot)
    {
        std::cerr << "Foliage history did not restore stable instance IDs and transforms.\n";
        return 1;
    }
    const auto serializedPaint = foliage->Serialize();
    FoliageComponent restoredFoliage;
    restoredFoliage.Deserialize(serializedPaint);
    if (!restoredFoliage.GetSelectedType()->asset.alignToTerrainNormal ||
        restoredFoliage.GetType(treeTypeIndex)->asset.alignToTerrainNormal)
    {
        std::cerr << "Growth orientation did not persist independently per type.\n";
        return 1;
    }
    const auto restoredPaint = restoredFoliage.CaptureInstanceSnapshot();
    if (restoredPaint.size() != paintSnapshot.size()) return 1;
    for (std::size_t t = 0; t < paintSnapshot.size(); ++t)
    {
        if (restoredPaint[t].size() != paintSnapshot[t].size()) return 1;
        for (std::size_t i = 0; i < paintSnapshot[t].size(); ++i)
            if (restoredPaint[t][i].id != paintSnapshot[t][i].id ||
                glm::distance(restoredPaint[t][i].position, paintSnapshot[t][i].position) > .0001f)
            {
                std::cerr << "Foliage serialization lost painted IDs or transforms.\n";
                return 1;
            }
    }
    // Missing orientation fields default to upright, without moving old data.
    auto legacyProperties = serializedPaint;
    std::erase_if(legacyProperties, [](const Property &property)
        { return property.name.ends_with(".AlignToTerrainNormal"); });
    restoredFoliage.Deserialize(legacyProperties);
    if (restoredFoliage.GetSelectedType()->asset.alignToTerrainNormal ||
        restoredFoliage.CaptureInstanceSnapshot() != restoredPaint)
    {
        std::cerr << "Legacy orientation fallback changed authored instances.\n";
        return 1;
    }
    const auto existingInstances = foliage->CaptureInstanceSnapshot();
    foliage->SetTypeAlignToTerrainNormal(static_cast<std::size_t>(foliage->GetSelectedTypeIndex()), false);
    if (foliage->CaptureInstanceSnapshot() != existingInstances) return 1;
    owner->SetRotation({20, 35, -15});
    const auto uprightStart = foliage->GetSelectedTypeInstanceCount();
    if (!foliage->ApplyBrush(brush, glm::vec3(owner->GetWorldTransform() * glm::vec4(1, 0, 1, 1)),
        [&](float x, float z) -> std::optional<FoliageSurfaceSample>
        { return FoliageSurfaceSample{x + z * .25f, slope}; })) return 1;
    for (std::size_t i = uprightStart; i < foliage->GetInstances().size(); ++i)
    {
        const auto &instance = foliage->GetInstances()[i];
        glm::mat4 tilt(1);
        tilt = glm::rotate(tilt, glm::radians(instance.rotationDegrees.y), glm::vec3(0, 1, 0));
        tilt = glm::rotate(tilt, glm::radians(instance.rotationDegrees.x), glm::vec3(1, 0, 0));
        tilt = glm::rotate(tilt, glm::radians(instance.rotationDegrees.z), glm::vec3(0, 0, 1));
        const glm::vec3 worldUp = glm::normalize(glm::mat3(owner->GetWorldTransform()) * glm::vec3(tilt[1]));
        if (glm::distance(worldUp, glm::vec3(0, 1, 0)) > .0001f)
        {
            std::cerr << "Upright foliage leaned with rotated/scaled terrain.\n";
            return 1;
        }
    }
    auto *terrain = owner->CreateComponent<TerrainComponent>(TerrainComponentConfig{.width = 3, .depth = 3});
    terrain->Deserialize({{"HeightSamples", PropertyType::String, "0,1,2,1,2,3,2,3,4"}});
    float height;
    glm::vec3 normal;
    if (terrain->TrySampleSurface(-.01f, 0, height, normal) ||
        terrain->TrySampleSurface(2.01f, 0, height, normal) ||
        terrain->TrySampleSurface(0, std::numeric_limits<float>::infinity(), height, normal) ||
        !terrain->TrySampleSurface(1, 1, height, normal) || std::abs(height - 2) > .0001f ||
        glm::distance(normal, glm::normalize(glm::vec3(-1, 1, -1))) > .0001f ||
        !terrain->TrySampleSurface(0, 0, height, normal) || std::abs(height) > .0001f ||
        glm::distance(normal, glm::normalize(glm::vec3(-1, 1, -1))) > .0001f)
    {
        std::cerr << "Terrain surface bounds query failed.\n";
        return 1;
    }
    // Foliage draws private copies of its materials: a saved or extracted material must reach them, in place.
    {
        Scene materialScene;
        auto materialOwner = std::make_unique<Entity>(EntityConfig{.name = "Leaves"});
        auto *leaves = materialScene.AddEntity(std::move(materialOwner))->CreateComponent<FoliageComponent>();
        leaves->AddType("Leaf");
        PlutoGE::render::MaterialConfig sourceConfig;
        sourceConfig.diffuseTransmission = 0.2f;
        PlutoGE::render::Material source(sourceConfig);
        leaves->SetTypeMeshAndMaterials(0, nullptr, {&source}, {});
        auto *copy = leaves->GetBakeMaterial(0, 0);
        if (!copy || copy == &source || copy->ReadConfig().diffuseTransmission != 0.2f)
        {
            std::cerr << "Foliage did not copy its material.\n";
            return 1;
        }
        const auto revision = copy->GetRevision();
        source.SetDiffuseTransmission(0.7f);
        source.SetDiffuseTransmissionColor({1.0f, 0.0f, 0.0f});
        leaves->SyncTypeMaterials(0, {&source});
        if (leaves->GetBakeMaterial(0, 0) != copy || copy->GetRevision() == revision ||
            copy->ReadConfig().diffuseTransmission != 0.7f || copy->ReadConfig().diffuseTransmissionColor.g != 0.0f)
        {
            std::cerr << "A changed material did not reach foliage's copy in place.\n";
            return 1;
        }
        PlutoGE::render::Material second(sourceConfig);
        leaves->SyncTypeMaterials(0, {&source, &second});
        if (leaves->GetType(0)->materials.size() != 2)
        {
            std::cerr << "A changed material layout did not reach foliage.\n";
            return 1;
        }
    }

    return 0;
}
