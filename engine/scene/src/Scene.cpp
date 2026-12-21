#include "PlutoGE/scene/components/AmbientLightVolumeComponent.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/platform/LoadingWork.h"
#include "RuntimeComponentIndex.h"
#include "AnimationPoseBatch.h"
#include "PlutoGE/core/TaskPool.h"
#include <atomic>
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/render/RenderSceneFrontend.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/audio/AudioSystem.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/ShaderGraph.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/SceneStreaming.h"
#include "PlutoGE/scene/UISystem.h"
#include "PlutoGE/scene/water/WaterSystem.h"
#include "PlutoGE/scene/components/ActiveRagdollComponent.h"
#include "PlutoGE/scene/components/RagdollTuningComponent.h"
#include "PlutoGE/scene/RagdollProfile.h"
#include "RagdollJoints.h"
#include "BulletCollisionShapes.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/scene/components/AudioEnvironmentVolumeComponent.h"
#include "PlutoGE/scene/components/CameraRigComponent.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/DecalComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/NavAgentComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/PhysicalSkyComponent.h"
#include "PlutoGE/scene/components/RigidbodyComponent.h"
#include "PlutoGE/scene/components/ScriptComponent.h"
#include "PlutoGE/scene/components/SequencerComponent.h"
#include "PlutoGE/scene/components/SoundEmitterComponent.h"
#include "PlutoGE/scene/components/SoundListenerComponent.h"
#include "PlutoGE/scene/components/SplineComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"
#include "PlutoGE/scene/components/VolumetricCloudComponent.h"
#include "PlutoGE/scene/components/WindComponent.h"
#include "PlutoGE/scene/components/DetailGrassComponent.h"
#include "PlutoGE/scene/components/WeatherComponent.h"
#include "PlutoGE/scene/components/HeightFogComponent.h"
#include "PlutoGE/scene/components/FogVolumeComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/OutlineComponent.h"
#include "PlutoGE/scripting/ScriptLogging.h"

#include <btBulletDynamicsCommon.h>
#include <BulletDynamics/ConstraintSolver/btGeneric6DofSpring2Constraint.h>
#include <BulletCollision/CollisionShapes/btHeightfieldTerrainShape.h>
#include <BulletCollision/CollisionShapes/btBvhTriangleMeshShape.h>
#include <BulletCollision/CollisionShapes/btTriangleMesh.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <sstream>
#include <span>
#include <unordered_set>
#include <utility>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/quaternion.hpp>

namespace PlutoGE::scene
{
    namespace
    {
        bool HasTagInHierarchy(const Entity *entity, const std::string &tag)
        {
            for (auto *current = entity; current; current = current->GetParent())
            {
                if (current->HasTag(tag))
                    return true;
            }
            return false;
        }

        void CollectActiveEntities(Entity *entity, std::vector<Entity *> &entities)
        {
            if (!entity || !entity->IsActive())
            {
                return;
            }

            entities.push_back(entity);
            for (auto *child : entity->GetChildren())
            {
                CollectActiveEntities(child, entities);
            }
        }

        bool EntitySubtreeContainsPhysicsCollider(const Entity *entity)
        {
            if (!entity)
                return false;
            if (const auto *collider = entity->GetComponent<ColliderComponent>();
                collider && collider->IsEnabled())
                return true;
            for (const auto *child : entity->GetChildren())
            {
                if (EntitySubtreeContainsPhysicsCollider(child))
                    return true;
            }
            return false;
        }

        void CollectActiveAudioComponents(Entity *entity,
                                          std::vector<SoundEmitterComponent *> &emitters,
                                          std::vector<SoundListenerComponent *> &listeners,
                                          std::vector<AudioEnvironmentVolumeComponent *> *volumes = nullptr)
        {
            if (!entity || !entity->IsActive())
            {
                return;
            }

            for (auto *emitter : entity->GetComponents<SoundEmitterComponent>())
            {
                if (emitter && emitter->IsEnabled())
                {
                    emitters.push_back(emitter);
                }
            }

            for (auto *listener : entity->GetComponents<SoundListenerComponent>())
            {
                if (listener && listener->IsEnabled())
                {
                    listeners.push_back(listener);
                }
            }

            if (volumes)
                for (auto *volume : entity->GetComponents<AudioEnvironmentVolumeComponent>())
                    if (volume && volume->IsEnabled())
                        volumes->push_back(volume);

            for (auto *child : entity->GetChildren())
            {
                CollectActiveAudioComponents(child, emitters, listeners, volumes);
            }
        }

        SoundListenerComponent *ChoosePrimaryListener(const std::vector<SoundListenerComponent *> &listeners)
        {
            for (auto *listener : listeners)
            {
                if (listener && listener->IsPrimary())
                {
                    return listener;
                }
            }

            return listeners.empty() ? nullptr : listeners.front();
        }

        glm::vec3 SafeNormalize(const glm::vec3 &value, const glm::vec3 &fallback)
        {
            const float lengthSquared = glm::dot(value, value);
            if (!std::isfinite(lengthSquared) || lengthSquared <= 0.000001f)
            {
                return fallback;
            }

            return value / std::sqrt(lengthSquared);
        }

        // A sound playing on a surface (a footstep, a bullet impact) is not
        // blocked by that surface: hits this close to the emitter are ignored.
        constexpr float AudioOcclusionSurfaceTolerance = 0.3f;

        float MeasureAudioOcclusion(const Scene &scene,
                                    const glm::vec3 &listenerPosition,
                                    const glm::vec3 &listenerForward,
                                    const glm::vec3 &listenerUp,
                                    const glm::vec3 &emitterPosition,
                                    EntityID emitterEntityId,
                                    EntityID listenerEntityId,
                                    std::size_t sampleCount)
        {
            const glm::vec3 emitterOffset = emitterPosition - listenerPosition;
            const float distance = glm::length(emitterOffset);
            if (distance <= 0.05f)
            {
                return 0.0f;
            }

            const glm::vec3 direction = emitterOffset / distance;
            const glm::vec3 right = SafeNormalize(glm::cross(listenerForward, listenerUp), glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 up = SafeNormalize(listenerUp, glm::vec3(0.0f, 1.0f, 0.0f));
            const float spread = std::clamp(distance * 0.035f, 0.08f, 0.45f);
            const std::array<glm::vec3, 5> listenerOffsets{
                glm::vec3(0.0f),
                right * spread,
                -right * spread,
                up * spread,
                -up * spread,
            };

            float blockedWeight = 0.0f;
            float totalWeight = 0.0f;
            sampleCount = std::clamp<std::size_t>(sampleCount, 1, listenerOffsets.size());
            for (std::size_t index = 0; index < sampleCount; ++index)
            {
                const float sampleWeight = index == 0 ? 1.5f : 1.0f;
                totalWeight += sampleWeight;

                glm::vec3 sampleOrigin = listenerPosition + listenerOffsets[index];
                float remainingDistance = distance;
                EntityID ignoredEntityId = emitterEntityId;
                bool blocked = false;
                for (int rayStep = 0; rayStep < 16 && remainingDistance > 0.001f; ++rayStep)
                {
                    PhysicsRaycastHit hit;
                    if (!scene.Raycast(sampleOrigin, direction, remainingDistance, hit, ignoredEntityId) || hit.entityId == 0 ||
                        remainingDistance - hit.distance <= AudioOcclusionSurfaceTolerance)
                    {
                        break;
                    }

                    const auto *hitEntity = scene.FindEntityByID(hit.entityId);
                    const auto *hitCollider = hitEntity ? hitEntity->GetComponent<ColliderComponent>() : nullptr;
                    const bool skipsAudio = hit.entityId == listenerEntityId ||
                                            (hitCollider && (!hitCollider->BlocksAudio() || hitCollider->IsTrigger()));
                    if (!skipsAudio)
                    {
                        blocked = true;
                        break;
                    }

                    ignoredEntityId = hit.entityId;
                    const float advance = std::max(hit.distance + 0.01f, 0.01f);
                    sampleOrigin += direction * advance;
                    remainingDistance -= advance;
                }

                if (blocked)
                {
                    blockedWeight += sampleWeight;
                }
            }

            const float blockedRatio = totalWeight > 0.0f ? blockedWeight / totalWeight : 0.0f;
            if (blockedRatio <= 0.0f)
            {
                return 0.0f;
            }

            const float distanceReinforcement = std::clamp(distance / 18.0f, 0.0f, 1.0f) * 0.18f;
            return std::clamp(0.25f + blockedRatio * 0.62f + distanceReinforcement, 0.0f, 1.0f);
        }

        btVector3 ToBullet(const glm::vec3 &value)
        {
            return btVector3(value.x, value.y, value.z);
        }

        glm::vec3 FromBullet(const btVector3 &value)
        {
            return glm::vec3(value.x(), value.y(), value.z());
        }

        bool IsFiniteVec3(const glm::vec3 &value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool BuildRaycastEndpoints(const glm::vec3 &origin,
                                   const glm::vec3 &direction,
                                   float maxDistance,
                                   btVector3 &from,
                                   btVector3 &to)
        {
            constexpr float kMinimumRayLength = 0.0001f;
            if (!IsFiniteVec3(origin) || !IsFiniteVec3(direction) || !std::isfinite(maxDistance) ||
                maxDistance <= kMinimumRayLength)
            {
                return false;
            }

            const float directionLengthSquared = glm::dot(direction, direction);
            if (!std::isfinite(directionLengthSquared) ||
                directionLengthSquared <= kMinimumRayLength * kMinimumRayLength)
            {
                return false;
            }

            const glm::vec3 normalizedDirection = direction / std::sqrt(directionLengthSquared);
            const glm::vec3 end = origin + normalizedDirection * maxDistance;
            if (!IsFiniteVec3(end) || glm::dot(end - origin, end - origin) <= kMinimumRayLength * kMinimumRayLength)
            {
                return false;
            }

            from = ToBullet(origin);
            to = ToBullet(end);
            return (to - from).length2() > kMinimumRayLength * kMinimumRayLength;
        }

        glm::vec3 NormalizeRaycastNormal(const btVector3 &normal)
        {
            const glm::vec3 value = FromBullet(normal);
            const float lengthSquared = glm::dot(value, value);
            return std::isfinite(lengthSquared) && lengthSquared > 0.000001f
                       ? value / std::sqrt(lengthSquared)
                       : glm::vec3(0.0f, 1.0f, 0.0f);
        }

        bool IntersectBoxColliderExactly(const Entity &entity,
                                         const ColliderComponent &collider,
                                         const btCollisionObject &object,
                                         const btVector3 &from,
                                         const btVector3 &to,
                                         btVector3 &hitPoint,
                                         btVector3 &hitNormal)
        {
            if (collider.GetShape() != ColliderShape::Box)
                return false;

            const btTransform inverseTransform = object.getWorldTransform().inverse();
            const btVector3 localFrom = inverseTransform * from;
            const btVector3 localTo = inverseTransform * to;
            const btVector3 direction = localTo - localFrom;
            const glm::vec3 worldScale = entity.GetWorldScale();
            const btVector3 center = ToBullet(collider.GetScaledCenter(worldScale));
            const btVector3 halfExtents = ToBullet(
                glm::max(collider.GetScaledSize(worldScale) * 0.5f, glm::vec3(0.0001f)));
            const btVector3 minimum = center - halfExtents;
            const btVector3 maximum = center + halfExtents;

            btScalar enter = btScalar(0.0f);
            btScalar exit = btScalar(1.0f);
            int enterAxis = -1;
            btScalar enterSign = btScalar(0.0f);
            for (int axis = 0; axis < 3; ++axis)
            {
                if (btFabs(direction[axis]) <= SIMD_EPSILON)
                {
                    if (localFrom[axis] < minimum[axis] || localFrom[axis] > maximum[axis])
                        return false;
                    continue;
                }

                btScalar nearTime = (minimum[axis] - localFrom[axis]) / direction[axis];
                btScalar farTime = (maximum[axis] - localFrom[axis]) / direction[axis];
                btScalar nearSign = btScalar(-1.0f);
                if (nearTime > farTime)
                {
                    std::swap(nearTime, farTime);
                    nearSign = btScalar(1.0f);
                }
                if (nearTime > enter)
                {
                    enter = nearTime;
                    enterAxis = axis;
                    enterSign = nearSign;
                }
                exit = btMin(exit, farTime);
                if (enter > exit)
                    return false;
            }

            if (enterAxis < 0 || enter < btScalar(0.0f) || enter > btScalar(1.0f))
                return false;
            btVector3 localNormal(0.0f, 0.0f, 0.0f);
            localNormal[enterAxis] = enterSign;
            hitPoint.setInterpolate3(from, to, enter);
            hitNormal = object.getWorldTransform().getBasis() * localNormal;
            hitNormal.normalize();
            return true;
        }

        bool IsEntityOrDescendantOf(const Entity *entity, EntityID ancestorId)
        {
            if (!entity || ancestorId == 0)
            {
                return false;
            }

            for (const auto *current = entity; current; current = current->GetParent())
            {
                if (current->GetID() == ancestorId)
                {
                    return true;
                }
            }

            return false;
        }

        // Solid colliders that pass PhysicsQueryOptions (tags, ignored hierarchy).
        bool PassesQueryOptions(const btCollisionObject *object, const PhysicsQueryOptions &options)
        {
            if (!object || !object->hasContactResponse())
                return false;
            const auto *entity = static_cast<const Entity *>(object->getUserPointer());
            if (!entity || IsEntityOrDescendantOf(entity, options.ignoredEntityId))
                return false;
            const auto matchesTag = [entity](const std::string &tag) { return entity->HasTag(tag); };
            if (std::any_of(options.excludeTags.begin(), options.excludeTags.end(), matchesTag))
                return false;
            return options.includeTags.empty() || std::any_of(options.includeTags.begin(), options.includeTags.end(), matchesTag);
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

        btQuaternion ToBulletRotation(const glm::vec3 &eulerDegrees)
        {
            const glm::mat4 rotationMatrix = glm::eulerAngleXYZ(
                glm::radians(eulerDegrees.x),
                glm::radians(eulerDegrees.y),
                glm::radians(eulerDegrees.z));
            const glm::quat rotation = glm::quat_cast(rotationMatrix);
            return btQuaternion(rotation.x, rotation.y, rotation.z, rotation.w);
        }

        btQuaternion ToBulletRotation(const glm::mat4 &transform)
        {
            glm::vec3 basisX(transform[0]);
            glm::vec3 basisY(transform[1]);
            glm::vec3 basisZ(transform[2]);
            if (glm::dot(basisX, basisX) <= 0.0f || glm::dot(basisY, basisY) <= 0.0f || glm::dot(basisZ, basisZ) <= 0.0f)
            {
                return btQuaternion::getIdentity();
            }

            basisX = glm::normalize(basisX);
            basisY = glm::normalize(basisY);
            basisZ = glm::normalize(basisZ);

            btMatrix3x3 rotationBasis;
            rotationBasis.setValue(
                basisX.x, basisY.x, basisZ.x,
                basisX.y, basisY.y, basisZ.y,
                basisX.z, basisY.z, basisZ.z);

            btQuaternion rotation;
            rotationBasis.getRotation(rotation);
            return rotation;
        }

        void ApplyWorldPhysicsTransform(Entity &entity, const btTransform &transform)
        {
            const btQuaternion bulletRotation = transform.getRotation();
            const glm::quat worldRotation(bulletRotation.w(), bulletRotation.x(), bulletRotation.y(), bulletRotation.z());
            glm::mat4 worldTransform = glm::translate(glm::mat4(1.0f), FromBullet(transform.getOrigin())) * glm::mat4_cast(worldRotation);

            if (auto *parent = entity.GetParent())
            {
                worldTransform = glm::inverse(parent->GetWorldTransform()) * worldTransform;
            }

            const auto localTransform = DecomposeTransform(worldTransform);
            entity.SetPosition(localTransform.position);
            entity.SetRotation(localTransform.rotation);
        }

        void SetEntityWorldPosition(Entity &entity, const glm::vec3 &worldPosition)
        {
            glm::vec3 localPosition = worldPosition;
            if (auto *parent = entity.GetParent())
            {
                localPosition = glm::vec3(glm::inverse(parent->GetWorldTransform()) * glm::vec4(worldPosition, 1.0f));
            }

            entity.SetPosition(localPosition);
        }

        using detail::BulletShapeCache;
        using detail::BulletShapeData;
        using detail::SharedBulletShape;

        BulletShapeData CreateSplineSegmentBulletShape(const SplineComponent &spline, const glm::vec3 &worldScale);

        BulletShapeData CreateFoliageCellBulletShape(const FoliageCollisionCell &cell)
        {
            BulletShapeData data;
            auto compound = std::make_unique<btCompoundShape>(true, static_cast<int>(cell.instances.size()));
            data.ownedChildShapes.reserve(cell.instances.size());
            for (const auto &instance : cell.instances)
            {
                const float scaleX = glm::length(glm::vec3(instance.worldTransform[0]));
                const float scaleY = glm::length(glm::vec3(instance.worldTransform[1]));
                const float scaleZ = glm::length(glm::vec3(instance.worldTransform[2]));
                btTransform childTransform;
                childTransform.setIdentity();
                childTransform.setOrigin(ToBullet(glm::vec3(instance.worldTransform * glm::vec4(instance.center, 1.0f))));
                childTransform.setRotation(ToBulletRotation(instance.worldTransform));
                if (instance.box)
                {
                    const glm::vec3 half = glm::max(instance.boxSize * glm::vec3(scaleX, scaleY, scaleZ) * 0.5f, glm::vec3(0.005f));
                    auto box = std::make_unique<btBoxShape>(btVector3(half.x, half.y, half.z));
                    compound->addChildShape(childTransform, box.get());
                    data.ownedChildShapes.push_back(std::move(box));
                    continue;
                }
                const float radius = (std::max)(instance.radius * (std::max)(scaleX, scaleZ), 0.01f);
                const float height = (std::max)(instance.height * scaleY, radius * 2.0f);
                auto capsule = std::make_unique<btCapsuleShape>(radius, height - radius * 2.0f);
                compound->addChildShape(childTransform, capsule.get());
                data.ownedChildShapes.push_back(std::move(capsule));
            }
            data.shape = std::move(compound);
            return data;
        }

        // One foliage collision cell in a Bullet world: a compound of capsules whose child i stands for instanceIds[i].
        struct BulletFoliageCellBody
        {
            FoliageComponent *foliage = nullptr;
            Entity *owner = nullptr;
            FoliageCellCoordinate coordinate;
            std::uint64_t signature = 0;
            std::vector<std::uint64_t> instanceIds;
            std::unique_ptr<btCollisionShape> shape;
            std::vector<std::unique_ptr<btCollisionShape>> childShapes;
            std::unique_ptr<btDefaultMotionState> motionState; // Rigid bodies only.
            // A static btRigidBody in the dynamics world, a plain collision object in the query world.
            std::unique_ptr<btCollisionObject> object;
        };

        enum class FoliageBodyKind
        {
            CollisionObject,
            StaticRigidBody,
        };

        // A world's foliage collision. It is kept apart from entity bodies, so that adding or removing an entity never
        // rebuilds foliage, and a foliage edit (felling one tree) rebuilds only the cells it touched.
        struct BulletFoliageBodies
        {
            struct ComponentState
            {
                std::uint64_t revision = 0;
                glm::mat4 ownerTransform{1.0f};
            };

            FoliageBodyKind kind = FoliageBodyKind::CollisionObject;
            std::vector<BulletFoliageCellBody> cells;
            // What each component looked like when its cells were last synchronized.
            std::unordered_map<const FoliageComponent *, ComponentState> synchronized;
            // Set when components came or went, or something outside them changed: compare every cell next time.
            bool dirty = true;
            std::unordered_map<const btCollisionObject *, std::size_t> cellByObject;

            // The foliage instance behind a hit on `object`'s compound child `childIndex`; 0 for anything else.
            [[nodiscard]] std::uint64_t FindInstance(const btCollisionObject *object, int childIndex) const
            {
                if (!object || childIndex < 0) return 0;
                const auto found = cellByObject.find(object);
                if (found == cellByObject.end()) return 0;
                const auto &ids = cells[found->second].instanceIds;
                return static_cast<std::size_t>(childIndex) < ids.size() ? ids[static_cast<std::size_t>(childIndex)] : 0;
            }

            void RemoveAll(btCollisionWorld &world)
            {
                for (auto &cell : cells)
                    if (cell.object) world.removeCollisionObject(cell.object.get());
                cells.clear();
                synchronized.clear();
                cellByObject.clear();
            }

            // Drops the cells of foliage owned by entities that are about to be freed, before anything can query them.
            void RemoveOwnedBy(btCollisionWorld &world, const std::unordered_set<Entity *> &owners)
            {
                const auto before = cells.size();
                std::erase_if(cells, [&](BulletFoliageCellBody &cell)
                {
                    if (!owners.contains(cell.owner)) return false;
                    if (cell.object) world.removeCollisionObject(cell.object.get());
                    synchronized.erase(cell.foliage);
                    return true;
                });
                if (cells.size() != before) ReindexObjects();
            }

            // Moves every cell, shapes and all, into another world of the same kind; nothing is rebuilt.
            void TransferTo(btCollisionWorld &from, BulletFoliageBodies &target, btCollisionWorld &to)
            {
                for (auto &cell : cells)
                {
                    if (cell.object) from.removeCollisionObject(cell.object.get());
                    target.Add(to, std::move(cell));
                }
                target.synchronized = std::move(synchronized);
                target.dirty = dirty;
                target.ReindexObjects();
                cells.clear();
                synchronized.clear();
                cellByObject.clear();
            }

            void Add(btCollisionWorld &world, BulletFoliageCellBody cell)
            {
                if (cell.object)
                {
                    if (kind == FoliageBodyKind::StaticRigidBody)
                        static_cast<btDiscreteDynamicsWorld &>(world).addRigidBody(static_cast<btRigidBody *>(cell.object.get()));
                    else
                        world.addCollisionObject(cell.object.get());
                }
                cells.push_back(std::move(cell));
            }

            void ReindexObjects()
            {
                cellByObject.clear();
                cellByObject.reserve(cells.size());
                for (std::size_t index = 0; index < cells.size(); ++index)
                    if (cells[index].object) cellByObject.emplace(cells[index].object.get(), index);
            }
        };

        BulletFoliageCellBody CreateFoliageCellBody(FoliageComponent &foliage, Entity &owner, const FoliageCollisionCell &cell,
                                                    FoliageBodyKind kind)
        {
            BulletFoliageCellBody body{
                .foliage = &foliage,
                .owner = &owner,
                .coordinate = cell.coordinate,
                .signature = cell.signature,
            };
            body.instanceIds.reserve(cell.instances.size());
            for (const auto &instance : cell.instances)
                body.instanceIds.push_back(instance.instanceId);
            auto shapeData = CreateFoliageCellBulletShape(cell);
            if (!shapeData.shape || cell.instances.empty())
                return body;
            if (kind == FoliageBodyKind::StaticRigidBody)
            {
                btTransform identity;
                identity.setIdentity();
                body.motionState = std::make_unique<btDefaultMotionState>(identity);
                btRigidBody::btRigidBodyConstructionInfo info(0.0f, body.motionState.get(), shapeData.shape.get());
                body.object = std::make_unique<btRigidBody>(info);
            }
            else
            {
                body.object = std::make_unique<btCollisionObject>();
                body.object->setCollisionShape(shapeData.shape.get());
                body.object->setWorldTransform(btTransform::getIdentity());
            }
            body.object->setUserPointer(&owner);
            body.shape = std::move(shapeData.shape);
            body.childShapes = std::move(shapeData.ownedChildShapes);
            return body;
        }

        struct FoliageCellKeyHash
        {
            std::size_t operator()(const std::pair<const FoliageComponent *, FoliageCellCoordinate> &key) const noexcept
            {
                return std::hash<const void *>{}(key.first) ^ (FoliageCellCoordinateHash{}(key.second) * 1099511628211ull);
            }
        };

        // Brings `bodies` in step with the scene's foliage. A component whose instances and transform have not changed
        // costs one comparison. For the rest, only cells whose contents changed are replaced: felling one tree rebuilds
        // one cell, and the world's other bodies keep their contacts and simulation state.
        void SynchronizeFoliageBodies(BulletFoliageBodies &bodies, btCollisionWorld &world,
                                      const std::vector<FoliageComponent *> &components)
        {
            std::unordered_map<const FoliageComponent *, BulletFoliageBodies::ComponentState> current;
            bool changed = false;
            for (auto *foliage : components)
            {
                auto *owner = foliage ? foliage->GetOwner() : nullptr;
                if (!foliage || !foliage->IsEnabled() || !owner || !owner->IsActive())
                    continue;
                const BulletFoliageBodies::ComponentState state{foliage->GetRevision(), owner->GetWorldTransform()};
                const auto previous = bodies.synchronized.find(foliage);
                changed |= previous == bodies.synchronized.end() || previous->second.revision != state.revision ||
                           previous->second.ownerTransform != state.ownerTransform;
                current.emplace(foliage, state);
            }
            if (!bodies.dirty && !changed && current.size() == bodies.synchronized.size())
                return;

            core::CpuScope scope("Physics foliage cell synchronization", core::CpuCategory::Physics);
            std::unordered_map<std::pair<const FoliageComponent *, FoliageCellCoordinate>, std::size_t, FoliageCellKeyHash> existing;
            existing.reserve(bodies.cells.size());
            for (std::size_t index = 0; index < bodies.cells.size(); ++index)
                existing.emplace(std::pair{static_cast<const FoliageComponent *>(bodies.cells[index].foliage),
                                           bodies.cells[index].coordinate},
                                 index);

            BulletFoliageBodies next;
            next.kind = bodies.kind;
            next.cells.reserve(bodies.cells.size());
            for (auto *foliage : components)
            {
                if (!current.contains(foliage))
                    continue;
                for (const auto &cell : foliage->BuildCollisionCells())
                {
                    if (cell.instances.empty())
                        continue;
                    const auto found = existing.find(std::pair{static_cast<const FoliageComponent *>(foliage), cell.coordinate});
                    if (found != existing.end() && bodies.cells[found->second].object &&
                        bodies.cells[found->second].signature == cell.signature)
                    {
                        // Unchanged: the body stays in the world. Moving the record leaves no object behind to retire.
                        next.cells.push_back(std::move(bodies.cells[found->second]));
                        continue;
                    }
                    next.Add(world, CreateFoliageCellBody(*foliage, *foliage->GetOwner(), cell, bodies.kind));
                }
            }
            for (auto &cell : bodies.cells)
                if (cell.object)
                    world.removeCollisionObject(cell.object.get());
            bodies.cells = std::move(next.cells);
            bodies.synchronized = std::move(current);
            bodies.dirty = false;
            bodies.ReindexObjects();
        }

        struct BulletStepBody
        {
            Entity *entity = nullptr;
            EntityID entityId = 0;
            ColliderComponent *collider = nullptr;
            RigidbodyComponent *rigidbody = nullptr;
            // The collider's geometry, possibly shared with other bodies and the query world.
            SharedBulletShape colliderShape;
            // A rigidbody with an offset centre of mass wraps the collider shape in a compound of its own.
            std::unique_ptr<btCompoundShape> centerOfMassShape;
            std::unique_ptr<btDefaultMotionState> motionState;
            std::unique_ptr<btRigidBody> body;
            uint64_t configurationSignature = 0;
            uint64_t synchronizedTransformRevision = 0;
            uint64_t synchronizedVelocityRevision = 0;
            // The entity's transform revision just after render extrapolation posed it, or 0 when it is not posed.
            // A different revision at restore time means something moved the entity after extrapolation.
            uint64_t renderTransformRevision = 0;
            btVector3 centerOfMassOffset{0.0f, 0.0f, 0.0f};
            bool dynamic = false;
        };

        struct BulletRagdollPart
        {
            std::unique_ptr<btCollisionShape> shape;
            std::unique_ptr<btDefaultMotionState> motionState;
            std::unique_ptr<btRigidBody> body;
            glm::mat4 jointFromBody{1.0f};
            size_t jointIndex = 0;
        };

        struct BulletRagdoll
        {
            AnimationComponent *animation = nullptr;
            MeshComponent *meshComponent = nullptr;
            const render::Skeleton *skeleton = nullptr;
            std::vector<BulletRagdollPart> parts;
            std::vector<int> jointToPart;
            std::vector<std::unique_ptr<btTypedConstraint>> constraints;
            std::vector<size_t> constraintParentParts;
            std::vector<size_t> constraintChildParts;
            uint64_t revision = 0;
            bool loggedPosePublication = false;
            btVector3 initialRootPosition{0.0f, 0.0f, 0.0f};
            uint32_t simulatedStepCount = 0;
            // Humanoids (RagdollProfile): one muscle per constraint, empty for
            // other rigs, which keep the generic joints.
            RagdollProfile profile;
            std::vector<detail::RagdollMuscle> muscles;
            // Seconds since the ragdoll was built; muscle tone follows it.
            float age = 0.0f;
        };

        struct RagdollJointTuning
        {
            float swingLimitDegrees = 42.0f;
            float twistLimitDegrees = 25.0f;
            float limitErrorReduction = 0.35f;
            float angularDamping = 0.65f;
            float angularFrictionForce = 1.5f;
            int solverIterations = 12;
        };

        constexpr RagdollJointTuning kDefaultRagdollJointTuning{};

        // Kinematic bodies are posed, and given their Rigidbody component's velocity, by StepPhysics before every
        // step. Bullet's default saveKinematicState then recomputes that velocity from how far the motion state
        // moved since the last step; with the engine having set both transforms to the same pose, that is always
        // zero, so a moving kinematic body met the solver as if standing still (and a moved one as a teleport).
        class RuntimeDynamicsWorld final : public btDiscreteDynamicsWorld
        {
        public:
            using btDiscreteDynamicsWorld::btDiscreteDynamicsWorld;

        protected:
            void saveKinematicState(btScalar) override
            {
            }
        };

        struct BulletRuntimeWorld
        {
            btDefaultCollisionConfiguration collisionConfiguration;
            btCollisionDispatcher dispatcher{&collisionConfiguration};
            btDbvtBroadphase broadphase;
            btSequentialImpulseConstraintSolver solver;
            RuntimeDynamicsWorld dynamicsWorld{&dispatcher, &broadphase, &solver, &collisionConfiguration};
            std::vector<BulletStepBody> bodies;
            std::vector<BulletRagdoll> ragdolls;
            BulletFoliageBodies foliage{.kind = FoliageBodyKind::StaticRigidBody};

            BulletRuntimeWorld()
            {
                dynamicsWorld.setGravity(btVector3(0.0f, -9.81f, 0.0f));
                auto &solverInfo = dynamicsWorld.getSolverInfo();
                solverInfo.m_numIterations = 20;
                solverInfo.m_splitImpulse = true;
                solverInfo.m_splitImpulsePenetrationThreshold = -0.02f;
            }

            ~BulletRuntimeWorld()
            {
                for (auto &ragdoll : ragdolls)
                {
                    for (auto &constraint : ragdoll.constraints)
                        dynamicsWorld.removeConstraint(constraint.get());
                    for (auto &part : ragdoll.parts)
                        dynamicsWorld.removeRigidBody(part.body.get());
                }
                for (auto &body : bodies)
                {
                    if (body.body)
                    {
                        dynamicsWorld.removeRigidBody(body.body.get());
                    }
                }
                foliage.RemoveAll(dynamicsWorld);
            }
        };

        class AnyPenetratingContact final : public btCollisionWorld::ContactResultCallback
        {
        public:
            btScalar addSingleResult(btManifoldPoint &point,
                                     const btCollisionObjectWrapper *, int, int,
                                     const btCollisionObjectWrapper *, int, int) override
            {
                penetrating = penetrating || point.getDistance() <= 0.001f;
                return 0.0f;
            }

            bool penetrating = false;
        };

        MeshComponent *FindRagdollMesh(Entity *entity, const AnimationComponent *animation)
        {
            if (!entity)
                return nullptr;
            if (entity != animation->GetOwner() && entity->GetComponent<AnimationComponent>())
                return nullptr;
            if (auto *mesh = entity->GetComponent<MeshComponent>();
                mesh && mesh->IsEnabled() && mesh->GetMesh() && mesh->GetMesh()->HasSkeleton() &&
                !mesh->GetFollowParentSkeleton())
                return mesh;
            for (auto *child : entity->GetChildren())
                if (auto *mesh = FindRagdollMesh(child, animation))
                    return mesh;
            return nullptr;
        }

        void LogRagdollDiagnostic(const std::string &message)
        {
            // scripting::DispatchScriptLog(scripting::ScriptLogSeverity::Info, message);
        }

        std::vector<size_t> SelectPhysicalRagdollJoints(const render::Skeleton &skeleton)
        {
            std::vector<uint8_t> selected(skeleton.joints.size(), 0);
            for (const auto &mapping : skeleton.humanoidBoneMappings)
                if (mapping.targetJointIndex >= 0 &&
                    mapping.targetJointIndex < static_cast<int>(selected.size()))
                    selected[static_cast<size_t>(mapping.targetJointIndex)] = 1;
            for (size_t jointIndex = 0; jointIndex < skeleton.joints.size(); ++jointIndex)
                if (render::GuessHumanoidBone(skeleton.joints[jointIndex].name).has_value())
                    selected[jointIndex] = 1;

            std::vector<size_t> result;
            for (size_t jointIndex = 0; jointIndex < selected.size(); ++jointIndex)
                if (selected[jointIndex])
                    result.push_back(jointIndex);

            // Unknown/non-humanoid rigs retain the old complete representation
            // rather than silently producing a broken articulation. Recognized
            // humanoids normally resolve to 15-22 bodies instead of every
            // finger, face, twist, IK, and attachment joint.
            if (result.size() < 6)
            {
                result.resize(skeleton.joints.size());
                std::iota(result.begin(), result.end(), size_t{0});
            }
            return result;
        }

        // A matrix's rotation with any (uniform) scale removed.
        glm::mat3 RotationOf(const glm::mat4 &transform)
        {
            glm::mat3 rotation(transform);
            for (int column = 0; column < 3; ++column)
            {
                const float length = glm::length(rotation[column]);
                rotation[column] = length > 1e-8f ? rotation[column] / length : glm::vec3(0.0f);
            }
            return rotation;
        }

        btTransform ToBulletTransform(const glm::vec3 &origin, const glm::mat3 &rotation)
        {
            btTransform transform;
            transform.setOrigin(ToBullet(origin));
            transform.setBasis(btMatrix3x3(rotation[0][0], rotation[1][0], rotation[2][0],
                                           rotation[0][1], rotation[1][1], rotation[2][1],
                                           rotation[0][2], rotation[1][2], rotation[2][2]));
            return transform;
        }

        // Humanoids get anatomical joints; rigs with too few recognised bones
        // keep the generic ones (SelectPhysicalRagdollJoints keeps every joint).
        constexpr size_t kMinimumHumanoidRagdollBones = 6;
        // Joint damping and muscles settle a humanoid, so its bodies need far
        // less damping of their own than the generic articulation (which
        // would otherwise slow the fall itself).
        constexpr float kHumanoidRagdollBodyAngularDamping = 0.3f;

        AnimationComponent *FindActiveRagdollOwner(Entity *entity)
        {
            for (auto *current = entity; current; current = current->GetParent())
            {
                auto *animation = current->GetComponent<AnimationComponent>();
                if (animation && animation->IsEnabled() && animation->IsRagdollEnabled())
                    return animation;
            }
            return nullptr;
        }

        glm::mat4 FromBulletTransform(const btTransform &transform)
        {
            const auto rotation = transform.getRotation();
            return glm::translate(glm::mat4(1.0f), FromBullet(transform.getOrigin())) *
                   glm::mat4_cast(glm::quat(rotation.w(), rotation.x(), rotation.y(), rotation.z()));
        }

        btTransform EntityToBodyTransform(const Entity &entity, const btVector3 &centerOfMassOffset)
        {
            btTransform transform;
            transform.setIdentity();
            transform.setRotation(ToBulletRotation(entity.GetWorldTransform()));
            transform.setOrigin(ToBullet(entity.GetWorldPosition()) +
                                quatRotate(transform.getRotation(), centerOfMassOffset));
            return transform;
        }

        btTransform BodyToEntityTransform(const btTransform &bodyTransform, const btVector3 &centerOfMassOffset)
        {
            btTransform transform = bodyTransform;
            transform.setOrigin(bodyTransform.getOrigin() -
                                quatRotate(bodyTransform.getRotation(), centerOfMassOffset));
            return transform;
        }

        struct BulletQueryBody
        {
            Entity *entity = nullptr;
            glm::mat4 synchronizedWorldTransform{1.0f};
            // The collider's geometry, possibly shared with other bodies and the simulation world.
            SharedBulletShape shape;
            std::unique_ptr<btCollisionObject> object;
            uint64_t configurationSignature = 0;
        };

        struct BulletQueryWorld
        {
            btDefaultCollisionConfiguration collisionConfiguration;
            btCollisionDispatcher dispatcher{&collisionConfiguration};
            btDbvtBroadphase broadphase;
            btCollisionWorld collisionWorld{&dispatcher, &broadphase, &collisionConfiguration};
            std::vector<BulletQueryBody> bodies;
            BulletFoliageBodies foliage{.kind = FoliageBodyKind::CollisionObject};

            ~BulletQueryWorld()
            {
                RemoveAllEntityBodies();
                foliage.RemoveAll(collisionWorld);
            }

            void RetireBody(BulletQueryBody &body)
            {
                if (body.object)
                    collisionWorld.removeCollisionObject(body.object.get());
                body.object.reset();
            }

            void RemoveAllEntityBodies()
            {
                for (auto &body : bodies)
                    RetireBody(body);
                bodies.clear();
            }

            // Drops the bodies of entities that are about to be freed, so no body ever points at a freed entity.
            void RemoveEntityBodies(const std::unordered_set<Entity *> &entities)
            {
                std::erase_if(bodies, [&](BulletQueryBody &body)
                {
                    if (!entities.contains(body.entity))
                        return false;
                    RetireBody(body);
                    return true;
                });
            }
        };

        uint64_t ComputeRuntimePhysicsBodySignature(const Entity &entity,
                                                    const ColliderComponent &collider,
                                                    const RigidbodyComponent *rigidbody);

        // Brings a world's entity bodies in step with `entities`, keeping their order. A record whose entity is still
        // listed with the same configuration signature stays as it is, with its broadphase proxy and simulation state;
        // every other entity gets a record from `create(entity, signature)`, and leftover records go to `retire` before
        // they are destroyed. Records are matched by entity address and signature, and a retired record's entity is
        // never dereferenced: it may already be freed. Because signatures hash the entity's ID, a new entity at a freed
        // entity's address is not mistaken for it. Returns how many records were created.
        //
        // Body is any record with `entity` and `configurationSignature` members, so each world keeps its own body type
        // and creation rules while sharing how membership changes are applied.
        template <typename Body, typename SignatureOf, typename Create, typename Retire>
        std::size_t ReconcileEntityBodies(std::vector<Body> &bodies, const std::vector<Entity *> &entities,
                                          const char *scopeName, SignatureOf &&signatureOf, Create &&create,
                                          Retire &&retire)
        {
            core::CpuScope signatureScope("Physics body signatures", core::CpuCategory::Physics);
            std::vector<uint64_t> signatures;
            signatures.reserve(entities.size());
            // Hashing is cheap, but touching every collider's entity, components and mesh misses the cache:
            // about 0.25 us per collider, 0.5 ms per pass in a 2000-collider city. Spread it over the workers.
            // Signatures only read, once the lazily cached world-scale decompositions and surface assets are
            // filled serially here.
            auto &pool = core::TaskPool::Shared();
            constexpr std::size_t grain = 256;
            if (entities.size() >= 2 * grain && pool.Concurrency() > 1 && !core::TaskPool::InsideTask())
            {
                for (auto *entity : entities)
                {
                    static_cast<void>(entity->GetWorldScale());
                    if (const auto *collider = entity->GetComponent<ColliderComponent>();
                        collider && !collider->GetSurfaceAssetReference().empty())
                        static_cast<void>(core::Engine::GetInstance().GetAssetManager().LoadSurfaceResponseAsset(
                            collider->GetSurfaceAssetReference()));
                }
                signatures.resize(entities.size());
                pool.RunRanges(entities.size(), grain, [&](std::size_t, std::size_t begin, std::size_t end)
                {
                    for (std::size_t index = begin; index < end; ++index)
                        signatures[index] = signatureOf(*entities[index]);
                });
            }
            else
                for (auto *entity : entities)
                    signatures.push_back(signatureOf(*entity));
            signatureScope.End();

            bool unchanged = bodies.size() == entities.size();
            for (std::size_t index = 0; unchanged && index < entities.size(); ++index)
                unchanged = bodies[index].entity == entities[index] &&
                            bodies[index].configurationSignature == signatures[index];
            if (unchanged)
                return 0;

            core::CpuScope scope(scopeName, core::CpuCategory::Physics);
            std::unordered_map<const Entity *, std::size_t> existing;
            existing.reserve(bodies.size());
            for (std::size_t index = 0; index < bodies.size(); ++index)
                existing.emplace(bodies[index].entity, index);

            std::vector<bool> kept(bodies.size(), false);
            std::vector<Body> next;
            next.reserve(entities.size());
            std::size_t created = 0;
            for (std::size_t index = 0; index < entities.size(); ++index)
            {
                const auto found = existing.find(entities[index]);
                if (found != existing.end() && !kept[found->second] &&
                    bodies[found->second].configurationSignature == signatures[index])
                {
                    kept[found->second] = true;
                    next.push_back(std::move(bodies[found->second]));
                    continue;
                }
                next.push_back(create(*entities[index], signatures[index]));
                ++created;
            }
            for (std::size_t index = 0; index < bodies.size(); ++index)
                if (!kept[index])
                    retire(bodies[index]);
            bodies = std::move(next);
            return created;
        }

        uint64_t QueryBodySignature(const Entity &entity)
        {
            return ComputeRuntimePhysicsBodySignature(entity, *entity.GetComponent<ColliderComponent>(),
                                                      entity.GetComponent<RigidbodyComponent>());
        }

        // Empty shapes retain a membership record so unsupported/temporarily
        // unavailable geometry cannot trigger endless query-world rebuilds.
        BulletQueryBody CreateBulletQueryBody(Entity &entity, uint64_t signature, BulletShapeCache &shapes)
        {
            BulletQueryBody body{
                .entity = &entity,
                .synchronizedWorldTransform = entity.GetWorldTransform(),
                .configurationSignature = signature,
            };
            auto *collider = entity.GetComponent<ColliderComponent>();
            if (!collider || !collider->IsEnabled() || collider->IsTrigger())
                return body;

            body.shape = shapes.Acquire(entity, *collider);
            if (!body.shape)
                return body;

            btTransform transform;
            transform.setIdentity();
            transform.setOrigin(ToBullet(entity.GetWorldPosition()));
            transform.setRotation(ToBulletRotation(entity.GetWorldTransform()));
            body.object = std::make_unique<btCollisionObject>();
            body.object->setCollisionShape(body.shape->Get());
            body.object->setWorldTransform(transform);
            body.object->setUserPointer(&entity);
            return body;
        }

        uint64_t RuntimeStepBodySignature(const Entity &entity)
        {
            const auto *rigidbody = entity.GetComponent<RigidbodyComponent>();
            return ComputeRuntimePhysicsBodySignature(entity, *entity.GetComponent<ColliderComponent>(),
                                                      rigidbody && rigidbody->IsEnabled() ? rigidbody : nullptr);
        }

        // Creates the simulation body for an entity's collider and adds it to `world`. A collider that cannot produce
        // a shape yet still gets a record, without a rigid body, so the world's records stay aligned with the scene's
        // colliders and are not recreated on every step.
        BulletStepBody CreateRuntimeStepBody(Entity &entity, uint64_t signature, btDiscreteDynamicsWorld &world,
                                             BulletShapeCache &shapes)
        {
            auto *collider = entity.GetComponent<ColliderComponent>();
            auto *rigidbody = entity.GetComponent<RigidbodyComponent>();
            const bool rigidbodyEnabled = rigidbody && rigidbody->IsEnabled();
            BulletStepBody stepBody{
                .entity = &entity,
                .entityId = entity.GetID(),
                .collider = collider,
                .rigidbody = rigidbodyEnabled ? rigidbody : nullptr,
                .colliderShape = shapes.Acquire(entity, *collider),
                .configurationSignature = signature,
            };
            if (!stepBody.colliderShape)
                return stepBody;

            const glm::vec3 worldScale = entity.GetWorldScale();
            const bool dynamic = rigidbodyEnabled && !rigidbody->IsKinematic();
            const float mass = dynamic ? rigidbody->GetMass() : 0.0f;
            const glm::vec3 scaledCenterOfMass = rigidbodyEnabled
                                                     ? rigidbody->GetCenterOfMass() * worldScale
                                                     : glm::vec3(0.0f);
            const btVector3 centerOfMassOffset = ToBullet(scaledCenterOfMass);
            btCollisionShape *bodyShape = stepBody.colliderShape->Get();
            if (rigidbodyEnabled && glm::length2(scaledCenterOfMass) > 0.00000001f)
            {
                stepBody.centerOfMassShape = std::make_unique<btCompoundShape>();
                btTransform childTransform;
                childTransform.setIdentity();
                childTransform.setOrigin(-centerOfMassOffset);
                stepBody.centerOfMassShape->addChildShape(childTransform, bodyShape);
                bodyShape = stepBody.centerOfMassShape.get();
            }
            btVector3 localInertia(0.0f, 0.0f, 0.0f);
            if (mass > 0.0f)
            {
                bodyShape->calculateLocalInertia(mass, localInertia);
            }

            const btTransform startTransform = EntityToBodyTransform(entity, centerOfMassOffset);

            auto motionState = std::make_unique<btDefaultMotionState>(startTransform);
            btRigidBody::btRigidBodyConstructionInfo constructionInfo(mass, motionState.get(), bodyShape, localInertia);
            constructionInfo.m_linearDamping = rigidbodyEnabled ? rigidbody->GetLinearDrag() : 0.0f;
            constructionInfo.m_angularDamping = rigidbodyEnabled ? rigidbody->GetAngularDrag() : 0.0f;
            auto body = std::make_unique<btRigidBody>(constructionInfo);
            body->setUserPointer(&entity);
            const bool hasSurface = !collider->GetSurfaceAssetReference().empty();
            const float surfaceFriction = hasSurface ? core::Engine::GetInstance().GetAssetManager().LoadSurfaceResponseAsset(collider->GetSurfaceAssetReference()).friction : 0.5f;
            body->setFriction(surfaceFriction);
            if (rigidbodyEnabled)
            {
                body->setFriction(hasSurface ? surfaceFriction : rigidbody->GetFriction());
                body->setRestitution(rigidbody->GetRestitution());
                body->setLinearVelocity(ToBullet(rigidbody->GetVelocity()));
                body->setAngularVelocity(rigidbody->HasFreezeRotation() ? btVector3(0.0f, 0.0f, 0.0f) : ToBullet(rigidbody->GetAngularVelocity()));
                body->setGravity(rigidbody->UsesGravity() ? world.getGravity() : btVector3(0.0f, 0.0f, 0.0f));
                if (rigidbody->HasFreezeRotation())
                {
                    body->setAngularFactor(btVector3(0.0f, 0.0f, 0.0f));
                }
            }
            else
            {
                // Bullet multiplies the restitution of both contact bodies.
                // Treat an unconfigured static collider as a neutral surface,
                // allowing a dynamic body's restitution to define its bounce.
                body->setRestitution(1.0f);
            }

            if (!dynamic && rigidbodyEnabled && rigidbody->IsKinematic())
            {
                body->setCollisionFlags(body->getCollisionFlags() | btCollisionObject::CF_KINEMATIC_OBJECT);
                body->setActivationState(DISABLE_DEACTIVATION);
            }
            if (dynamic)
            {
                body->setCcdMotionThreshold(0.0001f);
                float sweptRadius = collider->GetCcdSweptSphereRadius(worldScale, rigidbody->GetCenterOfMass());
                // A hull's size lives in its shape, not in the collider's dimensions: sweep a sphere well inside the
                // thinnest side of its bounds (hull bodies are centred on their centre of mass).
                if (collider->GetShape() == ColliderShape::ConvexHull)
                {
                    btTransform identity;
                    identity.setIdentity();
                    btVector3 aabbMin, aabbMax;
                    stepBody.colliderShape->Get()->getAabb(identity, aabbMin, aabbMax);
                    const btVector3 halfExtent = (aabbMax - aabbMin) * 0.5f;
                    sweptRadius = std::max(0.0f, static_cast<float>(halfExtent[halfExtent.minAxis()]) * 0.5f);
                }
                body->setCcdSweptSphereRadius(sweptRadius);
                body->setSleepingThresholds(0.1f, 0.1f);
                // Dynamic bodies must be allowed to sleep. Disabling
                // deactivation globally keeps resting spring-driven bodies awake
                // forever and exposes persistent solver noise.
                body->setActivationState(ACTIVE_TAG);
            }

            world.addRigidBody(body.get());
            stepBody.motionState = std::move(motionState);
            stepBody.body = std::move(body);
            stepBody.synchronizedTransformRevision = entity.GetTransformRevision();
            stepBody.synchronizedVelocityRevision = rigidbodyEnabled ? rigidbody->GetVelocityRevision() : 0;
            stepBody.centerOfMassOffset = centerOfMassOffset;
            stepBody.dynamic = dynamic;
            return stepBody;
        }

        class IgnoringRayResultCallback : public btCollisionWorld::ClosestRayResultCallback
        {
        public:
            IgnoringRayResultCallback(const btVector3 &from, const btVector3 &to, EntityID ignoredEntityId,
                                      bool staticObjectsOnly = false,
                                      const std::vector<std::string> &includeTags = {},
                                      const std::vector<std::string> &excludeTags = {})
                : btCollisionWorld::ClosestRayResultCallback(from, to), m_ignoredEntityId(ignoredEntityId),
                  m_staticObjectsOnly(staticObjectsOnly), m_includeTags(includeTags), m_excludeTags(excludeTags)
            {
            }

            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!btCollisionWorld::ClosestRayResultCallback::needsCollision(proxy))
                {
                    return false;
                }

                const auto *object = proxy ? static_cast<const btCollisionObject *>(proxy->m_clientObject) : nullptr;
                const auto *entity = object ? static_cast<const Entity *>(object->getUserPointer()) : nullptr;
                const auto matchesTag = [entity](const std::string &tag) { return entity && entity->HasTag(tag); };
                if (std::any_of(m_excludeTags.begin(), m_excludeTags.end(), matchesTag) ||
                    (!m_includeTags.empty() && !std::any_of(m_includeTags.begin(), m_includeTags.end(), matchesTag)))
                    return false;
                if (m_staticObjectsOnly)
                {
                    for (auto *ancestor = entity; ancestor; ancestor = ancestor->GetParent())
                    {
                        const auto *body = ancestor->GetComponent<RigidbodyComponent>();
                        if (body && (body->GetMass() > 0.0f || body->IsKinematic()))
                            return false;
                        if (const auto *mesh = ancestor->GetComponent<MeshComponent>(); mesh && !mesh->IsStatic())
                            return false;
                        if (const auto *terrain = ancestor->GetComponent<TerrainComponent>(); terrain && !terrain->IsStatic())
                            return false;
                        if (const auto *foliage = ancestor->GetComponent<FoliageComponent>(); foliage && !foliage->IsStatic())
                            return false;
                    }
                }
                return !IsEntityOrDescendantOf(entity, m_ignoredEntityId);
            }

            btScalar addSingleResult(btCollisionWorld::LocalRayResult &rayResult, bool normalInWorldSpace) override
            {
                if (rayResult.m_hitFraction <= m_closestHitFraction)
                    m_hitChildIndex = rayResult.m_localShapeInfo ? rayResult.m_localShapeInfo->m_triangleIndex : -1;
                return btCollisionWorld::ClosestRayResultCallback::addSingleResult(rayResult, normalInWorldSpace);
            }

            int m_hitChildIndex = -1;

        private:
            EntityID m_ignoredEntityId = 0;
            bool m_staticObjectsOnly = false;
            std::span<const std::string> m_includeTags, m_excludeTags;
        };

        class IgnoringConvexResultCallback final : public btCollisionWorld::ClosestConvexResultCallback
        {
        public:
            IgnoringConvexResultCallback(const btVector3 &from, const btVector3 &to, EntityID ignoredEntityId)
                : btCollisionWorld::ClosestConvexResultCallback(from, to), m_ignoredEntityId(ignoredEntityId)
            {
            }

            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!btCollisionWorld::ClosestConvexResultCallback::needsCollision(proxy))
                {
                    return false;
                }

                const auto *object = proxy ? static_cast<const btCollisionObject *>(proxy->m_clientObject) : nullptr;
                const auto *entity = object ? static_cast<const Entity *>(object->getUserPointer()) : nullptr;
                return !IsEntityOrDescendantOf(entity, m_ignoredEntityId);
            }

        private:
            EntityID m_ignoredEntityId = 0;
        };

        uint64_t MakeCollisionPairKey(EntityID first, EntityID second)
        {
            if (first > second)
            {
                std::swap(first, second);
            }

            return (static_cast<uint64_t>(first) << 32) | static_cast<uint64_t>(second);
        }

        std::pair<EntityID, EntityID> DecodeCollisionPairKey(uint64_t key)
        {
            return {
                static_cast<EntityID>(key >> 32),
                static_cast<EntityID>(key & 0xffffffffu),
            };
        }

        void NotifyCollision(Entity *entity, EntityID otherEntityId, bool entered, const CollisionContact &contact = {})
        {
            if (!entity || !entity->IsActive())
            {
                return;
            }

            for (auto *scriptComponent : entity->GetComponents<ScriptComponent>())
            {
                if (!scriptComponent || !scriptComponent->IsEnabled())
                {
                    continue;
                }

                if (entered)
                {
                    scriptComponent->OnCollisionEnter(otherEntityId, contact);
                }
                else
                {
                    scriptComponent->OnCollisionExit(otherEntityId);
                }
            }
        }

        void NotifyTrigger(Entity *entity, EntityID otherEntityId, bool entered)
        {
            if (!entity || !entity->IsActive())
                return;
            for (auto *scriptComponent : entity->GetComponents<ScriptComponent>())
            {
                if (!scriptComponent || !scriptComponent->IsEnabled())
                    continue;
                if (entered)
                    scriptComponent->OnTriggerEnter(otherEntityId);
                else
                    scriptComponent->OnTriggerExit(otherEntityId);
            }
        }

        void SyncBodyBackToEntity(BulletStepBody &stepBody)
        {
            if (!stepBody.dynamic || !stepBody.entity || !stepBody.rigidbody)
            {
                return;
            }

            const btTransform &transform = stepBody.body->getWorldTransform();
            ApplyWorldPhysicsTransform(*stepBody.entity,
                                       BodyToEntityTransform(transform, stepBody.centerOfMassOffset));
            stepBody.rigidbody->SetVelocity(FromBullet(stepBody.body->getLinearVelocity()));
            stepBody.rigidbody->SetAngularVelocity(FromBullet(stepBody.body->getAngularVelocity()));
            stepBody.synchronizedTransformRevision = stepBody.entity->GetTransformRevision();
            stepBody.synchronizedVelocityRevision = stepBody.rigidbody->GetVelocityRevision();
        }

        template <typename ValueType>
        void HashCombine(std::size_t &seed, const ValueType &value)
        {
            seed ^= std::hash<ValueType>{}(value) + 0x9e3779b9u + (seed << 6u) + (seed >> 2u);
        }

        void HashVec3(std::size_t &seed, const glm::vec3 &value)
        {
            HashCombine(seed, value.x);
            HashCombine(seed, value.y);
            HashCombine(seed, value.z);
        }

        void HashScale(std::size_t &seed, const glm::vec3 &value)
        {
            // World scale is decomposed from a floating-point transform. Pure
            // rotation changes can therefore introduce insignificant noise in
            // the extracted values. Exact hashing treated that noise as a
            // collider reconfiguration and rebuilt the complete Bullet world
            // every frame.
            constexpr double precision = 10000.0;
            HashCombine(seed, std::llround(static_cast<double>(value.x) * precision));
            HashCombine(seed, std::llround(static_cast<double>(value.y) * precision));
            HashCombine(seed, std::llround(static_cast<double>(value.z) * precision));
        }

        BulletShapeData CreateSplineSegmentBulletShape(const SplineComponent &spline, const glm::vec3 &worldScale)
        {
            BulletShapeData shapeData;
            const auto &pathPoints = spline.GetCollisionPathPoints();
            if (pathPoints.size() < 2)
            {
                return shapeData;
            }

            auto compoundShape = std::make_unique<btCompoundShape>();
            const bool closed = spline.IsClosed() && pathPoints.size() > 2;
            const std::size_t segmentCount = closed ? pathPoints.size() : pathPoints.size() - 1;
            const glm::vec3 absScale = glm::abs(worldScale);
            const float horizontalScale = std::max(absScale.x, absScale.z);
            const float halfWidth = std::max(spline.GetWidth() * horizontalScale * 0.5f, 0.0001f);
            const float halfThickness = std::max(spline.GetThickness() * absScale.y * 0.5f, 0.05f);
            const float segmentPadding = halfWidth;

            for (std::size_t segmentIndex = 0; segmentIndex < segmentCount; ++segmentIndex)
            {
                const std::size_t nextIndex = (segmentIndex + 1) % pathPoints.size();
                const glm::vec3 start = pathPoints[segmentIndex] * absScale;
                const glm::vec3 end = pathPoints[nextIndex] * absScale;
                glm::vec3 direction = end - start;
                const float length = glm::length(direction);
                if (length <= 0.0001f)
                {
                    continue;
                }

                direction /= length;
                auto childShape = std::make_unique<btBoxShape>(btVector3(
                    halfWidth,
                    halfThickness,
                    std::max(length * 0.5f + segmentPadding, 0.0001f)));

                const glm::vec3 center = (start + end) * 0.5f - glm::vec3(0.0f, halfThickness, 0.0f);
                const glm::quat rotation = glm::rotation(glm::vec3(0.0f, 0.0f, 1.0f), direction);

                btTransform childTransform;
                childTransform.setIdentity();
                childTransform.setOrigin(ToBullet(center));
                childTransform.setRotation(btQuaternion(rotation.x, rotation.y, rotation.z, rotation.w));
                compoundShape->addChildShape(childTransform, childShape.get());
                shapeData.ownedChildShapes.push_back(std::move(childShape));
            }

            if (shapeData.ownedChildShapes.empty())
            {
                return {};
            }

            shapeData.shape = std::move(compoundShape);
            return shapeData;
        }

        uint64_t ComputeRuntimePhysicsBodySignature(const Entity &entity,
                                                    const ColliderComponent &collider,
                                                    const RigidbodyComponent *rigidbody)
        {
            std::size_t signature = 0;
            HashCombine(signature, entity.GetID());
            HashCombine(signature, static_cast<int>(collider.GetShape()));
            HashCombine(signature, collider.IsEnabled());
            HashCombine(signature, collider.IsTrigger());
            HashVec3(signature, collider.GetCenter());
            HashVec3(signature, collider.GetSize());
            HashCombine(signature, collider.GetRadius());
            HashCombine(signature, collider.GetHeight());
            HashCombine(signature, collider.GetSurfaceAssetReference());
            if (!collider.GetSurfaceAssetReference().empty())
                HashCombine(signature, core::Engine::GetInstance().GetAssetManager().LoadSurfaceResponseAsset(collider.GetSurfaceAssetReference()).friction);
            HashScale(signature, entity.GetWorldScale());

            // Geometry by content revision (what the shape cache keys on), so a collider whose geometry changed in place
            // gets a new body and every other collider keeps its own.
            if (const auto *terrain = entity.GetComponent<TerrainComponent>())
            {
                HashCombine(signature, terrain->GetWidth());
                HashCombine(signature, terrain->GetDepth());
                HashCombine(signature, terrain->GetCellSize());
                HashCombine(signature, terrain->GetHeightsRevision());
                HashCombine(signature, terrain->GetHolesRevision());
            }
            if (const auto *meshComponent = entity.GetComponent<MeshComponent>())
            {
                const auto *mesh = meshComponent->GetMesh();
                HashCombine(signature, reinterpret_cast<std::uintptr_t>(mesh));
                if (mesh)
                {
                    HashCombine(signature, mesh->GetVertexCount());
                    HashCombine(signature, mesh->GetIndexCount());
                    HashCombine(signature, mesh->GetContentRevision());
                }
            }
            if (const auto *spline = entity.GetComponent<SplineComponent>())
            {
                HashCombine(signature, spline->ShouldGenerateCollision());
                HashCombine(signature, spline->GetCollisionSamplesPerSegment());
                const auto *collisionMesh = spline->GetGeneratedCollisionMesh();
                HashCombine(signature, reinterpret_cast<std::uintptr_t>(collisionMesh));
                if (collisionMesh)
                {
                    HashCombine(signature, collisionMesh->GetVertexCount());
                    HashCombine(signature, collisionMesh->GetIndexCount());
                    HashCombine(signature, collisionMesh->GetContentRevision());
                }
                HashCombine(signature, spline->GetCollisionPathPoints().size());
            }

            HashCombine(signature, rigidbody && rigidbody->IsEnabled());
            if (rigidbody && rigidbody->IsEnabled())
            {
                HashCombine(signature, rigidbody->GetMass());
                HashCombine(signature, rigidbody->GetLinearDrag());
                HashCombine(signature, rigidbody->GetAngularDrag());
                HashCombine(signature, rigidbody->GetFriction());
                HashCombine(signature, rigidbody->GetRestitution());
                HashCombine(signature, rigidbody->UsesGravity());
                HashCombine(signature, rigidbody->IsKinematic());
                HashCombine(signature, rigidbody->HasFreezeRotation());
                HashVec3(signature, rigidbody->GetCenterOfMass());
            }

            return static_cast<uint64_t>(signature);
        }
    }

    struct Scene::PhysicsQueryCache
    {
        // Never matches an update sequence, so the next query refreshes first.
        static constexpr uint64_t kStaleSequence = (std::numeric_limits<uint64_t>::max)();

        std::unique_ptr<BulletQueryWorld> world = std::make_unique<BulletQueryWorld>();
        uint64_t refreshSequence = kStaleSequence;
    };

    struct Scene::RuntimePhysicsState
    {
        std::unique_ptr<BulletRuntimeWorld> world;
        bool renderTransformsApplied = false;
    };

    Scene::Scene()
        : m_runtimeComponents(std::make_unique<RuntimeComponentIndex>()),
          m_collisionShapes(std::make_unique<BulletShapeCache>()),
          m_uiSystem(std::make_unique<UISystem>()),
          m_waterSystem(std::make_unique<water::WaterSystem>())
    {
        m_animationPoses = std::make_unique<AnimationPoseBatch>();
    }
    Scene::~Scene() = default;
    void Scene::RegisterRuntimeComponent(Component *component) { m_runtimeComponents->Register(component); }
    void Scene::UnregisterRuntimeComponent(Component *component) { m_runtimeComponents->Unregister(component); }
    void Scene::InvalidateRuntimeHierarchy() { m_runtimeComponents->InvalidateHierarchy(); }

    void Scene::NoteStructureChanged()
    {
        static std::atomic<std::uint64_t> nextRevision{1};
        m_structureRevision = nextRevision.fetch_add(1, std::memory_order_relaxed);
    }

    SceneStreaming &Scene::GetStreaming()
    {
        if (!m_streaming)
            m_streaming = std::make_unique<SceneStreaming>(*this);
        return *m_streaming;
    }
    std::uint64_t Scene::GetSectionOwner(EntityID id) const
    {
        const auto it = m_sectionOwners.find(id);
        return it == m_sectionOwners.end() ? 0 : it->second;
    }
    std::unordered_map<EntityID, EntityID> Scene::AdoptSectionEntities(Scene &source, std::uint64_t section)
    {
        if (&source == this || source.IsRuntimeStarted() || !section)
            throw std::runtime_error("Invalid section activation");
        // Linked generation contexts must move with their complete scene entity maps.
        std::unordered_map<EntityID, EntityID> remap;
        for (const auto &entity : source.m_entityStorage)
        {
            const auto id = Entity::GenerateUniqueID();
            if (!id || FindEntityByID(id) || remap.contains(entity->GetID()))
                throw std::runtime_error("Scene entity IDs exhausted or duplicated");
            remap.emplace(entity->GetID(), id);
        }
        // Remap the complete section before publishing any entities, so references
        // between different roots remain internal to this section instance.
        for (const auto &entity : source.m_entityStorage)
        {
            for (const auto &bucket : entity->GetComponentBuckets())
                for (auto *component : bucket)
                {
                    if (auto *script = dynamic_cast<ScriptComponent *>(component))
                    {
                        for (const auto &[name, value] : script->GetFieldValues())
                            if (const auto *id = std::get_if<std::uint32_t>(&value); id && *id && !remap.contains(*id))
                                throw std::runtime_error("Section script contains an external entity reference");
                        script->RemapEntityReferences(remap);
                    }
                    if (auto *sequence = dynamic_cast<SequencerComponent *>(component))
                    {
                        for (const auto &track : sequence->GetTimeline().tracks)
                            if (!remap.contains(track.entity))
                                throw std::runtime_error("Section timeline contains an external entity reference");
                        sequence->RemapBindings(remap);
                    }
                    std::vector<Property> changed;
                    for (auto property : component->Serialize())
                    {
                        if (property.type != PropertyType::Entity && property.name != "Target Entity")
                            continue;
                        const auto id = static_cast<EntityID>(std::stoul(property.value));
                        if (auto it = remap.find(id); it != remap.end())
                            property.value = std::to_string(it->second);
                        else if (id)
                            throw std::runtime_error("Section contains an external entity reference");
                        changed.push_back(std::move(property));
                    }
                    if (!changed.empty())
                        component->Deserialize(changed);
                }
        }
        std::vector<StaticModelSceneInstance> modelInstances;
        modelInstances.reserve(source.m_staticModelInstances.size());
        for (const auto &[root, instance] : source.m_staticModelInstances)
        {
            auto moved = instance;
            moved.state.rootEntityId = remap.at(root);
            for (auto &node : moved.state.nodeEntities)
                node.sceneEntityId = remap.at(node.sceneEntityId);
            for (auto &binding : moved.state.bindingEntities)
                binding = remap.at(binding);
            modelInstances.push_back(std::move(moved));
        }
        m_staticModelInstances.reserve(m_staticModelInstances.size() + modelInstances.size());
        m_entityStorage.reserve(m_entityStorage.size() + source.m_entityStorage.size());
        m_rootEntities.reserve(m_rootEntities.size() + source.m_rootEntities.size());
        m_entitiesById.reserve(m_entitiesById.size() + source.m_entityStorage.size());
        m_sectionOwners.reserve(m_sectionOwners.size() + source.m_entityStorage.size());
        for (auto &entity : source.m_entityStorage)
        {
            entity->m_id = remap.at(entity->GetID());
            m_entitiesById.emplace(entity->GetID(), entity.get());
            m_sectionOwners.emplace(entity->GetID(), section);
        }
        for (auto *root : source.m_rootEntities)
        {
            root->SetSceneRecursive(this);
            m_rootEntities.push_back(root);
        }
        for (auto &entity : source.m_entityStorage)
            m_entityStorage.push_back(std::move(entity));
        for (auto &instance : modelInstances)
            m_staticModelInstances.emplace(instance.state.rootEntityId, std::move(instance));
        source.m_staticModelInstances.clear();
        source.m_entityStorage.clear();
        source.m_rootEntities.clear();
        source.m_entitiesById.clear();
        InvalidatePhysicsQueryMembership();
        InvalidateSectionNavigation();
        return remap;
    }
    void Scene::InvalidateSectionNavigation()
    {
        m_sectionNavigationDirty = true;
        for (const auto &entity : m_entityStorage)
        {
            for (auto *navigation : entity->GetComponents<NavigationMeshComponent>())
                navigation->InvalidateBake();
            for (auto *agent : entity->GetComponents<NavAgentComponent>())
                agent->InvalidatePath();
        }
    }
    void Scene::UnloadSectionEntities(std::uint64_t section)
    {
        for (auto *root : m_rootEntities)
            if (GetSectionOwner(root->GetID()) == section)
                DestroyEntity(root->GetID());
        InvalidateSectionNavigation();
    }

    UISystem &Scene::GetUISystem()
    {
        return *m_uiSystem;
    }

    const UISystem &Scene::GetUISystem() const
    {
        return *m_uiSystem;
    }

    Scene::PhysicsQueryCache &Scene::GetPhysicsQueryCache() const
    {
        if (!m_physicsQueryCache || m_physicsQueryCache->refreshSequence != m_updateSequence)
            RefreshPhysicsQueryCache();
        return *m_physicsQueryCache;
    }

    void Scene::SynchronizePhysicsQueryTransforms() const
    {
        // Outside an update nothing bounds how stale membership is, so callers there get a full refresh.
        if (!m_updateInProgress || !m_physicsQueryCache || m_physicsQueryCache->refreshSequence != m_updateSequence)
        {
            RefreshPhysicsQueryCache();
            return;
        }
        core::CpuScope scope("Physics query transform synchronization", core::CpuCategory::Physics);
        SynchronizePhysicsQueryBodyTransforms();
    }

    void Scene::RefreshPhysicsQueryCache() const
    {
        core::CpuScope scope("Physics query synchronization", core::CpuCategory::Physics);
        RefreshPhysicsQueryMembership();
        SynchronizePhysicsQueryBodyTransforms();
        m_physicsQueryCache->refreshSequence = m_updateSequence;
    }

    void Scene::RefreshPhysicsQueryMembership() const
    {
        core::CpuScope indexScope("Physics query component index", core::CpuCategory::Physics);
        m_runtimeComponents->Refresh(m_rootEntities);
        indexScope.End();
        core::CpuScope reconcileScope("Physics query body reconcile", core::CpuCategory::Physics);
        std::vector<Entity *> queryEntities;
        queryEntities.reserve(m_runtimeComponents->colliders.size());
        for (auto *collider : m_runtimeComponents->colliders)
            if (RuntimeComponentIndex::Active(collider) && !collider->IsTrigger())
                queryEntities.push_back(collider->GetOwner());

        if (!m_physicsQueryCache)
            m_physicsQueryCache = std::make_unique<PhysicsQueryCache>();
        auto &world = *m_physicsQueryCache->world;
        // Colliders whose geometry changed in place have new signatures (content revisions): only they are recreated.
        m_physicsSyncStats.queryBodiesCreated += ReconcileEntityBodies(
            world.bodies, queryEntities, "Physics query membership update", QueryBodySignature,
            [&](Entity &entity, uint64_t signature)
            {
                auto body = CreateBulletQueryBody(entity, signature, *m_collisionShapes);
                if (body.object)
                    world.collisionWorld.addCollisionObject(body.object.get());
                return body;
            },
            [&](BulletQueryBody &body) { world.RetireBody(body); });
        reconcileScope.End();
        core::CpuScope foliageScope("Physics query foliage check", core::CpuCategory::Physics);
        SynchronizeFoliageBodies(world.foliage, world.collisionWorld, m_foliageComponents);
    }

    void Scene::SynchronizePhysicsQueryBodyTransforms() const
    {
        core::CpuScope scope("Physics query body transforms", core::CpuCategory::Physics);
        if (m_physicsQueryCache->world)
        {
            for (auto &body : m_physicsQueryCache->world->bodies)
            {
                if (!body.entity || !body.object)
                    continue;
                const glm::mat4 worldTransform = body.entity->GetWorldTransform();
                if (body.synchronizedWorldTransform == worldTransform)
                    continue;
                btTransform transform;
                transform.setIdentity();
                transform.setOrigin(ToBullet(body.entity->GetWorldPosition()));
                transform.setRotation(ToBulletRotation(worldTransform));
                body.object->setWorldTransform(transform);
                m_physicsQueryCache->world->collisionWorld.updateSingleAabb(body.object.get());
                body.synchronizedWorldTransform = worldTransform;
            }
        }
    }

    void Scene::InvalidatePhysicsQueryMembership() const
    {
        if (m_physicsQueryCache)
            m_physicsQueryCache->refreshSequence = PhysicsQueryCache::kStaleSequence;
    }

    void Scene::MarkColliderShapesDirty() const
    {
        // Body signatures carry the geometry's content revisions, so the next refresh replaces just the changed bodies.
        InvalidatePhysicsQueryMembership();
    }

    PhysicsSynchronizationStats Scene::GetPhysicsSynchronizationStats() const
    {
        auto stats = m_physicsSyncStats;
        stats.collisionShapesBuilt = m_collisionShapes->GetBuiltShapeCount();
        return stats;
    }

    void Scene::ResetRuntimePhysicsState()
    {
        RestoreRuntimePhysicsTransforms();
        if (m_runtimePhysicsState && m_runtimePhysicsState->world)
            for (auto &ragdoll : m_runtimePhysicsState->world->ragdolls)
                if (ragdoll.animation)
                    ragdoll.animation->ClearRagdollPhysicsPose();
        m_runtimePhysicsState.reset();
        m_activeCollisionPairs.clear();
        m_triggerState.reset();
    }

    void Scene::RestoreRuntimePhysicsTransforms()
    {
        if (!m_runtimePhysicsState || !m_runtimePhysicsState->world ||
            !m_runtimePhysicsState->renderTransformsApplied)
            return;

        for (auto &stepBody : m_runtimePhysicsState->world->bodies)
        {
            const uint64_t renderRevision = std::exchange(stepBody.renderTransformRevision, 0);
            if (!stepBody.dynamic || !stepBody.entity || !stepBody.body || renderRevision == 0)
                continue;
            // Moved since it was posed (a teleport in a late update, or between frames): that pose is the one the
            // body takes at the next step, so leave it, and the transform revision still marks it pending.
            if (stepBody.entity->GetTransformRevision() != renderRevision)
                continue;
            ApplyWorldPhysicsTransform(*stepBody.entity,
                                       BodyToEntityTransform(stepBody.body->getWorldTransform(), stepBody.centerOfMassOffset));
            stepBody.synchronizedTransformRevision = stepBody.entity->GetTransformRevision();
        }
        m_runtimePhysicsState->renderTransformsApplied = false;
    }

    void Scene::ApplyRuntimePhysicsRenderExtrapolation(float remainderTime)
    {
        if (!m_runtimeStarted || remainderTime <= 0.0f ||
            !m_runtimePhysicsState || !m_runtimePhysicsState->world)
            return;

        bool applied = false;
        for (auto &stepBody : m_runtimePhysicsState->world->bodies)
        {
            if (!stepBody.dynamic || !stepBody.entity || !stepBody.body)
                continue;
            // A script moved the entity since the last step (a teleport on a frame without a physics step). Its
            // pose reaches the body at the next step; drawing the body's old pose would undo the teleport.
            if (stepBody.entity->GetTransformRevision() != stepBody.synchronizedTransformRevision)
                continue;

            btTransform renderTransform = stepBody.body->getWorldTransform();
            renderTransform.setOrigin(
                renderTransform.getOrigin() + stepBody.body->getLinearVelocity() * remainderTime);

            const btVector3 angularVelocity = stepBody.body->getAngularVelocity();
            const btScalar angularSpeed = angularVelocity.length();
            if (angularSpeed > SIMD_EPSILON)
            {
                btQuaternion rotation =
                    btQuaternion(angularVelocity / angularSpeed, angularSpeed * remainderTime) *
                    renderTransform.getRotation();
                rotation.normalize();
                renderTransform.setRotation(rotation);
            }

            ApplyWorldPhysicsTransform(*stepBody.entity,
                                       BodyToEntityTransform(renderTransform, stepBody.centerOfMassOffset));
            stepBody.renderTransformRevision = stepBody.entity->GetTransformRevision();
            applied = true;
        }
        m_runtimePhysicsState->renderTransformsApplied = applied;
    }

    void Scene::RebuildRuntimePhysicsState(const std::vector<Entity *> &entities,
                                           const std::vector<Entity *> &activeEntities)
    {
        core::CpuScope scope("Physics simulation world rebuild", core::CpuCategory::Physics);
        struct PreservedRagdollPart
        {
            btTransform transform;
            btVector3 linearVelocity;
            btVector3 angularVelocity;
            glm::mat4 jointFromBody{1.0f};
            int activationState = ACTIVE_TAG;
        };
        std::unordered_map<AnimationComponent *, std::unordered_map<size_t, PreservedRagdollPart>>
            preservedRagdolls;
        std::unordered_map<AnimationComponent *, float> preservedRagdollAges;
        if (m_runtimePhysicsState && m_runtimePhysicsState->world)
        {
            for (auto &ragdoll : m_runtimePhysicsState->world->ragdolls)
            {
                if (ragdoll.animation && ragdoll.revision == ragdoll.animation->GetRagdollRevision())
                {
                    auto &preservedParts = preservedRagdolls[ragdoll.animation];
                    preservedRagdollAges[ragdoll.animation] = ragdoll.age;
                    preservedParts.reserve(ragdoll.parts.size());
                    for (const auto &part : ragdoll.parts)
                    {
                        if (!part.body)
                            continue;
                        preservedParts.emplace(part.jointIndex, PreservedRagdollPart{
                                                                    .transform = part.body->getWorldTransform(),
                                                                    .linearVelocity = part.body->getLinearVelocity(),
                                                                    .angularVelocity = part.body->getAngularVelocity(),
                                                                    .jointFromBody = part.jointFromBody,
                                                                    .activationState = part.body->getActivationState(),
                                                                });
                    }
                }
            }
        }
        if (!m_runtimePhysicsState)
        {
            m_runtimePhysicsState = std::make_unique<RuntimePhysicsState>();
        }

        auto runtimeWorld = std::make_unique<BulletRuntimeWorld>();
        runtimeWorld->bodies.reserve(entities.size());

        for (auto *entity : entities)
        {
            auto *collider = entity ? entity->GetComponent<ColliderComponent>() : nullptr;
            if (!entity || !collider || !collider->IsEnabled() || collider->IsTrigger())
                continue;
            runtimeWorld->bodies.push_back(CreateRuntimeStepBody(*entity, RuntimeStepBodySignature(*entity),
                                                                 runtimeWorld->dynamicsWorld, *m_collisionShapes));
        }
        m_physicsSyncStats.simulationBodiesCreated += runtimeWorld->bodies.size();
        ++m_physicsSyncStats.simulationWorldRebuilds;

        // Foliage cells carry over from the world being replaced, so an entity change never rebuilds them.
        if (m_runtimePhysicsState->world)
        {
            auto &previous = *m_runtimePhysicsState->world;
            previous.foliage.TransferTo(previous.dynamicsWorld, runtimeWorld->foliage, runtimeWorld->dynamicsWorld);
        }
        SynchronizeFoliageBodies(runtimeWorld->foliage, runtimeWorld->dynamicsWorld, m_foliageComponents);

        // Ragdolls share this dynamics world with ordinary scene bodies. Each
        // skeleton joint gets a rigid collision shape and parent/child bodies
        // are connected with angularly limited cone-twist constraints.
        for (auto *entity : activeEntities)
        {
            auto *animation = entity ? entity->GetComponent<AnimationComponent>() : nullptr;
            if (!animation || !animation->IsEnabled() || !animation->IsRagdollEnabled())
                continue;
            auto *meshComponent = FindRagdollMesh(entity, animation);
            auto *mesh = meshComponent ? meshComponent->GetMesh() : nullptr;
            if (!mesh || !mesh->HasSkeleton())
            {
                std::ostringstream message;
                message << "[Ragdoll] construct failed entity=" << entity->GetID()
                        << " name='" << entity->GetName() << "': no descendant skeletal mesh";
                LogRagdollDiagnostic(message.str());
                continue;
            }

            const auto &skeleton = mesh->GetSkeleton();
            if (m_runtimePhysicsState->world)
            {
                auto &previousWorld = *m_runtimePhysicsState->world;
                auto previous = std::find_if(previousWorld.ragdolls.begin(), previousWorld.ragdolls.end(),
                    [&](const BulletRagdoll &ragdoll)
                    {
                        return ragdoll.animation == animation && !ragdoll.parts.empty() &&
                            ragdoll.revision == animation->GetRagdollRevision() &&
                            ragdoll.skeleton == &skeleton && ragdoll.meshComponent == meshComponent;
                    });
                if (previous != previousWorld.ragdolls.end())
                {
                    // Unrelated deaths, spawns and collider changes must not
                    // restart an existing corpse or clear its rendered pose.
                    for (auto &constraint : previous->constraints)
                        previousWorld.dynamicsWorld.removeConstraint(constraint.get());
                    for (auto &part : previous->parts)
                        previousWorld.dynamicsWorld.removeRigidBody(part.body.get());
                    for (auto &part : previous->parts)
                        runtimeWorld->dynamicsWorld.addRigidBody(part.body.get());
                    for (auto &constraint : previous->constraints)
                        runtimeWorld->dynamicsWorld.addConstraint(constraint.get(), true);
                    runtimeWorld->ragdolls.push_back(std::move(*previous));
                    continue;
                }
            }
            animation->ClearRagdollPhysicsPose();
            const auto &skinMatrices = animation->GetJointMatrices(skeleton, mesh->GetAnimationNodes());
            if (skinMatrices.size() != skeleton.joints.size())
            {
                std::ostringstream message;
                message << "[Ragdoll] construct failed entity=" << entity->GetID()
                        << ": initial pose has " << skinMatrices.size() << " matrices for "
                        << skeleton.joints.size() << " joints";
                LogRagdollDiagnostic(message.str());
                continue;
            }

            BulletRagdoll ragdoll;
            ragdoll.animation = animation;
            ragdoll.meshComponent = meshComponent;
            ragdoll.skeleton = &skeleton;
            ragdoll.revision = animation->GetRagdollRevision();
            ragdoll.profile = ResolveRagdollProfile(animation->GetOwner()->GetComponent<RagdollTuningComponent>());
            if (const auto age = preservedRagdollAges.find(animation); age != preservedRagdollAges.end())
                ragdoll.age = age->second;
            const auto physicalJoints = SelectPhysicalRagdollJoints(skeleton);
            ragdoll.parts.reserve(physicalJoints.size());
            ragdoll.jointToPart.assign(skeleton.joints.size(), -1);
            std::vector<uint8_t> physicalJointMask(skeleton.joints.size(), 0);
            for (const size_t physicalJoint : physicalJoints)
                physicalJointMask[physicalJoint] = 1;

            // Humanoid anatomy: each joint's bone, the bind pose (limits are
            // measured from it) and the body's up and forward in that pose.
            const auto bones = ClassifyRagdollJoints(skeleton);
            const bool humanoid = static_cast<size_t>(std::count_if(physicalJoints.begin(), physicalJoints.end(),
                [&](size_t joint) { return bones[joint].has_value(); })) >= kMinimumHumanoidRagdollBones;
            std::vector<glm::mat4> bindGlobals(skeleton.joints.size());
            std::vector<glm::vec3> bindPositions(skeleton.joints.size());
            for (size_t jointIndex = 0; jointIndex < skeleton.joints.size(); ++jointIndex)
            {
                const auto &joint = skeleton.joints[jointIndex];
                bindGlobals[jointIndex] = glm::inverse(joint.inverseRootMatrix) * glm::inverse(joint.inverseBindMatrix);
                bindPositions[jointIndex] = glm::vec3(bindGlobals[jointIndex][3]);
            }
            const RagdollBodyAxes bodyAxes = EstimateRagdollBodyAxes(bones, bindPositions);
            float massFractionTotal = 0.0f;
            for (const size_t jointIndex : physicalJoints)
                massFractionTotal += ragdoll.profile.For(bones[jointIndex]).massFraction;
            std::vector<glm::vec3> partBindDirections;
            partBindDirections.reserve(physicalJoints.size());

            std::vector<glm::mat4> jointWorldTransforms(skeleton.joints.size());
            // Skinning matrices are local to the rendered mesh model, which
            // may live on a transformed descendant and have an authored mesh
            // offset. Using the AnimationComponent owner's transform places
            // the physics articulation in a different space from the pixels.
            const glm::mat4 ownerWorld = meshComponent->GetOwner()->GetWorldTransform() *
                                         meshComponent->GetMeshOffsetTransform();
            for (size_t jointIndex = 0; jointIndex < skeleton.joints.size(); ++jointIndex)
            {
                const auto &joint = skeleton.joints[jointIndex];
                const glm::mat4 jointGlobal = glm::inverse(joint.inverseRootMatrix) * skinMatrices[jointIndex] *
                                              glm::inverse(joint.inverseBindMatrix);
                jointWorldTransforms[jointIndex] = ownerWorld * jointGlobal;
            }
            const auto preservedRagdoll = preservedRagdolls.find(animation);
            if (preservedRagdoll != preservedRagdolls.end())
            {
                for (const auto &[jointIndex, part] : preservedRagdoll->second)
                {
                    if (jointIndex < jointWorldTransforms.size())
                        jointWorldTransforms[jointIndex] =
                            FromBulletTransform(part.transform) * part.jointFromBody;
                }
            }

            for (const size_t jointIndex : physicalJoints)
            {
                const glm::vec3 jointPosition(jointWorldTransforms[jointIndex][3]);
                int childIndex = -1;
                for (const size_t candidate : physicalJoints)
                {
                    int ancestor = skeleton.joints[candidate].parentJointIndex;
                    while (ancestor >= 0 && !physicalJointMask[static_cast<size_t>(ancestor)])
                        ancestor = skeleton.joints[static_cast<size_t>(ancestor)].parentJointIndex;
                    if (ancestor == static_cast<int>(jointIndex))
                    {
                        childIndex = static_cast<int>(candidate);
                        break;
                    }
                }

                glm::vec3 endPosition = jointPosition;
                glm::vec3 bindDirection(0.0f, 1.0f, 0.0f);
                if (childIndex >= 0)
                {
                    endPosition = glm::vec3(jointWorldTransforms[static_cast<size_t>(childIndex)][3]);
                    bindDirection = bindPositions[static_cast<size_t>(childIndex)] - bindPositions[jointIndex];
                }
                else
                {
                    int parent = skeleton.joints[jointIndex].parentJointIndex;
                    while (parent >= 0 && ragdoll.jointToPart[static_cast<size_t>(parent)] < 0)
                        parent = skeleton.joints[static_cast<size_t>(parent)].parentJointIndex;
                    if (parent >= 0)
                    {
                        endPosition += (jointPosition - glm::vec3(jointWorldTransforms[static_cast<size_t>(parent)][3])) * 0.45f;
                        bindDirection = bindPositions[jointIndex] - bindPositions[static_cast<size_t>(parent)];
                    }
                    else
                        endPosition += glm::vec3(0.0f, 0.2f, 0.0f);
                }
                partBindDirections.push_back(bindDirection);

                const auto &boneSettings = ragdoll.profile.For(bones[jointIndex]);
                glm::vec3 direction = endPosition - jointPosition;
                const float length = std::max(glm::length(direction), 0.08f);
                direction = glm::length(direction) > 0.00001f ? glm::normalize(direction) : glm::vec3(0, 1, 0);
                const float radius = humanoid && boneSettings.radius > 0.0f
                                         ? boneSettings.radius
                                         : std::clamp(length * 0.22f, 0.035f, 0.16f);
                auto shape = std::make_unique<btCapsuleShape>(radius, std::max(0.0f, length - 2.0f * radius));

                const glm::quat bodyRotation = glm::rotation(glm::vec3(0, 1, 0), direction);
                const glm::vec3 bodyPosition = jointPosition + direction * (length * 0.5f);
                const glm::mat4 bodyWorld = glm::translate(glm::mat4(1.0f), bodyPosition) * glm::mat4_cast(bodyRotation);
                btTransform bulletTransform;
                bulletTransform.setIdentity();
                bulletTransform.setOrigin(ToBullet(bodyPosition));
                bulletTransform.setRotation(btQuaternion(bodyRotation.x, bodyRotation.y, bodyRotation.z, bodyRotation.w));

                // Humanoids split a real body mass anatomically (neighbouring
                // segments stay within a modest ratio). Other rigs keep masses
                // from bone length: a modest mass ratio is essential for stable
                // articulated constraint solving.
                const float mass = humanoid && massFractionTotal > 0.0f
                                       ? ragdoll.profile.bodyMass * boneSettings.massFraction / massFractionTotal
                                       : std::clamp(length * 3.0f, 0.5f, 3.0f);
                btVector3 inertia;
                shape->calculateLocalInertia(mass, inertia);
                auto motionState = std::make_unique<btDefaultMotionState>(bulletTransform);
                btRigidBody::btRigidBodyConstructionInfo info(mass, motionState.get(), shape.get(), inertia);
                info.m_linearDamping = 0.05f;
                info.m_angularDamping = humanoid ? kHumanoidRagdollBodyAngularDamping : kDefaultRagdollJointTuning.angularDamping;
                auto body = std::make_unique<btRigidBody>(info);
                body->setFriction(0.8f);
                body->setRestitution(0.0f);
                body->setUserPointer(entity);
                body->setCcdMotionThreshold(radius * 0.5f);
                body->setCcdSweptSphereRadius(radius * 0.8f);
                body->setSleepingThresholds(0.08f, 0.12f);
                glm::mat4 jointFromBody = glm::inverse(bodyWorld) * jointWorldTransforms[jointIndex];
                if (preservedRagdoll != preservedRagdolls.end())
                {
                    const auto preservedPart = preservedRagdoll->second.find(jointIndex);
                    if (preservedPart != preservedRagdoll->second.end())
                    {
                        const auto &state = preservedPart->second;
                        body->setWorldTransform(state.transform);
                        motionState->setWorldTransform(state.transform);
                        body->setInterpolationWorldTransform(state.transform);
                        body->setLinearVelocity(state.linearVelocity);
                        body->setAngularVelocity(state.angularVelocity);
                        body->setActivationState(state.activationState);
                        jointFromBody = state.jointFromBody;
                    }
                }
                runtimeWorld->dynamicsWorld.addRigidBody(body.get());
                ragdoll.jointToPart[jointIndex] = static_cast<int>(ragdoll.parts.size());
                ragdoll.parts.push_back(BulletRagdollPart{
                    .shape = std::move(shape),
                    .motionState = std::move(motionState),
                    .body = std::move(body),
                    .jointFromBody = jointFromBody,
                    .jointIndex = jointIndex,
                });
            }

            // Each part's parent part, for the muscles' loads (what lies beyond each joint).
            std::vector<int> parentParts(ragdoll.parts.size(), -1);
            for (size_t partIndex = 0; partIndex < ragdoll.parts.size(); ++partIndex)
            {
                int parentJointIndex = skeleton.joints[ragdoll.parts[partIndex].jointIndex].parentJointIndex;
                while (parentJointIndex >= 0 && ragdoll.jointToPart[static_cast<size_t>(parentJointIndex)] < 0)
                    parentJointIndex = skeleton.joints[static_cast<size_t>(parentJointIndex)].parentJointIndex;
                if (parentJointIndex >= 0)
                    parentParts[partIndex] = ragdoll.jointToPart[static_cast<size_t>(parentJointIndex)];
            }
            const auto descends = [&](size_t partIndex, size_t ancestor)
            {
                for (int current = static_cast<int>(partIndex); current >= 0; current = parentParts[static_cast<size_t>(current)])
                    if (current == static_cast<int>(ancestor))
                        return true;
                return false;
            };
            const bool anatomical = humanoid && ragdoll.profile.anatomicalLimits;

            for (size_t childPartIndex = 0; childPartIndex < ragdoll.parts.size(); ++childPartIndex)
            {
                const size_t jointIndex = ragdoll.parts[childPartIndex].jointIndex;
                if (parentParts[childPartIndex] < 0)
                    continue;
                const size_t parentPartIndex = static_cast<size_t>(parentParts[childPartIndex]);
                const size_t parentJointIndex = ragdoll.parts[parentPartIndex].jointIndex;
                const glm::vec3 pivot(jointWorldTransforms[jointIndex][3]);
                btTransform jointFrame;
                jointFrame.setIdentity();
                jointFrame.setOrigin(ToBullet(pivot));
                jointFrame.setRotation(ToBulletRotation(jointWorldTransforms[jointIndex]));
                btTransform parentJointFrame = jointFrame;
                const auto &boneSettings = ragdoll.profile.For(bones[jointIndex]);
                if (anatomical)
                {
                    // The joint's anatomical frame in bind pose, attached to
                    // each bone: the two coincide (all angles zero) when the
                    // pair is in its bind relation, so limits are anatomical
                    // whatever pose the ragdoll starts from.
                    const glm::mat3 anatomy = RagdollJointBasis(partBindDirections[childPartIndex],
                                                                bodyAxes.Direction(boneSettings.flexDirection));
                    const glm::mat3 inChild = glm::transpose(RotationOf(bindGlobals[jointIndex])) * anatomy;
                    const glm::mat3 inParent = glm::transpose(RotationOf(bindGlobals[parentJointIndex])) * anatomy;
                    jointFrame = ToBulletTransform(pivot, RotationOf(jointWorldTransforms[jointIndex]) * inChild);
                    parentJointFrame = ToBulletTransform(pivot, RotationOf(jointWorldTransforms[parentJointIndex]) * inParent);
                }
                const btTransform parentFrame = ragdoll.parts[parentPartIndex].body->getWorldTransform().inverse() * parentJointFrame;
                const btTransform childFrame = ragdoll.parts[childPartIndex].body->getWorldTransform().inverse() * jointFrame;
                auto constraint = std::make_unique<btGeneric6DofSpring2Constraint>(
                    *ragdoll.parts[parentPartIndex].body,
                    *ragdoll.parts[childPartIndex].body, parentFrame, childFrame, RO_XYZ);
                const auto &tuning = kDefaultRagdollJointTuning;
                constraint->setLinearLowerLimit(btVector3(0, 0, 0));
                constraint->setLinearUpperLimit(btVector3(0, 0, 0));
                if (anatomical)
                {
                    // The muscle's load: everything beyond the joint, held out level.
                    float distalMass = 0.0f, distalInertia = 0.0f;
                    glm::vec3 distalMoment(0.0f);
                    for (size_t partIndex = 0; partIndex < ragdoll.parts.size(); ++partIndex)
                    {
                        if (!descends(partIndex, childPartIndex))
                            continue;
                        const auto *body = ragdoll.parts[partIndex].body.get();
                        const float partMass = body->getInvMass() > 0.0f ? 1.0f / body->getInvMass() : 0.0f;
                        const glm::vec3 offset = FromBullet(body->getCenterOfMassPosition()) - pivot;
                        distalMass += partMass;
                        distalMoment += offset * partMass;
                        distalInertia += partMass * glm::dot(offset, offset);
                    }
                    const float lever = distalMass > 0.0f ? glm::length(distalMoment / distalMass) : 0.0f;
                    constexpr float gravity = 9.81f;
                    ragdoll.muscles.push_back(detail::ConfigureAnatomicalJoint(
                        *constraint, boneSettings, gravity * distalMass * lever, distalInertia));
                    detail::DriveRagdollMuscle(*constraint, ragdoll.muscles.back(), ragdoll.profile,
                                               ragdoll.profile.tone.At(ragdoll.age));
                }
                else
                {
                    const btVector3 angularLimits(
                        glm::radians(tuning.twistLimitDegrees),
                        glm::radians(tuning.swingLimitDegrees),
                        glm::radians(tuning.swingLimitDegrees));
                    constraint->setAngularLowerLimit(-angularLimits);
                    constraint->setAngularUpperLimit(angularLimits);
                    for (int axis = 3; axis < 6; ++axis)
                    {
                        // A zero-velocity motor acts as bounded joint friction. It
                        // dissipates motion but, unlike a positional spring, cannot
                        // add energy by pulling the ragdoll toward a rest pose.
                        constraint->enableMotor(axis, true);
                        constraint->setTargetVelocity(axis, 0.0f);
                        constraint->setMaxMotorForce(axis, tuning.angularFrictionForce);
                        constraint->setBounce(axis, 0.0f);
                        constraint->setParam(BT_CONSTRAINT_STOP_ERP, tuning.limitErrorReduction, axis);
                        constraint->setParam(BT_CONSTRAINT_STOP_CFM, 0.0f, axis);
                    }
                }
                constraint->setOverrideNumSolverIterations(tuning.solverIterations);
                constraint->setDbgDrawSize(0.15f);
                runtimeWorld->dynamicsWorld.addConstraint(constraint.get(), true);
                ragdoll.constraints.push_back(std::move(constraint));
                ragdoll.constraintParentParts.push_back(parentPartIndex);
                ragdoll.constraintChildParts.push_back(childPartIndex);
            }

            // Imported skeletons frequently produce capsules that touch or
            // overlap in their activation pose (hips/spine, clavicles/chest,
            // etc.). Letting those contacts fight the joint solver is the main
            // source of ragdoll jitter. Preserve self-collision for separated
            // limbs, but filter every pair that starts in penetration.
            for (size_t first = 0; first < ragdoll.parts.size(); ++first)
                for (size_t second = first + 1; second < ragdoll.parts.size(); ++second)
                {
                    AnyPenetratingContact contact;
                    runtimeWorld->dynamicsWorld.contactPairTest(
                        ragdoll.parts[first].body.get(), ragdoll.parts[second].body.get(), contact);
                    if (contact.penetrating)
                    {
                        ragdoll.parts[first].body->setIgnoreCollisionCheck(ragdoll.parts[second].body.get(), true);
                        ragdoll.parts[second].body->setIgnoreCollisionCheck(ragdoll.parts[first].body.get(), true);
                    }
                }
            runtimeWorld->ragdolls.push_back(std::move(ragdoll));
            const auto &built = runtimeWorld->ragdolls.back();
            if (!built.parts.empty())
                runtimeWorld->ragdolls.back().initialRootPosition =
                    built.parts.front().body->getCenterOfMassPosition();
            std::ostringstream message;
            message << "[Ragdoll] constructed entity=" << entity->GetID()
                    << " bodies=" << built.parts.size()
                    << " constraints=" << built.constraints.size()
                    << " skeletonJoints=" << skeleton.joints.size();
            LogRagdollDiagnostic(message.str());
        }

        m_runtimePhysicsState->world = std::move(runtimeWorld);
    }

    void Scene::SyncPhysicsQueryTransform(const Entity &entity) const
    {
        if (!m_physicsQueryCache || !m_physicsQueryCache->world)
        {
            return;
        }

        for (auto &body : m_physicsQueryCache->world->bodies)
        {
            if (body.entity != &entity || !body.object)
            {
                continue;
            }

            btTransform transform;
            transform.setIdentity();
            transform.setOrigin(ToBullet(entity.GetWorldPosition()));
            transform.setRotation(ToBulletRotation(entity.GetWorldTransform()));
            body.object->setWorldTransform(transform);
            m_physicsQueryCache->world->collisionWorld.updateSingleAabb(body.object.get());
            return;
        }
    }

    namespace
    {
        template <class Function>
        void VisitCameraRigs(const std::vector<Entity *> &roots, Function function)
        {
            const auto visit = [&](Entity *entity, const auto &self) -> void
            {
                for (auto *rig : entity->GetComponents<CameraRigComponent>())
                    function(*rig);
                for (auto *child : entity->GetChildren())
                    self(child, self);
            };
            for (auto *root : roots)
                visit(root, visit);
        }
    }

    namespace
    {
        void ResetSequencers(const std::vector<Entity *> &roots)
        {
            for (auto *entity : roots)
            {
                for (auto *sequencer : entity->GetComponents<SequencerComponent>())
                    sequencer->ResetRuntime();
                ResetSequencers(entity->GetChildren());
            }
        }
    }

    void Scene::StartRuntime()
    {
        if (m_runtimeStarted)
        {
            return;
        }

        m_waterSystem->Reset(*this);
        ResetSequencers(m_rootEntities);
        VisitCameraRigs(m_rootEntities, [](CameraRigComponent &rig)
                        { rig.ResetRuntime(); });
        ResetRuntimePhysicsState();
        m_pendingRigidbodyForces.clear();
        m_physicsTimeAccumulator = 0.0f;

        // Legacy scenes may contain one entity per skeleton joint. Rendering
        // already consumes AnimationComponent's matrix palette directly; only
        // joints with gameplay children need scene entities at runtime.
        std::vector<MeshComponent *> skinnedMeshes;
        const auto collectSkinnedMeshes = [&](Entity *entity, const auto &self) -> void
        {
            if (!entity)
                return;
            if (auto *mesh = entity->GetComponent<MeshComponent>();
                mesh && mesh->GetMesh() && mesh->GetMesh()->HasSkeleton())
                skinnedMeshes.push_back(mesh);
            const auto children = entity->GetChildren();
            for (auto *child : children)
                self(child, self);
        };
        const auto roots = m_rootEntities;
        for (auto *rootEntity : roots)
            collectSkinnedMeshes(rootEntity, collectSkinnedMeshes);
        for (auto *mesh : skinnedMeshes)
            mesh->CompactSkeletonAttachmentEntities();

        // Refresh component-owned meshes against the runtime physics/query
        // world before agents begin requesting paths.
        const auto bakeNavigationMeshes = [&](Entity *entity, const auto &self) -> void
        {
            if (!entity || !entity->IsActive())
                return;
            if (auto *navigationMesh = entity->GetComponent<NavigationMeshComponent>();
                navigationMesh && navigationMesh->IsEnabled() && navigationMesh->ShouldHaveBake())
            {
                platform::LoadingWork::Checkpoint();
                // At once, whatever the time slice: agents may ask for paths on the first frame.
                navigationMesh->Bake();
            }
            for (auto *child : entity->GetChildren())
                self(child, self);
        };
        std::optional<core::CpuScope> stage(std::in_place, "Navigation bake");
        for (auto *rootEntity : m_rootEntities)
            bakeNavigationMeshes(rootEntity, bakeNavigationMeshes);
        stage.emplace("Script prepare");

        // OnCreate may request additive loads or query the scene generation.
        // Publish the runtime lifetime before invoking gameplay callbacks.
        m_runtimeStarted = true;
        m_runtimeClock = {};
        m_shaderTime = 0.0f;
        render::SetShaderGraphTimeSeconds(0.0f);
        m_runtimeComponents->Refresh(m_rootEntities);
        // Two phases: create and configure every script, then run OnCreate, so a script can look up any other
        // script in the scene from its OnCreate.
        const auto scriptHandles = m_runtimeComponents->SnapshotScripts();
        for (const auto handle : scriptHandles)
        {
            if (auto *scriptComponent = m_runtimeComponents->Resolve(handle))
            {
                platform::LoadingWork::Checkpoint();
                scriptComponent->Prepare();
            }
        }
        stage.emplace("Script start");
        for (const auto handle : scriptHandles)
        {
            auto *scriptComponent = m_runtimeComponents->Resolve(handle);
            if (!scriptComponent)
                continue;
            platform::LoadingWork::Checkpoint();
            scriptComponent->Start();
        }
        stage.emplace("Audio preload");

        auto &engine = core::Engine::GetInstance();
        auto &audioSystem = engine.GetAudioSystem();
        audioSystem.ClearEmitters();
        if (engine.GetConfig().headless)
            return;
        audioSystem.PrewarmVoicePool(audio::AudioSystem::MaximumMixedVoiceCount);

        // Decode and upload scene clips before gameplay begins. Without this,
        // the first shot and hit confirmation can prepare two clips in one frame.
        std::vector<SoundEmitterComponent *> audioEmitters;
        std::vector<SoundListenerComponent *> audioListeners;
        for (auto *rootEntity : m_rootEntities)
            CollectActiveAudioComponents(rootEntity, audioEmitters, audioListeners);
        std::unordered_set<std::string> preloadedClipPaths;
        for (const auto *emitter : audioEmitters)
        {
            if (!emitter || emitter->GetClipReference().empty())
                continue;
            const std::string clipPath = engine.GetAssetManager().ResolveAssetPath(emitter->GetClipReference());
            if (!clipPath.empty() && preloadedClipPaths.insert(clipPath).second)
                (void)audioSystem.PreloadClip(clipPath);
        }
    }

    void Scene::StopRuntime()
    {
        if (!m_runtimeStarted)
        {
            return;
        }

        m_runtimeComponents->Refresh(m_rootEntities);
        for (const auto handle : m_runtimeComponents->SnapshotScripts())
        {
            auto *scriptComponent = m_runtimeComponents->Resolve(handle);
            if (!scriptComponent)
                continue;
            platform::LoadingWork::Checkpoint();
            scriptComponent->Stop();
        }

        m_waterSystem->Reset(*this);
        core::Engine::GetInstance().GetAudioSystem().ClearEmitters();
        m_sceneSounds.clear();

        if (m_streaming)
            m_streaming->Reset();
        FlushPendingDestroyEntities();
        m_runtimeStarted = false;
        m_runtimePaused = false;
        m_runtimeStepPending = false;
        ResetSequencers(m_rootEntities);
        VisitCameraRigs(m_rootEntities, [](CameraRigComponent &rig)
                        { rig.ResetRuntime(); });
        ResetRuntimePhysicsState();
        m_pendingRigidbodyForces.clear();
        m_physicsTimeAccumulator = 0.0f;
    }

    void Scene::SetTimeScale(float timeScale)
    {
        m_timeScale = std::clamp(timeScale, 0.0f, 16.0f);
    }

    void Scene::SetEnvironmentMap(render::Texture *texture, const std::string &filePath)
    {
        m_environmentMapTexture = texture;
        m_environmentMapPath = filePath;
    }

    void Scene::ClearEnvironmentMap()
    {
        m_environmentMapTexture = nullptr;
        m_environmentMapPath.clear();
        m_environmentIntensity = 1.0f;
    }

    void Scene::SetEnvironmentIntensity(float intensity)
    {
        m_environmentIntensity = std::max(intensity, 0.0f);
    }

    std::vector<AmbientLightVolumeComponent *> Scene::GetAmbientLightVolumes() const
    {
        std::vector<AmbientLightVolumeComponent *> volumes;
        const auto visit = [&](auto &&self, Entity *entity) -> void
        {
            if (!entity)
                return;
            if (auto *volume = entity->GetComponent<AmbientLightVolumeComponent>())
                volumes.push_back(volume);
            for (auto *child : entity->GetChildren())
                self(self, child);
        };
        for (auto *root : m_rootEntities)
            visit(visit, root);
        return volumes;
    }
    std::vector<AdaptiveProbeVolumeComponent *> Scene::GetAdaptiveProbeVolumes() const
    {
        std::vector<AdaptiveProbeVolumeComponent *> volumes;
        const auto visit = [&](auto &&self, Entity *entity) -> void
        {
            if (!entity)
                return;
            if (auto *volume = entity->GetComponent<AdaptiveProbeVolumeComponent>())
                volumes.push_back(volume);
            for (auto *child : entity->GetChildren())
                self(self, child);
        };
        for (auto *root : m_rootEntities)
            visit(visit, root);
        return volumes;
    }

    const AdaptiveProbeVolumeComponent *Scene::GetActiveAdaptiveProbeVolume() const
    {
        for (const auto *volume : GetAdaptiveProbeVolumes())
            if (volume->HasUsableBake())
                return volume;
        return nullptr;
    }

    Scene::ActiveAdaptiveProbes Scene::GetActiveAdaptiveProbes() const
    {
        ActiveAdaptiveProbes active;
        if (const auto *placed = GetActiveAdaptiveProbeVolume())
        {
            active.volume = placed->GetBakedVolume();
            active.reflectionOcclusion = placed->GetReflectionOcclusion();
            active.blendDistance = placed->GetBlendDistance();
            return active;
        }
        if (const auto *baked = GetBakedLighting(); baked && baked->HasUsableAutomaticProbes())
        {
            active.volume = baked->GetAutomaticProbeVolume();
            active.reflectionOcclusion = baked->GetReflectionOcclusion();
            // The automatic box has a margin around the geometry: fade over a few metres of it.
            active.blendDistance = 2.0f;
            active.automatic = true;
        }
        return active;
    }

    std::vector<const BakedProbeVolume *> Scene::GetBakedProbeVolumes() const
    {
        // Shaders composite volumes front to back and keep only the first few, so
        // order them most specific first: priority, then smallest volume.
        std::vector<const AmbientLightVolumeComponent *> components;
        for (auto *component : GetAmbientLightVolumes())
            if (component->HasUsableBake())
                components.push_back(component);
        const auto volume = [](const AmbientLightVolumeComponent *component) {
            const auto &size = component->GetBakedVolume().size;
            return size.x * size.y * size.z;
        };
        std::stable_sort(components.begin(), components.end(), [&](const auto *a, const auto *b) {
            return a->GetPriority() != b->GetPriority() ? a->GetPriority() > b->GetPriority() : volume(a) < volume(b);
        });
        std::vector<const BakedProbeVolume *> volumes;
        for (const auto *component : components)
            volumes.push_back(&component->GetBakedVolume());
        return volumes;
    }
    const BakedProbeVolume &Scene::GetBakedProbeVolume() const
    {
        for (auto *component : GetAmbientLightVolumes())
            if (component->HasUsableBake())
                return component->GetBakedVolume();
        static const BakedProbeVolume empty;
        return empty;
    }
    std::uint64_t Scene::GetBakedProbeRevision() const
    {
        std::uint64_t hash = 1469598103934665603ull;
        for (auto *component : GetAmbientLightVolumes())
        {
            if (!component->HasUsableBake())
                continue;
            hash = (hash ^ component->GetRevision()) * 1099511628211ull;
            hash = (hash ^ component->GetOwner()->GetID()) * 1099511628211ull;
        }
        return hash;
    }
    void Scene::SetBakedProbeVolume(BakedProbeVolume volume)
    {
        auto components = GetAmbientLightVolumes();
        auto *component = components.empty() ? nullptr : components.front();
        if (!component)
        {
            auto entity = std::make_unique<Entity>();
            entity->SetName("Ambient Light Volume");
            component = entity->CreateComponent<AmbientLightVolumeComponent>();
            AddEntity(std::move(entity));
        }
        if (volume.IsValid())
        {
            auto *owner = component->GetOwner();
            glm::mat4 transform(volume.gridBasis);
            transform[3] = glm::vec4(volume.GridToWorld(glm::vec3(.5f)), 1);
            if (owner->GetParent())
                transform = glm::inverse(owner->GetParent()->GetWorldTransform()) * transform;
            owner->SetLocalTransformMatrix(transform);
            component->SetSize(volume.size);
        }
        component->SetBakedVolume(std::move(volume));
    }
    void Scene::ClearBakedProbeVolume()
    {
        for (auto *component : GetAmbientLightVolumes())
            component->ClearBake();
    }

    namespace
    {
        IblCaptureVolume SanitizeIblCaptureVolume(IblCaptureVolume captureVolume)
        {
            captureVolume.size = glm::max(captureVolume.size, glm::vec3(0.0001f));
            captureVolume.intensity = std::max(captureVolume.intensity, 0.0f);
            captureVolume.blendDistance = std::max(captureVolume.blendDistance, 0.0f);
            return captureVolume;
        }
    }

    int Scene::AddIblCaptureVolume(IblCaptureVolume captureVolume)
    {
        // Shaders composite captures front to back, so keep the most specific
        // first: priority, then smallest volume. Equal keys keep insertion order.
        const auto volume = [](const IblCaptureVolume &capture) { return capture.size.x * capture.size.y * capture.size.z; };
        captureVolume = SanitizeIblCaptureVolume(std::move(captureVolume));
        const auto position = std::upper_bound(m_iblCaptureVolumes.begin(), m_iblCaptureVolumes.end(), captureVolume,
            [&](const IblCaptureVolume &added, const IblCaptureVolume &existing) {
                return added.priority != existing.priority ? added.priority > existing.priority : volume(added) < volume(existing);
            });
        // When full, a more specific capture displaces the least specific one.
        if (m_iblCaptureVolumes.size() >= static_cast<std::size_t>(kMaxIblCaptureVolumes))
        {
            if (position == m_iblCaptureVolumes.end())
                return -1;
            const auto index = position - m_iblCaptureVolumes.begin();
            m_iblCaptureVolumes.pop_back();
            m_iblCaptureVolumes.insert(m_iblCaptureVolumes.begin() + index, std::move(captureVolume));
            return static_cast<int>(index);
        }
        return static_cast<int>(m_iblCaptureVolumes.insert(position, std::move(captureVolume)) - m_iblCaptureVolumes.begin());
    }

    void Scene::ClearIblCaptureVolumes()
    {
        m_iblCaptureVolumes.clear();
    }

    void Scene::MarkShadowLightsDirty()
    {
        for (auto *light : m_lights)
        {
            if (light && light->castsShadows)
            {
                light->isDirty = true;
            }
        }
    }

    void Scene::RefreshEnvironmentComponents() const
    {
        if (!m_environmentComponentsDirty)
            return;
        m_environmentLights.clear();
        m_physicalSkies.clear();
        m_bakedLighting.clear();
        m_volumetricClouds.clear();
        m_winds.clear();
        m_weathers.clear();
        m_heightFogs.clear();
        m_fogVolumes.clear();
        m_cameras.clear();
        m_outlines.clear();
        m_detailGrass.clear();
        const auto collect = [&](auto &&self, Entity *entity) -> void
        {
            if (!entity)
                return;
            for (auto *light : entity->GetComponents<LightComponent>())
                m_environmentLights.push_back(light);
            for (auto *sky : entity->GetComponents<PhysicalSkyComponent>())
                m_physicalSkies.push_back(sky);
            for (auto *baked : entity->GetComponents<BakedLightingComponent>())
                m_bakedLighting.push_back(baked);
            for (auto *cloud : entity->GetComponents<VolumetricCloudComponent>())
                m_volumetricClouds.push_back(cloud);
            for (auto *wind : entity->GetComponents<WindComponent>())
                m_winds.push_back(wind);
            for (auto *weather : entity->GetComponents<WeatherComponent>())
                m_weathers.push_back(weather);
            for (auto *fog : entity->GetComponents<HeightFogComponent>())
                m_heightFogs.push_back(fog);
            for (auto *volume : entity->GetComponents<FogVolumeComponent>())
                m_fogVolumes.push_back(volume);
            for (auto *camera : entity->GetComponents<CameraComponent>())
                m_cameras.push_back(camera);
            for (auto *outline : entity->GetComponents<OutlineComponent>())
                m_outlines.push_back(outline);
            for (auto *grass : entity->GetComponents<DetailGrassComponent>())
                m_detailGrass.push_back(grass);
            for (auto *child : entity->GetChildren())
                self(self, child);
        };
        for (auto *root : m_rootEntities)
            collect(collect, root);
        m_environmentComponentsDirty = false;
    }

    BakedLightingComponent *Scene::GetBakedLighting() const
    {
        RefreshEnvironmentComponents();
        // A streamed section's own Baked Lighting never replaces the scene's: the scene's bake covers its sections.
        for (auto *baked : m_bakedLighting)
            if (baked->IsEnabled() && baked->GetOwner() && baked->GetOwner()->IsActive() &&
                !GetSectionOwner(baked->GetOwner()->GetID()))
                return baked;
        return nullptr;
    }

    std::vector<BakedLightingComponent *> Scene::GetSceneBakedLightingComponents() const
    {
        RefreshEnvironmentComponents();
        std::vector<BakedLightingComponent *> components;
        for (auto *baked : m_bakedLighting)
            if (baked->GetOwner() && !GetSectionOwner(baked->GetOwner()->GetID()))
                components.push_back(baked);
        return components;
    }

    BakedLightingComponent *Scene::FindBakedLighting() const
    {
        if (auto *inUse = GetBakedLighting())
            return inUse;
        const auto components = GetSceneBakedLightingComponents();
        return components.empty() ? nullptr : components.front();
    }

    BakedLightingComponent &Scene::EnsureBakedLighting()
    {
        if (auto *inUse = GetBakedLighting())
            return *inUse;
        // Switched off (to compare with realtime lighting, say): baking or choosing a setting means using it again.
        // A new object instead would leave two, and switching the old one back on would put its outdated bake in use.
        if (auto *switchedOff = FindBakedLighting())
        {
            switchedOff->SetEnabled(true);
            for (auto *entity = switchedOff->GetOwner(); entity; entity = entity->GetParent())
                if (!entity->IsSelfActive())
                    entity->SetActive(true);
            InvalidateEnvironmentComponents();
            return *switchedOff;
        }
        auto entity = std::make_unique<Entity>();
        entity->SetName("Baked Lighting");
        auto *component = entity->CreateComponent<BakedLightingComponent>();
        AddEntity(std::move(entity));
        return *component;
    }

    const std::vector<PhysicalSkyComponent *> &Scene::GetPhysicalSkyComponents() const
    {
        RefreshEnvironmentComponents();
        return m_physicalSkies;
    }

    const std::vector<VolumetricCloudComponent *> &Scene::GetVolumetricCloudComponents() const
    {
        RefreshEnvironmentComponents();
        return m_volumetricClouds;
    }

    const std::vector<WindComponent *> &Scene::GetWindComponents() const
    {
        RefreshEnvironmentComponents();
        return m_winds;
    }

    const std::vector<WeatherComponent *> &Scene::GetWeatherComponents() const
    {
        RefreshEnvironmentComponents();
        return m_weathers;
    }

    const std::vector<HeightFogComponent *> &Scene::GetHeightFogComponents() const
    {
        RefreshEnvironmentComponents();
        return m_heightFogs;
    }

    const std::vector<FogVolumeComponent *> &Scene::GetFogVolumeComponents() const
    {
        RefreshEnvironmentComponents();
        return m_fogVolumes;
    }

    const std::vector<CameraComponent *> &Scene::GetCameraComponents() const
    {
        RefreshEnvironmentComponents();
        return m_cameras;
    }

    const std::vector<OutlineComponent *> &Scene::GetOutlineComponents() const
    {
        RefreshEnvironmentComponents();
        return m_outlines;
    }

    const std::vector<DetailGrassComponent *> &Scene::GetDetailGrassComponents() const
    {
        RefreshEnvironmentComponents();
        return m_detailGrass;
    }

    std::vector<Light *> Scene::GetLights() const
    {
        return GetLights([](const Entity &)
                         { return true; });
    }

    std::vector<Light *> Scene::GetLights(const std::function<bool(const Entity &)> &include) const
    {
        RefreshEnvironmentComponents();
        std::vector<Light *> lights;
        lights.reserve(m_environmentLights.size());
        for (auto *component : m_environmentLights)
            if (component->IsEnabled() && component->GetOwner() && component->GetOwner()->IsActiveInHierarchy() &&
                include(*component->GetOwner()))
                lights.push_back(&component->GetLight());
        // Appended last so the first authored directional light still wins.
        if (m_previewLight)
            lights.push_back(m_previewLight.get());
        return lights;
    }

    void Scene::SetPreviewLightingEnabled(bool enabled)
    {
        if (!enabled)
        {
            m_previewLight.reset();
            return;
        }
        if (m_previewLight)
            return;

        m_previewLight = std::make_unique<Light>();
        m_previewLight->type = LightType::Directional;
        m_previewLight->intensity = 3.0f;
        m_previewLight->direction = glm::normalize(glm::vec3(-0.45f, -0.85f, -0.25f));
    }

    Entity *Scene::AddEntity(std::unique_ptr<Entity> entity, Entity *parent)
    {
        if (!entity)
        {
            return nullptr;
        }

        // Non-physical entities (decals, UI, audio helpers) do not change the
        // query world. In particular, invalidating here after a hit raycast
        // forced audio occlusion to rebuild the entire collision world.
        if (EntitySubtreeContainsPhysicsCollider(entity.get()) && m_physicsQueryCache)
            m_physicsQueryCache->refreshSequence = std::numeric_limits<uint64_t>::max();

        auto *entityPtr = entity.get();
        NoteStructureChanged();
        m_entityStorage.push_back(std::move(entity));
        m_entitiesById[entityPtr->GetID()] = entityPtr;

        if (parent)
        {
            if (const auto section = GetSectionOwner(parent->GetID()))
                m_sectionOwners[entityPtr->GetID()] = section;
            parent->AddChild(entityPtr);
        }
        else
        {
            m_rootEntities.push_back(entityPtr);
            entityPtr->SetSceneRecursive(this);
        }

        return entityPtr;
    }

    void Scene::CollectEntitySubtree(Entity *entity, std::vector<Entity *> &entities) const
    {
        if (!entity)
        {
            return;
        }

        entities.push_back(entity);
        for (auto *child : entity->GetChildren())
        {
            CollectEntitySubtree(child, entities);
        }
    }

    void Scene::RemoveEntity(Entity *entity)
    {
        InvalidateEnvironmentComponents();
        if (!entity)
        {
            return;
        }
        NoteStructureChanged();

        if (EntitySubtreeContainsPhysicsCollider(entity))
            InvalidatePhysicsQueryMembership();

        // Check if the entity is a root entity
        auto it = std::find(m_rootEntities.begin(), m_rootEntities.end(), entity);
        if (it != m_rootEntities.end())
        {
            entity->SetSceneRecursive(nullptr);
            m_rootEntities.erase(it);
        }
        else
        {
            // If not a root entity, we need to search through the hierarchy to find and remove it
            for (auto rootEntity : m_rootEntities)
            {
                if (RemoveEntityRecursive(rootEntity, entity))
                {
                    break;
                }
            }
        }

        std::vector<Entity *> subtree;
        CollectEntitySubtree(entity, subtree);
        const std::unordered_set<Entity *> entitySet(subtree.begin(), subtree.end());
        // Remove references before freeing the subtree, while leaving surviving
        // corpses in their current simulation state. Resetting the whole world
        // here restarts every other ragdoll when a corpse is cleaned up.
        RestoreRuntimePhysicsTransforms();
        if (m_runtimePhysicsState && m_runtimePhysicsState->world)
        {
            auto &world = *m_runtimePhysicsState->world;
            std::erase_if(world.ragdolls, [&](BulletRagdoll &ragdoll)
            {
                if (!entitySet.contains(ragdoll.animation->GetOwner()) &&
                    !entitySet.contains(ragdoll.meshComponent->GetOwner()))
                    return false;
                for (auto &constraint : ragdoll.constraints)
                    world.dynamicsWorld.removeConstraint(constraint.get());
                for (auto &part : ragdoll.parts)
                    world.dynamicsWorld.removeRigidBody(part.body.get());
                ragdoll.animation->ClearRagdollPhysicsPose();
                return true;
            });
            std::erase_if(world.bodies, [&](BulletStepBody &body)
            {
                if (!entitySet.contains(body.entity))
                    return false;
                if (body.body)
                    world.dynamicsWorld.removeRigidBody(body.body.get());
                return true;
            });
            world.foliage.RemoveOwnedBy(world.dynamicsWorld, entitySet);
        }
        if (m_physicsQueryCache)
        {
            // Bullet query objects store pointers to collider entities: drop them before the entities are freed.
            auto &queryWorld = *m_physicsQueryCache->world;
            queryWorld.RemoveEntityBodies(entitySet);
            queryWorld.foliage.RemoveOwnedBy(queryWorld.collisionWorld, entitySet);
        }
        std::vector<EntityID> removedInstanceRoots;
        for (const auto *removed : subtree)
            if (m_staticModelInstances.contains(removed->GetID()))
                removedInstanceRoots.push_back(removed->GetID());
        for (const auto *subtreeEntity : subtree)
        {
            m_sectionOwners.erase(subtreeEntity->GetID());
            m_entitiesById.erase(subtreeEntity->GetID());
        }

        m_entityStorage.erase(
            std::remove_if(
                m_entityStorage.begin(),
                m_entityStorage.end(),
                [&entitySet](const std::unique_ptr<Entity> &ownedEntity)
                {
                    return entitySet.contains(ownedEntity.get());
                }),
            m_entityStorage.end());

        for (const auto id : removedInstanceRoots)
            m_staticModelInstances.erase(id);
    }

    uint64_t Scene::PlayOneShotSound(const SoundPlayback &playback)
    {
        auto &engine = core::Engine::GetInstance();
        if (!m_runtimeStarted || playback.clipReference.empty() || engine.GetConfig().headless)
            return 0;
        std::string clipPath = engine.GetAssetManager().ResolveAssetPath(playback.clipReference);
        if (clipPath.empty())
            return 0;
        // The top bit keeps these keys apart from SoundEmitterComponent's hashed keys.
        const uint64_t key = (uint64_t{1} << 63) | m_nextSceneSoundSerial++;
        SoundPlayback clamped = playback;
        clamped.volume = std::max(playback.volume, 0.0f);
        clamped.pitch = std::clamp(playback.pitch, 0.25f, 4.0f);
        clamped.minDistance = std::max(playback.minDistance, 0.01f);
        clamped.maxDistance = std::max(playback.maxDistance, clamped.minDistance);
        m_sceneSounds.push_back(SceneSound{.key = key, .clipPath = std::move(clipPath), .playback = std::move(clamped)});
        return key;
    }

    void Scene::StopOneShotSound(uint64_t handle)
    {
        std::erase_if(m_sceneSounds, [handle](const SceneSound &sound) { return sound.key == handle; });
    }

    bool Scene::UpdateSoundPlayback(uint64_t handle, const glm::vec3 &position, float volume)
    {
        for (auto &sound : m_sceneSounds)
            if (sound.key == handle)
            {
                sound.playback.position = position;
                sound.playback.volume = std::isfinite(volume) ? std::max(volume, 0.0f) : sound.playback.volume;
                return true;
            }
        return false;
    }

    bool Scene::IsEntityAlive(EntityID entityId) const
    {
        const auto *entity = entityId != 0 ? FindEntityByID(entityId) : nullptr;
        for (const auto *current = entity; current; current = current->GetParent())
            if (m_pendingDestroyEntityIds.contains(current->GetID()))
                return false;
        return entity != nullptr;
    }

    bool Scene::DestroyEntity(EntityID entityId)
    {
        if (entityId == 0 || m_pendingDestroyEntityIds.contains(entityId))
        {
            return false;
        }

        auto *entity = FindEntityByID(entityId);
        if (!entity)
        {
            return false;
        }

        const bool affectsPhysics = EntitySubtreeContainsPhysicsCollider(entity);
        entity->SetActive(false);
        // Deactivated colliders leave the query world on the next query. Their storage stays valid until the deferred
        // RemoveEntity, which drops their bodies before freeing them.
        if (affectsPhysics)
            InvalidatePhysicsQueryMembership();
        m_pendingDestroyEntityIds.insert(entityId);
        m_pendingDestroyEntities.push_back(entityId);
        return true;
    }

    bool Scene::HasNativeRuntimeUI() const
    {
        return std::any_of(m_canvasComponents.begin(), m_canvasComponents.end(), [](const auto *canvas)
                           {
            // RmlUi canvases, including text-source ones, are drawn by the RmlUi runtime.
            return canvas && canvas->IsEnabled() && canvas->GetOwner() && canvas->GetOwner()->IsActive() &&
                   canvas->GetBackend() == UIRenderBackend::Native; });
    }

    bool Scene::HasRmlRuntimeUI() const
    {
        const bool hasRmlCanvas = std::any_of(m_canvasComponents.begin(), m_canvasComponents.end(), [](const auto *canvas)
                                              { return canvas && canvas->IsEnabled() && canvas->GetBackend() == UIRenderBackend::RmlUi &&
                                                       canvas->GetOwner() && canvas->GetOwner()->IsActive(); });
        if (hasRmlCanvas)
            return true;

        return std::any_of(m_rmlWidgetComponents.begin(), m_rmlWidgetComponents.end(), [](const auto *widget)
                           {
            const auto *entity = widget ? widget->GetOwner() : nullptr;
            return entity && entity->IsActive() && widget->IsEnabled() && !widget->GetSource().empty(); });
    }

    std::size_t Scene::RefreshFoliageTypeAsset(const std::string &assetReference)
    {
        std::size_t refreshed = 0;
        for (auto *foliage : m_foliageComponents)
            if (foliage) refreshed += foliage->ReloadTypeAssets(assetReference);
        return refreshed;
    }

    std::size_t Scene::PreviewFoliageTypeAsset(const std::string &assetReference, const FoliageTypeAsset &asset)
    {
        std::size_t previewed = 0;
        for (auto *foliage : m_foliageComponents)
            if (foliage) previewed += foliage->PreviewTypeAsset(assetReference, asset);
        return previewed;
    }

    std::size_t Scene::RefreshMaterialAsset(const std::string &materialAssetReference, render::Material *material)
    {
        std::size_t refreshedCount = 0;
        for (auto *meshComponent : m_meshComponents)
        {
            if (meshComponent && meshComponent->RefreshMaterialAsset(materialAssetReference, material))
            {
                ++refreshedCount;
            }
        }
        for (auto *foliage : m_foliageComponents)
            if (foliage) refreshedCount += foliage->RefreshMaterialAsset(material);
        return refreshedCount;
    }

    std::size_t Scene::RemapMaterialAsset(const std::string &oldMaterialAssetReference,
                                          const std::string &newMaterialAssetReference,
                                          render::Material *material)
    {
        std::size_t remappedCount = 0;
        for (auto *meshComponent : m_meshComponents)
        {
            if (meshComponent && meshComponent->RemapMaterialAsset(oldMaterialAssetReference, newMaterialAssetReference, material))
                ++remappedCount;
        }
        // Foliage takes its materials from its model's bindings, which the remap has already changed.
        for (auto *foliage : m_foliageComponents)
            if (foliage) remappedCount += foliage->RefreshMaterialAsset(material);
        return remappedCount;
    }

    void Scene::FlushPendingDestroyEntities()
    {
        if (m_pendingDestroyEntities.empty())
        {
            return;
        }

        auto pendingDestroyEntities = std::move(m_pendingDestroyEntities);
        m_pendingDestroyEntities.clear();
        m_pendingDestroyEntityIds.clear();

        for (const auto entityId : pendingDestroyEntities)
        {
            if (auto *entity = FindEntityByID(entityId))
            {
                RemoveEntity(entity);
            }
        }
    }

    bool Scene::RemoveEntityRecursive(Entity *current, Entity *target)
    {
        auto &children = current->m_children;
        auto it = std::find(children.begin(), children.end(), target);
        if (it != children.end())
        {
            target->SetSceneRecursive(nullptr);
            children.erase(it);
            return true; // Entity found and removed
        }

        // Recursively search in children
        for (auto child : children)
        {
            if (RemoveEntityRecursive(child, target))
            {
                return true; // Entity found and removed in subtree
            }
        }

        return false; // Entity not found in this branch
    }

    void Scene::Update(float deltaTime)
    {
        // Sets a flag for a scope, clearing it however the scope ends.
        struct ScopedFlag
        {
            bool &flag;
            explicit ScopedFlag(bool &value) : flag(value) { flag = true; }
            ~ScopedFlag() { flag = false; }
        };
        const ScopedFlag updateInProgress(m_updateInProgress);
        if (m_streaming)
            m_streaming->Pump();
        if (m_runtimeStarted && m_runtimePaused)
        {
            if (!std::exchange(m_runtimeStepPending, false))
            {
                // Paused: present the frozen state without advancing anything.
                m_updateTimingStats = {};
                if (!core::Engine::GetInstance().GetConfig().headless)
                    SubmitRenderCommands();
                return;
            }
            deltaTime = kRuntimeStepSeconds;
        }
        using Clock = std::chrono::high_resolution_clock;
        core::CpuScope preparationScope("Scene.Preparation");
        const auto updateStart = Clock::now();
        m_updateTimingStats.componentTimings.clear();
        m_updateTimingStats.animationTimings.clear();
        m_updateTimingStats.scriptUpdateTimings.clear();
        m_updateTimingStats.scriptLateUpdateTimings.clear();
        const float simulationDeltaTime = m_runtimeStarted
                                              ? std::max(deltaTime, 0.0f) * m_timeScale
                                              : deltaTime;
        if (m_runtimeStarted)
        {
            m_runtimeClock.unscaledDeltaTime = std::max(deltaTime, 0.0f);
            m_runtimeClock.deltaTime = std::max(simulationDeltaTime, 0.0f);
            m_runtimeClock.unscaledTime += m_runtimeClock.unscaledDeltaTime;
            m_runtimeClock.time += m_runtimeClock.deltaTime;
            ++m_runtimeClock.frameCount;
        }
        m_shaderTime += std::max(simulationDeltaTime, 0.0f);
        render::SetShaderGraphTimeSeconds(m_shaderTime);
        RestoreRuntimePhysicsTransforms();
        ++m_updateSequence;
        if (m_sectionNavigationDirty)
        {
            m_sectionNavigationDirty = false;
            // Refresh persistent navigation before scripts can request paths,
            // independent of the order of roots/components in the scene.
            for (const auto &entity : m_entityStorage)
                if (entity->IsActive())
                    for (auto *navigation : entity->GetComponents<NavigationMeshComponent>())
                        if (navigation->IsEnabled())
                            navigation->Update(0);
        }
        // Continuous forces are state sampled by scripts each render frame. If
        // no fixed step occurred after the previous sample, replace that stale
        // sample rather than accumulating another full-strength copy. Impulses
        // are discrete events and must remain queued until physics consumes them.
        std::erase_if(m_pendingRigidbodyForces,
                      [](const PendingRigidbodyForce &force)
                      { return !force.impulse; });
        ClearIblCaptureVolumes();
        preparationScope.End();
        const auto preparationEnd = Clock::now();
        core::CpuScope runtimeScope("Runtime UI", core::CpuCategory::UI);

        if (m_runtimeStarted && !core::Engine::GetInstance().GetConfig().headless)
        {
            auto &window = core::Engine::GetInstance().GetWindow();
            const auto extents = window.GetExtents();
            const glm::vec2 defaultCanvasSize(static_cast<float>(extents.width), static_cast<float>(extents.height));
            const glm::vec2 canvasSize = m_runtimeUIInputOverride ? m_runtimeUIInputOverride->canvasSize : defaultCanvasSize;
            if (canvasSize.x > 0.0f && canvasSize.y > 0.0f)
            {
                const auto &input = window.GetInputState();
                const bool pointerInside = !m_runtimeUIInputOverride || m_runtimeUIInputOverride->pointerInside;
                const glm::vec2 mousePosition = m_runtimeUIInputOverride
                                                    ? m_runtimeUIInputOverride->mousePosition
                                                    : glm::vec2(static_cast<float>(input.mouseState.x),
                                                                canvasSize.y - static_cast<float>(input.mouseState.y));
                UIInputContext uiInput{
                    .viewportSize = canvasSize,
                    .pointerPosition = pointerInside ? mousePosition : glm::vec2(-1.0f),
                    .pointerDelta = glm::vec2(static_cast<float>(input.mouseState.deltaX),
                                              static_cast<float>(-input.mouseState.deltaY)),
                    .pointerInside = pointerInside,
                    .pointerDown = pointerInside && input.IsMouseButtonDown(0),
                    .pointerPressed = pointerInside && input.IsMouseButtonPressed(0),
                    .pointerReleased = input.IsMouseButtonReleased(0),
                    .scrollDelta = pointerInside ? glm::vec2(static_cast<float>(input.mouseState.scrollDeltaX),
                                                             static_cast<float>(input.mouseState.scrollDeltaY))
                                                 : glm::vec2(0.0f),
                };
                m_uiSystem->GetInputMapper().Map(input, uiInput, simulationDeltaTime);
                m_uiSystem->SetClipboard([&window] { return window.GetClipboardText(); },
                                         [&window](const std::string &text) { window.SetClipboardText(text); });
                m_uiSystem->Update(*this, uiInput, simulationDeltaTime);
            }
        }
        runtimeScope.End();
        const auto runtimeUiEnd = Clock::now();
        core::CpuScope componentsScope("Component.Update", core::CpuCategory::Other);

        // Scripts may instantiate a prefab while an entity is updating. Iterate a
        // snapshot so appending a new root cannot invalidate this traversal.
        const std::size_t rootCountAtFrameStart = m_rootEntities.size();
        {
            const ScopedFlag batchingPoses(m_batchingAnimationPoses);
            for (std::size_t rootIndex = 0; rootIndex < rootCountAtFrameStart; ++rootIndex)
            {
                auto *rootEntity = m_rootEntities[rootIndex];
                if (rootEntity->IsActive())
                {
                    rootEntity->Update(simulationDeltaTime);
                }
            }
        }
        {
            // Poses left pending by the pass above, before physics, late scripts and rendering read them.
            core::CpuScope poseScope("Animation pose evaluation", core::CpuCategory::Animation);
            const auto poseStart = Clock::now();
            m_runtimeComponents->Refresh(m_rootEntities);
            m_updateTimingStats.animationPoseCount = static_cast<std::uint32_t>(m_animationPoses->Evaluate(
                m_runtimeComponents->animations, m_parallelAnimation ? &core::TaskPool::Shared() : nullptr));
            m_updateTimingStats.animationPoseMs = std::chrono::duration<float, std::milli>(Clock::now() - poseStart).count();
        }
        componentsScope.End();
        const auto componentsEnd = Clock::now();
        core::CpuScope physicsScope("Physics.FixedStep", core::CpuCategory::Physics);

        FlushPendingDestroyEntities();
        if (m_runtimeStarted)
        {
            constexpr float fixedPhysicsStep = 1.0f / 60.0f;
            constexpr int maximumPhysicsSubstepsPerFrame = 8;
            constexpr float maximumAccumulatedPhysicsTime =
                fixedPhysicsStep * static_cast<float>(maximumPhysicsSubstepsPerFrame);

            m_physicsTimeAccumulator = std::min(
                m_physicsTimeAccumulator + simulationDeltaTime,
                maximumAccumulatedPhysicsTime);
            const int physicsSubstepCount = std::min(
                static_cast<int>(m_physicsTimeAccumulator / fixedPhysicsStep),
                maximumPhysicsSubstepsPerFrame);
            if (physicsSubstepCount > 0)
            {
                for (int substep = 0; substep < physicsSubstepCount; ++substep)
                {
                    m_inFixedScriptUpdate = true;
                    m_runtimeComponents->Refresh(m_rootEntities);
                    for (const auto handle : m_runtimeComponents->SnapshotScripts())
                    {
                        auto *scriptComponent = m_runtimeComponents->Resolve(handle);
                        if (scriptComponent && scriptComponent->IsEnabled())
                        {
                            scriptComponent->FixedUpdate(fixedPhysicsStep);
                        }
                    }
                    m_inFixedScriptUpdate = false;
                    StepPhysics(fixedPhysicsStep);
                    m_physicsTimeAccumulator -= fixedPhysicsStep;
                }
            }
        }
        FlushPendingDestroyEntities();
        if (m_runtimeStarted)
        {
            // Water reads the bodies where physics left them: ripples, splashes and splash sounds.
            core::CpuScope waterScope("Water.Interactions", core::CpuCategory::Physics);
            m_waterSystem->Update(*this, simulationDeltaTime);
        }
        physicsScope.End();
        const auto physicsEnd = Clock::now();
        core::CpuScope lateScope("Script.LateUpdate", core::CpuCategory::Scripts);

        // Present physics bodies on the render timeline before late-update so
        // cameras and other followers observe the same extrapolated transforms
        // that will be rendered this frame. These transforms are restored to
        // the authoritative fixed-step state at the start of the next update.
        if (!core::Engine::GetInstance().GetConfig().headless)
            ApplyRuntimePhysicsRenderExtrapolation(m_physicsTimeAccumulator);

        // Resolve built-in cameras before late followers compute screen/world positions.
        if (m_runtimeStarted)
            VisitCameraRigs(m_rootEntities, [simulationDeltaTime](CameraRigComponent &rig)
                            { rig.UpdateRig(simulationDeltaTime); });

        m_runtimeComponents->Refresh(m_rootEntities);
        for (const auto handle : m_runtimeComponents->SnapshotScripts())
        {
            auto *scriptComponent = m_runtimeComponents->Resolve(handle);
            if (!scriptComponent)
                continue;
            if (scriptComponent && scriptComponent->IsEnabled())
            {
                const auto scriptStart = m_detailedTimingEnabled ? Clock::now() : Clock::time_point{};
                scriptComponent->LateUpdate(simulationDeltaTime);
                if (!m_detailedTimingEnabled)
                    continue;
                if (const auto *live = m_runtimeComponents->Resolve(handle); live && live->GetOwner())
                {
                    const auto *owner = live->GetOwner();
                    const float elapsedMs = std::chrono::duration<float, std::milli>(Clock::now() - scriptStart).count();
                    RecordScriptTiming(live->GetScriptClass(), elapsedMs, *owner, true);
                }
            }
        }
        lateScope.End();
        const auto lateScriptsEnd = Clock::now();
        core::CpuScope audioScope("Audio.Update", core::CpuCategory::Audio);

        const auto audioStart = Clock::now();
        if (m_runtimeStarted && !core::Engine::GetInstance().GetConfig().headless)
        {
            // Retain frame-scratch capacity so audio-heavy scenes do not churn the
            // allocator while collecting the same component sets each update.
            thread_local std::vector<SoundEmitterComponent *> emitters;
            thread_local std::vector<SoundListenerComponent *> listeners;
            thread_local std::vector<AudioEnvironmentVolumeComponent *> environmentVolumes;
            thread_local std::vector<audio::EmitterState> emitterStates;
            emitters.clear();
            listeners.clear();
            environmentVolumes.clear();
            emitterStates.clear();
            m_runtimeComponents->Refresh(m_rootEntities);
            for (auto *emitter : m_runtimeComponents->emitters)
                if (RuntimeComponentIndex::Active(emitter))
                    emitters.push_back(emitter);
            for (auto *listener : m_runtimeComponents->listeners)
                if (RuntimeComponentIndex::Active(listener))
                    listeners.push_back(listener);
            for (auto *volume : m_runtimeComponents->volumes)
                if (RuntimeComponentIndex::Active(volume))
                    environmentVolumes.push_back(volume);

            audio::ListenerState listenerState;
            const auto *listenerComponent = ChoosePrimaryListener(listeners);
            if (listenerComponent && listenerComponent->GetOwner())
            {
                const auto *listenerOwner = listenerComponent->GetOwner();
                const glm::mat4 listenerTransform = listenerOwner->GetWorldTransform();
                listenerState.active = true;
                listenerState.position = listenerOwner->GetWorldPosition();
                listenerState.forward = SafeNormalize(-glm::vec3(listenerTransform[2]), glm::vec3(0.0f, 0.0f, -1.0f));
                listenerState.up = SafeNormalize(glm::vec3(listenerTransform[1]), glm::vec3(0.0f, 1.0f, 0.0f));
                listenerState.masterVolume = listenerComponent->GetMasterVolume();
                listenerState.occlusionStrength = listenerComponent->GetOcclusionStrength();
                listenerState.airAbsorptionStrength = listenerComponent->GetAirAbsorptionStrength();
                listenerState.lowPassStrength = listenerComponent->GetLowPassStrength();
                int priority = std::numeric_limits<int>::min();
                float weight = 0.0f;
                for (const auto *v : environmentVolumes)
                {
                    const float w = v->InfluenceAt(listenerState.position);
                    if (w <= 0.0f || v->GetPriority() < priority)
                        continue;
                    if (v->GetPriority() > priority)
                    {
                        priority = v->GetPriority();
                        weight = 0.0f;
                        listenerState.environmentReverbWet = listenerState.environmentReverbDecay = listenerState.environmentReverbDensity = listenerState.environmentReverbDiffusion = 0.0f;
                        listenerState.environmentEchoWet = listenerState.environmentEchoDelay = listenerState.environmentEchoFeedback = listenerState.environmentLowPass = listenerState.environmentGain = 0.0f;
                    }
                    weight += w;
                    listenerState.environmentReverbWet += v->GetReverbWet() * w;
                    listenerState.environmentReverbDecay += v->GetReverbDecay() * w;
                    listenerState.environmentReverbDensity += v->GetReverbDensity() * w;
                    listenerState.environmentReverbDiffusion += v->GetReverbDiffusion() * w;
                    listenerState.environmentEchoWet += v->GetEchoWet() * w;
                    listenerState.environmentEchoDelay += v->GetEchoDelay() * w;
                    listenerState.environmentEchoFeedback += v->GetEchoFeedback() * w;
                    listenerState.environmentLowPass += v->GetLowPass() * w;
                    listenerState.environmentGain += v->GetGain() * w;
                }
                if (weight > 0.0f)
                {
                    // Preserve a dry contribution while entering a boundary fade.
                    listenerState.environmentGain += std::max(1.0f - weight, 0.0f);
                    const float k = 1.0f / std::max(weight, 1.0f);
                    listenerState.environmentReverbWet *= k;
                    listenerState.environmentReverbDecay *= k;
                    listenerState.environmentReverbDensity *= k;
                    listenerState.environmentReverbDiffusion *= k;
                    listenerState.environmentEchoWet *= k;
                    listenerState.environmentEchoDelay *= k;
                    listenerState.environmentEchoFeedback *= k;
                    listenerState.environmentLowPass *= k;
                    listenerState.environmentGain *= k;
                }
            }

            // Water ambience and the underwater filter, once the listener and its environment are known.
            m_waterSystem->UpdateAudio(*this, listenerState);

            emitterStates.reserve(emitters.size());
            auto &engine = core::Engine::GetInstance();
            // Occlusion uses several physics rays per refresh. A small scene can
            // otherwise synchronize all emitters into a large intermittent CPU
            // spike. Two refreshes per frame sustain the normal 8-12.5 Hz cadence
            // for typical scenes while placing a hard bound on frame cost.
            const std::size_t maximumOcclusionRefreshesPerFrame =
                emitters.size() > 48 ? 1 : 2;
            const std::size_t occlusionSampleCount = emitters.size() > 16 ? 1 : 5;
            std::size_t occlusionRefreshCount = 0;
            for (auto *emitter : emitters)
            {
                const auto *owner = emitter ? emitter->GetOwner() : nullptr;
                if (!emitter || !owner || owner->GetID() == 0)
                {
                    continue;
                }

                audio::EmitterState emitterState;
                emitterState.key = emitter->GetRuntimeKey();
                emitterState.position = owner->GetWorldPosition();
                emitterState.playing = emitter->IsPlaying();
                emitterState.paused = emitter->IsPaused();
                emitterState.looping = emitter->GetLooping();
                emitterState.spatialized = emitter->IsSpatialized();
                emitterState.restartRequested = emitter->ConsumeRestartRequested();
                emitterState.volume = emitter->GetVolume();
                emitterState.pitch = emitter->GetPitch();
                emitterState.minDistance = emitter->GetMinDistance();
                emitterState.maxDistance = emitter->GetMaxDistance();
                emitterState.rolloff = emitter->GetRolloff();
                emitterState.airAbsorptionStrength = emitter->GetAirAbsorptionStrength();
                emitterState.dopplerScale = emitter->GetDopplerScale();
                emitterState.lowPassStrength = emitter->GetLowPassStrength();

                bool hasAudiblePlayback = emitterState.playing && !emitterState.paused;
                if (!hasAudiblePlayback)
                {
                    for (const auto &oneShotPlayback : emitter->GetOneShotPlaybacks())
                    {
                        if (oneShotPlayback.pending || engine.GetAudioSystem().IsEmitterActive(oneShotPlayback.key))
                        {
                            hasAudiblePlayback = true;
                            break;
                        }
                    }
                }

                // Resolving an asset path may query the filesystem. Stopped
                // emitters need no path, and all one-shots share this result.
                const std::string resolvedClipPath = hasAudiblePlayback
                                                         ? engine.GetAssetManager().ResolveAssetPath(emitter->GetClipReference())
                                                         : std::string{};
                emitterState.clipPath = resolvedClipPath;

                if (listenerState.active && emitterState.spatialized && hasAudiblePlayback)
                {
                    if (emitter->ShouldRefreshAudioOcclusion() &&
                        occlusionRefreshCount < maximumOcclusionRefreshesPerFrame)
                    {
                        const EntityID listenerEntityId = listenerComponent && listenerComponent->GetOwner()
                                                              ? listenerComponent->GetOwner()->GetID()
                                                              : 0;
                        emitter->CacheAudioOcclusion(MeasureAudioOcclusion(*this,
                                                                           listenerState.position,
                                                                           listenerState.forward,
                                                                           listenerState.up,
                                                                           emitterState.position,
                                                                           owner->GetID(),
                                                                           listenerEntityId,
                                                                           occlusionSampleCount));
                        ++occlusionRefreshCount;
                    }
                    emitterState.occlusion = std::clamp(emitter->GetCachedAudioOcclusion() *
                                                            emitter->GetOcclusionStrength() *
                                                            listenerState.occlusionStrength,
                                                        0.0f,
                                                        1.0f);
                }
                else
                {
                    emitter->ClearCachedAudioOcclusion();
                }

                emitterStates.push_back(std::move(emitterState));

                for (const auto &oneShotPlayback : emitter->GetOneShotPlaybacks())
                {
                    const bool oneShotActive = engine.GetAudioSystem().IsEmitterActive(oneShotPlayback.key);
                    if (!oneShotPlayback.pending && !oneShotActive)
                    {
                        continue;
                    }

                    audio::EmitterState oneShotState;
                    oneShotState.key = oneShotPlayback.key;
                    oneShotState.clipPath = resolvedClipPath;
                    oneShotState.position = owner->GetWorldPosition();
                    oneShotState.playing = true;
                    oneShotState.paused = false;
                    oneShotState.looping = false;
                    oneShotState.spatialized = emitter->IsSpatialized();
                    oneShotState.restartRequested = false;
                    oneShotState.volume = emitter->GetVolume() * std::max(oneShotPlayback.volumeScale, 0.0f);
                    oneShotState.pitch = emitter->GetPitch() * std::clamp(oneShotPlayback.pitchScale, 0.25f, 4.0f);
                    oneShotState.minDistance = emitter->GetMinDistance();
                    oneShotState.maxDistance = emitter->GetMaxDistance();
                    oneShotState.rolloff = emitter->GetRolloff();
                    oneShotState.airAbsorptionStrength = emitter->GetAirAbsorptionStrength();
                    oneShotState.dopplerScale = emitter->GetDopplerScale();
                    oneShotState.lowPassStrength = emitter->GetLowPassStrength();
                    oneShotState.occlusion = listenerState.active && oneShotState.spatialized ? emitterStates.back().occlusion : 0.0f;
                    emitterStates.push_back(std::move(oneShotState));

                    if (oneShotPlayback.pending)
                    {
                        emitter->MarkOneShotPlaybackStarted(oneShotPlayback.key);
                    }
                }
            }

            // Scene one-shots: started once, then kept while their voice plays. A stopped sound simply leaves the
            // list, and the audio system ends voices it no longer receives.
            std::erase_if(m_sceneSounds, [&](const SceneSound &sound)
                          { return !sound.pending && !engine.GetAudioSystem().IsEmitterActive(sound.key); });
            for (auto &sound : m_sceneSounds)
            {
                if (sound.pending && listenerState.active && sound.playback.spatial)
                {
                    const EntityID listenerEntityId = listenerComponent && listenerComponent->GetOwner() ? listenerComponent->GetOwner()->GetID() : 0;
                    sound.occlusion = std::clamp(MeasureAudioOcclusion(*this, listenerState.position, listenerState.forward, listenerState.up,
                                                                       sound.playback.position, 0, listenerEntityId, occlusionSampleCount) *
                                                     listenerState.occlusionStrength,
                                                 0.0f, 1.0f);
                }
                audio::EmitterState state;
                state.key = sound.key;
                state.clipPath = sound.clipPath;
                state.position = sound.playback.position;
                state.playing = true;
                state.spatialized = sound.playback.spatial;
                state.volume = sound.playback.volume;
                state.pitch = sound.playback.pitch;
                state.minDistance = sound.playback.minDistance;
                state.maxDistance = sound.playback.maxDistance;
                state.looping = sound.playback.looping;
                state.occlusion = sound.occlusion;
                emitterStates.push_back(std::move(state));
                sound.pending = false;
            }

            engine.GetAudioSystem().Update(listenerState, emitterStates, simulationDeltaTime);

            for (auto *emitter : emitters)
            {
                if (!emitter)
                {
                    continue;
                }

                if (emitter->IsPlaying() && !emitter->IsPaused() && !emitter->GetLooping())
                {
                    if (!engine.GetAudioSystem().IsEmitterActive(emitter->GetRuntimeKey()))
                    {
                        emitter->NotifyPlaybackFinished();
                    }
                }

                std::vector<std::uint64_t> finishedOneShotKeys;
                for (const auto &oneShotPlayback : emitter->GetOneShotPlaybacks())
                {
                    if (!oneShotPlayback.pending && !engine.GetAudioSystem().IsEmitterActive(oneShotPlayback.key))
                    {
                        finishedOneShotKeys.push_back(oneShotPlayback.key);
                    }
                }

                for (const auto finishedKey : finishedOneShotKeys)
                {
                    emitter->NotifyOneShotPlaybackFinished(finishedKey);
                }
            }
        }

        audioScope.End();
        const auto audioEnd = Clock::now();
        core::CpuScope submissionScope("Render.Submission", core::CpuCategory::Rendering);
        if (!core::Engine::GetInstance().GetConfig().headless)
            SubmitRenderCommands();
        submissionScope.End();
        const auto submissionEnd = Clock::now();

        m_updateTimingStats.preparationMs = std::chrono::duration<float, std::milli>(preparationEnd - updateStart).count();
        m_updateTimingStats.runtimeUiMs = std::chrono::duration<float, std::milli>(runtimeUiEnd - preparationEnd).count();
        m_updateTimingStats.componentsMs = std::chrono::duration<float, std::milli>(componentsEnd - runtimeUiEnd).count();
        m_updateTimingStats.physicsMs = std::chrono::duration<float, std::milli>(physicsEnd - componentsEnd).count();
        m_updateTimingStats.lateScriptsMs = std::chrono::duration<float, std::milli>(lateScriptsEnd - physicsEnd).count();
        m_updateTimingStats.audioMs = std::chrono::duration<float, std::milli>(audioEnd - audioStart).count();
        m_updateTimingStats.renderSubmissionMs = std::chrono::duration<float, std::milli>(submissionEnd - audioEnd).count();
    }

    namespace
    {
        // Names are compared in place; only a name seen for the first time this update is copied.
        void AccumulateTiming(std::vector<SceneUpdateTimingStats::ComponentTiming> &timings,
                              std::string_view name, float elapsedMs, const Entity &entity)
        {
            auto it = std::find_if(timings.begin(), timings.end(), [&](const auto &timing)
                                   { return timing.name == name; });
            if (it == timings.end())
            {
                timings.push_back({.name = std::string(name)});
                it = std::prev(timings.end());
            }
            it->totalMs += elapsedMs;
            ++it->callCount;
            if (elapsedMs > it->maxInstanceMs)
            {
                it->maxInstanceMs = elapsedMs;
                it->slowestEntityId = entity.GetID();
                it->slowestEntityName = entity.GetName();
            }
        }
    }

    void Scene::RecordComponentTiming(const char *name, float elapsedMs, const Entity &entity)
    {
        if (m_detailedTimingEnabled)
            AccumulateTiming(m_updateTimingStats.componentTimings, name ? name : "Unknown", elapsedMs, entity);
    }

    void Scene::RecordAnimationTiming(const char *phase, float elapsedMs, const Entity &entity)
    {
        if (m_detailedTimingEnabled)
            AccumulateTiming(m_updateTimingStats.animationTimings, phase ? phase : "Unknown", elapsedMs, entity);
    }

    void Scene::RecordScriptTiming(const std::string &scriptClass, float elapsedMs, const Entity &entity, bool lateUpdate)
    {
        if (!m_detailedTimingEnabled)
            return;
        AccumulateTiming(lateUpdate ? m_updateTimingStats.scriptLateUpdateTimings : m_updateTimingStats.scriptUpdateTimings,
                         scriptClass.empty() ? std::string_view("<unassigned>") : std::string_view(scriptClass), elapsedMs, entity);
    }

    void Scene::SetRuntimeUIInputOverride(const glm::vec2 &canvasSize, const glm::vec2 &mousePosition, bool pointerInside,
                                          const glm::vec4 &pointerViewport)
    {
        m_runtimeUIInputOverride = RuntimeUIInputOverride{
            .canvasSize = glm::max(canvasSize, glm::vec2(0.0f)),
            .mousePosition = mousePosition,
            .pointerInside = pointerInside,
            .pointerViewport = pointerViewport,
        };
    }

    bool Scene::GetRuntimePointerViewport(glm::vec4 &viewport) const
    {
        if (!m_runtimeUIInputOverride)
            return false;
        const auto bounds = m_runtimeUIInputOverride->pointerViewport;
        if (!std::isfinite(bounds.x) || !std::isfinite(bounds.y) || !std::isfinite(bounds.z) ||
            !std::isfinite(bounds.w) || bounds.z <= 0 || bounds.w <= 0)
            return false;
        viewport = bounds;
        return true;
    }

    void Scene::ClearRuntimeUIInputOverride()
    {
        m_runtimeUIInputOverride.reset();
    }

    bool Scene::GetRuntimeUIInputOverride(glm::vec2 &canvasSize,
                                          glm::vec2 &mousePosition,
                                          bool &pointerInside) const
    {
        if (!m_runtimeUIInputOverride)
            return false;
        canvasSize = m_runtimeUIInputOverride->canvasSize;
        mousePosition = m_runtimeUIInputOverride->mousePosition;
        pointerInside = m_runtimeUIInputOverride->pointerInside;
        return true;
    }

    bool Scene::ContainsEntity(const Entity *entity) const
    {
        if (!entity)
        {
            return false;
        }

        const auto iterator = m_entitiesById.find(entity->GetID());
        return iterator != m_entitiesById.end() && iterator->second == entity;
    }

    void Scene::SubmitRenderCommands()
    {
        using Clock = std::chrono::high_resolution_clock;
        const auto meshStart = Clock::now();
        auto &renderScene = core::Engine::GetInstance().GetRenderScene();
        const bool republish = renderScene.BeginRenderSceneScope(m_renderSceneLifetime);
        struct ScopeExit
        {
            render::RenderSceneFrontend &renderScene;
            ~ScopeExit() { renderScene.EndRenderSceneScope(); }
        } scopeExit{renderScene};
        // Geometry mutation is rare. Until all asset writers send per-resource
        // notifications, an epoch gates this compatibility invalidation walk.
        const auto meshEpoch = render::Mesh::ContentEpoch();
        if (republish || m_meshContentEpoch != meshEpoch)
            for (auto *mesh : m_meshComponents)
            {
                const auto revision = mesh->GetMesh() ? mesh->GetMesh()->GetContentRevision() : 0;
                auto &previousRevision = m_renderMeshRevisions[mesh];
                if (previousRevision != revision)
                {
                    mesh->NotifyMeshDataChanged();
                    previousRevision = revision;
                }
                if (republish)
                {
                    mesh->ResetRenderHistory();
                    m_dirtyRenderMeshes.insert(mesh);
                }
            }
        m_meshContentEpoch = meshEpoch;
        for (auto id : m_removedRenderProducers)
            renderScene.RemoveRenderProducer(id);
        m_removedRenderProducers.clear();
        auto pending = std::move(m_dirtyRenderMeshes);
        m_dirtyRenderMeshes.clear();
        pending.insert(m_dynamicRenderMeshes.begin(), m_dynamicRenderMeshes.end());
        std::vector<MeshComponent *> ordered(pending.begin(), pending.end());
        std::ranges::sort(ordered, {}, &MeshComponent::GetRenderProducerId);
        for (auto *meshComponent : ordered)
        {
            if (meshComponent->NeedsFrameRenderSubmission())
                m_dynamicRenderMeshes.insert(meshComponent);
            else
                m_dynamicRenderMeshes.erase(meshComponent);
            auto *owner = meshComponent->GetOwner();
            if (!meshComponent->IsEnabled() || !meshComponent->IsVisible() || !meshComponent->GetMesh() || !owner || !owner->IsActive())
            {
                renderScene.RemoveRenderProducer(meshComponent->GetRenderProducerId());
                meshComponent->ResetRenderHistory();
                continue;
            }
            meshComponent->SubmitRenderCommands();
        }
        const auto terrainStart = Clock::now();

        for (auto *terrainComponent : m_terrainComponents)
        {
            if (!terrainComponent || !terrainComponent->IsEnabled())
            {
                continue;
            }

            auto *owner = terrainComponent->GetOwner();
            if (!owner || !owner->IsActive())
            {
                continue;
            }

            terrainComponent->SubmitRenderCommands();
        }
        const auto foliageStart = Clock::now();

        for (auto *foliageComponent : m_foliageComponents)
        {
            if (!foliageComponent || !foliageComponent->IsEnabled())
            {
                continue;
            }

            auto *owner = foliageComponent->GetOwner();
            if (!owner || !owner->IsActive())
            {
                continue;
            }

            foliageComponent->SubmitRenderCommands();
        }
        for (auto *decalComponent : m_decalComponents)
        {
            if (decalComponent && decalComponent->IsEnabled() &&
                decalComponent->GetOwner() && decalComponent->GetOwner()->IsActive())
                decalComponent->SubmitRenderCommand();
        }
        const auto submissionEnd = Clock::now();

        m_updateTimingStats.meshSubmissionMs = std::chrono::duration<float, std::milli>(terrainStart - meshStart).count();
        m_updateTimingStats.terrainSubmissionMs = std::chrono::duration<float, std::milli>(foliageStart - terrainStart).count();
        m_updateTimingStats.foliageSubmissionMs = std::chrono::duration<float, std::milli>(submissionEnd - foliageStart).count();
    }

    void Scene::SetSimulationDetail(const SimulationDetail &detail)
    {
        const auto share = [](float value) { return std::isfinite(value) && value > 0.0f ? std::min(value, 1.0f) : 1.0f; };
        m_simulationDetail = {.particleEmission = share(detail.particleEmission)};
    }

    void Scene::RegisterParticleSystemComponent(ParticleSystemComponent *particleSystemComponent)
    {
        if (!particleSystemComponent)
        {
            return;
        }

        if (std::find(m_particleSystemComponents.begin(), m_particleSystemComponents.end(), particleSystemComponent) == m_particleSystemComponents.end())
        {
            m_particleSystemComponents.push_back(particleSystemComponent);
        }
    }

    void Scene::UnregisterParticleSystemComponent(ParticleSystemComponent *particleSystemComponent)
    {
        if (!particleSystemComponent)
        {
            return;
        }

        m_particleSystemComponents.erase(std::remove(m_particleSystemComponents.begin(), m_particleSystemComponents.end(), particleSystemComponent), m_particleSystemComponents.end());
    }

    void Scene::RegisterDecalComponent(DecalComponent *decalComponent)
    {
        if (decalComponent && std::find(m_decalComponents.begin(), m_decalComponents.end(), decalComponent) == m_decalComponents.end())
            m_decalComponents.push_back(decalComponent);
    }

    void Scene::UnregisterDecalComponent(DecalComponent *decalComponent)
    {
        m_decalComponents.erase(std::remove(m_decalComponents.begin(), m_decalComponents.end(), decalComponent), m_decalComponents.end());
    }

    void Scene::RegisterCanvasComponent(CanvasComponent *canvasComponent)
    {
        if (canvasComponent &&
            std::find(m_canvasComponents.begin(), m_canvasComponents.end(), canvasComponent) == m_canvasComponents.end())
        {
            m_canvasComponents.push_back(canvasComponent);
        }
    }

    void Scene::UnregisterCanvasComponent(CanvasComponent *canvasComponent)
    {
        m_canvasComponents.erase(
            std::remove(m_canvasComponents.begin(), m_canvasComponents.end(), canvasComponent),
            m_canvasComponents.end());
    }

    void Scene::InvalidateFoliagePhysics()
    {
        // Both worlds compare cell signatures at their next synchronization and replace only the cells that changed.
        // The query world does so before the next query, so a ray never reaches a tree that was just removed; the
        // simulation does so before its next step.
        if (m_physicsQueryCache)
        {
            m_physicsQueryCache->world->foliage.dirty = true;
            m_physicsQueryCache->refreshSequence = PhysicsQueryCache::kStaleSequence;
        }
        if (m_runtimePhysicsState && m_runtimePhysicsState->world)
            m_runtimePhysicsState->world->foliage.dirty = true;
    }

    void Scene::RegisterRmlWidgetComponent(RmlWidgetComponent *widgetComponent)
    {
        if (widgetComponent &&
            std::find(m_rmlWidgetComponents.begin(), m_rmlWidgetComponents.end(), widgetComponent) ==
                m_rmlWidgetComponents.end())
            m_rmlWidgetComponents.push_back(widgetComponent);
    }

    void Scene::UnregisterRmlWidgetComponent(RmlWidgetComponent *widgetComponent)
    {
        m_rmlWidgetComponents.erase(
            std::remove(m_rmlWidgetComponents.begin(), m_rmlWidgetComponents.end(), widgetComponent),
            m_rmlWidgetComponents.end());
    }

    void Scene::QueueRenderSubtree(Entity *entity)
    {
        if (!entity)
            return;
        for (auto *mesh : entity->GetComponents<MeshComponent>())
            QueueMeshRenderUpdate(mesh);
        for (auto *child : entity->GetChildren())
            QueueRenderSubtree(child);
    }

    void Scene::QueueMeshRenderUpdate(MeshComponent *meshComponent)
    {
        if (meshComponent)
            m_dirtyRenderMeshes.insert(meshComponent);
    }

    void Scene::RegisterMeshComponent(MeshComponent *meshComponent)
    {
        if (!meshComponent)
        {
            return;
        }

        if (std::find(m_meshComponents.begin(), m_meshComponents.end(), meshComponent) == m_meshComponents.end())
        {
            m_meshComponents.push_back(meshComponent);
            QueueMeshRenderUpdate(meshComponent);
        }
    }

    void Scene::UnregisterMeshComponent(MeshComponent *meshComponent)
    {
        if (!meshComponent)
        {
            return;
        }

        m_dirtyRenderMeshes.erase(meshComponent);
        m_dynamicRenderMeshes.erase(meshComponent);
        m_renderMeshRevisions.erase(meshComponent);
        m_removedRenderProducers.push_back(meshComponent->GetRenderProducerId());
        m_meshComponents.erase(std::remove(m_meshComponents.begin(), m_meshComponents.end(), meshComponent), m_meshComponents.end());
    }

    void Scene::RegisterTerrainComponent(TerrainComponent *terrainComponent)
    {
        if (!terrainComponent)
        {
            return;
        }

        if (std::find(m_terrainComponents.begin(), m_terrainComponents.end(), terrainComponent) == m_terrainComponents.end())
        {
            m_terrainComponents.push_back(terrainComponent);
        }
    }

    void Scene::UnregisterTerrainComponent(TerrainComponent *terrainComponent)
    {
        if (!terrainComponent)
        {
            return;
        }

        m_terrainComponents.erase(std::remove(m_terrainComponents.begin(), m_terrainComponents.end(), terrainComponent), m_terrainComponents.end());
    }

    void Scene::RegisterFoliageComponent(FoliageComponent *foliageComponent)
    {
        if (!foliageComponent)
        {
            return;
        }

        if (std::find(m_foliageComponents.begin(), m_foliageComponents.end(), foliageComponent) == m_foliageComponents.end())
        {
            m_foliageComponents.push_back(foliageComponent);
            InvalidateFoliagePhysics();
        }
    }

    void Scene::UnregisterFoliageComponent(FoliageComponent *foliageComponent)
    {
        if (!foliageComponent)
        {
            return;
        }

        const auto oldSize = m_foliageComponents.size();
        m_foliageComponents.erase(std::remove(m_foliageComponents.begin(), m_foliageComponents.end(), foliageComponent), m_foliageComponents.end());
        if (m_foliageComponents.size() != oldSize)
        {
            InvalidateFoliagePhysics();
        }
    }

    float Scene::ComputeAudioOcclusion(const glm::vec3 &listenerPosition, const glm::vec3 &listenerForward,
                                       const glm::vec3 &listenerUp, const glm::vec3 &emitterPosition,
                                       EntityID emitterEntityId, EntityID listenerEntityId,
                                       std::size_t sampleCount) const
    {
        return MeasureAudioOcclusion(*this, listenerPosition, listenerForward, listenerUp, emitterPosition,
                                     emitterEntityId, listenerEntityId, sampleCount);
    }

    bool Scene::Raycast(const glm::vec3 &origin,
                        const glm::vec3 &direction,
                        float maxDistance,
                        PhysicsRaycastHit &hit,
                        EntityID ignoredEntityId, bool staticObjectsOnly,
                        const std::vector<std::string> &includeTags,
                        const std::vector<std::string> &excludeTags) const
    {
        hit = {};
        btVector3 from;
        btVector3 to;
        if (!BuildRaycastEndpoints(origin, direction, maxDistance, from, to))
        {
            return false;
        }

        IgnoringRayResultCallback callback(from, to, ignoredEntityId, staticObjectsOnly, includeTags, excludeTags);
        const bool useRuntimeWorld = m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world;
        if (useRuntimeWorld)
            m_runtimePhysicsState->world->dynamicsWorld.rayTest(from, to, callback);
        else
            GetPhysicsQueryCache().world->collisionWorld.rayTest(from, to, callback);
        if (!callback.hasHit())
        {
            return false;
        }

        auto *entity = callback.m_collisionObject
                           ? static_cast<Entity *>(callback.m_collisionObject->getUserPointer())
                           : nullptr;
        if (!entity)
        {
            return false;
        }

        hit.entityId = entity->GetID();
        btVector3 resolvedPoint = callback.m_hitPointWorld;
        btVector3 resolvedNormal = callback.m_hitNormalWorld;
        if (const auto *collider = entity->GetComponent<ColliderComponent>())
            IntersectBoxColliderExactly(*entity, *collider, *callback.m_collisionObject,
                                        from, to, resolvedPoint, resolvedNormal);
        hit.point = FromBullet(resolvedPoint);
        hit.normal = NormalizeRaycastNormal(resolvedNormal);
        hit.distance = glm::length(hit.point - origin);
        hit.foliageInstanceId = FindFoliageInstance(callback.m_collisionObject, callback.m_hitChildIndex, useRuntimeWorld);
        return true;
    }

    bool Scene::SweepSphere(const glm::vec3 &from, const glm::vec3 &to, float radius,
                            PhysicsRaycastHit &hit, EntityID ignoredEntityId, EntityID secondIgnoredEntityId) const
    {
        hit = {};
        const float distance = glm::length(to - from);
        btVector3 start, end;
        if (!std::isfinite(radius) || radius <= 0 || !BuildRaycastEndpoints(from, to - from, distance, start, end))
            return false;
        class Filter final : public btCollisionWorld::ClosestConvexResultCallback
        {
        public:
            Filter(const btVector3 &a, const btVector3 &b, EntityID first, EntityID second)
                : ClosestConvexResultCallback(a, b), first(first), second(second) {}
            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!ClosestConvexResultCallback::needsCollision(proxy))
                    return false;
                auto *object = proxy ? static_cast<const btCollisionObject *>(proxy->m_clientObject) : nullptr;
                auto *entity = object ? static_cast<const Entity *>(object->getUserPointer()) : nullptr;
                return object && object->hasContactResponse() && !IsEntityOrDescendantOf(entity, first) && !IsEntityOrDescendantOf(entity, second);
            }
            btScalar addSingleResult(btCollisionWorld::LocalConvexResult &result, bool normalInWorldSpace) override
            {
                if (result.m_hitFraction <= m_closestHitFraction)
                    hitChildIndex = result.m_localShapeInfo ? result.m_localShapeInfo->m_triangleIndex : -1;
                return ClosestConvexResultCallback::addSingleResult(result, normalInWorldSpace);
            }
            EntityID first, second;
            int hitChildIndex = -1;
        } callback(start, end, ignoredEntityId, secondIgnoredEntityId);
        btSphereShape shape(radius);
        btTransform a, b;
        a.setIdentity();
        b.setIdentity();
        a.setOrigin(start);
        b.setOrigin(end);
        const bool runtimeWorld = m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world;
        if (runtimeWorld)
            m_runtimePhysicsState->world->dynamicsWorld.convexSweepTest(&shape, a, b, callback);
        else
            GetPhysicsQueryCache().world->collisionWorld.convexSweepTest(&shape, a, b, callback);
        if (!callback.hasHit())
            return false;
        auto *entity = static_cast<Entity *>(callback.m_hitCollisionObject->getUserPointer());
        hit.entityId = entity ? entity->GetID() : 0;
        hit.point = FromBullet(callback.m_hitPointWorld);
        hit.normal = NormalizeRaycastNormal(callback.m_hitNormalWorld);
        hit.distance = distance * callback.m_closestHitFraction;
        hit.foliageInstanceId = FindFoliageInstance(callback.m_hitCollisionObject, callback.hitChildIndex, runtimeWorld);
        return true;
    }

    std::uint64_t Scene::FindFoliageInstance(const void *collisionObject, int childIndex, bool runtimeWorld) const
    {
        const auto *object = static_cast<const btCollisionObject *>(collisionObject);
        if (runtimeWorld)
            return m_runtimePhysicsState && m_runtimePhysicsState->world
                       ? m_runtimePhysicsState->world->foliage.FindInstance(object, childIndex)
                       : 0;
        return m_physicsQueryCache ? m_physicsQueryCache->world->foliage.FindInstance(object, childIndex) : 0;
    }

    bool Scene::QueryCapsule(const glm::vec3 &center, const glm::vec3 &displacement, float radius, float height,
                             PhysicsRaycastHit &hit, EntityID ignoredEntityId) const
    {
        hit = {};
        if (!std::isfinite(radius) || !std::isfinite(height) || radius <= 0 || height < radius * 2 ||
            !std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) ||
            !std::isfinite(displacement.x) || !std::isfinite(displacement.y) || !std::isfinite(displacement.z))
            return false;
        auto &world = m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world
            ? static_cast<btCollisionWorld &>(m_runtimePhysicsState->world->dynamicsWorld)
            : GetPhysicsQueryCache().world->collisionWorld;
        btCapsuleShape shape(radius, height - radius * 2);
        btTransform from, to;
        from.setIdentity();
        from.setOrigin(ToBullet(center));
        to = from;
        to.setOrigin(ToBullet(center + displacement));
        btCollisionObject probe;
        probe.setCollisionShape(&shape);
        probe.setWorldTransform(from);
        class Contact final : public btCollisionWorld::ContactResultCallback
        {
        public:
            Contact(EntityID ignored, const btCollisionObject *probe) : ignored(ignored), probe(probe) {}
            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!ContactResultCallback::needsCollision(proxy)) return false;
                const auto *object = static_cast<const btCollisionObject *>(proxy->m_clientObject);
                return object && object->hasContactResponse() &&
                    !IsEntityOrDescendantOf(static_cast<const Entity *>(object->getUserPointer()), ignored);
            }
            btScalar addSingleResult(btManifoldPoint &point, const btCollisionObjectWrapper *a, int, int,
                                     const btCollisionObjectWrapper *b, int, int) override
            {
                if (point.getDistance() >= -0.0001f) return 0;
                const bool probeIsA = a->getCollisionObject() == probe;
                const auto *other = probeIsA ? b->getCollisionObject() : a->getCollisionObject();
                const auto *entity = static_cast<const Entity *>(other->getUserPointer());
                hit.entityId = entity ? entity->GetID() : 0;
                hit.point = FromBullet(probeIsA ? point.getPositionWorldOnB() : point.getPositionWorldOnA());
                hit.normal = FromBullet(probeIsA ? point.m_normalWorldOnB : -point.m_normalWorldOnB);
                found = true;
                return 0;
            }
            EntityID ignored;
            const btCollisionObject *probe;
            bool found = false;
            PhysicsRaycastHit hit{};
        } contact(ignoredEntityId, &probe);
        world.contactTest(&probe, contact);
        if (contact.found) { hit = contact.hit; return true; }
        const float distance = glm::length(displacement);
        if (distance <= 0.00001f) return false;
        class Sweep final : public btCollisionWorld::ClosestConvexResultCallback
        {
        public:
            Sweep(const btVector3 &a, const btVector3 &b, EntityID ignored)
                : ClosestConvexResultCallback(a, b), ignored(ignored) {}
            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!ClosestConvexResultCallback::needsCollision(proxy)) return false;
                const auto *object = proxy ? static_cast<const btCollisionObject *>(proxy->m_clientObject) : nullptr;
                return object && object->hasContactResponse() &&
                    !IsEntityOrDescendantOf(static_cast<const Entity *>(object->getUserPointer()), ignored);
            }
            EntityID ignored;
        } sweep(from.getOrigin(), to.getOrigin(), ignoredEntityId);
        world.convexSweepTest(&shape, from, to, sweep);
        if (!sweep.hasHit()) return false;
        const auto *entity = static_cast<const Entity *>(sweep.m_hitCollisionObject->getUserPointer());
        hit.entityId = entity ? entity->GetID() : 0;
        hit.point = FromBullet(sweep.m_hitPointWorld);
        hit.normal = NormalizeRaycastNormal(sweep.m_hitNormalWorld);
        hit.distance = distance * sweep.m_closestHitFraction;
        return true;
    }

    void Scene::RaycastBatch(const std::vector<PhysicsRaycastRequest> &requests,
                             EntityID ignoredEntityId,
                             std::vector<PhysicsRaycastHit> &hits,
                             std::vector<uint8_t> &hitResults) const
    {
        hits.assign(requests.size(), {});
        hitResults.assign(requests.size(), 0);
        if (requests.empty())
        {
            return;
        }

        auto &queryCache = GetPhysicsQueryCache();
        for (std::size_t index = 0; index < requests.size(); ++index)
        {
            const auto &request = requests[index];
            btVector3 from;
            btVector3 to;
            if (!BuildRaycastEndpoints(request.origin, request.direction, request.maxDistance, from, to))
            {
                continue;
            }

            IgnoringRayResultCallback callback(from, to, ignoredEntityId);
            queryCache.world->collisionWorld.rayTest(from, to, callback);
            if (!callback.hasHit())
            {
                continue;
            }

            auto *entity = callback.m_collisionObject
                               ? static_cast<Entity *>(callback.m_collisionObject->getUserPointer())
                               : nullptr;
            if (!entity)
            {
                continue;
            }

            auto &hit = hits[index];
            hit.entityId = entity->GetID();
            hit.point = FromBullet(callback.m_hitPointWorld);
            hit.normal = NormalizeRaycastNormal(callback.m_hitNormalWorld);
            hit.distance = glm::length(hit.point - request.origin);
            hit.foliageInstanceId = queryCache.world->foliage.FindInstance(callback.m_collisionObject, callback.m_hitChildIndex);
            hitResults[index] = 1;
        }
    }

    bool Scene::RaycastByTag(const glm::vec3 &origin,
                             const glm::vec3 &direction,
                             float maxDistance,
                             const std::string &tag,
                             PhysicsRaycastHit &hit,
                             EntityID ignoredEntityId) const
    {
        hit = {};
        if (tag.empty())
        {
            return Raycast(origin, direction, maxDistance, hit, ignoredEntityId);
        }

        btVector3 from;
        btVector3 to;
        if (!BuildRaycastEndpoints(origin, direction, maxDistance, from, to))
        {
            return false;
        }

        class TaggedRayResultCallback final : public IgnoringRayResultCallback
        {
        public:
            TaggedRayResultCallback(const btVector3 &from, const btVector3 &to, EntityID ignoredEntityId, const std::string &tag)
                : IgnoringRayResultCallback(from, to, ignoredEntityId), m_tag(tag)
            {
            }

            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!IgnoringRayResultCallback::needsCollision(proxy))
                {
                    return false;
                }

                const auto *collisionObject = proxy ? static_cast<const btCollisionObject *>(proxy->m_clientObject) : nullptr;
                const auto *entity = collisionObject ? static_cast<const Entity *>(collisionObject->getUserPointer()) : nullptr;
                return HasTagInHierarchy(entity, m_tag);
            }

        private:
            const std::string &m_tag;
        };

        TaggedRayResultCallback callback(from, to, ignoredEntityId, tag);
        const bool useRuntimeWorld = m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world;
        if (useRuntimeWorld)
            m_runtimePhysicsState->world->dynamicsWorld.rayTest(from, to, callback);
        else
            GetPhysicsQueryCache().world->collisionWorld.rayTest(from, to, callback);
        if (!callback.hasHit())
        {
            return false;
        }

        auto *entity = callback.m_collisionObject
                           ? static_cast<Entity *>(callback.m_collisionObject->getUserPointer())
                           : nullptr;
        if (!entity || !HasTagInHierarchy(entity, tag))
        {
            return false;
        }

        hit.entityId = entity->GetID();
        btVector3 resolvedPoint = callback.m_hitPointWorld;
        btVector3 resolvedNormal = callback.m_hitNormalWorld;
        if (const auto *collider = entity->GetComponent<ColliderComponent>())
            IntersectBoxColliderExactly(*entity, *collider, *callback.m_collisionObject,
                                        from, to, resolvedPoint, resolvedNormal);
        hit.point = FromBullet(resolvedPoint);
        hit.normal = NormalizeRaycastNormal(resolvedNormal);
        hit.distance = glm::length(hit.point - origin);
        hit.foliageInstanceId = FindFoliageInstance(callback.m_collisionObject, callback.m_hitChildIndex, useRuntimeWorld);
        return true;
    }

    glm::vec3 Scene::MoveKinematic(Entity &entity, const glm::vec3 &displacement, float skinWidth) const
    {
        if (glm::dot(displacement, displacement) <= 0.0000000001f)
        {
            return glm::vec3(0.0f);
        }

        auto *collider = entity.GetComponent<ColliderComponent>();
        if (!collider || !collider->IsEnabled() || collider->IsTrigger())
        {
            SetEntityWorldPosition(entity, entity.GetWorldPosition() + displacement);
            return displacement;
        }

        auto &queryCache = GetPhysicsQueryCache();
        // Reuse the collision shape already owned by the query world. The old
        // path allocated and destroyed a Bullet shape for every kinematic
        // sweep (the FPS controller performs one every frame).
        btConvexShape *convexShape = nullptr;
        btTransform colliderOffset;
        colliderOffset.setIdentity();
        bool compoundShapeUnsupported = false;

        const auto resolveSweepShape = [&](btCollisionShape *shape)
        {
            convexShape = dynamic_cast<btConvexShape *>(shape);
            colliderOffset.setIdentity();
            compoundShapeUnsupported = false;
            if (convexShape)
            {
                return;
            }

            auto *compoundShape = dynamic_cast<btCompoundShape *>(shape);
            if (!compoundShape)
            {
                return;
            }

            compoundShapeUnsupported = true;
            if (compoundShape->getNumChildShapes() == 1)
            {
                convexShape = dynamic_cast<btConvexShape *>(compoundShape->getChildShape(0));
                if (convexShape)
                {
                    colliderOffset = compoundShape->getChildTransform(0);
                    compoundShapeUnsupported = false;
                }
            }
        };

        for (auto &body : queryCache.world->bodies)
        {
            if (body.entity == &entity)
            {
                resolveSweepShape(body.shape ? body.shape->Get() : nullptr);
                break;
            }
        }

        BulletShapeData fallbackShapeData;
        if (!convexShape)
        {
            fallbackShapeData = detail::BuildColliderShape(entity, *collider);
            resolveSweepShape(fallbackShapeData.shape.get());
        }
        if (!convexShape)
        {
            // Compound colliders cannot safely use the unchecked movement path:
            // doing so bypasses collision detection entirely. Multi-child or
            // non-convex compound shapes need a dedicated sweep implementation.
            if (compoundShapeUnsupported)
            {
                return glm::vec3(0.0f);
            }
            SetEntityWorldPosition(entity, entity.GetWorldPosition() + displacement);
            return displacement;
        }

        const glm::vec3 startPosition = entity.GetWorldPosition();
        glm::vec3 currentPosition = startPosition;
        glm::vec3 remaining = displacement;
        const btQuaternion rotation = ToBulletRotation(entity.GetWorldTransform());
        skinWidth = std::max(skinWidth, 0.0f);

        for (int iteration = 0; iteration < 4; ++iteration)
        {
            const float remainingLength = glm::length(remaining);
            if (remainingLength <= 0.00001f)
            {
                break;
            }

            btTransform entityFrom;
            entityFrom.setIdentity();
            entityFrom.setOrigin(ToBullet(currentPosition));
            entityFrom.setRotation(rotation);

            btTransform entityTo;
            entityTo.setIdentity();
            entityTo.setOrigin(ToBullet(currentPosition + remaining));
            entityTo.setRotation(rotation);

            // Offset colliders are represented by a one-child compound shape.
            // Sweep the child in collider space, while retaining currentPosition
            // as the entity origin so the result is converted back implicitly.
            const btTransform from = entityFrom * colliderOffset;
            const btTransform to = entityTo * colliderOffset;

            IgnoringConvexResultCallback callback(from.getOrigin(), to.getOrigin(), entity.GetID());
            queryCache.world->collisionWorld.convexSweepTest(convexShape, from, to, callback);
            if (!callback.hasHit())
            {
                currentPosition += remaining;
                break;
            }

            const float safeFraction = std::max(callback.m_closestHitFraction - skinWidth / remainingLength, 0.0f);
            currentPosition += remaining * safeFraction;

            glm::vec3 hitNormal = FromBullet(callback.m_hitNormalWorld);
            const float normalLength = glm::length(hitNormal);
            if (normalLength <= 0.00001f)
            {
                break;
            }

            hitNormal /= normalLength;
            const glm::vec2 horizontalRemaining(remaining.x, remaining.z);
            const bool downwardOnly = remaining.y < 0.0f &&
                                      glm::dot(horizontalRemaining, horizontalRemaining) <= 0.0000001f;
            const auto *rigidbody = entity.GetComponent<RigidbodyComponent>();
            const float friction = rigidbody ? rigidbody->GetFriction() : 1.5f;
            const float minimumSupportNormalY = 1.0f / std::sqrt(1.0f + friction * friction);
            if (downwardOnly && hitNormal.y >= minimumSupportNormalY)
            {
                // A grounding/gravity sweep should stop on a walkable surface.
                // Coulomb friction can hold while tan(slope) <= friction;
                // otherwise projection intentionally permits downhill sliding.
                break;
            }

            // Continue from the position we actually advanced to. Using the raw
            // hit fraction here discarded the skin-width portion on every
            // contact, causing frame- and surface-dependent movement speed.
            const glm::vec3 untraveled = remaining * (1.0f - safeFraction);
            remaining = untraveled - hitNormal * glm::dot(untraveled, hitNormal);
        }

        SetEntityWorldPosition(entity, currentPosition);
        SyncPhysicsQueryTransform(entity);
        return currentPosition - startPosition;
    }

    bool Scene::AddRigidbodyForce(EntityID entityId,
                                  const glm::vec3 &value,
                                  bool impulse,
                                  std::optional<glm::vec3> worldPosition)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) ||
            (worldPosition && (!std::isfinite(worldPosition->x) ||
                               !std::isfinite(worldPosition->y) ||
                               !std::isfinite(worldPosition->z))))
        {
            return false;
        }

        auto *entity = FindEntityByID(entityId);
        auto *rigidbody = entity ? entity->GetComponent<RigidbodyComponent>() : nullptr;
        auto *collider = entity ? entity->GetComponent<ColliderComponent>() : nullptr;
        if (!entity || !entity->IsActive() || !rigidbody || !rigidbody->IsEnabled() || rigidbody->IsKinematic() ||
            !collider || !collider->IsEnabled() || collider->IsTrigger())
        {
            return false;
        }

        if (m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world)
        {
            auto &bodies = m_runtimePhysicsState->world->bodies;
            const auto bodyIterator = std::find_if(bodies.begin(), bodies.end(),
                                                   [entityId](const BulletStepBody &body)
                                                   {
                                                       return body.entityId == entityId && body.dynamic && body.body;
                                                   });
            if (bodyIterator != bodies.end())
            {
                if (!impulse && !bodyIterator->body->isActive())
                    return true;
                if (impulse)
                    bodyIterator->body->activate(true);

                const btVector3 nativeValue = ToBullet(value);
                const btVector3 relativePosition = worldPosition
                                                       ? ToBullet(*worldPosition) - bodyIterator->body->getCenterOfMassPosition()
                                                       : btVector3(0.0f, 0.0f, 0.0f);
                if (impulse)
                {
                    if (worldPosition)
                        bodyIterator->body->applyImpulse(nativeValue, relativePosition);
                    else
                        bodyIterator->body->applyCentralImpulse(nativeValue);
                }
                else
                {
                    if (worldPosition)
                        bodyIterator->body->applyForce(nativeValue, relativePosition);
                    else
                        bodyIterator->body->applyCentralForce(nativeValue);
                }
                return true;
            }
        }

        m_pendingRigidbodyForces.push_back(PendingRigidbodyForce{
            .entityId = entityId,
            .value = value,
            .worldPosition = worldPosition,
            .impulse = impulse,
        });
        return true;
    }

    bool Scene::GetRigidbodyVelocityAtPoint(EntityID entityId,
                                            const glm::vec3 &worldPosition,
                                            glm::vec3 &velocity) const
    {
        velocity = glm::vec3(0.0f);
        if (m_runtimePhysicsState && m_runtimePhysicsState->world)
        {
            for (const auto &stepBody : m_runtimePhysicsState->world->bodies)
            {
                if (stepBody.entityId != entityId || !stepBody.dynamic || !stepBody.body)
                    continue;
                const btVector3 relativePosition = ToBullet(worldPosition) - stepBody.body->getCenterOfMassPosition();
                velocity = FromBullet(stepBody.body->getVelocityInLocalPoint(relativePosition));
                return true;
            }
        }

        auto *entity = FindEntityByID(entityId);
        auto *rigidbody = entity ? entity->GetComponent<RigidbodyComponent>() : nullptr;
        if (!entity || !rigidbody)
            return false;
        const glm::vec3 relativePosition = worldPosition - entity->GetWorldPosition();
        velocity = rigidbody->GetVelocity() + glm::cross(rigidbody->GetAngularVelocity(), relativePosition);
        return true;
    }

    Entity *Scene::SpawnDecal(const PhysicsRaycastHit &hit,
                              const std::string &materialAssetReference,
                              const glm::vec2 &size,
                              float depth,
                              float lifetime,
                              float fadeDuration)
    {
        if (materialAssetReference.empty() || glm::length2(hit.normal) < 0.000001f)
            return nullptr;

        const glm::vec3 normal = glm::normalize(hit.normal);
        const float safeDepth = std::max(depth, 0.001f);
        auto entity = std::make_unique<Entity>(EntityConfig{.name = "Decal"});
        Entity *decalEntity = entity.get();
        // The projector's +Z axis points away from the receiving surface. Put
        // almost all of its depth behind the collision point, leaving only a
        // small bias in front to cover numerical differences between collision
        // and render geometry (notably terrain heightfields and foliage
        // collision proxies).
        decalEntity->SetPosition(hit.point - normal * (safeDepth * 0.5f - 0.001f));
        const glm::quat orientation = glm::rotation(glm::vec3(0.0f, 0.0f, 1.0f), normal);
        decalEntity->SetRotation(glm::degrees(glm::eulerAngles(orientation)));
        decalEntity->SetScale(glm::vec3(glm::max(size, glm::vec2(0.001f)), safeDepth));
        decalEntity->CreateComponent<DecalComponent>(DecalComponentConfig{
            .materialAssetReference = materialAssetReference,
            .lifetime = lifetime,
            .fadeDuration = fadeDuration,
        });
        return AddEntity(std::move(entity));
    }

    void Scene::SynchronizeDynamicBodiesFromEntities()
    {
        if (!m_runtimePhysicsState || !m_runtimePhysicsState->world)
            return;
        auto &runtimeWorld = *m_runtimePhysicsState->world;
        for (auto &stepBody : runtimeWorld.bodies)
        {
            if (!stepBody.body || !stepBody.entity || !stepBody.dynamic)
                continue;
            if (stepBody.entity->GetTransformRevision() != stepBody.synchronizedTransformRevision)
            {
                const btTransform requestedTransform =
                    EntityToBodyTransform(*stepBody.entity, stepBody.centerOfMassOffset);
                stepBody.body->setWorldTransform(requestedTransform);
                if (stepBody.motionState)
                    stepBody.motionState->setWorldTransform(requestedTransform);
                stepBody.body->setInterpolationWorldTransform(requestedTransform);
                stepBody.body->activate(true);
                runtimeWorld.dynamicsWorld.updateSingleAabb(stepBody.body.get());
                stepBody.synchronizedTransformRevision = stepBody.entity->GetTransformRevision();
            }

            if (stepBody.rigidbody &&
                stepBody.rigidbody->GetVelocityRevision() != stepBody.synchronizedVelocityRevision)
            {
                const btVector3 requestedLinearVelocity = ToBullet(stepBody.rigidbody->GetVelocity());
                const btVector3 requestedAngularVelocity = stepBody.rigidbody->HasFreezeRotation()
                                                               ? btVector3(0.0f, 0.0f, 0.0f)
                                                               : ToBullet(stepBody.rigidbody->GetAngularVelocity());
                if ((requestedLinearVelocity - stepBody.body->getLinearVelocity()).length2() > btScalar(1.0e-8f))
                    stepBody.body->setLinearVelocity(requestedLinearVelocity);
                if ((requestedAngularVelocity - stepBody.body->getAngularVelocity()).length2() > btScalar(1.0e-8f))
                    stepBody.body->setAngularVelocity(requestedAngularVelocity);
                stepBody.synchronizedVelocityRevision = stepBody.rigidbody->GetVelocityRevision();
            }
        }
    }

    bool Scene::BeginPhysicsResimulationStep()
    {
        if (!m_runtimeStarted || m_inFixedScriptUpdate)
            return false;
        if (!m_runtimePhysicsState || !m_runtimePhysicsState->world)
            return false;
        // Rewound bodies move now, so forces applied in the scope use their rewound centres of mass.
        SynchronizeDynamicBodiesFromEntities();
        m_inFixedScriptUpdate = true;
        return true;
    }

    void Scene::EndPhysicsResimulationStep()
    {
        if (!m_inFixedScriptUpdate)
            return;
        m_inFixedScriptUpdate = false;
        StepPhysics(kFixedPhysicsStep);
    }

    void Scene::ForgetCollisionContacts(EntityID entityId)
    {
        std::erase_if(m_activeCollisionPairs, [entityId](uint64_t key)
        {
            const auto [first, second] = DecodeCollisionPairKey(key);
            return first == entityId || second == entityId;
        });
    }

    void Scene::StepPhysics(float deltaTime)
    {
        if (!m_runtimeStarted)
        {
            return;
        }

        constexpr float fixedPhysicsStep = 1.0f / 60.0f;
        constexpr int maximumPhysicsSubstepsPerFrame = 8;
        const float step = std::clamp(
            deltaTime,
            0.0f,
            fixedPhysicsStep * static_cast<float>(maximumPhysicsSubstepsPerFrame));
        if (step <= 0.0f)
        {
            return;
        }

        m_runtimeComponents->Refresh(m_rootEntities);
        bool rebuildRuntimePhysics = !m_runtimePhysicsState || !m_runtimePhysicsState->world;
        std::vector<Entity *> physicsEntities;
        physicsEntities.reserve(m_runtimeComponents->colliders.size());
        for (auto *collider : m_runtimeComponents->colliders)
        {
            auto *entity = collider->GetOwner();
            if (RuntimeComponentIndex::Active(collider) && !collider->IsTrigger() && !FindActiveRagdollOwner(entity))
                physicsEntities.push_back(entity);
        }
        std::vector<AnimationComponent *> activeRagdolls;
        for (auto *animation : m_runtimeComponents->animations)
            if (RuntimeComponentIndex::Active(animation) && animation->IsRagdollEnabled() &&
                FindRagdollMesh(animation->GetOwner(), animation))
                activeRagdolls.push_back(animation);

        if (!rebuildRuntimePhysics)
        {
            auto &world = *m_runtimePhysicsState->world;
            // Spawns, removals and reconfigured colliders replace only their own bodies: every other body keeps its
            // shape, contacts and simulation state.
            m_physicsSyncStats.simulationBodiesCreated += ReconcileEntityBodies(
                world.bodies, physicsEntities, "Physics simulation membership update", RuntimeStepBodySignature,
                [&](Entity &entity, uint64_t signature)
                { return CreateRuntimeStepBody(entity, signature, world.dynamicsWorld, *m_collisionShapes); },
                [&](BulletStepBody &body)
                {
                    if (body.body)
                        world.dynamicsWorld.removeRigidBody(body.body.get());
                });

            // Ragdolls are built against the whole world, so a ragdoll change still replaces it; the shape cache
            // keeps that cheap.
            {
                const auto &existingRagdolls = m_runtimePhysicsState->world->ragdolls;
                if (existingRagdolls.size() != activeRagdolls.size())
                {
                    std::ostringstream message;
                    message << "[Ragdoll] rebuilding: ragdoll count stored=" << existingRagdolls.size()
                            << " discovered=" << activeRagdolls.size();
                    LogRagdollDiagnostic(message.str());
                    rebuildRuntimePhysics = true;
                }
                for (size_t index = 0; !rebuildRuntimePhysics && index < activeRagdolls.size(); ++index)
                {
                    auto *currentMeshComponent = FindRagdollMesh(activeRagdolls[index]->GetOwner(), activeRagdolls[index]);
                    auto *currentMesh = currentMeshComponent ? currentMeshComponent->GetMesh() : nullptr;
                    if (existingRagdolls[index].animation != activeRagdolls[index] ||
                        existingRagdolls[index].revision != activeRagdolls[index]->GetRagdollRevision() ||
                        !currentMesh || existingRagdolls[index].skeleton != &currentMesh->GetSkeleton())
                    {
                        std::ostringstream message;
                        message << "[Ragdoll] rebuilding: ragdoll changed index=" << index
                                << " entity=" << activeRagdolls[index]->GetOwner()->GetID()
                                << " animationChanged=" << (existingRagdolls[index].animation != activeRagdolls[index])
                                << " revisionChanged="
                                << (existingRagdolls[index].revision != activeRagdolls[index]->GetRagdollRevision())
                                << " meshMissing=" << (!currentMesh)
                                << " skeletonChanged="
                                << (currentMesh && existingRagdolls[index].skeleton != &currentMesh->GetSkeleton());
                        LogRagdollDiagnostic(message.str());
                        rebuildRuntimePhysics = true;
                    }
                }
            }
        }

        if (rebuildRuntimePhysics)
        {
            core::CpuScope rebuildScope("Physics body world rebuild", core::CpuCategory::Physics);
            std::vector<Entity *> entities;
            for (auto *rootEntity : m_rootEntities)
                CollectActiveEntities(rootEntity, entities);
            RebuildRuntimePhysicsState(physicsEntities, entities);
        }

        if (!m_runtimePhysicsState || !m_runtimePhysicsState->world)
        {
            return;
        }

        auto &runtimeWorld = *m_runtimePhysicsState->world;
        SynchronizeFoliageBodies(runtimeWorld.foliage, runtimeWorld.dynamicsWorld, m_foliageComponents);
        SynchronizeDynamicBodiesFromEntities();
        for (auto &stepBody : runtimeWorld.bodies)
        {
            if (!stepBody.body || !stepBody.entity || stepBody.dynamic)
            {
                continue;
            }

            const auto transformRevision = stepBody.entity->GetTransformRevision();
            const bool revisionChanged = transformRevision != stepBody.synchronizedTransformRevision;
            const btTransform transform = revisionChanged
                                              ? EntityToBodyTransform(*stepBody.entity, stepBody.centerOfMassOffset)
                                              : stepBody.body->getWorldTransform();
            stepBody.synchronizedTransformRevision = transformRevision;
            const bool transformChanged = revisionChanged && !(stepBody.body->getWorldTransform() == transform);
            if (!transformChanged)
            {
                // Static and stationary kinematic bodies are already present in
                // Bullet's broadphase. Updating their transform and AABB again
                // creates avoidable broadphase work every fixed step.
                if (stepBody.rigidbody && stepBody.rigidbody->IsKinematic())
                {
                    stepBody.body->setLinearVelocity(ToBullet(stepBody.rigidbody->GetVelocity()));
                    stepBody.body->setAngularVelocity(stepBody.rigidbody->HasFreezeRotation()
                                                          ? btVector3(0.0f, 0.0f, 0.0f)
                                                          : ToBullet(stepBody.rigidbody->GetAngularVelocity()));
                }
                continue;
            }
            stepBody.body->setWorldTransform(transform);
            if (stepBody.motionState)
            {
                stepBody.motionState->setWorldTransform(transform);
            }
            stepBody.body->setInterpolationWorldTransform(transform);

            if (stepBody.rigidbody && stepBody.rigidbody->IsKinematic())
            {
                stepBody.body->setLinearVelocity(ToBullet(stepBody.rigidbody->GetVelocity()));
                stepBody.body->setAngularVelocity(stepBody.rigidbody->HasFreezeRotation() ? btVector3(0.0f, 0.0f, 0.0f) : ToBullet(stepBody.rigidbody->GetAngularVelocity()));
            }
            else
            {
                stepBody.body->setLinearVelocity(btVector3(0.0f, 0.0f, 0.0f));
                stepBody.body->setAngularVelocity(btVector3(0.0f, 0.0f, 0.0f));
            }

            runtimeWorld.dynamicsWorld.updateSingleAabb(stepBody.body.get());
        }

        for (auto &ragdoll : runtimeWorld.ragdolls)
        {
            if (!ragdoll.animation)
                continue;

            auto *controller = ragdoll.animation->GetOwner()->GetComponent<ActiveRagdollComponent>();
            const bool activelyDriven = controller && controller->IsEnabled() && ragdoll.meshComponent &&
                                        ragdoll.meshComponent->GetMesh() && ragdoll.skeleton;
            if (activelyDriven)
            {
                for (auto &part : ragdoll.parts)
                    part.body->activate(true);
                auto *mesh = ragdoll.meshComponent->GetMesh();
                const auto animatedSkin = ragdoll.animation->GetAnimatedJointMatrices(
                    *ragdoll.skeleton, mesh->GetAnimationNodes());
                if (animatedSkin.size() == ragdoll.skeleton->joints.size())
                {
                    std::vector<btTransform> targetBodies(ragdoll.parts.size());
                    const glm::mat4 ownerWorld = ragdoll.meshComponent->GetOwner()->GetWorldTransform() *
                                                 ragdoll.meshComponent->GetMeshOffsetTransform();
                    for (size_t partIndex = 0; partIndex < ragdoll.parts.size(); ++partIndex)
                    {
                        const size_t jointIndex = ragdoll.parts[partIndex].jointIndex;
                        const auto &joint = ragdoll.skeleton->joints[jointIndex];
                        const glm::mat4 jointGlobal = glm::inverse(joint.inverseRootMatrix) * animatedSkin[jointIndex] *
                                                      glm::inverse(joint.inverseBindMatrix);
                        const glm::mat4 targetBody = ownerWorld * jointGlobal * glm::inverse(ragdoll.parts[partIndex].jointFromBody);
                        targetBodies[partIndex].setIdentity();
                        targetBodies[partIndex].setOrigin(ToBullet(glm::vec3(targetBody[3])));
                        targetBodies[partIndex].setRotation(ToBulletRotation(targetBody));
                    }

                    if (!ragdoll.parts.empty())
                    {
                        auto *root = ragdoll.parts.front().body.get();
                        const btScalar mass = root->getInvMass() > 0.0f ? 1.0f / root->getInvMass() : 0.0f;
                        btVector3 force = (targetBodies.front().getOrigin() - root->getCenterOfMassPosition()) *
                                              (controller->GetPositionStrength() * mass) -
                                          root->getLinearVelocity() * (controller->GetDamping() * mass);
                        const btScalar forceLength = force.length();
                        if (forceLength > controller->GetMaxForce() && forceLength > SIMD_EPSILON)
                            force *= controller->GetMaxForce() / forceLength;
                        root->applyCentralForce(force);

                        btQuaternion rotationError = targetBodies.front().getRotation() * root->getOrientation().inverse();
                        rotationError.normalize();
                        if (rotationError.w() < 0.0f)
                            rotationError = btQuaternion(-rotationError.x(), -rotationError.y(), -rotationError.z(), -rotationError.w());
                        const btScalar angle = rotationError.getAngle();
                        const btVector3 axis = angle > SIMD_EPSILON ? rotationError.getAxis() : btVector3(0, 0, 0);
                        btVector3 torque = axis * (angle * controller->GetRotationStrength()) -
                                           root->getAngularVelocity() * controller->GetDamping();
                        const btScalar torqueLength = torque.length();
                        if (torqueLength > controller->GetMaxTorque() && torqueLength > SIMD_EPSILON)
                            torque *= controller->GetMaxTorque() / torqueLength;
                        root->applyTorque(torque);
                    }

                    for (size_t constraintIndex = 0; constraintIndex < ragdoll.constraints.size(); ++constraintIndex)
                    {
                        auto *constraint = static_cast<btGeneric6DofSpring2Constraint *>(ragdoll.constraints[constraintIndex].get());
                        const size_t parentPart = ragdoll.constraintParentParts[constraintIndex];
                        const size_t childPart = ragdoll.constraintChildParts[constraintIndex];
                        const btTransform frameA = targetBodies[parentPart] * constraint->getFrameOffsetA();
                        const btTransform frameB = targetBodies[childPart] * constraint->getFrameOffsetB();
                        btVector3 targetAngles(0, 0, 0);
                        btGeneric6DofSpring2Constraint::matrixToEulerXYZ(
                            (frameA.inverse() * frameB).getBasis(), targetAngles);
                        for (int axis = 3; axis < 6; ++axis)
                        {
                            constraint->enableMotor(axis, true);
                            constraint->setServo(axis, true);
                            constraint->setServoTarget(axis, targetAngles[axis - 3]);
                            constraint->setMaxMotorForce(axis, controller->GetMaxTorque());
                        }
                    }
                }
            }
            else if (!ragdoll.muscles.empty())
            {
                // Humanoid muscles: tone follows the ragdoll's age, and the
                // tuning component may change the whole-body values live.
                ragdoll.age += step;
                ApplyRagdollTuning(ragdoll.profile, ragdoll.animation->GetOwner()->GetComponent<RagdollTuningComponent>());
                const float tone = ragdoll.profile.tone.At(ragdoll.age);
                for (size_t constraintIndex = 0; constraintIndex < ragdoll.constraints.size(); ++constraintIndex)
                    detail::DriveRagdollMuscle(*static_cast<btGeneric6DofSpring2Constraint *>(ragdoll.constraints[constraintIndex].get()),
                                               ragdoll.muscles[constraintIndex], ragdoll.profile, tone);
            }
            else
            {
                for (auto &constraintBase : ragdoll.constraints)
                {
                    auto *constraint = static_cast<btGeneric6DofSpring2Constraint *>(constraintBase.get());
                    for (int axis = 3; axis < 6; ++axis)
                    {
                        constraint->setServo(axis, false);
                        constraint->setTargetVelocity(axis, 0.0f);
                        constraint->setMaxMotorForce(axis, kDefaultRagdollJointTuning.angularFrictionForce);
                    }
                }
            }
            const glm::vec3 impulse = ragdoll.animation->ConsumeRagdollImpulse();
            if (glm::dot(impulse, impulse) <= 0.0f)
                continue;
            float totalMass = 0.0f;
            for (const auto &part : ragdoll.parts)
                totalMass += part.body->getInvMass() > 0.0f ? 1.0f / part.body->getInvMass() : 0.0f;
            for (auto &part : ragdoll.parts)
            {
                const float mass = part.body->getInvMass() > 0.0f ? 1.0f / part.body->getInvMass() : 0.0f;
                part.body->activate(true);
                part.body->applyCentralImpulse(ToBullet(impulse * (totalMass > 0.0f ? mass / totalMass : 0.0f)));
            }
        }

        for (const auto &pendingForce : m_pendingRigidbodyForces)
        {
            const auto bodyIterator = std::find_if(runtimeWorld.bodies.begin(), runtimeWorld.bodies.end(),
                                                   [&](const BulletStepBody &stepBody)
                                                   {
                                                       return stepBody.entityId == pendingForce.entityId &&
                                                              stepBody.dynamic && stepBody.body;
                                                   });
            if (bodyIterator == runtimeWorld.bodies.end())
            {
                continue;
            }

            const btVector3 force = ToBullet(pendingForce.value);
            const bool hasWorldPosition = pendingForce.worldPosition.has_value();
            const btVector3 relativePosition = hasWorldPosition
                                                   ? ToBullet(*pendingForce.worldPosition) -
                                                         bodyIterator->body->getCenterOfMassPosition()
                                                   : btVector3(0.0f, 0.0f, 0.0f);
            if (pendingForce.impulse)
            {
                bodyIterator->body->activate(true);
                if (hasWorldPosition)
                {
                    bodyIterator->body->applyImpulse(force, relativePosition);
                }
                else
                {
                    bodyIterator->body->applyCentralImpulse(force);
                }
            }
            else
            {
                // Continuous support forces should not wake a body that Bullet
                // has already settled. Input and other discrete events use an
                // impulse to wake it before new forces are evaluated.
                if (!bodyIterator->body->isActive())
                {
                    continue;
                }
                if (hasWorldPosition)
                {
                    bodyIterator->body->applyForce(force, relativePosition);
                }
                else
                {
                    bodyIterator->body->applyCentralForce(force);
                }
            }
        }
        m_pendingRigidbodyForces.clear();

        {
            core::CpuScope simulationScope("Physics Bullet simulation", core::CpuCategory::Physics);
            runtimeWorld.dynamicsWorld.stepSimulation(step, maximumPhysicsSubstepsPerFrame, fixedPhysicsStep);
        }

        for (auto &ragdoll : runtimeWorld.ragdolls)
        {
            if (!ragdoll.animation || !ragdoll.meshComponent || !ragdoll.meshComponent->GetMesh() ||
                !ragdoll.skeleton || ragdoll.jointToPart.size() != ragdoll.skeleton->joints.size())
                continue;
            const auto animatedSkin = ragdoll.animation->GetAnimatedJointMatrices(
                *ragdoll.skeleton, ragdoll.meshComponent->GetMesh()->GetAnimationNodes());
            if (animatedSkin.size() != ragdoll.skeleton->joints.size())
            {
                std::ostringstream message;
                message << "[Ragdoll] pose extraction skipped entity="
                        << ragdoll.animation->GetOwner()->GetID() << ": animated pose has "
                        << animatedSkin.size() << " matrices for "
                        << ragdoll.skeleton->joints.size() << " joints";
                LogRagdollDiagnostic(message.str());
                continue;
            }

            const glm::mat4 inverseOwnerWorld = glm::inverse(
                ragdoll.meshComponent->GetOwner()->GetWorldTransform() *
                ragdoll.meshComponent->GetMeshOffsetTransform());
            std::vector<glm::mat4> animatedGlobals(animatedSkin.size(), glm::mat4(1.0f));
            std::vector<glm::mat4> physicsGlobals(animatedSkin.size(), glm::mat4(1.0f));
            std::vector<uint8_t> evaluated(animatedSkin.size(), 0);
            for (size_t jointIndex = 0; jointIndex < animatedSkin.size(); ++jointIndex)
            {
                const auto &joint = ragdoll.skeleton->joints[jointIndex];
                animatedGlobals[jointIndex] = glm::inverse(joint.inverseRootMatrix) * animatedSkin[jointIndex] *
                                              glm::inverse(joint.inverseBindMatrix);
            }

            std::function<glm::mat4(size_t)> evaluatePhysicsGlobal = [&](size_t jointIndex) -> glm::mat4
            {
                if (evaluated[jointIndex])
                    return physicsGlobals[jointIndex];
                evaluated[jointIndex] = 1;
                const int partIndex = ragdoll.jointToPart[jointIndex];
                if (partIndex >= 0)
                {
                    const auto &part = ragdoll.parts[static_cast<size_t>(partIndex)];
                    const glm::mat4 jointWorld = FromBulletTransform(part.body->getWorldTransform()) * part.jointFromBody;
                    physicsGlobals[jointIndex] = inverseOwnerWorld * jointWorld;
                    return physicsGlobals[jointIndex];
                }

                const int parent = ragdoll.skeleton->joints[jointIndex].parentJointIndex;
                if (parent < 0)
                {
                    physicsGlobals[jointIndex] = animatedGlobals[jointIndex];
                    return physicsGlobals[jointIndex];
                }
                const glm::mat4 animatedLocal = glm::inverse(animatedGlobals[static_cast<size_t>(parent)]) *
                                                animatedGlobals[jointIndex];
                physicsGlobals[jointIndex] = evaluatePhysicsGlobal(static_cast<size_t>(parent)) * animatedLocal;
                return physicsGlobals[jointIndex];
            };

            std::vector<glm::mat4> skinMatrices(animatedSkin.size(), glm::mat4(1.0f));
            for (size_t jointIndex = 0; jointIndex < skinMatrices.size(); ++jointIndex)
            {
                const auto &joint = ragdoll.skeleton->joints[jointIndex];
                skinMatrices[jointIndex] = joint.inverseRootMatrix * evaluatePhysicsGlobal(jointIndex) *
                                           joint.inverseBindMatrix;
            }
            ragdoll.animation->SetRagdollPhysicsPose(*ragdoll.skeleton, std::move(skinMatrices));
            ++ragdoll.simulatedStepCount;
            if (ragdoll.simulatedStepCount == 10 && !ragdoll.parts.empty())
            {
                const btVector3 displacement = ragdoll.parts.front().body->getCenterOfMassPosition() -
                                               ragdoll.initialRootPosition;
                std::ostringstream message;
                message << "[Ragdoll] after 10 steps entity=" << ragdoll.animation->GetOwner()->GetID()
                        << " rootDelta=(" << displacement.x() << ',' << displacement.y() << ','
                        << displacement.z() << ") active="
                        << ragdoll.parts.front().body->isActive();
                LogRagdollDiagnostic(message.str());
            }
            if (!ragdoll.loggedPosePublication)
            {
                std::ostringstream message;
                message << "[Ragdoll] published physics pose entity="
                        << ragdoll.animation->GetOwner()->GetID() << " matrices="
                        << ragdoll.skeleton->joints.size();
                LogRagdollDiagnostic(message.str());
                ragdoll.loggedPosePublication = true;
            }
        }

        std::unordered_map<uint64_t, CollisionContact> currentCollisionPairs;
        const int manifoldCount = runtimeWorld.dynamicsWorld.getDispatcher()->getNumManifolds();
        for (int manifoldIndex = 0; manifoldIndex < manifoldCount; ++manifoldIndex)
        {
            auto *manifold = runtimeWorld.dynamicsWorld.getDispatcher()->getManifoldByIndexInternal(manifoldIndex);
            if (!manifold || manifold->getNumContacts() <= 0)
            {
                continue;
            }

            const auto *bodyA = static_cast<const btRigidBody *>(manifold->getBody0());
            const auto *bodyB = static_cast<const btRigidBody *>(manifold->getBody1());
            auto *entityA = bodyA ? static_cast<Entity *>(bodyA->getUserPointer()) : nullptr;
            auto *entityB = bodyB ? static_cast<Entity *>(bodyB->getUserPointer()) : nullptr;
            if (!entityA || !entityB || entityA == entityB)
            {
                continue;
            }

            // The deepest touching point describes the contact; impulses add up over the manifold.
            bool hasContact = false;
            CollisionContact contact;
            float deepest = 0.0f;
            for (int contactIndex = 0; contactIndex < manifold->getNumContacts(); ++contactIndex)
            {
                const auto &point = manifold->getContactPoint(contactIndex);
                if (point.getDistance() > 0.0f)
                    continue;
                contact.impulse += static_cast<float>(point.getAppliedImpulse());
                if (!hasContact || point.getDistance() < deepest)
                {
                    deepest = point.getDistance();
                    contact.point = FromBullet(point.getPositionWorldOnB());
                    // m_normalWorldOnB points from B towards A: B's surface normal as seen by A.
                    contact.normal = FromBullet(point.m_normalWorldOnB);
                }
                hasContact = true;
            }

            if (hasContact)
            {
                // Stored from the lower ID's point of view (MakeCollisionPairKey orders the pair that way).
                if (entityA->GetID() > entityB->GetID())
                    contact.normal = -contact.normal;
                auto [existing, inserted] = currentCollisionPairs.try_emplace(MakeCollisionPairKey(entityA->GetID(), entityB->GetID()), contact);
                if (!inserted)
                    existing->second.impulse += contact.impulse;
            }
        }

        for (auto &stepBody : runtimeWorld.bodies)
        {
            SyncBodyBackToEntity(stepBody);
            if (stepBody.dynamic && stepBody.entity)
                SyncPhysicsQueryTransform(*stepBody.entity);
        }

        DispatchCollisionEvents(std::move(currentCollisionPairs));
        UpdateTriggers();
    }

    void Scene::DispatchCollisionEvents(std::unordered_map<uint64_t, CollisionContact> currentCollisionPairs)
    {
        std::unordered_set<uint64_t> currentKeys;
        currentKeys.reserve(currentCollisionPairs.size());
        for (const auto &[pairKey, contact] : currentCollisionPairs)
        {
            currentKeys.insert(pairKey);
            if (m_activeCollisionPairs.contains(pairKey))
            {
                continue;
            }

            const auto [firstId, secondId] = DecodeCollisionPairKey(pairKey);
            NotifyCollision(FindEntityByID(firstId), secondId, true, contact);
            CollisionContact mirrored = contact;
            mirrored.normal = -contact.normal;
            NotifyCollision(FindEntityByID(secondId), firstId, true, mirrored);
        }

        for (const auto pairKey : m_activeCollisionPairs)
        {
            if (currentKeys.contains(pairKey))
            {
                continue;
            }

            const auto [firstId, secondId] = DecodeCollisionPairKey(pairKey);
            NotifyCollision(FindEntityByID(firstId), secondId, false);
            NotifyCollision(FindEntityByID(secondId), firstId, false);
        }

        m_activeCollisionPairs = std::move(currentKeys);
    }

    struct Scene::TriggerState
    {
        struct Shape
        {
            SharedBulletShape shape;
            uint64_t signature = 0;
        };
        std::unordered_map<EntityID, Shape> shapes;
        // (trigger << 32) | other: ordered, unlike collision pairs.
        std::unordered_set<uint64_t> activePairs;
    };

    void Scene::UpdateTriggers()
    {
        if (!m_runtimePhysicsState || !m_runtimePhysicsState->world)
            return;
        if (!m_triggerState)
            m_triggerState = std::make_unique<TriggerState>();
        auto &state = *m_triggerState;
        auto &world = m_runtimePhysicsState->world->dynamicsWorld;

        std::unordered_set<uint64_t> currentPairs;
        std::unordered_set<EntityID> liveTriggers;
        for (auto *collider : m_runtimeComponents->colliders)
        {
            if (!RuntimeComponentIndex::Active(collider) || !collider->IsTrigger())
                continue;
            auto *trigger = collider->GetOwner();
            if (!trigger)
                continue;
            liveTriggers.insert(trigger->GetID());
            auto &shape = state.shapes[trigger->GetID()];
            const auto signature = ComputeRuntimePhysicsBodySignature(*trigger, *collider, trigger->GetComponent<RigidbodyComponent>());
            if (!shape.shape || shape.signature != signature)
            {
                shape.shape = m_collisionShapes->Acquire(*trigger, *collider);
                shape.signature = signature;
            }
            if (!shape.shape)
                continue;

            btCollisionObject probe;
            probe.setCollisionShape(shape.shape->Get());
            btTransform transform;
            transform.setIdentity();
            transform.setOrigin(ToBullet(trigger->GetWorldPosition()));
            transform.setRotation(ToBulletRotation(trigger->GetWorldTransform()));
            probe.setWorldTransform(transform);

            // Moving bodies only (dynamic or kinematic): level geometry resting inside a volume is not an event.
            class Overlaps final : public btCollisionWorld::ContactResultCallback
            {
            public:
                Overlaps(EntityID triggerId, const btCollisionObject *probe) : triggerId(triggerId), probe(probe) {}
                bool needsCollision(btBroadphaseProxy *proxy) const override
                {
                    if (!ContactResultCallback::needsCollision(proxy))
                        return false;
                    const auto *object = static_cast<const btCollisionObject *>(proxy->m_clientObject);
                    return object && object != probe && !object->isStaticObject() &&
                           !IsEntityOrDescendantOf(static_cast<const Entity *>(object->getUserPointer()), triggerId);
                }
                btScalar addSingleResult(btManifoldPoint &point, const btCollisionObjectWrapper *a, int, int,
                                         const btCollisionObjectWrapper *b, int, int) override
                {
                    if (point.getDistance() > 0.0f)
                        return 0;
                    const auto *other = a->getCollisionObject() == probe ? b->getCollisionObject() : a->getCollisionObject();
                    if (const auto *entity = static_cast<const Entity *>(other->getUserPointer()))
                        others.insert(entity->GetID());
                    return 0;
                }
                EntityID triggerId;
                const btCollisionObject *probe;
                std::unordered_set<EntityID> others;
            } overlaps(trigger->GetID(), &probe);
            world.contactTest(&probe, overlaps);
            for (const auto otherId : overlaps.others)
                currentPairs.insert((static_cast<uint64_t>(trigger->GetID()) << 32) | otherId);
        }
        std::erase_if(state.shapes, [&](const auto &entry) { return !liveTriggers.contains(entry.first); });

        const auto split = [](uint64_t key) { return std::pair{static_cast<EntityID>(key >> 32), static_cast<EntityID>(key & 0xffffffffu)}; };
        for (const auto key : currentPairs)
        {
            if (state.activePairs.contains(key))
                continue;
            const auto [triggerId, otherId] = split(key);
            NotifyTrigger(FindEntityByID(triggerId), otherId, true);
            NotifyTrigger(FindEntityByID(otherId), triggerId, true);
        }
        for (const auto key : state.activePairs)
        {
            if (currentPairs.contains(key))
                continue;
            const auto [triggerId, otherId] = split(key);
            NotifyTrigger(FindEntityByID(triggerId), otherId, false);
            NotifyTrigger(FindEntityByID(otherId), triggerId, false);
        }
        state.activePairs = std::move(currentPairs);
    }

    std::vector<EntityID> Scene::OverlapShape(const void *bulletShape, const glm::vec3 &position, const glm::quat &rotation,
                                             const PhysicsQueryOptions &options) const
    {
        auto &world = m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world
            ? static_cast<btCollisionWorld &>(m_runtimePhysicsState->world->dynamicsWorld)
            : GetPhysicsQueryCache().world->collisionWorld;
        btCollisionObject probe;
        probe.setCollisionShape(const_cast<btCollisionShape *>(static_cast<const btCollisionShape *>(bulletShape)));
        btTransform transform;
        transform.setIdentity();
        transform.setOrigin(ToBullet(position));
        transform.setRotation(btQuaternion(rotation.x, rotation.y, rotation.z, rotation.w));
        probe.setWorldTransform(transform);

        class Overlaps final : public btCollisionWorld::ContactResultCallback
        {
        public:
            Overlaps(const PhysicsQueryOptions &options, const btCollisionObject *probe) : options(options), probe(probe) {}
            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                if (!ContactResultCallback::needsCollision(proxy))
                    return false;
                const auto *object = static_cast<const btCollisionObject *>(proxy->m_clientObject);
                return object != probe && PassesQueryOptions(object, options);
            }
            btScalar addSingleResult(btManifoldPoint &point, const btCollisionObjectWrapper *a, int, int,
                                     const btCollisionObjectWrapper *b, int, int) override
            {
                if (point.getDistance() > 0.0f)
                    return 0;
                const auto *other = a->getCollisionObject() == probe ? b->getCollisionObject() : a->getCollisionObject();
                if (const auto *entity = static_cast<const Entity *>(other->getUserPointer());
                    entity && std::find(found.begin(), found.end(), entity->GetID()) == found.end())
                    found.push_back(entity->GetID());
                return 0;
            }
            const PhysicsQueryOptions &options;
            const btCollisionObject *probe;
            std::vector<EntityID> found;
        } overlaps(options, &probe);
        world.contactTest(&probe, overlaps);
        return std::move(overlaps.found);
    }

    std::vector<EntityID> Scene::OverlapSphere(const glm::vec3 &center, float radius, const PhysicsQueryOptions &options) const
    {
        if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z))
            return {};
        btSphereShape shape(radius);
        return OverlapShape(&shape, center, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), options);
    }

    std::vector<EntityID> Scene::OverlapBox(const glm::vec3 &center, const glm::vec3 &halfExtents, const glm::quat &rotation,
                                           const PhysicsQueryOptions &options) const
    {
        if (!(halfExtents.x > 0.0f && halfExtents.y > 0.0f && halfExtents.z > 0.0f) || !std::isfinite(center.x) ||
            !std::isfinite(center.y) || !std::isfinite(center.z))
            return {};
        btBoxShape shape(ToBullet(halfExtents));
        return OverlapShape(&shape, center, glm::normalize(rotation), options);
    }

    std::vector<PhysicsRaycastHit> Scene::RaycastAll(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance,
                                                     const PhysicsQueryOptions &options) const
    {
        btVector3 from;
        btVector3 to;
        if (!BuildRaycastEndpoints(origin, direction, maxDistance, from, to))
            return {};
        class AllHits final : public btCollisionWorld::AllHitsRayResultCallback
        {
        public:
            AllHits(const btVector3 &from, const btVector3 &to, const PhysicsQueryOptions &options)
                : AllHitsRayResultCallback(from, to), options(options) {}
            bool needsCollision(btBroadphaseProxy *proxy) const override
            {
                return AllHitsRayResultCallback::needsCollision(proxy) &&
                       PassesQueryOptions(static_cast<const btCollisionObject *>(proxy->m_clientObject), options);
            }
            btScalar addSingleResult(btCollisionWorld::LocalRayResult &result, bool normalInWorldSpace) override
            {
                childIndices.push_back(result.m_localShapeInfo ? result.m_localShapeInfo->m_triangleIndex : -1);
                return AllHitsRayResultCallback::addSingleResult(result, normalInWorldSpace);
            }
            const PhysicsQueryOptions &options;
            std::vector<int> childIndices; // Parallel to m_collisionObjects.
        } callback(from, to, options);
        const bool useRuntimeWorld = m_inFixedScriptUpdate && m_runtimePhysicsState && m_runtimePhysicsState->world;
        if (useRuntimeWorld)
            m_runtimePhysicsState->world->dynamicsWorld.rayTest(from, to, callback);
        else
            GetPhysicsQueryCache().world->collisionWorld.rayTest(from, to, callback);

        // A collider with several triangles or children reports one hit: its nearest. Foliage reports one per instance.
        std::vector<std::pair<btScalar, int>> order;
        for (int index = 0; index < callback.m_collisionObjects.size(); ++index)
            order.emplace_back(callback.m_hitFractions[index], index);
        std::sort(order.begin(), order.end());
        std::vector<PhysicsRaycastHit> hits;
        std::vector<std::pair<const btCollisionObject *, std::uint64_t>> seen;
        for (const auto &[fraction, index] : order)
        {
            const auto *object = callback.m_collisionObjects[index];
            const int childIndex = static_cast<std::size_t>(index) < callback.childIndices.size()
                                       ? callback.childIndices[static_cast<std::size_t>(index)]
                                       : -1;
            const std::uint64_t foliageInstanceId = FindFoliageInstance(object, childIndex, useRuntimeWorld);
            const std::pair key{object, foliageInstanceId};
            if (std::find(seen.begin(), seen.end(), key) != seen.end())
                continue;
            seen.push_back(key);
            const auto *entity = static_cast<const Entity *>(object->getUserPointer());
            if (!entity)
                continue;
            PhysicsRaycastHit hit;
            hit.entityId = entity->GetID();
            hit.point = FromBullet(callback.m_hitPointWorld[index]);
            hit.normal = NormalizeRaycastNormal(callback.m_hitNormalWorld[index]);
            hit.distance = glm::length(hit.point - origin);
            hit.foliageInstanceId = foliageInstanceId;
            hits.push_back(hit);
        }
        return hits;
    }

    void SearchEntityByNameRecursive(Entity *current, const std::string &name, Entity **result)
    {
        if (current->GetName() == name)
        {
            *result = current;
            return;
        }

        for (auto child : current->GetChildren())
        {
            SearchEntityByNameRecursive(child, name, result);
            if (*result)
                return; // Early exit if found
        }
    }

    Entity *Scene::FindEntityByName(const std::string &name) const
    {
        for (auto rootEntity : m_rootEntities)
        {
            if (rootEntity->GetName() == name)
            {
                return rootEntity;
            }
            Entity *result = nullptr;
            SearchEntityByNameRecursive(rootEntity, name, &result);
            if (result)
            {
                return result;
            }
        }
        return nullptr; // Not found
    }

    Entity *Scene::FindEntityByID(EntityID id) const
    {
        const auto iterator = m_entitiesById.find(id);
        return iterator == m_entitiesById.end() ? nullptr : iterator->second;
    }

    void SearchEntitiesByTagRecursive(Entity *current, const std::string &tag, std::vector<Entity *> &results)
    {
        if (std::find(current->GetTags().begin(), current->GetTags().end(), tag) != current->GetTags().end())
        {
            results.push_back(current);
        }

        for (auto child : current->GetChildren())
        {
            SearchEntitiesByTagRecursive(child, tag, results);
        }
    }
    std::vector<Entity *> Scene::FindEntitiesByTag(const std::string &tag) const
    {
        std::vector<Entity *> taggedEntities;
        for (auto rootEntity : m_rootEntities)
        {
            SearchEntitiesByTagRecursive(rootEntity, tag, taggedEntities);
        }
        return taggedEntities;
    }
}

namespace PlutoGE::scene
{
    assets::SurfaceResponseAsset Scene::ResolveSurfaceResponse(EntityID id, bool *loaded) const
    {
        if (loaded)
            *loaded = false;
        const auto *entity = FindEntityByID(id);
        const auto *collider = entity ? entity->GetComponent<ColliderComponent>() : nullptr;
        if (!collider || !collider->IsEnabled())
            return {};
        return core::Engine::GetInstance().GetAssetManager().LoadSurfaceResponseAsset(collider->GetSurfaceAssetReference(), loaded);
    }
}
