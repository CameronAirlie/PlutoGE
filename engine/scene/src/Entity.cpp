#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/SceneSerializer.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/Component.h"
#include "PlutoGE/scene/components/DecalComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/ScriptComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/scene/components/WindComponent.h"
#include "PlutoGE/scene/components/WeatherComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/OutlineComponent.h"
#include "PlutoGE/scene/components/DetailGrassComponent.h"
#include "PlutoGE/scripting/ScriptRuntime.h"
#include <unordered_map>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <iostream>
#include <limits>
#include <chrono>
#include <typeinfo>

namespace PlutoGE::scene
{
    namespace
    {
        // Components the scene caches for per-frame render lookups (Scene::RefreshEnvironmentComponents).
        bool IsEnvironmentComponentType(ComponentTypeID typeID)
        {
            return typeID == GetComponentTypeID<LightComponent>() || typeID == GetComponentTypeID<PhysicalSkyComponent>() ||
                   typeID == GetComponentTypeID<VolumetricCloudComponent>() ||
                   typeID == GetComponentTypeID<WindComponent>() || typeID == GetComponentTypeID<WeatherComponent>() ||
                   typeID == GetComponentTypeID<HeightFogComponent>() || typeID == GetComponentTypeID<FogVolumeComponent>() ||
                   typeID == GetComponentTypeID<CameraComponent>() ||
                   typeID == GetComponentTypeID<OutlineComponent>() || typeID == GetComponentTypeID<DetailGrassComponent>();
        }

        const std::string &ComponentTraceName(const Component &component)
        {
            thread_local std::unordered_map<ComponentTypeID, std::string> names;
            const auto id = component.GetTypeID();
            auto found = names.find(id);
            if (found == names.end())
                found = names.emplace(id, SceneSerializer::GetComponentTypeName(component) + ".Update").first;
            return found->second;
        }

        EntityID &CurrentEntityIDCounter()
        {
            static EntityID currentID = 0;
            return currentID;
        }

        struct DecomposedTransform
        {
            glm::vec3 position{0.0f};
            glm::vec3 rotation{0.0f};
            glm::vec3 scale{1.0f};
        };

        DecomposedTransform DecomposeTransform(const glm::mat4 &transform)
        {
            DecomposedTransform result;
            result.position = glm::vec3(transform[3]);

            glm::vec3 basisX(transform[0]);
            glm::vec3 basisY(transform[1]);
            glm::vec3 basisZ(transform[2]);
            result.scale = glm::vec3(glm::length(basisX), glm::length(basisY), glm::length(basisZ));

            if (result.scale.x <= std::numeric_limits<float>::epsilon() ||
                result.scale.y <= std::numeric_limits<float>::epsilon() ||
                result.scale.z <= std::numeric_limits<float>::epsilon())
            {
                return result;
            }

            basisX /= result.scale.x;
            basisY /= result.scale.y;
            basisZ /= result.scale.z;

            if (glm::dot(glm::cross(basisX, basisY), basisZ) < 0.0f)
            {
                result.scale.x = -result.scale.x;
                basisX = -basisX;
            }

            glm::mat4 rotationMatrix(1.0f);
            rotationMatrix[0] = glm::vec4(glm::normalize(basisX), 0.0f);
            rotationMatrix[1] = glm::vec4(glm::normalize(basisY), 0.0f);
            rotationMatrix[2] = glm::vec4(glm::normalize(basisZ), 0.0f);

            float rotationX = 0.0f;
            float rotationY = 0.0f;
            float rotationZ = 0.0f;
            glm::extractEulerAngleXYZ(rotationMatrix, rotationX, rotationY, rotationZ);
            result.rotation = glm::degrees(glm::vec3(rotationX, rotationY, rotationZ));
            return result;
        }
    }

    Entity::Entity(const EntityConfig &config)
        : m_id(GenerateUniqueID()), m_name(config.name), m_tags(config.tags)
    {
    }

    Entity::Entity(EntityID id, const EntityConfig &config)
        : m_id(id == 0 ? GenerateUniqueID() : ReserveUniqueID(id)), m_name(config.name), m_tags(config.tags)
    {
    }

    void Entity::MarkShadowSceneDirty()
    {
        if (m_scene)
        {
            m_scene->MarkShadowLightsDirty();
        }
    }

    void Entity::MarkTransformDirtyRecursive()
    {
        if (m_scene) if (auto *mesh = GetComponent<MeshComponent>()) m_scene->QueueMeshRenderUpdate(mesh);
        m_worldTransformDirty = true;
        m_worldDecompositionDirty = true;
        ++m_transformRevision;
        if (m_scene && GetComponent<FoliageComponent>())
        {
            m_scene->InvalidateFoliagePhysics();
        }
        for (auto *child : m_children)
        {
            if (child)
            {
                child->MarkTransformDirtyRecursive();
            }
        }
    }

    bool Entity::SetLocalTransformMatrix(const glm::mat4 &matrix)
    {
        Transform transform;
        glm::mat4 correction;
        if (!FactorLocalTransform(matrix, transform, correction)) return false;
        RecordTransformEdit(TransformEditChannel::Affine);
        m_transform = transform;
        m_localTransformCorrection = correction;
        m_cachedLocalTransform = matrix;
        m_localTransformDirty = false;
        MarkTransformDirtyRecursive();
        return true;
    }

    bool Entity::SetLocalTransformCorrection(const glm::mat4 &correction)
    {
        if (!IsLinearTransformCorrection(correction)) return false;
        if (m_localTransformCorrection == correction) return true;
        RecordTransformEdit(TransformEditChannel::Affine);
        m_localTransformCorrection = correction;
        m_localTransformDirty = true;
        MarkTransformDirtyRecursive();
        return true;
    }

    void Entity::SetPosition(const glm::vec3 &position)
    {
        if (m_transform.position == position)
        {
            return;
        }

        RecordTransformEdit(TransformEditChannel::Position);
        m_transform.position = position;
        m_localTransformDirty = true;
        MarkTransformDirtyRecursive();
    }

    void Entity::SetWorldPosition(const glm::vec3 &position)
    {
        glm::vec3 localPosition = position;
        if (m_parent)
        {
            localPosition = glm::vec3(glm::inverse(m_parent->GetWorldTransform()) * glm::vec4(position, 1.0f));
        }

        SetPosition(localPosition);
    }

    void Entity::SetRotation(const glm::vec3 &rotation)
    {
        if (m_transform.rotation == rotation)
        {
            return;
        }

        RecordTransformEdit(TransformEditChannel::Rotation);
        m_transform.rotation = rotation;
        m_localTransformDirty = true;
        MarkTransformDirtyRecursive();
    }

    void Entity::SetWorldRotation(const glm::vec3 &rotation)
    {
        if (!m_parent)
        {
            SetRotation(rotation);
            return;
        }

        glm::mat4 worldTransform(1.0f);
        worldTransform = glm::translate(worldTransform, GetWorldPosition());
        worldTransform = glm::rotate(worldTransform, glm::radians(rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
        worldTransform = glm::rotate(worldTransform, glm::radians(rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
        worldTransform = glm::rotate(worldTransform, glm::radians(rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));

        const auto localTransform = DecomposeTransform(glm::inverse(m_parent->GetWorldTransform()) * worldTransform);
        SetRotation(localTransform.rotation);
    }

    void Entity::SetScale(const glm::vec3 &scale)
    {
        if (m_transform.scale == scale)
        {
            return;
        }

        RecordTransformEdit(TransformEditChannel::Scale);
        m_transform.scale = scale;
        m_localTransformDirty = true;
        MarkTransformDirtyRecursive();
    }

    void Entity::SetLocalTransform(const Transform &transform)
    {
        const bool position = m_transform.position != transform.position;
        const bool rotation = m_transform.rotation != transform.rotation;
        const bool scale = m_transform.scale != transform.scale;
        if (!position && !rotation && !scale)
        {
            return;
        }

        if (position) RecordTransformEdit(TransformEditChannel::Position);
        if (rotation) RecordTransformEdit(TransformEditChannel::Rotation);
        if (scale) RecordTransformEdit(TransformEditChannel::Scale);
        m_transform = transform;
        m_localTransformDirty = true;
        MarkTransformDirtyRecursive();
    }

    void Entity::SetActive(bool active)
    {
        if (m_isActive == active)
        {
            return;
        }

        m_isActive = active;
        if (m_scene) m_scene->QueueRenderSubtree(this);
        MarkShadowSceneDirty();
    }

    void Entity::AddChild(Entity *child)
    {
        if (child && m_scene && child->m_scene == m_scene &&
            m_scene->GetSectionOwner(GetID()) != m_scene->GetSectionOwner(child->GetID())) return;

        if (!child)
        {
            return;
        }

        if (child == this || child->m_parent == this || IsDescendantOf(child))
        {
            return;
        }

        if (child->m_parent)
        {
            auto &siblings = child->m_parent->m_children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), child), siblings.end());
        }
        else if (m_scene && child->m_scene == m_scene)
        {
            auto &rootEntities = m_scene->m_rootEntities;
            rootEntities.erase(std::remove(rootEntities.begin(), rootEntities.end(), child), rootEntities.end());
        }

        if (m_scene)
        {
            m_scene->InvalidateRuntimeHierarchy();
            m_scene->NoteStructureChanged();
        }
        if (child->m_scene)
        {
            child->m_scene->InvalidateRuntimeHierarchy();
            child->m_scene->NoteStructureChanged();
        }
        m_children.push_back(child);
        child->m_parent = this;
        if (m_scene)
            m_scene->InvalidateEnvironmentComponents();
        child->SetSceneRecursive(m_scene);
        child->MarkTransformDirtyRecursive();
        child->MarkShadowSceneDirty();
    }

    void Entity::SetParent(Entity *parent)
    {
        if (parent)
        {
            parent->AddChild(this);
            return;
        }

        if (!m_parent)
        {
            return;
        }

        auto &siblings = m_parent->m_children;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
        m_parent = nullptr;
        MarkTransformDirtyRecursive();

        if (m_scene)
        {
            m_scene->m_rootEntities.push_back(this);
            m_scene->InvalidateRuntimeHierarchy();
            m_scene->NoteStructureChanged();
            m_scene->InvalidateEnvironmentComponents();
        }

        MarkShadowSceneDirty();
    }

    std::vector<Entity *> *Entity::GetSiblingList() const
    {
        if (m_parent)
        {
            return &m_parent->m_children;
        }
        return m_scene ? &m_scene->m_rootEntities : nullptr;
    }

    std::size_t Entity::GetSiblingIndex() const
    {
        const auto *siblings = GetSiblingList();
        if (!siblings)
        {
            return 0;
        }
        const auto it = std::find(siblings->begin(), siblings->end(), this);
        return static_cast<std::size_t>(it - siblings->begin());
    }

    void Entity::SetSiblingIndex(std::size_t index)
    {
        auto *siblings = GetSiblingList();
        if (!siblings)
        {
            return;
        }
        const auto current = std::find(siblings->begin(), siblings->end(), this);
        if (current == siblings->end())
        {
            return;
        }
        const auto from = static_cast<std::size_t>(current - siblings->begin());
        const auto to = std::min(index, siblings->size() - 1);
        if (from == to)
        {
            return;
        }
        // Rotating the span between the two positions keeps every other sibling's order.
        if (from < to)
        {
            std::rotate(current, current + 1, siblings->begin() + static_cast<std::ptrdiff_t>(to) + 1);
        }
        else
        {
            std::rotate(siblings->begin() + static_cast<std::ptrdiff_t>(to), current, current + 1);
        }
        if (m_scene)
        {
            m_scene->InvalidateRuntimeHierarchy();
            m_scene->NoteStructureChanged();
        }
    }

    EntityID Entity::GenerateUniqueID()
    {
        auto &currentID = CurrentEntityIDCounter();
        return ++currentID;
    }

    EntityID Entity::ReserveUniqueID(EntityID id)
    {
        auto &currentID = CurrentEntityIDCounter();
        currentID = std::max(currentID, id);
        return id;
    }

    void Entity::EnsureComponentBucketSize(ComponentTypeID typeID)
    {
        if (typeID >= m_componentBuckets.size())
        {
            m_componentBuckets.resize(typeID + 1);
        }
    }

    void Entity::AttachComponent(Component *component)
    {
        const auto typeID = component->GetTypeID();
        EnsureComponentBucketSize(typeID);

        component->m_entity = this;
        m_componentBuckets[typeID].push_back(component);
        if (m_scene && IsEnvironmentComponentType(typeID))
            m_scene->InvalidateEnvironmentComponents();
        ++m_componentRevision;
        if (m_scene) m_scene->NoteStructureChanged();
        if (m_scene && typeID == GetComponentTypeID<AnimationComponent>())
            m_scene->QueueRenderSubtree(this);
    }

    void Entity::DetachComponent(Component *component)
    {
        const auto typeID = component->GetTypeID();
        if (typeID >= m_componentBuckets.size())
        {
            return;
        }

        auto &bucket = m_componentBuckets[typeID];
        if (m_scene && IsEnvironmentComponentType(typeID))
            m_scene->InvalidateEnvironmentComponents();
        bucket.erase(std::remove(bucket.begin(), bucket.end(), component), bucket.end());
        component->m_entity = nullptr;
        ++m_componentRevision;
        if (m_scene) m_scene->NoteStructureChanged();
        if (m_scene && typeID == GetComponentTypeID<AnimationComponent>())
            m_scene->QueueRenderSubtree(this);
    }

    Component *Entity::AddComponent(Component *component)
    {
        if (!component)
        {
            return nullptr;
        }

        AttachComponent(component);
        if (m_scene) m_scene->RegisterRuntimeComponent(component);
        m_componentStorage.emplace_back(component);

        if (m_scene)
        {
            if (dynamic_cast<ColliderComponent *>(component))
            {
                m_scene->InvalidatePhysicsQueryMembership();
            }

            if (auto *lightComponent = dynamic_cast<LightComponent *>(component))
            {
                m_scene->AddLight(&lightComponent->GetLight());
            }

            if (dynamic_cast<MeshComponent *>(component))
            {
                m_scene->RegisterMeshComponent(static_cast<MeshComponent *>(component));
                m_scene->MarkShadowLightsDirty();
            }

            if (dynamic_cast<TerrainComponent *>(component))
            {
                m_scene->RegisterTerrainComponent(static_cast<TerrainComponent *>(component));
                m_scene->MarkShadowLightsDirty();
            }

            if (dynamic_cast<FoliageComponent *>(component))
            {
                m_scene->RegisterFoliageComponent(static_cast<FoliageComponent *>(component));
                m_scene->MarkShadowLightsDirty();
            }

            if (dynamic_cast<ParticleSystemComponent *>(component))
            {
                m_scene->RegisterParticleSystemComponent(static_cast<ParticleSystemComponent *>(component));
            }
            if (auto *decal = dynamic_cast<DecalComponent *>(component))
                m_scene->RegisterDecalComponent(decal);
            if (auto *canvas = dynamic_cast<CanvasComponent *>(component))
                m_scene->RegisterCanvasComponent(canvas);
            if (auto *widget = dynamic_cast<RmlWidgetComponent *>(component))
                m_scene->RegisterRmlWidgetComponent(widget);
        }

        return component;
    }

    bool Entity::MoveComponentWithinType(Component *component, int offset)
    {
        if (!component || component->GetOwner() != this || component->GetTypeID() >= m_componentBuckets.size())
            return false;
        auto &bucket = m_componentBuckets[component->GetTypeID()];
        const auto it = std::find(bucket.begin(), bucket.end(), component);
        if (it == bucket.end())
            return false;
        const auto index = static_cast<std::ptrdiff_t>(it - bucket.begin());
        const auto target = index + offset;
        if (offset == 0 || target < 0 || target >= static_cast<std::ptrdiff_t>(bucket.size()))
            return false;
        Component *other = bucket[static_cast<std::size_t>(target)];
        std::swap(bucket[static_cast<std::size_t>(index)], bucket[static_cast<std::size_t>(target)]);
        // Keep ownership in the same relative order, so anything walking storage agrees with the buckets.
        const auto owned = [&](Component *wanted)
        { return std::find_if(m_componentStorage.begin(), m_componentStorage.end(), [&](const auto &stored) { return stored.get() == wanted; }); };
        const auto first = owned(component);
        const auto second = owned(other);
        if (first != m_componentStorage.end() && second != m_componentStorage.end())
            std::iter_swap(first, second);
        ++m_componentRevision;
        return true;
    }

    bool Entity::RemoveComponent(Component *component)
    {
        if (!component || component->GetOwner() != this)
        {
            return false;
        }
        component->OnRemoved();

        if (m_scene)
        {
            if (dynamic_cast<ColliderComponent *>(component))
            {
                m_scene->InvalidatePhysicsQueryMembership();
            }

            if (auto *lightComponent = dynamic_cast<LightComponent *>(component))
            {
                m_scene->RemoveLight(&lightComponent->GetLight());
            }

            if (dynamic_cast<MeshComponent *>(component))
            {
                m_scene->UnregisterMeshComponent(static_cast<MeshComponent *>(component));
                m_scene->MarkShadowLightsDirty();
            }

            if (dynamic_cast<TerrainComponent *>(component))
            {
                m_scene->UnregisterTerrainComponent(static_cast<TerrainComponent *>(component));
                m_scene->MarkShadowLightsDirty();
            }

            if (dynamic_cast<FoliageComponent *>(component))
            {
                m_scene->UnregisterFoliageComponent(static_cast<FoliageComponent *>(component));
                m_scene->MarkShadowLightsDirty();
            }

            if (dynamic_cast<ParticleSystemComponent *>(component))
            {
                m_scene->UnregisterParticleSystemComponent(static_cast<ParticleSystemComponent *>(component));
            }
            if (auto *decal = dynamic_cast<DecalComponent *>(component))
                m_scene->UnregisterDecalComponent(decal);
            if (auto *canvas = dynamic_cast<CanvasComponent *>(component))
                m_scene->UnregisterCanvasComponent(canvas);
            if (auto *widget = dynamic_cast<RmlWidgetComponent *>(component))
                m_scene->UnregisterRmlWidgetComponent(widget);
        }

        if (m_scene) m_scene->UnregisterRuntimeComponent(component);
        DetachComponent(component);

        const auto it = std::find_if(m_componentStorage.begin(), m_componentStorage.end(),
                                     [component](const auto &ownedComponent)
                                     {
                                         return ownedComponent.get() == component;
                                     });

        if (it == m_componentStorage.end())
        {
            return false;
        }

        m_componentStorage.erase(it);
        return true;
    }

    void Entity::SetSceneRecursive(Scene *scene)
    {
        if (m_scene == scene)
        {
            return;
        }

        if (m_scene)
            m_scene->InvalidateEnvironmentComponents();
        if (scene)
            scene->InvalidateEnvironmentComponents();
        if (m_scene)
        {
            for (auto *lightComponent : GetComponents<LightComponent>())
            {
                if (lightComponent)
                {
                    m_scene->RemoveLight(&lightComponent->GetLight());
                }
            }

            for (auto *meshComponent : GetComponents<MeshComponent>())
            {
                if (meshComponent)
                {
                    m_scene->UnregisterMeshComponent(meshComponent);
                }
            }

            for (auto *terrainComponent : GetComponents<TerrainComponent>())
            {
                if (terrainComponent)
                {
                    m_scene->UnregisterTerrainComponent(terrainComponent);
                }
            }

            for (auto *foliageComponent : GetComponents<FoliageComponent>())
            {
                if (foliageComponent)
                {
                    m_scene->UnregisterFoliageComponent(foliageComponent);
                }
            }

            for (auto *particleSystemComponent : GetComponents<ParticleSystemComponent>())
            {
                if (particleSystemComponent)
                {
                    m_scene->UnregisterParticleSystemComponent(particleSystemComponent);
                }
            }
            for (auto *decal : GetComponents<DecalComponent>())
                m_scene->UnregisterDecalComponent(decal);
            for (auto *canvas : GetComponents<CanvasComponent>())
                m_scene->UnregisterCanvasComponent(canvas);
            for (auto *widget : GetComponents<RmlWidgetComponent>())
                m_scene->UnregisterRmlWidgetComponent(widget);
        }

        if (m_scene)
            for (const auto &component : m_componentStorage) m_scene->UnregisterRuntimeComponent(component.get());
        m_scene = scene;
        if (m_scene)
            for (const auto &component : m_componentStorage) m_scene->RegisterRuntimeComponent(component.get());

        if (m_scene)
        {
            for (auto *lightComponent : GetComponents<LightComponent>())
            {
                if (lightComponent)
                {
                    m_scene->AddLight(&lightComponent->GetLight());
                }
            }

            for (auto *meshComponent : GetComponents<MeshComponent>())
            {
                if (meshComponent)
                {
                    m_scene->RegisterMeshComponent(meshComponent);
                }
            }

            for (auto *terrainComponent : GetComponents<TerrainComponent>())
            {
                if (terrainComponent)
                {
                    m_scene->RegisterTerrainComponent(terrainComponent);
                }
            }

            for (auto *foliageComponent : GetComponents<FoliageComponent>())
            {
                if (foliageComponent)
                {
                    m_scene->RegisterFoliageComponent(foliageComponent);
                }
            }

            for (auto *particleSystemComponent : GetComponents<ParticleSystemComponent>())
            {
                if (particleSystemComponent)
                {
                    m_scene->RegisterParticleSystemComponent(particleSystemComponent);
                }
            }
            for (auto *decal : GetComponents<DecalComponent>())
                m_scene->RegisterDecalComponent(decal);
            for (auto *canvas : GetComponents<CanvasComponent>())
                m_scene->RegisterCanvasComponent(canvas);
            for (auto *widget : GetComponents<RmlWidgetComponent>())
                m_scene->RegisterRmlWidgetComponent(widget);
        }

        for (auto *child : m_children)
        {
            if (child)
            {
                child->SetSceneRecursive(scene);
            }
        }
    }

    bool Entity::IsTransientInHierarchy() const
    {
        for (const auto *entity = this; entity; entity = entity->GetParent())
            if (entity->m_transient)
                return true;
        return false;
    }

    void Entity::Update(float deltaTime)
    {
        const bool timed = m_scene && m_scene->IsDetailedTimingEnabled();
        for (const auto &component : m_componentStorage)
        {
            if (component->IsEnabled() && component->RequiresFrameUpdate())
            {
                const auto start = timed ? std::chrono::high_resolution_clock::now() : std::chrono::high_resolution_clock::time_point{};
                core::CpuScope componentScope(core::CpuTrace::current ? ComponentTraceName(*component) : std::string_view{}, core::CpuCategory::Other, core::CpuTrace::current ? std::string_view(GetName()) : std::string_view{});
                component->Update(deltaTime);
                componentScope.End();
                if (timed)
                {
                    const float elapsedMs = std::chrono::duration<float, std::milli>(
                        std::chrono::high_resolution_clock::now() - start).count();
                    m_scene->RecordComponentTiming(typeid(*component).name(), elapsedMs, *this);
                    if (const auto *script = dynamic_cast<const ScriptComponent *>(component.get()))
                    {
                        m_scene->RecordScriptTiming(script->GetScriptClass(), elapsedMs, *this, false);
                    }
                }
            }
        }

        // Recursively update child entities
        for (auto child : m_children)
        {
            if (child->IsActive())
            {
                child->Update(deltaTime);
            }
        }
    }

    bool Entity::IsDescendantOf(const Entity *entity) const
    {
        for (auto *current = m_parent; current; current = current->m_parent)
        {
            if (current == entity)
            {
                return true;
            }
        }

        return false;
    }

    bool Entity::IsActive() const
    {
        for (const Entity *entity = this; entity; entity = entity->m_parent)
            if (!entity->m_isActive)
                return false;
        return true;
    }

    void Entity::SetPrefabLink(std::string source, EntityID prefabEntityId, bool isRoot)
    {
        m_prefabSource = std::move(source);
        m_prefabEntityId = prefabEntityId;
        m_isPrefabInstanceRoot = isRoot;
    }

    void Entity::ClearPrefabLinkRecursive()
    {
        m_prefabSource.clear();
        m_prefabEntityId = 0;
        m_isPrefabInstanceRoot = false;
        m_prefabFingerprint = 0;
        m_prefabOverrides.clear();

        for (auto *child : m_children)
        {
            if (child)
            {
                child->ClearPrefabLinkRecursive();
            }
        }
    }

    void Entity::AddPrefabOverride(std::string propertyPath)
    {
        if (propertyPath == "Transform.Position") RecordTransformEdit(TransformEditChannel::Position);
        else if (propertyPath == "Transform.Rotation") RecordTransformEdit(TransformEditChannel::Rotation);
        else if (propertyPath == "Transform.Scale") RecordTransformEdit(TransformEditChannel::Scale);
        else if (propertyPath == "Transform.LinearCorrection") RecordTransformEdit(TransformEditChannel::Affine);
        if (m_prefabSource.empty() || propertyPath.empty())
        {
            return;
        }

        if (std::find(m_prefabOverrides.begin(), m_prefabOverrides.end(), propertyPath) == m_prefabOverrides.end())
        {
            m_prefabOverrides.push_back(std::move(propertyPath));
        }
    }

    void Entity::ClearPrefabOverridesRecursive()
    {
        m_prefabOverrides.clear();
        for (auto *child : m_children)
        {
            if (child)
            {
                child->ClearPrefabOverridesRecursive();
            }
        }
    }

    bool Entity::HasTag(const std::string &tag) const
    {
        return std::find(m_tags.begin(), m_tags.end(), tag) != m_tags.end();
    }

    void Entity::AddTag(std::string tag)
    {
        if (tag.empty() || HasTag(tag))
        {
            return;
        }

        m_tags.push_back(std::move(tag));
    }

    bool Entity::RemoveTag(const std::string &tag)
    {
        const auto iterator = std::find(m_tags.begin(), m_tags.end(), tag);
        if (iterator == m_tags.end())
        {
            return false;
        }

        m_tags.erase(iterator);
        return true;
    }

    glm::vec3 Entity::GetWorldPosition() const
    {
        return glm::vec3(GetWorldTransform()[3]);
    }

    glm::vec3 Entity::GetWorldRotation() const
    {
        UpdateWorldDecomposition();
        return m_cachedWorldRotation;
    }

    glm::vec3 Entity::GetWorldScale() const
    {
        UpdateWorldDecomposition();
        return m_cachedWorldScale;
    }

    void Entity::UpdateWorldDecomposition() const
    {
        if (!m_worldDecompositionDirty)
            return;
        const auto decomposed = DecomposeTransform(GetWorldTransform());
        m_cachedWorldRotation = decomposed.rotation;
        m_cachedWorldScale = decomposed.scale;
        m_worldDecompositionDirty = false;
    }

    glm::mat4 Entity::GetWorldTransform() const
    {
        if (!m_worldTransformDirty)
        {
            return m_cachedWorldTransform;
        }

        if (m_parent)
        {
            m_cachedWorldTransform = m_parent->GetWorldTransform() * GetLocalTransform();
        }
        else
        {
            m_cachedWorldTransform = GetLocalTransform();
        }

        m_worldTransformDirty = false;
        return m_cachedWorldTransform;
    }

    glm::mat4 Entity::GetLocalTransform() const
    {
        if (!m_localTransformDirty)
        {
            return m_cachedLocalTransform;
        }

        m_cachedLocalTransform = ComposeLocalTransform(m_transform, m_localTransformCorrection);
        m_localTransformDirty = false;
        return m_cachedLocalTransform;
    }
}
