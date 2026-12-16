#include "PlutoGE/render/RhiRenderService.h"
#include "PlutoGE/core/CpuTrace.h"
#include "PlutoGE/scene/CameraTagFilter.h"
#include "PlutoGE/scene/SceneStreaming.h"
#include "PlutoGE/platform/ContentPack.h"
#include <cstring>
#include <cstdlib>
#include "PlutoGE/scene/components/CameraRigComponent.h"
#include "PlutoGE/scripting/HostFxrScriptRuntime.h"

#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"
#include "PlutoGE/audio/AudioSystem.h"
#include "PlutoGE/platform/InputState.h"
#include "PlutoGE/scripting/ScriptLogging.h"
#include "PlutoGE/scripting/ScriptErrors.h"
#include "PlutoGE/render/DebugDraw.h"
#include "PlutoGE/render/Material.h"
#include "PlutoGE/render/RmlUiRuntime.h"
#include "PlutoGE/scene/Entity.h"
#include "PlutoGE/scene/Prefab.h"
#include "PlutoGE/scene/Scene.h"
#include "PlutoGE/scene/UISystem.h"
#include "PlutoGE/scene/NavigationSystem.h"
#include "PlutoGE/scene/components/AnimationComponent.h"
#include "PlutoGE/render/SkeletonJointLookup.h"
#include "PlutoGE/scene/components/SkeletonAttachmentComponent.h"
#include "PlutoGE/scene/components/ActiveRagdollComponent.h"
#include "PlutoGE/scene/components/CameraComponent.h"
#include "PlutoGE/scene/components/ColliderComponent.h"
#include "PlutoGE/scene/components/LightComponent.h"
#include "PlutoGE/scene/components/MeshComponent.h"
#include "PlutoGE/scene/components/NavigationMeshComponent.h"
#include "PlutoGE/scene/components/ParticleSystemComponent.h"
#include "PlutoGE/scene/components/RigidbodyComponent.h"
#include "PlutoGE/scene/components/ScriptComponent.h"
#include "PlutoGE/scene/components/SoundEmitterComponent.h"
#include "PlutoGE/scene/components/FoliageComponent.h"
#include "PlutoGE/scene/components/TerrainComponent.h"
#include "PlutoGE/scene/components/UIComponent.h"

#include "TerrainScriptApi.h"
#include "FoliageScriptApi.h"
#include "UpscalerScriptApi.h"
#include "LoadingScreenScriptApi.h"
#include "FractureScriptApi.h"
#include "TerrainVolumeScriptApi.h"
#include "ComponentScriptApi.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>

#ifdef _WIN32
#include <Windows.h>
#define PLUTO_HOST_CALL __cdecl
#else
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>
#define PLUTO_HOST_CALL
#endif
#include <GLFW/glfw3.h>

namespace PlutoGE::scripting
{
    namespace
    {
#if defined(_WIN32) || defined(__linux__)
#ifdef _WIN32
        using char_t = wchar_t;
#define HOST_TEXT(value) L##value
#else
        using char_t = char;
#define HOST_TEXT(value) value
#endif
        using hostfxr_handle = void *;

        struct hostfxr_initialize_parameters
        {
            size_t size;
            const char_t *host_path;
            const char_t *dotnet_root;
        };

        enum hostfxr_delegate_type
        {
            hdt_com_activation = 0,
            hdt_load_in_memory_assembly = 1,
            hdt_winrt_activation = 2,
            hdt_com_register = 3,
            hdt_com_unregister = 4,
            hdt_load_assembly_and_get_function_pointer = 5,
        };

        using hostfxr_initialize_for_runtime_config_fn = int(PLUTO_HOST_CALL *)(const char_t *, const hostfxr_initialize_parameters *, hostfxr_handle *);
        using hostfxr_get_runtime_delegate_fn = int(PLUTO_HOST_CALL *)(hostfxr_handle, hostfxr_delegate_type, void **);
        using hostfxr_close_fn = int(PLUTO_HOST_CALL *)(hostfxr_handle);
        using load_assembly_and_get_function_pointer_fn = int(PLUTO_HOST_CALL *)(const char_t *, const char_t *, const char_t *, const char_t *, void *, void **);

        using load_script_assembly_fn = int(PLUTO_HOST_CALL *)(const char *, const char *);
        using register_script_assembly_image_fn = int(PLUTO_HOST_CALL *)(const char *, const void *, int, const void *, int);
        using load_registered_script_assembly_fn = int(PLUTO_HOST_CALL *)(const char *, const char *);
        using unload_script_assembly_fn = int(PLUTO_HOST_CALL *)();
        using get_marshaled_string_fn = const char *(PLUTO_HOST_CALL *)();
        using get_field_data_fn = const char *(PLUTO_HOST_CALL *)(int64_t);
        using free_marshaled_string_fn = void(PLUTO_HOST_CALL *)(const char *);
        using create_script_instance_fn = int64_t(PLUTO_HOST_CALL *)(const char *, uint32_t);
        using destroy_script_instance_fn = void(PLUTO_HOST_CALL *)(int64_t);
        using invoke_on_create_fn = int(PLUTO_HOST_CALL *)(int64_t);
        using invoke_on_update_fn = int(PLUTO_HOST_CALL *)(int64_t, float);
        using invoke_on_fixed_update_fn = int(PLUTO_HOST_CALL *)(int64_t, float);
        using invoke_on_late_update_fn = int(PLUTO_HOST_CALL *)(int64_t, float);
        using invoke_on_destroy_fn = int(PLUTO_HOST_CALL *)(int64_t);
        using invoke_on_collision_fn = int(PLUTO_HOST_CALL *)(int64_t, uint32_t);
        using invoke_on_animation_event_fn = int(PLUTO_HOST_CALL *)(int64_t, const char *, const char *, float, int32_t);
        using apply_field_data_fn = int(PLUTO_HOST_CALL *)(int64_t, const char *);
        using set_entity_id_fn = int(PLUTO_HOST_CALL *)(int64_t, uint32_t);
        using register_game_object_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_prefab_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *);
        using register_window_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_scene_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *);
        using register_scriptable_object_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *);
        using register_camera_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *);
        using register_entity_tag_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_light_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *);
        using register_mesh_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *);
        using register_mesh_geometry_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_prefab_spawn_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_mesh_camera_hidden_joints_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using get_mesh_camera_hidden_joints_fn = const char *(PLUTO_HOST_CALL *)(uint32_t);
        using set_mesh_camera_hidden_joints_fn = void(PLUTO_HOST_CALL *)(uint32_t, const char *);
        using register_time_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_physics_query_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *);
        using register_entity_lifetime_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_sound_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_log_context_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_animation_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_rigidbody_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_collider_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_particle_system_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_sound_emitter_component_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_runtime_ui_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_advanced_ui_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_rml_ui_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_input_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
        using register_physics_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *, void *);
        using register_animation_blend_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_animation_pose_rate_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);
        using register_capsule_query_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_navigation_api_fn = int(PLUTO_HOST_CALL *)(void *, void *, void *);
        using register_debug_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_surface_response_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_terrain_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_foliage_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_component_property_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_camera_rig_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_skeletal_api_fn = int(PLUTO_HOST_CALL *)(void *);
        using register_debug_draw_api_fn = int(PLUTO_HOST_CALL *)(void *, void *);

        struct HostFxrLocation
        {
            std::filesystem::path libraryPath;
            std::filesystem::path dotnetRoot;
        };

        struct NativeVector3
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
        };

        struct NativeQuaternion
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
            float w = 1.0f;
        };

        // Mirrors ScriptBridge.NativeRaycastHit.
        struct NativeRaycastHit
        {
            uint32_t entityId = 0;
            NativeVector3 point{};
            NativeVector3 normal{};
            float distance = 0.0f;
            // The foliage instance hit on `entityId`'s FoliageComponent; 0 when the hit was not foliage.
            uint64_t foliageInstanceId = 0;
        };
        static_assert(sizeof(NativeRaycastHit) == 40, "Keep in step with ScriptBridge.NativeRaycastHit");

        NativeRaycastHit ToNativeRaycastHit(const scene::PhysicsRaycastHit &hit)
        {
            return NativeRaycastHit{
                .entityId = hit.entityId,
                .point = NativeVector3{hit.point.x, hit.point.y, hit.point.z},
                .normal = NativeVector3{hit.normal.x, hit.normal.y, hit.normal.z},
                .distance = hit.distance,
                .foliageInstanceId = hit.foliageInstanceId,
            };
        }

        using get_entity_vector3_fn = NativeVector3(PLUTO_HOST_CALL *)(uint32_t);
        using set_entity_vector3_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3);
        using get_entity_quaternion_fn = NativeQuaternion(PLUTO_HOST_CALL *)(uint32_t);
        using set_entity_quaternion_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeQuaternion);
        using get_entity_active_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using set_entity_active_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_entity_tag_count_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using get_entity_tag_fn = const char *(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using change_entity_tag_fn = int32_t(PLUTO_HOST_CALL *)(uint32_t, const char *);
        using find_entities_with_component_fn = int32_t(PLUTO_HOST_CALL *)(int32_t, int32_t, uint32_t *, int32_t);
        using get_entity_world_matrix_fn = int32_t(PLUTO_HOST_CALL *)(uint32_t, float *);
        using get_sound_emitter_range_fn = float(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using set_sound_emitter_range_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t, float);
        using begin_physics_resimulation_fn = int32_t(PLUTO_HOST_CALL *)();
        using end_physics_resimulation_fn = void(PLUTO_HOST_CALL *)();
        using forget_physics_contacts_fn = void(PLUTO_HOST_CALL *)(uint32_t);
        using destroy_entity_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using get_entity_name_fn = const char *(PLUTO_HOST_CALL *)(uint32_t);
        using find_entity_by_name_fn = uint32_t(PLUTO_HOST_CALL *)(const char *);
        using get_entity_count_by_tag_fn = int32_t(PLUTO_HOST_CALL *)(const char *);
        using get_entity_by_tag_fn = uint32_t(PLUTO_HOST_CALL *)(const char *, int32_t);
        using instantiate_prefab_fn = uint32_t(PLUTO_HOST_CALL *)(const char *);
        using preload_prefab_fn = int32_t(PLUTO_HOST_CALL *)(const char *);
        using is_prefab_ready_fn = int32_t(PLUTO_HOST_CALL *)(const char *);
        using instantiate_prefab_prepared_fn = uint32_t(PLUTO_HOST_CALL *)(const char *, uint32_t);
        using start_entity_scripts_fn = void(PLUTO_HOST_CALL *)(uint32_t);
        using load_scene_fn = int(PLUTO_HOST_CALL *)(const char *);
        using quit_application_fn = void(PLUTO_HOST_CALL *)();
        using load_scriptable_object_asset_fn = const char *(PLUTO_HOST_CALL *)(const char *);
        using has_entity_component_fn = int(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_component_enabled_fn = int(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using set_component_enabled_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t, int32_t);
        using get_camera_main_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using set_camera_main_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_camera_fov_fn = float(PLUTO_HOST_CALL *)(uint32_t);
        using set_camera_fov_fn = void(PLUTO_HOST_CALL *)(uint32_t, float);
        using get_light_intensity_fn = float(PLUTO_HOST_CALL *)(uint32_t);
        using set_light_intensity_fn = void(PLUTO_HOST_CALL *)(uint32_t, float);
        using get_light_color_fn = NativeVector3(PLUTO_HOST_CALL *)(uint32_t);
        using set_light_color_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3);
        using get_mesh_static_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using set_mesh_static_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_mesh_color_fn = NativeVector3(PLUTO_HOST_CALL *)(uint32_t);
        using set_mesh_color_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3);
        using set_mesh_geometry_fn = int32_t(PLUTO_HOST_CALL *)(uint32_t, const float *, const float *, const float *, int32_t, const uint32_t *, int32_t);
        using clear_mesh_geometry_fn = void(PLUTO_HOST_CALL *)(uint32_t);
        using get_component_float_fn = float(PLUTO_HOST_CALL *)(uint32_t);
        using set_component_float_fn = void(PLUTO_HOST_CALL *)(uint32_t, float);
        using get_component_bool_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using set_component_bool_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_component_int_fn = int(PLUTO_HOST_CALL *)(uint32_t);
        using set_component_int_fn = void(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_component_string_by_index_fn = const char *(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using get_component_string_fn = const char *(PLUTO_HOST_CALL *)(uint32_t);
        using get_component_float_by_index_fn = float(PLUTO_HOST_CALL *)(uint32_t, int32_t);
        using component_action_fn = void(PLUTO_HOST_CALL *)(uint32_t);
        using component_action_with_two_floats_fn = void(PLUTO_HOST_CALL *)(uint32_t, float, float);
        using get_component_vector3_fn = NativeVector3(PLUTO_HOST_CALL *)(uint32_t);
        using set_component_vector3_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3);
        using rigidbody_force_at_position_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3, NativeVector3);
        using set_component_string_fn = void(PLUTO_HOST_CALL *)(uint32_t, const char *);
        using particle_emit_at_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3, int32_t);
        using particle_emit_at_velocity_fn = void(PLUTO_HOST_CALL *)(uint32_t, NativeVector3, NativeVector3, int32_t);
        using set_animation_bool_parameter_fn = void(PLUTO_HOST_CALL *)(uint32_t, const char *, int32_t);
        using set_animation_float_parameter_fn = void(PLUTO_HOST_CALL *)(uint32_t, const char *, float);
        using set_animation_int_parameter_fn = void(PLUTO_HOST_CALL *)(uint32_t, const char *, int32_t);
        using get_input_key_fn = int(PLUTO_HOST_CALL *)(int32_t);
        using get_input_mouse_button_fn = int(PLUTO_HOST_CALL *)(int32_t);
        using get_input_mouse_vector2_fn = NativeVector3(PLUTO_HOST_CALL *)();
        using get_input_quit_requested_fn = int(PLUTO_HOST_CALL *)();
        using get_input_cursor_locked_fn = int(PLUTO_HOST_CALL *)();
        using set_input_cursor_locked_fn = void(PLUTO_HOST_CALL *)(int32_t);
        using physics_raycast_fn = int(PLUTO_HOST_CALL *)(NativeVector3, NativeVector3, float, uint32_t, NativeRaycastHit *);
        using physics_raycast_tagged_fn = int(PLUTO_HOST_CALL *)(NativeVector3, NativeVector3, float, uint32_t, const char *, NativeRaycastHit *);
        using physics_move_kinematic_fn = NativeVector3(PLUTO_HOST_CALL *)(uint32_t, NativeVector3, float);
        using spawn_decal_fn = uint32_t(PLUTO_HOST_CALL *)(NativeVector3, NativeVector3, const char *, NativeVector3, float, float);
        using navigation_project_point_fn = int(PLUTO_HOST_CALL *)(uint32_t, NativeVector3, float, float, NativeVector3 *);
        using navigation_find_path_fn = int32_t(PLUTO_HOST_CALL *)(uint32_t, NativeVector3, NativeVector3, float, float, NativeVector3 *, int32_t, int32_t *);
        using navigation_control_fn = int64_t(PLUTO_HOST_CALL *)(uint32_t, int32_t, NativeVector3, NativeVector3, float);
        using script_log_fn = void(PLUTO_HOST_CALL *)(int32_t, const char *);
        constexpr std::basic_string_view<char_t> kScriptBridgeType = HOST_TEXT("PlutoGE.ScriptCore.Native.ScriptBridge, PlutoGE.ScriptCore");
        constexpr std::string_view kScriptCoreAssembly = "PlutoGE.ScriptCore.dll";
        constexpr std::string_view kScriptCoreRuntimeConfig = "PlutoGE.ScriptCore.runtimeconfig.json";

        const char_t *GetUnmanagedCallersOnlyMethodMarker()
        {
            return reinterpret_cast<const char_t *>(static_cast<std::intptr_t>(-1));
        }

        enum class ManagedComponentKind : int32_t
        {
            Mesh = 0,
            Camera = 1,
            Light = 2,
            Script = 3,
            Rigidbody = 4,
            Collider = 5,
            Animation = 6,
            Canvas = 7,
            RectTransform = 8,
            UIImage = 9,
            UIText = 10,
            UIButton = 11,
            ParticleSystem = 12,
            SoundEmitter = 13,
            RmlWidget = 14,
            ActiveRagdoll = 15,
            Terrain = 16,
            Foliage = 17,
        };

        std::string HostStringToUtf8(std::basic_string_view<char_t> text)
        {
#ifdef _WIN32
            if (text.empty())
            {
                return {};
            }

            const int utf8Size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            if (utf8Size <= 0)
            {
                return {};
            }

            std::string utf8(static_cast<size_t>(utf8Size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), utf8Size, nullptr, nullptr);
            return utf8;
#else
            return std::string(text);
#endif
        }

        std::optional<std::basic_string<char_t>> GetEnvironmentVariableText(const char_t *name)
        {
#ifdef _WIN32
            const DWORD requiredSize = GetEnvironmentVariableW(name, nullptr, 0);
            if (requiredSize == 0)
            {
                return std::nullopt;
            }

            std::wstring value(requiredSize, L'\0');
            GetEnvironmentVariableW(name, value.data(), requiredSize);
            if (!value.empty() && value.back() == L'\0')
            {
                value.pop_back();
            }

            return value;
#else
            const char *value = std::getenv(name);
            if (!value || *value == '\0')
            {
                return std::nullopt;
            }
            return std::string(value);
#endif
        }

        std::filesystem::path GetExecutableDirectory()
        {
#ifdef _WIN32
            std::array<wchar_t, MAX_PATH> modulePath{};
            const DWORD modulePathLength = GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));
            if (modulePathLength == 0 || modulePathLength >= modulePath.size())
            {
                return {};
            }

            return std::filesystem::path(modulePath.data()).parent_path().lexically_normal();
#else
            std::array<char, PATH_MAX> modulePath{};
            const ssize_t modulePathLength = readlink("/proc/self/exe", modulePath.data(), modulePath.size() - 1);
            if (modulePathLength <= 0 || static_cast<size_t>(modulePathLength) >= modulePath.size())
            {
                return {};
            }
            modulePath[static_cast<size_t>(modulePathLength)] = '\0';
            return std::filesystem::path(modulePath.data()).parent_path().lexically_normal();
#endif
        }

        uint64_t GetProcessIdValue()
        {
#ifdef _WIN32
            return static_cast<uint64_t>(GetCurrentProcessId());
#else
            return static_cast<uint64_t>(getpid());
#endif
        }

        uint64_t GetMonotonicTimestamp()
        {
#ifdef _WIN32
            return static_cast<uint64_t>(GetTickCount64());
#else
            return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
        }

        std::optional<std::filesystem::path> FindHostFxrInDotnetRoot(const std::filesystem::path &dotnetRoot)
        {
            const auto fxrDirectory = dotnetRoot / "host" / "fxr";
            if (!std::filesystem::exists(fxrDirectory))
            {
                return std::nullopt;
            }

            std::vector<std::filesystem::path> versions;
            for (const auto &entry : std::filesystem::directory_iterator(fxrDirectory))
            {
                if (entry.is_directory())
                {
                    versions.push_back(entry.path());
                }
            }

            std::sort(versions.begin(), versions.end());
            for (auto iterator = versions.rbegin(); iterator != versions.rend(); ++iterator)
            {
#ifdef _WIN32
                const auto candidate = *iterator / "hostfxr.dll";
#else
                const auto candidate = *iterator / "libhostfxr.so";
#endif
                if (std::filesystem::exists(candidate))
                {
                    return candidate;
                }
            }

            return std::nullopt;
        }

        std::optional<HostFxrLocation> FindHostFxrLibrary()
        {
            std::vector<std::filesystem::path> dotnetRoots;
            if (const auto executableDirectory = GetExecutableDirectory(); !executableDirectory.empty())
            {
                dotnetRoots.emplace_back(executableDirectory / "DotnetRuntime");
            }

            if (const auto dotnetRoot = GetEnvironmentVariableText(HOST_TEXT("DOTNET_ROOT")))
            {
                dotnetRoots.emplace_back(*dotnetRoot);
            }

#ifdef _WIN32
            if (const auto programFiles = GetEnvironmentVariableText(HOST_TEXT("ProgramFiles")))
            {
                dotnetRoots.emplace_back(std::filesystem::path(*programFiles) / "dotnet");
            }
#else
            dotnetRoots.emplace_back("/usr/share/dotnet");
            dotnetRoots.emplace_back("/usr/lib/dotnet");
#endif

            for (const auto &dotnetRoot : dotnetRoots)
            {
                if (const auto hostFxrPath = FindHostFxrInDotnetRoot(dotnetRoot))
                {
                    return HostFxrLocation{*hostFxrPath, dotnetRoot};
                }
            }

            return std::nullopt;
        }

        std::vector<std::filesystem::path> BuildScriptCoreCandidates(const std::filesystem::path &assemblyPath)
        {
            std::vector<std::filesystem::path> candidates;

            if (const auto envOverride = GetEnvironmentVariableText(HOST_TEXT("PLUTOGE_SCRIPTCORE_DIR")))
            {
                candidates.emplace_back(*envOverride);
            }

            auto current = std::filesystem::current_path();
            std::vector<std::filesystem::path> searchRoots;
            const auto executableDirectory = GetExecutableDirectory();
            if (!executableDirectory.empty())
            {
                current = executableDirectory;
                searchRoots.push_back(current);
            }

            searchRoots.push_back(std::filesystem::current_path());

            for (auto root : searchRoots)
            {
                while (!root.empty())
                {
                    candidates.push_back(root / "engine" / "scripting" / "managed" / "PlutoGE.ScriptCore" / "bin" / "Release" / "net8.0");
                    candidates.push_back(root / "engine" / "scripting" / "managed" / "PlutoGE.ScriptCore" / "bin" / "Debug" / "net8.0");

                    if (root == root.root_path())
                    {
                        break;
                    }

                    root = root.parent_path();
                }
            }

            if (!executableDirectory.empty())
            {
                candidates.push_back(executableDirectory);
            }

            candidates.push_back(std::filesystem::current_path());
            candidates.push_back(assemblyPath.parent_path());

            return candidates;
        }

        std::optional<std::pair<std::filesystem::path, std::filesystem::path>> FindScriptCorePaths(const std::filesystem::path &assemblyPath)
        {
            for (const auto &candidateDirectory : BuildScriptCoreCandidates(assemblyPath))
            {
                const auto assemblyCandidate = candidateDirectory / kScriptCoreAssembly;
                const auto runtimeConfigCandidate = candidateDirectory / kScriptCoreRuntimeConfig;
                if (std::filesystem::exists(assemblyCandidate) && std::filesystem::exists(runtimeConfigCandidate))
                {
                    return std::make_pair(assemblyCandidate, runtimeConfigCandidate);
                }
            }

            return std::nullopt;
        }

        std::vector<std::string> SplitEscaped(std::string_view text, char delimiter)
        {
            std::vector<std::string> parts;
            std::string current;
            bool escaping = false;

            for (const char character : text)
            {
                if (escaping)
                {
                    switch (character)
                    {
                    case 'n':
                        current.push_back('\n');
                        break;
                    case 't':
                        current.push_back('\t');
                        break;
                    case '\\':
                        current.push_back('\\');
                        break;
                    default:
                        current.push_back(character);
                        break;
                    }

                    escaping = false;
                    continue;
                }

                if (character == '\\')
                {
                    escaping = true;
                    continue;
                }

                if (character == delimiter)
                {
                    parts.push_back(current);
                    current.clear();
                    continue;
                }

                current.push_back(character);
            }

            parts.push_back(current);
            return parts;
        }

        std::string EscapeText(std::string_view text)
        {
            std::string escaped;
            escaped.reserve(text.size());

            for (const char character : text)
            {
                switch (character)
                {
                case '\\':
                    escaped += "\\\\";
                    break;
                case '\n':
                    escaped += "\\n";
                    break;
                case '\t':
                    escaped += "\\t";
                    break;
                default:
                    escaped.push_back(character);
                    break;
                }
            }

            return escaped;
        }

        ScriptFieldType ParseFieldType(std::string_view token)
        {
            int fieldTypeValue = 0;
            std::from_chars(token.data(), token.data() + token.size(), fieldTypeValue);
            if (fieldTypeValue < static_cast<int>(ScriptFieldType::None) || fieldTypeValue > static_cast<int>(ScriptFieldType::Quaternion))
            {
                return ScriptFieldType::None;
            }

            return static_cast<ScriptFieldType>(fieldTypeValue);
        }

        ScriptFieldValue ParseFieldValue(ScriptFieldType type, const std::string &token)
        {
            return ParseFieldValueText(type, token);
        }

        ScriptFieldValue ParseFieldValue(const ScriptFieldDefinition &field, const std::string &token)
        {
            if (!field.isArray)
            {
                return ParseFieldValue(field.type, token);
            }
            return DecodeReferenceArray(token).value_or(ScriptReferenceArray{});
        }

        ScriptFieldType GetSerializedFieldType(std::string_view fieldName,
                                               const std::vector<ScriptFieldDefinition> &fieldDefinitions,
                                               const ScriptFieldValue &fieldValue)
        {
            for (const auto &fieldDefinition : fieldDefinitions)
            {
                if (fieldDefinition.name == fieldName)
                {
                    return fieldDefinition.type;
                }
            }

            return InferFieldType(fieldValue);
        }

        std::string SerializeFieldValue(const ScriptFieldValue &value)
        {
            return FormatFieldValueText(value);
        }

        // Element types a managed T[] or List<T> field may use: assets plus every plain value type.
        bool IsSupportedArrayElementType(ScriptFieldType type)
        {
            switch (type)
            {
            case ScriptFieldType::Boolean:
            case ScriptFieldType::Int32:
            case ScriptFieldType::Float:
            case ScriptFieldType::Double:
            case ScriptFieldType::String:
            case ScriptFieldType::Vector2:
            case ScriptFieldType::Vector3:
            case ScriptFieldType::Enum:
            case ScriptFieldType::Color:
            case ScriptFieldType::Vector4:
            case ScriptFieldType::Quaternion:
                return true;
            default:
                return IsAssetFieldType(type);
            }
        }

        std::vector<std::string> SplitList(std::string_view text)
        {
            std::vector<std::string> items;
            while (!text.empty())
            {
                const auto separator = text.find(';');
                if (separator != 0)
                    items.emplace_back(text.substr(0, separator));
                if (separator == std::string_view::npos)
                    break;
                text.remove_prefix(separator + 1);
            }
            return items;
        }

        std::string SerializeFieldData(const std::unordered_map<std::string, ScriptFieldValue> &fieldValues,
                                       const std::vector<ScriptFieldDefinition> &fieldDefinitions)
        {
            std::ostringstream stream;
            for (const auto &[fieldName, fieldValue] : fieldValues)
            {
                const auto fieldType = GetSerializedFieldType(fieldName, fieldDefinitions, fieldValue);
                stream << "FIELD\t"
                       << EscapeText(fieldName) << '\t'
                       << static_cast<int>(fieldType) << '\t'
                       << EscapeText(SerializeFieldValue(fieldValue)) << '\n';
            }

            return stream.str();
        }

        std::vector<ScriptClassDefinition> ParseMetadata(std::string_view metadata)
        {
            std::vector<ScriptClassDefinition> classes;
            std::optional<ScriptClassDefinition> currentClass;

            size_t lineStart = 0;
            while (lineStart <= metadata.size())
            {
                const size_t lineEnd = metadata.find('\n', lineStart);
                const auto line = metadata.substr(lineStart, lineEnd == std::string_view::npos ? metadata.size() - lineStart : lineEnd - lineStart);

                if (!line.empty())
                {
                    const auto tokens = SplitEscaped(line, '\t');
                    if (!tokens.empty())
                    {
                        if ((tokens[0] == "CLASS" || tokens[0] == "OBJECT") && tokens.size() >= 4)
                        {
                            if (currentClass)
                            {
                                classes.push_back(*currentClass);
                            }

                            currentClass = ScriptClassDefinition{};
                            currentClass->assemblyName = tokens[1];
                            currentClass->namespaceName = tokens[2];
                            currentClass->className = tokens[3];
                            currentClass->kind = tokens[0] == "OBJECT" ? ScriptClassKind::ScriptableObject : ScriptClassKind::Behaviour;
                            if (tokens.size() >= 5)
                            {
                                currentClass->assignableTypeNames = SplitEscaped(tokens[4], ';');
                            }
                            if (tokens.size() >= 6)
                            {
                                currentClass->callbacks = static_cast<std::uint8_t>(
                                    std::clamp(std::atoi(tokens[5].c_str()), 0, static_cast<int>(AllScriptCallbacks)));
                            }
                        }
                        else if (tokens[0] == "FIELD" && tokens.size() >= 5 && currentClass)
                        {
                            ScriptFieldDefinition fieldDefinition;
                            fieldDefinition.name = tokens[1];
                            fieldDefinition.type = ParseFieldType(tokens[2]);
                            fieldDefinition.serialized = tokens[3] == "1";
                            if (tokens.size() >= 6)
                            {
                                fieldDefinition.referenceTypeName = tokens[5];
                            }
                            if (tokens.size() >= 7)
                            {
                                fieldDefinition.defaultValueIsNull = tokens[6] == "1";
                            }
                            if (tokens.size() >= 8)
                            {
                                fieldDefinition.assetType = assets::ParseProjectAssetTypeId(tokens[7]).value_or(assets::ProjectAssetType::Unknown);
                            }
                            if (tokens.size() >= 9)
                            {
                                fieldDefinition.isArray = tokens[8] == "1";
                            }
                            // An asset type this engine does not know: string members still edit as
                            // reference text; typed members and arrays cannot be represented and are hidden.
                            if (fieldDefinition.type == ScriptFieldType::Asset && fieldDefinition.assetType == assets::ProjectAssetType::Unknown)
                            {
                                fieldDefinition.type = fieldDefinition.referenceTypeName == "System.String" && !fieldDefinition.isArray
                                                           ? ScriptFieldType::String : ScriptFieldType::None;
                            }
                            if (fieldDefinition.isArray && !IsSupportedArrayElementType(fieldDefinition.type))
                            {
                                fieldDefinition.type = ScriptFieldType::None;
                                fieldDefinition.isArray = false;
                            }
                            // Optional presentation columns (bridges that predate them stop at token 8).
                            if (tokens.size() >= 10)
                                fieldDefinition.header = tokens[9];
                            if (tokens.size() >= 11)
                                fieldDefinition.tooltip = tokens[10];
                            if (tokens.size() >= 13 && !tokens[11].empty() && !tokens[12].empty())
                                fieldDefinition.range = glm::dvec2(std::strtod(tokens[11].c_str(), nullptr),
                                                                   std::strtod(tokens[12].c_str(), nullptr));
                            if (tokens.size() >= 14)
                                fieldDefinition.enumNames = SplitList(tokens[13]);
                            if (tokens.size() >= 15)
                                fieldDefinition.formerNames = SplitList(tokens[14]);
                            // The default's shape depends on every token above.
                            fieldDefinition.defaultValue = ParseFieldValue(fieldDefinition, tokens[4]);
                            currentClass->fields.push_back(std::move(fieldDefinition));
                        }
                        else if (tokens[0] == "END" && currentClass)
                        {
                            classes.push_back(*currentClass);
                            currentClass.reset();
                        }
                    }
                }

                if (lineEnd == std::string_view::npos)
                {
                    break;
                }

                lineStart = lineEnd + 1;
            }

            if (currentClass)
            {
                classes.push_back(*currentClass);
            }

            return classes;
        }

        std::unordered_map<std::string, ScriptFieldValue> ParseFieldData(std::string_view fieldData,
                                                                        const std::vector<ScriptFieldDefinition> &fieldDefinitions)
        {
            std::unordered_map<std::string, ScriptFieldValue> fieldValues;

            std::string_view remaining = fieldData;
            while (!remaining.empty())
            {
                const auto lineEnd = remaining.find('\n');
                const std::string_view line = lineEnd == std::string_view::npos
                                                  ? remaining
                                                  : remaining.substr(0, lineEnd);

                if (!line.empty())
                {
                    const auto tokens = SplitEscaped(line, '\t');
                    if (tokens.size() >= 4 && tokens[0] == "FIELD")
                    {
                        const auto definition = std::find_if(fieldDefinitions.begin(), fieldDefinitions.end(),
                                                             [&](const auto &field) { return field.name == tokens[1]; });
                        fieldValues[tokens[1]] = definition != fieldDefinitions.end()
                                                     ? ParseFieldValue(*definition, tokens[3])
                                                     : ParseFieldValue(ParseFieldType(tokens[2]), tokens[3]);
                    }
                }

                if (lineEnd == std::string_view::npos)
                {
                    break;
                }

                remaining.remove_prefix(lineEnd + 1);
            }

            return fieldValues;
        }

        scene::Entity *FindEntity(uint32_t entityId)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene)
            {
                return nullptr;
            }

            return scene->FindEntityByID(entityId);
        }

        struct NativeSkeletalRequest
        {
            int operation;
            uint32_t owner, mesh, socket;
            NativeVector3 position, pole;
            NativeQuaternion rotation;
            float weight, rotationWeight;
        };
        static_assert(sizeof(NativeSkeletalRequest) == 64);

        int PLUTO_HOST_CALL ControlSkeleton(NativeSkeletalRequest *request, const char *id,
                                           const char *root, const char *middle, const char *tip)
        {
            if (!request) return 0;
            auto *owner = FindEntity(request->owner);
            auto *meshEntity = FindEntity(request->mesh);
            auto *meshComponent = meshEntity ? meshEntity->GetComponent<scene::MeshComponent>() : nullptr;
            auto *mesh = meshComponent ? meshComponent->GetMesh() : nullptr;
            auto *animation = owner ? owner->GetComponent<scene::AnimationComponent>() : nullptr;
            if (request->operation == 1 || request->operation == 4 || request->operation == 5)
            {
                if (!animation) return 0;
                if (request->operation == 4) { animation->ClearTwoBoneIK(id ? id : ""); return 1; }
                if (request->operation == 5) { animation->ClearAllTwoBoneIK(); return 1; }
                if (!mesh || !id || !root || !middle || !tip) return 0;
                bool ownsMesh = false;
                for (auto *ancestor = meshEntity; ancestor; ancestor = ancestor->GetParent())
                    if (ancestor == owner) { ownsMesh = true; break; }
                if (!ownsMesh) return 0;
                const auto world = meshEntity->GetWorldTransform()*meshComponent->GetMeshOffsetTransform();
                if (std::abs(glm::determinant(world)) < 1e-8f) return 0;
                const auto inverse = glm::inverse(world);
                scene::TwoBoneIKTarget target;
                target.root = root; target.middle = middle; target.tip = tip;
                target.position = glm::vec3(inverse*glm::vec4(request->position.x, request->position.y, request->position.z, 1));
                target.pole = glm::vec3(inverse*glm::vec4(request->pole.x, request->pole.y, request->pole.z, 1));
                glm::mat3 basis(world);
                for (int i=0; i<3; ++i) basis[i]=glm::normalize(basis[i]);
                target.rotation = glm::inverse(glm::normalize(glm::quat_cast(basis)))*
                    glm::quat(request->rotation.w,request->rotation.x,request->rotation.y,request->rotation.z);
                target.weight=request->weight; target.rotationWeight=request->rotationWeight;
                auto palette = animation->GetJointMatrices(mesh->GetSkeleton(), mesh->GetAnimationNodes());
                if (!scene::SolveTwoBoneIK(mesh->GetSkeleton(), palette, target)) return 0;
                return animation->SetTwoBoneIK(id, std::move(target)) ? 1 : 0;
            }
            if (request->operation == 3)
            {
                auto *socket = FindEntity(request->socket);
                auto *attachment = socket ? socket->GetComponent<scene::SkeletonAttachmentComponent>() : nullptr;
                return attachment && socket->RemoveComponent(attachment) ? 1 : 0;
            }
            if (!mesh || !root) return 0;
            const auto &skeleton = mesh->GetSkeleton();
            const int jointIndex = render::FindSkeletonJoint(skeleton, root);
            if (jointIndex < 0) return 0;
            const auto &joint = skeleton.joints[jointIndex];
            if (request->operation == 2)
            {
                auto *socket = FindEntity(request->socket);
                if (!socket || joint.nodeIndex < 0 || joint.nodeIndex >= static_cast<int>(mesh->GetAnimationNodes().size())) return 0;
                for (auto *ancestor=meshEntity; ancestor; ancestor=ancestor->GetParent())
                    if (ancestor == socket) return 0;
                socket->SetParent(meshEntity);
                auto *attachment=socket->GetComponent<scene::SkeletonAttachmentComponent>();
                if (!attachment) attachment=socket->CreateComponent<scene::SkeletonAttachmentComponent>();
                attachment->SetTargetNodeIndex(joint.nodeIndex);
                attachment->SetJointName(root);
                // A unit rotation requests a bone-space offset; a zero request keeps the
                // socket's existing (for example editor-authored) offsets.
                const glm::quat offsetRotation(request->rotation.w, request->rotation.x, request->rotation.y, request->rotation.z);
                if (glm::length(offsetRotation) > 0.5f)
                {
                    glm::vec3 angles(0.0f);
                    glm::extractEulerAngleXYZ(glm::mat4_cast(glm::normalize(offsetRotation)), angles.x, angles.y, angles.z);
                    attachment->SetPositionOffset({request->position.x, request->position.y, request->position.z});
                    attachment->SetRotationOffset(glm::degrees(angles));
                }
                attachment->BindSource(meshComponent, jointIndex);
                attachment->SetEnabled(true);
                attachment->Update(0);
                return 1;
            }
            if (request->operation == 6)
            {
                if (!animation)
                    for (auto *ancestor=meshEntity; ancestor && !animation; ancestor=ancestor->GetParent())
                        animation=ancestor->GetComponent<scene::AnimationComponent>();
                if (!animation) return 0;
                const auto &palette=animation->GetJointMatrices(skeleton, mesh->GetAnimationNodes());
                const auto world=meshEntity->GetWorldTransform()*meshComponent->GetMeshOffsetTransform()*
                    palette[jointIndex]*glm::inverse(joint.inverseBindMatrix);
                glm::mat3 basis(world);
                for (int i=0; i<3; ++i) { if (glm::length(basis[i]) < 1e-6f) return 0; basis[i]=glm::normalize(basis[i]); }
                const auto rotation=glm::normalize(glm::quat_cast(basis));
                request->position={world[3].x,world[3].y,world[3].z};
                request->rotation={rotation.x,rotation.y,rotation.z,rotation.w};
                return 1;
            }
            return 0;
        }

        scene::Component *FindComponentOn(scene::Entity *entity, ManagedComponentKind componentKind)
        {
            if (!entity)
            {
                return nullptr;
            }

            switch (componentKind)
            {
            case ManagedComponentKind::Mesh:
                return entity->GetComponent<scene::MeshComponent>();
            case ManagedComponentKind::Camera:
                return entity->GetComponent<scene::CameraComponent>();
            case ManagedComponentKind::Light:
                return entity->GetComponent<scene::LightComponent>();
            case ManagedComponentKind::Script:
                return entity->GetComponent<scene::ScriptComponent>();
            case ManagedComponentKind::Rigidbody:
                return entity->GetComponent<scene::RigidbodyComponent>();
            case ManagedComponentKind::Collider:
                return entity->GetComponent<scene::ColliderComponent>();
            case ManagedComponentKind::Animation:
                return entity->GetComponent<scene::AnimationComponent>();
            case ManagedComponentKind::Canvas:
                return entity->GetComponent<scene::CanvasComponent>();
            case ManagedComponentKind::RectTransform:
                return entity->GetComponent<scene::RectTransformComponent>();
            case ManagedComponentKind::UIImage:
                return entity->GetComponent<scene::UIImageComponent>();
            case ManagedComponentKind::UIText:
                return entity->GetComponent<scene::UITextComponent>();
            case ManagedComponentKind::UIButton:
                return entity->GetComponent<scene::UIButtonComponent>();
            case ManagedComponentKind::ParticleSystem:
                return entity->GetComponent<scene::ParticleSystemComponent>();
            case ManagedComponentKind::SoundEmitter:
                return entity->GetComponent<scene::SoundEmitterComponent>();
            case ManagedComponentKind::RmlWidget:
                return entity->GetComponent<scene::RmlWidgetComponent>();
            case ManagedComponentKind::ActiveRagdoll:
                return entity->GetComponent<scene::ActiveRagdollComponent>();
            case ManagedComponentKind::Terrain:
                return entity->GetComponent<scene::TerrainComponent>();
            case ManagedComponentKind::Foliage:
                return entity->GetComponent<scene::FoliageComponent>();
            default:
                return nullptr;
            }
        }

        scene::Component *FindComponent(uint32_t entityId, ManagedComponentKind componentKind)
        {
            return FindComponentOn(FindEntity(entityId), componentKind);
        }

        // Fills up to capacity ids in hierarchy order and returns the total match count, so
        // managed code can size its buffer and retry. Inactive subtrees and disabled
        // components are skipped unless includeInactive is set.
        int32_t FindEntitiesWithComponent(int32_t componentKind, int32_t includeInactive, uint32_t *entityIds, int32_t capacity)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene)
            {
                return 0;
            }

            int32_t count = 0;
            const auto kind = static_cast<ManagedComponentKind>(componentKind);
            const auto visit = [&](auto &&self, scene::Entity *entity) -> void {
                if (!entity || (includeInactive == 0 && !entity->IsActiveInHierarchy()))
                {
                    return;
                }
                const auto *component = FindComponentOn(entity, kind);
                if (component && (includeInactive != 0 || component->IsEnabled()))
                {
                    if (entityIds && count < capacity)
                    {
                        entityIds[count] = entity->GetID();
                    }
                    ++count;
                }
                for (auto *child : entity->GetChildren())
                {
                    self(self, child);
                }
            };
            for (auto *root : scene->GetRootEntities())
            {
                visit(visit, root);
            }
            return count;
        }

        // Column-major world transform, including scale, for building world-space bounds.
        int32_t GetEntityWorldMatrix(uint32_t entityId, float *matrix)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !matrix)
            {
                return 0;
            }
            const glm::mat4 world = entity->GetWorldTransform();
            std::memcpy(matrix, &world[0][0], sizeof(float) * 16);
            return 1;
        }

        const platform::InputState &GetInputState()
        {
            return core::Engine::GetInstance().GetWindow().GetInputState();
        }

        bool IsScriptInputEnabled()
        {
            return core::Engine::GetInstance().GetWindow().IsScriptInputEnabled();
        }

        // Gameplay input yields to UI: RmlUi documents and native canvases.
        bool IsUIPointerCaptured()
        {
            if (render::RmlUiRuntime::Get().IsPointerInputCaptured())
                return true;
            const auto *scene = core::Engine::GetInstance().GetScene();
            return scene && scene->GetUISystem().IsPointerOverUI();
        }

        bool IsUIKeyboardCaptured()
        {
            if (render::RmlUiRuntime::Get().IsKeyboardInputCaptured())
                return true;
            const auto *scene = core::Engine::GetInstance().GetScene();
            return scene && scene->GetUISystem().IsKeyboardCaptured();
        }

        bool IsFiniteVector3(NativeVector3 value)
        {
            return std::isfinite(value.x) &&
                   std::isfinite(value.y) &&
                   std::isfinite(value.z);
        }

        NativeVector3 GetEntityPosition(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return {};
            }

            const auto position = entity->GetPosition();
            return NativeVector3{position.x, position.y, position.z};
        }

        NativeVector3 GetEntityWorldPosition(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return {};
            }

            const auto position = entity->GetWorldPosition();
            return NativeVector3{position.x, position.y, position.z};
        }

        void SetEntityWorldPosition(uint32_t entityId, NativeVector3 position)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !IsFiniteVector3(position))
            {
                return;
            }

            entity->SetWorldPosition(glm::vec3(position.x, position.y, position.z));
        }

        void SetEntityPosition(uint32_t entityId, NativeVector3 position)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !IsFiniteVector3(position))
            {
                return;
            }

            entity->SetPosition(glm::vec3(position.x, position.y, position.z));
        }

        NativeVector3 GetEntityRotation(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return {};
            }

            const auto rotation = entity->GetRotation();
            return NativeVector3{rotation.x, rotation.y, rotation.z};
        }

        NativeVector3 GetEntityWorldRotation(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return {};
            }

            const auto rotation = entity->GetWorldRotation();
            return NativeVector3{rotation.x, rotation.y, rotation.z};
        }

        void SetEntityRotation(uint32_t entityId, NativeVector3 rotation)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !IsFiniteVector3(rotation))
            {
                return;
            }

            entity->SetRotation(glm::vec3(rotation.x, rotation.y, rotation.z));
        }

        void SetEntityWorldRotation(uint32_t entityId, NativeVector3 rotation)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !IsFiniteVector3(rotation))
            {
                return;
            }

            entity->SetWorldRotation(glm::vec3(rotation.x, rotation.y, rotation.z));
        }

        NativeQuaternion GetEntityRotationQuaternion(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
                return {};

            const glm::vec3 radians = glm::radians(entity->GetRotation());
            const glm::quat rotation = glm::normalize(glm::quat_cast(
                glm::eulerAngleXYZ(radians.x, radians.y, radians.z)));
            return {rotation.x, rotation.y, rotation.z, rotation.w};
        }

        void SetEntityRotationQuaternion(uint32_t entityId, NativeQuaternion value)
        {
            auto *entity = FindEntity(entityId);
            const glm::quat input(value.w, value.x, value.y, value.z);
            const float lengthSquared = glm::dot(input, input);
            if (!entity || !std::isfinite(lengthSquared) || lengthSquared <= 1.0e-12f)
                return;

            const glm::mat4 matrix = glm::mat4_cast(glm::normalize(input));
            float x = 0.0f, y = 0.0f, z = 0.0f;
            glm::extractEulerAngleXYZ(matrix, x, y, z);
            entity->SetRotation(glm::degrees(glm::vec3(x, y, z)));
        }

        NativeVector3 GetEntityScale(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return {};
            }

            const auto scale = entity->GetScale();
            return NativeVector3{scale.x, scale.y, scale.z};
        }

        void SetEntityScale(uint32_t entityId, NativeVector3 scale)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !IsFiniteVector3(scale))
            {
                return;
            }

            entity->SetScale(glm::vec3(scale.x, scale.y, scale.z));
        }

        NativeVector3 GetEntityForward(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return NativeVector3{0.0f, 0.0f, -1.0f};
            }

            const glm::mat4 worldTransform = entity->GetWorldTransform();
            const glm::vec3 forward = glm::normalize(-glm::vec3(worldTransform[2]));
            return NativeVector3{forward.x, forward.y, forward.z};
        }

        NativeVector3 GetEntityRight(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return NativeVector3{1.0f, 0.0f, 0.0f};
            }

            const glm::mat4 worldTransform = entity->GetWorldTransform();
            const glm::vec3 right = glm::normalize(glm::vec3(worldTransform[0]));
            return NativeVector3{right.x, right.y, right.z};
        }

        int32_t GetEntityActive(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity && entity->IsSelfActive() ? 1 : 0;
        }

        void SetEntityActive(uint32_t entityId, int32_t active)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return;
            }

            entity->SetActive(active != 0);
        }

        int32_t GetEntityTagCount(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? static_cast<int32_t>(entity->GetTags().size()) : 0;
        }

        const char *GetEntityTag(uint32_t entityId, int32_t tagIndex)
        {
            thread_local std::string tagStorage;
            tagStorage.clear();

            auto *entity = FindEntity(entityId);
            if (!entity || tagIndex < 0 || tagIndex >= static_cast<int32_t>(entity->GetTags().size()))
            {
                return tagStorage.c_str();
            }

            tagStorage = entity->GetTags()[static_cast<std::size_t>(tagIndex)];
            return tagStorage.c_str();
        }

        int32_t AddEntityTag(uint32_t entityId, const char *tag)
        {
            auto *entity = FindEntity(entityId);
            if (!entity || !tag || *tag == '\0' || entity->HasTag(tag))
                return 0;
            entity->AddTag(tag);
            return 1;
        }

        int32_t RemoveEntityTag(uint32_t entityId, const char *tag)
        {
            auto *entity = FindEntity(entityId);
            return entity && tag && entity->RemoveTag(tag) ? 1 : 0;
        }

        int32_t DestroyEntity(uint32_t entityId)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            return scene && scene->DestroyEntity(entityId) ? 1 : 0;
        }

        const char *GetEntityName(uint32_t entityId)
        {
            thread_local std::string nameStorage;
            auto *entity = FindEntity(entityId);
            nameStorage = entity ? entity->GetName() : std::string{};
            return nameStorage.c_str();
        }

        uint32_t FindEntityByName(const char *name)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            auto *entity = activeScene && name ? activeScene->FindEntityByName(name) : nullptr;
            return entity ? entity->GetID() : 0;
        }

        int32_t GetEntityCountByTag(const char *tag)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            return activeScene && tag ? static_cast<int32_t>(activeScene->FindEntitiesByTag(tag).size()) : 0;
        }

        uint32_t GetEntityByTag(const char *tag, int32_t index)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            if (!activeScene || !tag || index < 0)
            {
                return 0;
            }

            const auto entities = activeScene->FindEntitiesByTag(tag);
            return index < static_cast<int32_t>(entities.size()) && entities[static_cast<std::size_t>(index)]
                       ? entities[static_cast<std::size_t>(index)]->GetID()
                       : 0;
        }

        // Mirrors RuntimeComponentIndex::Active: inactive entities and disabled
        // scripts stay unstarted until the scene's own update reaches them.
        void StartPrefabScripts(scene::Entity *entity)
        {
            if (entity)
                scene::ScriptComponent::StartHierarchy(*entity);
        }

        uint32_t InstantiatePrefab(const char *prefabReference)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            if (!activeScene || !prefabReference || prefabReference[0] == '\0')
            {
                return 0;
            }

            std::string errorMessage;
            auto *instance = scene::Prefab::Instantiate(*activeScene, prefabReference, nullptr, &errorMessage);
            if (!instance)
            {
                if (!errorMessage.empty())
                {
                    DispatchScriptLog(ScriptLogSeverity::Warning,
                                      "Failed to instantiate prefab '" + std::string(prefabReference) + "': " + errorMessage);
                }
                return 0;
            }

            // Start scripts now so the caller can GetComponent<TScript>() on the
            // returned entity instead of waiting for the next script update.
            if (activeScene->IsRuntimeStarted())
                StartPrefabScripts(instance);

            return instance->GetID();
        }

        // Spawning in two steps lets C# place and configure a new object before any of its scripts run OnCreate:
        // InstantiatePrefabPrepared creates the object (under `parentId` when non-zero) with its scripts created
        // and configured, then StartEntityScripts runs their OnCreate.
        uint32_t InstantiatePrefabPrepared(const char *prefabReference, uint32_t parentId)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            if (!activeScene || !prefabReference || prefabReference[0] == '\0')
                return 0;
            auto *parent = parentId != 0 ? activeScene->FindEntityByID(parentId) : nullptr;
            if (parentId != 0 && !parent)
            {
                DispatchScriptLog(ScriptLogSeverity::Warning, "Cannot instantiate prefab '" + std::string(prefabReference) +
                                                                  "': the parent no longer exists.");
                return 0;
            }
            std::string errorMessage;
            auto *instance = scene::Prefab::Instantiate(*activeScene, prefabReference, parent, &errorMessage);
            if (!instance)
            {
                if (!errorMessage.empty())
                    DispatchScriptLog(ScriptLogSeverity::Warning,
                                      "Failed to instantiate prefab '" + std::string(prefabReference) + "': " + errorMessage);
                return 0;
            }
            if (activeScene->IsRuntimeStarted())
                scene::ScriptComponent::PrepareHierarchy(*instance);
            return instance->GetID();
        }

        // Mirrors ScriptBridge.NativeRuntimeClock.
        struct RuntimeClockData
        {
            float deltaTime;
            float unscaledDeltaTime;
            float fixedDeltaTime;
            float timeScale;
            double time;
            double unscaledTime;
            uint64_t frameCount;
        };
        static_assert(sizeof(RuntimeClockData) == 40);

        void GetRuntimeClock(RuntimeClockData *clock)
        {
            if (!clock)
                return;
            const auto *activeScene = core::Engine::GetInstance().GetScene();
            const scene::Scene::RuntimeClock state = activeScene ? activeScene->GetRuntimeClock() : scene::Scene::RuntimeClock{};
            *clock = RuntimeClockData{
                .deltaTime = state.deltaTime,
                .unscaledDeltaTime = state.unscaledDeltaTime,
                .fixedDeltaTime = scene::Scene::kFixedTimeStep,
                .timeScale = activeScene ? activeScene->GetTimeScale() : 1.0f,
                .time = state.time,
                .unscaledTime = state.unscaledTime,
                .frameCount = state.frameCount,
            };
        }

        void StartEntityScripts(uint32_t entityId)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            auto *entity = activeScene ? activeScene->FindEntityByID(entityId) : nullptr;
            if (entity && activeScene->IsRuntimeStarted())
                scene::ScriptComponent::StartHierarchy(*entity);
        }

        int32_t PreloadPrefab(const char *prefabReference)
        {
            return prefabReference && prefabReference[0] != '\0' && scene::Prefab::Preload(prefabReference).ready ? 1 : 0;
        }

        int32_t IsPrefabReady(const char *prefabReference)
        {
            return prefabReference && prefabReference[0] != '\0' && scene::Prefab::IsReady(prefabReference) ? 1 : 0;
        }

        struct SceneStreamingRequest
        {
            std::uint64_t id, generation;
            std::int32_t operation, state;
            float progress;
            const char *path;
            const char *error;
        };
        static_assert(sizeof(SceneStreamingRequest) == 48);
        int ControlSceneStreaming(SceneStreamingRequest *request)
        {
            if (!request) return 0;
            static thread_local std::string error;
            error.clear();
            request->error = nullptr;
            try
            {
                // Full transitions outlive the outgoing scene generation.
                if (request->operation == 7)
                {
                    const auto &status = core::Engine::GetInstance().GetSceneLoading().Status();
                    request->state = static_cast<std::int32_t>(status.stage);
                    error = status.error;
                    request->error = error.c_str();
                    return 1;
                }
                auto *scene = core::Engine::GetInstance().GetScene();
                if (!scene || !scene->IsRuntimeStarted()) throw std::runtime_error("Scene streaming requires runtime");
                auto &streaming = scene->GetStreaming();
                if (request->operation != 0 && request->operation != 6 && request->generation != streaming.Generation()) throw std::runtime_error("Scene section belongs to a previous scene");
                switch (request->operation)
                {
                case 0:
                    if (!request->path || !request->path[0]) return 0;
                    request->id = streaming.Load(core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(request->path), request->state != 0);
                    request->generation = streaming.Generation();
                    return request->id != 0;
                case 1:
                {
                    const auto status = streaming.Status(request->id);
                    request->state = static_cast<std::int32_t>(status.state);
                    request->progress = status.progress;
                    error = status.error;
                    request->error = error.c_str();
                    return 1;
                }
                case 2: return streaming.Activate(request->id);
                case 3: return streaming.Cancel(request->id);
                case 4: return streaming.Unload(request->id);
                case 5: return streaming.Forget(request->id);
                case 6: request->generation = streaming.Generation(); return 1;
                default: return 0;
                }
            }
            catch (const std::exception &exception) { error = exception.what(); request->error = error.c_str(); return 0; }
        }

        int LoadScene(const char *sceneAssetReference)
        {
            if (!sceneAssetReference || sceneAssetReference[0] == '\0')
            {
                return 0;
            }
            return core::Engine::GetInstance().RequestSceneLoad(sceneAssetReference) ? 1 : 0;
        }

        const char *GetActiveScenePath()
        {
            const auto *activeScene = core::Engine::GetInstance().GetScene();
            return activeScene ? activeScene->GetFilePath().c_str() : "";
        }

        int32_t GetWindowedSize(int32_t *width, int32_t *height)
        {
            if (!width || !height) return 0;
            const auto size = core::Engine::GetInstance().GetWindow().GetWindowedSize();
            *width = size.width; *height = size.height;
            return size.width > 0 && size.height > 0;
        }
        int32_t GetWindowedSizeLimit(int32_t *width, int32_t *height)
        {
            if (!width || !height) return 0;
            const auto size = core::Engine::GetInstance().GetWindow().GetWindowedSizeLimit();
            *width = size.width; *height = size.height;
            return size.width > 0 && size.height > 0;
        }
        int32_t SetWindowedSize(int32_t width, int32_t height)
        {
            return core::Engine::GetInstance().GetWindow().SetWindowedSize(width, height) ? 1 : 0;
        }

        int32_t GetWindowFullscreen()
        {
            return core::Engine::GetInstance().GetWindow().IsFullscreen() ? 1 : 0;
        }

        void SetWindowFullscreen(int32_t fullscreen)
        {
            auto &engine = core::Engine::GetInstance();
            // Project display preferences belong to the standalone game window.
            // Play-in-editor scripts must not change the editor host's window mode.
            if (engine.GetConfig().isEditorHost) return;
            engine.GetWindow().SetFullscreen(fullscreen != 0);
        }

        NativeVector3 GetViewportPointer()
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured()) return {};
            auto &window = core::Engine::GetInstance().GetWindow();
            auto *scene = core::Engine::GetInstance().GetScene();
            glm::vec2 size{}, pointer{};
            bool inside = false;
            if (scene && scene->GetRuntimeUIInputOverride(size, pointer, inside))
            {
                if (!inside || size.x <= 0 || size.y <= 0) return {};
                glm::vec4 viewport{};
                if (scene->GetRuntimePointerViewport(viewport))
                {
                    // UI events keep their frame snapshot, but aiming samples at
                    // the instant of the query, after simulation and camera work.
                    auto *handle = static_cast<GLFWwindow *>(window.GetWindow());
                    if (!handle) return {};
                    double cursorX = 0, cursorY = 0;
                    glfwGetCursorPos(handle, &cursorX, &cursorY);
                    const double x = (cursorX - viewport.x) / viewport.z;
                    const double y = (cursorY - viewport.y) / viewport.w;
                    if (x < 0 || y < 0 || x >= 1 || y >= 1) return {};
                    return {static_cast<float>(x), static_cast<float>(y), 1};
                }
                return {pointer.x / size.x, 1.0f - pointer.y / size.y, 1};
            }
            int width = 0, height = 0;
            auto *handle = static_cast<GLFWwindow *>(window.GetWindow());
            if (!handle || !glfwGetWindowAttrib(handle, GLFW_FOCUSED)) return {};
            glfwGetWindowSize(handle, &width, &height); // Cursor coordinates are logical pixels, not framebuffer pixels.
            double cursorX = 0, cursorY = 0;
            glfwGetCursorPos(handle, &cursorX, &cursorY);
            if (width <= 0 || height <= 0 || cursorX < 0 || cursorY < 0 || cursorX >= width || cursorY >= height) return {};
            return {static_cast<float>(cursorX / width), static_cast<float>(cursorY / height), 1};
        }
        int32_t ViewportToWorldRay(uint32_t entityId, NativeVector3 point, NativeVector3 *origin, NativeVector3 *direction)
        {
            if (!origin || !direction || !std::isfinite(point.x) || !std::isfinite(point.y) || point.x < 0 || point.x > 1 || point.y < 0 || point.y > 1) return 0;
            auto *entity = FindEntity(entityId);
            auto *camera = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            if (!camera) return 0;
            auto &engine = core::Engine::GetInstance();
            const auto extents = engine.GetWindow().GetExtents();
            glm::vec2 size(extents.width, extents.height), pointer{};
            bool inside = false;
            if (auto *scene = engine.GetScene()) (void)scene->GetRuntimeUIInputOverride(size, pointer, inside);
            if (size.x <= 0 || size.y <= 0) return 0;
            const auto data = camera->GetCameraData(static_cast<int>(size.x), static_cast<int>(size.y));
            const auto inverse = glm::inverse(data.projection * data.view);
            auto nearPoint = inverse * glm::vec4(point.x * 2 - 1, 1 - point.y * 2, 1, 1);
            auto farPoint = inverse * glm::vec4(point.x * 2 - 1, 1 - point.y * 2, -1, 1);
            if (std::abs(nearPoint.w) < 0.000001f || std::abs(farPoint.w) < 0.000001f) return 0;
            const glm::vec3 start = glm::vec3(nearPoint) / nearPoint.w;
            const glm::vec3 delta = glm::vec3(farPoint) / farPoint.w - start;
            const float length = glm::length(delta);
            if (!std::isfinite(length) || length < 0.000001f) return 0;
            const auto ray = delta / length;
            *origin = {start.x, start.y, start.z}; *direction = {ray.x, ray.y, ray.z};
            return 1;
        }

        // The inverse of ViewportToWorldRay, in the same viewport: x, y 0..1 from the top-left, z the distance in front.
        int32_t WorldToViewport(uint32_t entityId, NativeVector3 world, NativeVector3 *viewport)
        {
            if (!viewport || !IsFiniteVector3(world)) return 0;
            auto *entity = FindEntity(entityId);
            auto *camera = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            if (!camera) return 0;
            auto &engine = core::Engine::GetInstance();
            const auto extents = engine.GetWindow().GetExtents();
            glm::vec2 size(extents.width, extents.height), pointer{};
            bool inside = false;
            if (auto *scene = engine.GetScene()) (void)scene->GetRuntimeUIInputOverride(size, pointer, inside);
            const auto point = camera->WorldToViewport(glm::vec3(world.x, world.y, world.z), static_cast<int>(size.x), static_cast<int>(size.y));
            if (!point) return 0;
            *viewport = {point->x, point->y, point->z};
            return 1;
        }

        // Graphics quality crosses the bridge as the keyed text of GraphicsQualitySettings.h (FormatGraphicsQuality,
        // ParseGraphicsQuality), UTF-8 without a terminator, so the layout never depends on the settings' order or
        // count. Each writer returns the byte length the text needs, writing it only when `capacity` holds it, and -1
        // on failure; the managed side calls again with a larger buffer.
        int32_t CopyBridgeText(const std::string &text, uint8_t *buffer, int32_t capacity)
        {
            if (text.size() > static_cast<std::size_t>((std::numeric_limits<int32_t>::max)())) return -1;
            const auto length = static_cast<int32_t>(text.size());
            if (buffer && capacity >= length) std::memcpy(buffer, text.data(), text.size());
            return length;
        }
        int32_t DescribeGraphicsQuality(uint8_t *buffer, int32_t capacity)
        {
            return CopyBridgeText(render::DescribeGraphicsQualitySettings(), buffer, capacity);
        }
        int32_t GetGraphicsQuality(int32_t preset, uint8_t *buffer, int32_t capacity)
        {
            if (preset < -1 || preset >= static_cast<int32_t>(render::GraphicsPresetCount)) return -1;
            auto &service = core::Engine::GetInstance().GetRhiRenderService();
            const auto quality = preset == -1 ? service.GetGraphicsQuality()
                                              : service.GetGraphicsPreset(static_cast<render::GraphicsPreset>(preset));
            return CopyBridgeText(render::FormatGraphicsQuality(quality), buffer, capacity);
        }
        // Entries the text lacks keep their default ("no cap"); unknown ids or values out of range reject it whole.
        int32_t SetGraphicsQuality(const uint8_t *text, int32_t length)
        {
            if (!text || length < 0) return 0;
            render::GraphicsQuality quality;
            if (!render::ParseGraphicsQuality({reinterpret_cast<const char *>(text), static_cast<std::size_t>(length)},
                                              quality, render::UnknownGraphicsQualityKeys::Reject))
                return 0;
            return core::Engine::GetInstance().GetRhiRenderService().SetGraphicsQuality(quality) ? 1 : 0;
        }

        int32_t GetDisplayVSync() { return core::Engine::GetInstance().IsVSyncEnabled() ? 1 : 0; }
        int32_t SetDisplayVSync(int32_t enabled)
        {
            // Swapchain recreation can fail; never unwind C++ through a managed callback.
            try { return core::Engine::GetInstance().SetVSyncEnabled(enabled != 0) ? 1 : 0; }
            catch (...) { return 0; }
        }
        // HDR output (docs/HDR_OUTPUT.md): modes are rhi::DisplayOutputMode values.
        int32_t GetHdrOutput() { return static_cast<int32_t>(core::Engine::GetInstance().GetDisplayOutput()); }
        int32_t IsHdrOutputSupported(int32_t mode)
        {
            if (mode < 0 || mode > 2) return 0;
            try { return core::Engine::GetInstance().SupportsDisplayOutput(static_cast<render::rhi::DisplayOutputMode>(mode)) ? 1 : 0; }
            catch (...) { return 0; }
        }
        int32_t SetHdrOutput(int32_t mode)
        {
            if (mode < 0 || mode > 2) return 0;
            try { return core::Engine::GetInstance().SetDisplayOutput(static_cast<render::rhi::DisplayOutputMode>(mode)) ? 1 : 0; }
            catch (...) { return 0; }
        }
        int32_t GetHdrLuminance(float *paperWhite, float *peak)
        {
            if (!paperWhite || !peak) return 0;
            const auto luminance = core::Engine::GetInstance().GetDisplayLuminance();
            *paperWhite = luminance.paperWhiteNits;
            *peak = luminance.peakNits;
            return 1;
        }
        int32_t SetHdrLuminance(float paperWhite, float peak)
        {
            if (!std::isfinite(paperWhite) || !std::isfinite(peak)) return 0;
            core::Engine::GetInstance().SetDisplayLuminance({paperWhite, peak});
            return 1;
        }
        double GetFrameRateLimit() { return core::Engine::GetInstance().GetMaxFrameRate(); }
        int32_t SetFrameRateLimit(double framesPerSecond)
        {
            if (!std::isfinite(framesPerSecond) || framesPerSecond < 0.0) return 0;
            try { core::Engine::GetInstance().SetMaxFrameRate(framesPerSecond); return 1; }
            catch (...) { return 0; }
        }
        int32_t SetSceneShadowResolution(int32_t resolution)
        {
            if (resolution < 256 || resolution > 8192) return 0;
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene) return 0;
            for (auto *light : scene->GetLights())
            {
                if (light->type != scene::LightType::Directional) continue;
                light->directionalShadowSettings.resolution = resolution;
                light->isDirty = true;
            }
            return 1;
        }

        void QuitApplication()
        {
            core::Engine::GetInstance().RequestApplicationQuit();
        }

        const char *LoadScriptableObjectAsset(const char *assetReference)
        {
            static thread_local std::string assetData;
            assetData.clear();
            if (!assetReference || *assetReference == '\0')
            {
                return assetData.c_str();
            }

            const auto path = core::Engine::GetInstance().GetAssetManager().ResolveAssetPath(assetReference);
            PlutoGE::content::InputFile input(path, std::ios::in | std::ios::binary);
            if (!input.is_open())
            {
                return assetData.c_str();
            }

            std::ostringstream stream;
            stream << input.rdbuf();
            assetData = stream.str();
            return assetData.c_str();
        }

        int32_t HasEntityComponent(uint32_t entityId, int32_t componentKind)
        {
            return FindComponent(entityId, static_cast<ManagedComponentKind>(componentKind)) ? 1 : 0;
        }

        int32_t GetComponentEnabled(uint32_t entityId, int32_t componentKind)
        {
            auto *component = FindComponent(entityId, static_cast<ManagedComponentKind>(componentKind));
            return component && component->IsEnabled() ? 1 : 0;
        }

        void SetComponentEnabled(uint32_t entityId, int32_t componentKind, int32_t enabled)
        {
            auto *component = FindComponent(entityId, static_cast<ManagedComponentKind>(componentKind));
            if (!component)
            {
                return;
            }

            component->SetEnabled(enabled != 0);
        }

        int32_t GetCameraMain(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            auto *cameraComponent = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            return cameraComponent && cameraComponent->IsMainCamera() ? 1 : 0;
        }

        void SetCameraMain(uint32_t entityId, int32_t isMain)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return;
            }

            if (auto *cameraComponent = entity->GetComponent<scene::CameraComponent>())
            {
                cameraComponent->SetMainCamera(isMain != 0);
            }
        }

        float GetCameraFov(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return 0.0f;
            }

            auto *cameraComponent = entity->GetComponent<scene::CameraComponent>();
            return cameraComponent && cameraComponent->GetCamera() ? cameraComponent->GetCamera()->GetFOV() : 0.0f;
        }

        void SetCameraFov(uint32_t entityId, float fov)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return;
            }

            if (auto *cameraComponent = entity->GetComponent<scene::CameraComponent>(); cameraComponent && cameraComponent->GetCamera())
            {
                cameraComponent->GetCamera()->SetFOV(fov);
            }
        }

        int32_t GetCameraProjection(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            auto *component = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            return component && component->GetCamera() && component->GetCamera()->IsOrthographic() ? 1 : 0;
        }

        void SetCameraProjection(uint32_t entityId, int32_t projection)
        {
            auto *entity = FindEntity(entityId);
            auto *component = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            if (component && component->GetCamera() && (projection == 0 || projection == 1))
                component->GetCamera()->SetProjection(static_cast<render::CameraProjection>(projection));
        }

        float GetCameraOrthographicHeight(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            auto *component = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            return component && component->GetCamera() ? component->GetCamera()->GetOrthographicHeight() : 10.0f;
        }

        void SetCameraOrthographicHeight(uint32_t entityId, float height)
        {
            auto *entity = FindEntity(entityId);
            auto *component = entity ? entity->GetComponent<scene::CameraComponent>() : nullptr;
            if (component && component->GetCamera()) component->GetCamera()->SetOrthographicHeight(height);
        }

        float GetLightIntensity(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return 0.0f;
            }

            if (auto *lightComponent = entity->GetComponent<scene::LightComponent>())
            {
                return lightComponent->GetLight().intensity;
            }

            return 0.0f;
        }

        void SetLightIntensity(uint32_t entityId, float intensity)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return;
            }

            if (auto *lightComponent = entity->GetComponent<scene::LightComponent>())
            {
                lightComponent->SetIntensity(intensity);
            }
        }

        NativeVector3 GetLightColor(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return {};
            }

            if (auto *lightComponent = entity->GetComponent<scene::LightComponent>())
            {
                const auto color = lightComponent->GetLight().color;
                return NativeVector3{color.x, color.y, color.z};
            }

            return {};
        }

        void SetLightColor(uint32_t entityId, NativeVector3 color)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return;
            }

            if (auto *lightComponent = entity->GetComponent<scene::LightComponent>())
            {
                lightComponent->SetColor(glm::vec3(color.x, color.y, color.z));
            }
        }

        int32_t GetMeshStatic(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return 0;
            }

            if (auto *meshComponent = entity->GetComponent<scene::MeshComponent>())
            {
                return meshComponent->IsStatic() ? 1 : 0;
            }

            return 0;
        }

        void SetMeshStatic(uint32_t entityId, int32_t isStatic)
        {
            auto *entity = FindEntity(entityId);
            if (!entity)
            {
                return;
            }

            if (auto *meshComponent = entity->GetComponent<scene::MeshComponent>())
            {
                meshComponent->SetStatic(isStatic != 0);
            }
        }

        // Joints hidden from cameras (MeshComponent::SetCameraHiddenJoints), as a comma-separated list.
        const char *GetMeshCameraHiddenJoints(uint32_t entityId)
        {
            thread_local std::string jointsStorage;
            auto *entity = FindEntity(entityId);
            auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
            jointsStorage = meshComponent ? scene::CameraTagFilter::FormatTagList(meshComponent->GetCameraHiddenJoints()) : std::string{};
            return jointsStorage.c_str();
        }

        void SetMeshCameraHiddenJoints(uint32_t entityId, const char *joints)
        {
            auto *entity = FindEntity(entityId);
            if (auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr)
                meshComponent->SetCameraHiddenJoints(scene::CameraTagFilter::ParseTagList(joints ? joints : ""));
        }

        NativeVector3 GetMeshColor(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
            const auto drawn = meshComponent ? meshComponent->GetDrawnMaterials(false) : std::vector<render::Material *>{};
            if (drawn.empty())
            {
                return NativeVector3{1.0f, 1.0f, 1.0f};
            }

            const auto color = drawn.front()->GetConfig().color;
            return NativeVector3{color.r, color.g, color.b};
        }

        void SetMeshColor(uint32_t entityId, NativeVector3 color)
        {
            auto *entity = FindEntity(entityId);
            auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
            if (!meshComponent || !IsFiniteVector3(color))
            {
                return;
            }

            // Every material the mesh draws with, made this instance's own: a tint reaches submesh overrides too.
            for (auto *material : meshComponent->GetDrawnMaterials(true))
            {
                const auto alpha = material->GetConfig().color.a;
                material->SetColor(glm::vec4(color.x, color.y, color.z, alpha));
            }
        }

        scene::AnimationComponent *FindAnimation(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::AnimationComponent>() : nullptr;
        }

        int32_t GetAnimationClipCount(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component ? component->GetClipCount() : 0;
        }

        int32_t GetAnimationClipIndex(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component ? component->GetCurrentClipIndex() : 0;
        }

        void SetAnimationClipIndex(uint32_t entityId, int32_t clipIndex)
        {
            if (auto *component = FindAnimation(entityId))
            {
                component->SetCurrentClipIndex(clipIndex);
            }
        }

        const char *GetAnimationClipName(uint32_t entityId, int32_t clipIndex)
        {
            thread_local std::string clipNameStorage;
            clipNameStorage.clear();

            auto *component = FindAnimation(entityId);
            if (!component || clipIndex < 0 || clipIndex >= component->GetClipCount())
            {
                return clipNameStorage.c_str();
            }

            clipNameStorage = component->GetClips()[static_cast<size_t>(clipIndex)].name;
            return clipNameStorage.c_str();
        }

        float GetAnimationClipDuration(uint32_t entityId, int32_t clipIndex)
        {
            auto *component = FindAnimation(entityId);
            if (!component || clipIndex < 0 || clipIndex >= component->GetClipCount())
            {
                return 0.0f;
            }

            return component->GetClips()[static_cast<size_t>(clipIndex)].duration;
        }

        int32_t GetAnimationPlaying(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component && component->IsPlaying() ? 1 : 0;
        }
        void SetAnimationPlaying(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindAnimation(entityId))
                component->SetPlaying(value != 0);
        }
        int32_t GetAnimationLooping(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component && component->IsLooping() ? 1 : 0;
        }
        void SetAnimationLooping(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindAnimation(entityId))
                component->SetLooping(value != 0);
        }
        int32_t GetAnimationAutoplay(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component && component->IsAutoplay() ? 1 : 0;
        }
        void SetAnimationAutoplay(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindAnimation(entityId))
                component->SetAutoplay(value != 0);
        }
        float GetAnimationSpeed(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component ? component->GetSpeed() : 0.0f;
        }
        void SetAnimationSpeed(uint32_t entityId, float value)
        {
            if (auto *component = FindAnimation(entityId))
                component->SetSpeed(value);
        }
        float GetAnimationTime(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component ? component->GetTime() : 0.0f;
        }
        void SetAnimationTime(uint32_t entityId, float value)
        {
            if (auto *component = FindAnimation(entityId))
                component->Seek(value);
        }
        void AnimationPlay(uint32_t entityId)
        {
            if (auto *component = FindAnimation(entityId))
                component->Play();
        }
        void AnimationPause(uint32_t entityId)
        {
            if (auto *component = FindAnimation(entityId))
                component->Pause();
        }
        void AnimationStop(uint32_t entityId)
        {
            if (auto *component = FindAnimation(entityId))
                component->Stop();
        }
        void SetAnimationBoolParameter(uint32_t entityId, const char *name, int32_t value)
        {
            if (auto *component = FindAnimation(entityId); component && name)
            {
                component->SetBool(name, value != 0);
            }
        }
        void SetAnimationFloatParameter(uint32_t entityId, const char *name, float value)
        {
            if (auto *component = FindAnimation(entityId); component && name)
            {
                component->SetFloat(name, value);
            }
        }
        void SetAnimationIntParameter(uint32_t entityId, const char *name, int32_t value)
        {
            if (auto *component = FindAnimation(entityId); component && name)
            {
                component->SetInt(name, value);
            }
        }
        void SetAnimationTriggerParameter(uint32_t entityId, const char *name)
        {
            if (auto *component = FindAnimation(entityId); component && name)
            {
                component->SetTrigger(name);
            }
        }
        void ResetAnimationTriggerParameter(uint32_t entityId, const char *name)
        {
            if (auto *component = FindAnimation(entityId); component && name)
            {
                component->ResetTrigger(name);
            }
        }
        int32_t AnimationCrossFadeState(uint32_t entityId, const char *name, float duration, float startTime)
        {
            auto *component = FindAnimation(entityId);
            return component && name && component->CrossFadeState(name, duration, startTime) ? 1 : 0;
        }
        void SeekBlendedAnimation(uint32_t entityId, float time)
        {
            if (auto *component = FindAnimation(entityId)) component->Seek(time, true);
        }
        float GetAnimationPoseUpdateRate(uint32_t entityId)
        {
            const auto *component = FindAnimation(entityId);
            return component ? component->GetPoseUpdateRate() : 0.0f;
        }
        void SetAnimationPoseUpdateRate(uint32_t entityId, float updatesPerSecond)
        {
            if (auto *component = FindAnimation(entityId)) component->SetPoseUpdateRate(updatesPerSecond);
        }
        void AnimationPlayState(uint32_t entityId, const char *name)
        {
            if (auto *component = FindAnimation(entityId); component && name)
            {
                component->PlayState(name);
            }
        }

        int32_t GetRagdollEnabled(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component && component->IsRagdollEnabled() ? 1 : 0;
        }
        void SetRagdollEnabled(uint32_t entityId, int32_t enabled)
        {
            if (auto *component = FindAnimation(entityId)) component->SetRagdollEnabled(enabled != 0);
        }
        float GetRagdollWeight(uint32_t entityId)
        {
            auto *component = FindAnimation(entityId);
            return component ? component->GetRagdollWeight() : 0.0f;
        }
        void SetRagdollWeight(uint32_t entityId, float weight)
        {
            if (auto *component = FindAnimation(entityId)) component->SetRagdollWeight(weight);
        }
        void AddRagdollImpulse(uint32_t entityId, NativeVector3 impulse)
        {
            if (auto *component = FindAnimation(entityId))
                component->AddRagdollImpulse(glm::vec3(impulse.x, impulse.y, impulse.z));
        }
        void ResetRagdoll(uint32_t entityId)
        {
            if (auto *component = FindAnimation(entityId)) component->ResetRagdoll();
        }

        scene::ActiveRagdollComponent *FindActiveRagdoll(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::ActiveRagdollComponent>() : nullptr;
        }
        float GetActiveRagdollPositionStrength(uint32_t entityId) { auto *c = FindActiveRagdoll(entityId); return c ? c->GetPositionStrength() : 0.0f; }
        void SetActiveRagdollPositionStrength(uint32_t entityId, float value) { if (auto *c = FindActiveRagdoll(entityId)) c->SetPositionStrength(value); }
        float GetActiveRagdollRotationStrength(uint32_t entityId) { auto *c = FindActiveRagdoll(entityId); return c ? c->GetRotationStrength() : 0.0f; }
        void SetActiveRagdollRotationStrength(uint32_t entityId, float value) { if (auto *c = FindActiveRagdoll(entityId)) c->SetRotationStrength(value); }
        float GetActiveRagdollDamping(uint32_t entityId) { auto *c = FindActiveRagdoll(entityId); return c ? c->GetDamping() : 0.0f; }
        void SetActiveRagdollDamping(uint32_t entityId, float value) { if (auto *c = FindActiveRagdoll(entityId)) c->SetDamping(value); }

        scene::RigidbodyComponent *FindRigidbody(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::RigidbodyComponent>() : nullptr;
        }

        scene::ColliderComponent *FindCollider(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::ColliderComponent>() : nullptr;
        }

        float GetRigidbodyMass(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component ? component->GetMass() : 0.0f;
        }
        void SetRigidbodyMass(uint32_t entityId, float value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetMass(value);
        }
        float GetRigidbodyLinearDrag(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component ? component->GetLinearDrag() : 0.0f;
        }
        void SetRigidbodyLinearDrag(uint32_t entityId, float value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetLinearDrag(value);
        }
        float GetRigidbodyAngularDrag(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component ? component->GetAngularDrag() : 0.0f;
        }
        void SetRigidbodyAngularDrag(uint32_t entityId, float value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetAngularDrag(value);
        }
        float GetRigidbodyFriction(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component ? component->GetFriction() : 0.0f;
        }
        void SetRigidbodyFriction(uint32_t entityId, float value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetFriction(value);
        }
        int32_t GetRigidbodyUseGravity(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component && component->UsesGravity() ? 1 : 0;
        }
        void SetRigidbodyUseGravity(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetUseGravity(value != 0);
        }
        int32_t GetRigidbodyKinematic(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component && component->IsKinematic() ? 1 : 0;
        }
        void SetRigidbodyKinematic(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetKinematic(value != 0);
        }
        int32_t GetRigidbodyFreezeRotation(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            return component && component->HasFreezeRotation() ? 1 : 0;
        }
        void SetRigidbodyFreezeRotation(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindRigidbody(entityId))
                component->SetFreezeRotation(value != 0);
        }
        NativeVector3 GetRigidbodyCenterOfMass(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            const auto value = component ? component->GetCenterOfMass() : glm::vec3{0.0f};
            return NativeVector3{value.x, value.y, value.z};
        }
        void SetRigidbodyCenterOfMass(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindRigidbody(entityId); component && IsFiniteVector3(value))
                component->SetCenterOfMass(glm::vec3(value.x, value.y, value.z));
        }
        NativeVector3 GetRigidbodyVelocity(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            const auto value = component ? component->GetVelocity() : glm::vec3{0.0f};
            return NativeVector3{value.x, value.y, value.z};
        }
        NativeVector3 GetRigidbodyVelocityAtPoint(uint32_t entityId, NativeVector3 worldPosition)
        {
            glm::vec3 velocity{0.0f};
            if (auto *scene = core::Engine::GetInstance().GetScene();
                scene && IsFiniteVector3(worldPosition))
            {
                scene->GetRigidbodyVelocityAtPoint(
                    entityId, glm::vec3(worldPosition.x, worldPosition.y, worldPosition.z), velocity);
            }
            return NativeVector3{velocity.x, velocity.y, velocity.z};
        }
        void SetRigidbodyVelocity(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindRigidbody(entityId); component && IsFiniteVector3(value))
            {
                component->SetVelocity(glm::vec3(value.x, value.y, value.z));
            }
        }
        NativeVector3 GetRigidbodyAngularVelocity(uint32_t entityId)
        {
            auto *component = FindRigidbody(entityId);
            const auto value = component ? component->GetAngularVelocity() : glm::vec3{0.0f};
            return NativeVector3{value.x, value.y, value.z};
        }
        void SetRigidbodyAngularVelocity(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindRigidbody(entityId); component && IsFiniteVector3(value))
            {
                component->SetAngularVelocity(glm::vec3(value.x, value.y, value.z));
            }
        }

        NativeVector3 GetMeshEmission(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
            const auto drawn = meshComponent ? meshComponent->GetDrawnMaterials(false) : std::vector<render::Material *>{};
            if (drawn.empty())
            {
                return {};
            }

            const auto emission = drawn.front()->GetConfig().emission;
            return NativeVector3{emission.r, emission.g, emission.b};
        }

        void SetMeshEmission(uint32_t entityId, NativeVector3 emission)
        {
            auto *entity = FindEntity(entityId);
            auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
            if (!meshComponent || !IsFiniteVector3(emission))
            {
                return;
            }

            const glm::vec3 clamped((std::max)(emission.x, 0.0f), (std::max)(emission.y, 0.0f), (std::max)(emission.z, 0.0f));
            for (auto *material : meshComponent->GetDrawnMaterials(true))
            {
                material->SetEmission(clamped);
            }
        }

        // Positions are xyz triples; normals (xyz) and uvs (uv) are optional. Missing
        // normals are smoothed from the triangles. Returns 0 for invalid input.
        int32_t SetMeshGeometry(uint32_t entityId, const float *positions, const float *normals, const float *uvs,
                                int32_t vertexCount, const uint32_t *indices, int32_t indexCount)
        {
            auto *entity = FindEntity(entityId);
            auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr;
            if (!meshComponent || vertexCount < 0 || indexCount < 0 || (vertexCount > 0 && !positions) || (indexCount > 0 && !indices))
            {
                return 0;
            }

            render::MeshData data;
            data.vertices.resize(static_cast<std::size_t>(vertexCount));
            for (std::size_t i = 0; i < data.vertices.size(); ++i)
            {
                auto &vertex = data.vertices[i];
                vertex.position = {positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]};
                if (!std::isfinite(vertex.position[0]) || !std::isfinite(vertex.position[1]) || !std::isfinite(vertex.position[2]))
                {
                    return 0;
                }
                vertex.normal = normals ? std::array<float, 3>{normals[i * 3], normals[i * 3 + 1], normals[i * 3 + 2]}
                                        : std::array<float, 3>{0.0f, 0.0f, 0.0f};
                vertex.uv = uvs ? std::array<float, 2>{uvs[i * 2], uvs[i * 2 + 1]} : std::array<float, 2>{0.0f, 0.0f};
                vertex.tangent = {0.0f, 0.0f, 0.0f, 0.0f}; // Generated by the mesh.
                vertex.uv2 = vertex.uv;
            }
            data.indices.assign(indices, indices + indexCount);
            if (!render::Mesh::IsValidTriangleList(data))
            {
                return 0;
            }

            if (!normals)
            {
                for (std::size_t i = 0; i + 2 < data.indices.size(); i += 3)
                {
                    auto position = [&](std::size_t corner) {
                        const auto &p = data.vertices[data.indices[i + corner]].position;
                        return glm::vec3(p[0], p[1], p[2]);
                    };
                    const glm::vec3 face = glm::cross(position(1) - position(0), position(2) - position(0));
                    for (std::size_t corner = 0; corner < 3; ++corner)
                    {
                        auto &normal = data.vertices[data.indices[i + corner]].normal;
                        normal = {normal[0] + face.x, normal[1] + face.y, normal[2] + face.z};
                    }
                }
                for (auto &vertex : data.vertices)
                {
                    const glm::vec3 normal(vertex.normal[0], vertex.normal[1], vertex.normal[2]);
                    const float length = glm::length(normal);
                    const glm::vec3 unit = length > 1e-8f ? normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
                    vertex.normal = {unit.x, unit.y, unit.z};
                }
            }
            return meshComponent->SetRuntimeGeometry(std::move(data)) ? 1 : 0;
        }

        void ClearMeshGeometry(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            if (auto *meshComponent = entity ? entity->GetComponent<scene::MeshComponent>() : nullptr)
            {
                meshComponent->ClearRuntimeGeometry();
            }
        }
        void AddRigidbodyForce(uint32_t entityId, NativeVector3 value)
        {
            if (IsFiniteVector3(value))
            {
                if (auto *activeScene = core::Engine::GetInstance().GetScene())
                {
                    activeScene->AddRigidbodyForce(entityId, glm::vec3(value.x, value.y, value.z), false);
                }
            }
        }
        void AddRigidbodyImpulse(uint32_t entityId, NativeVector3 value)
        {
            if (IsFiniteVector3(value))
            {
                if (auto *activeScene = core::Engine::GetInstance().GetScene())
                {
                    activeScene->AddRigidbodyForce(entityId, glm::vec3(value.x, value.y, value.z), true);
                }
            }
        }

        void AddRigidbodyForceAtPosition(uint32_t entityId, NativeVector3 value, NativeVector3 worldPosition)
        {
            if (IsFiniteVector3(value) && IsFiniteVector3(worldPosition))
            {
                if (auto *activeScene = core::Engine::GetInstance().GetScene())
                {
                    activeScene->AddRigidbodyForce(
                        entityId,
                        glm::vec3(value.x, value.y, value.z),
                        false,
                        glm::vec3(worldPosition.x, worldPosition.y, worldPosition.z));
                }
            }
        }

        void AddRigidbodyImpulseAtPosition(uint32_t entityId, NativeVector3 value, NativeVector3 worldPosition)
        {
            if (IsFiniteVector3(value) && IsFiniteVector3(worldPosition))
            {
                if (auto *activeScene = core::Engine::GetInstance().GetScene())
                {
                    activeScene->AddRigidbodyForce(
                        entityId,
                        glm::vec3(value.x, value.y, value.z),
                        true,
                        glm::vec3(worldPosition.x, worldPosition.y, worldPosition.z));
                }
            }
        }

        int32_t GetColliderShape(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            return component ? static_cast<int32_t>(component->GetShape()) : 0;
        }
        void SetColliderShape(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindCollider(entityId))
            {
                component->SetShape(static_cast<scene::ColliderShape>(
                    std::clamp(value, 0, static_cast<int32_t>(scene::ColliderShape::ConvexHull))));
            }
        }
        NativeVector3 GetColliderCenter(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            const auto value = component ? component->GetCenter() : glm::vec3{0.0f};
            return NativeVector3{value.x, value.y, value.z};
        }
        void SetColliderCenter(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindCollider(entityId); component && IsFiniteVector3(value))
            {
                component->SetCenter(glm::vec3(value.x, value.y, value.z));
            }
        }
        NativeVector3 GetColliderSize(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            const auto value = component ? component->GetSize() : glm::vec3{1.0f};
            return NativeVector3{value.x, value.y, value.z};
        }
        void SetColliderSize(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindCollider(entityId); component && IsFiniteVector3(value))
            {
                component->SetSize(glm::vec3(value.x, value.y, value.z));
            }
        }
        float GetColliderRadius(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            return component ? component->GetRadius() : 0.0f;
        }
        void SetColliderRadius(uint32_t entityId, float value)
        {
            if (auto *component = FindCollider(entityId))
                component->SetRadius(value);
        }
        float GetColliderHeight(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            return component ? component->GetHeight() : 0.0f;
        }
        void SetColliderHeight(uint32_t entityId, float value)
        {
            if (auto *component = FindCollider(entityId))
                component->SetHeight(value);
        }
        int32_t GetColliderTrigger(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            return component && component->IsTrigger() ? 1 : 0;
        }
        void SetColliderTrigger(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindCollider(entityId))
                component->SetTrigger(value != 0);
        }
        int32_t GetColliderBlocksAudio(uint32_t entityId)
        {
            auto *component = FindCollider(entityId);
            return component && component->BlocksAudio() ? 1 : 0;
        }
        void SetColliderBlocksAudio(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindCollider(entityId))
                component->SetBlocksAudio(value != 0);
        }

        scene::ParticleSystemComponent *FindParticleSystem(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::ParticleSystemComponent>() : nullptr;
        }

        int32_t GetParticleSystemPlaying(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component && component->IsPlaying() ? 1 : 0;
        }
        int32_t GetParticleSystemParticleCount(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetParticleCount() : 0;
        }
        void ParticleSystemPlay(uint32_t entityId)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->Play();
        }
        void ParticleSystemPause(uint32_t entityId)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->Pause();
        }
        void ParticleSystemStop(uint32_t entityId, int32_t clear)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->Stop(clear != 0);
        }
        void ParticleSystemClear(uint32_t entityId)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->Clear();
        }
        void ParticleSystemEmit(uint32_t entityId, int32_t count)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->Emit(count);
        }
        void ParticleSystemEmitAt(uint32_t entityId, NativeVector3 position, int32_t count)
        {
            if (auto *component = FindParticleSystem(entityId); component && IsFiniteVector3(position))
            {
                component->EmitAt(glm::vec3(position.x, position.y, position.z), count);
            }
        }
        void ParticleSystemEmitAtVelocity(uint32_t entityId, NativeVector3 position, NativeVector3 velocity, int32_t count)
        {
            if (auto *component = FindParticleSystem(entityId); component && IsFiniteVector3(position) && IsFiniteVector3(velocity))
                component->EmitAt(glm::vec3(position.x, position.y, position.z), count, glm::vec3(velocity.x, velocity.y, velocity.z));
        }
        const char *GetParticleSystemAssetReference(uint32_t entityId)
        {
            thread_local std::string assetReferenceStorage;
            assetReferenceStorage.clear();
            if (auto *component = FindParticleSystem(entityId))
            {
                assetReferenceStorage = component->GetParticleSystemAssetReference();
            }
            return assetReferenceStorage.c_str();
        }
        void SetParticleSystemAssetReference(uint32_t entityId, const char *assetReference)
        {
            if (auto *component = FindParticleSystem(entityId))
            {
                component->SetParticleSystemAssetReference(assetReference ? assetReference : "");
            }
        }
        int32_t GetParticleSystemLooping(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component && component->GetLooping() ? 1 : 0;
        }
        void SetParticleSystemLooping(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetLooping(value != 0);
        }
        int32_t GetParticleSystemPlayOnAwake(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component && component->GetPlayOnAwake() ? 1 : 0;
        }
        void SetParticleSystemPlayOnAwake(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetPlayOnAwake(value != 0);
        }
        float GetParticleSystemDuration(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetDuration() : 0.0f;
        }
        void SetParticleSystemDuration(uint32_t entityId, float value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetDuration(value);
        }
        float GetParticleSystemStartLifetime(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetStartLifetime() : 0.0f;
        }
        void SetParticleSystemStartLifetime(uint32_t entityId, float value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetStartLifetime(value);
        }
        float GetParticleSystemStartSpeed(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetStartSpeed() : 0.0f;
        }
        void SetParticleSystemStartSpeed(uint32_t entityId, float value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetStartSpeed(value);
        }
        float GetParticleSystemStartSize(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetStartSize() : 0.0f;
        }
        void SetParticleSystemStartSize(uint32_t entityId, float value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetStartSize(value);
        }
        float GetParticleSystemGravityModifier(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetGravityModifier() : 0.0f;
        }
        void SetParticleSystemGravityModifier(uint32_t entityId, float value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetGravityModifier(value);
        }
        float GetParticleSystemEmissionRate(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? component->GetEmissionRateOverTime() : 0.0f;
        }
        void SetParticleSystemEmissionRate(uint32_t entityId, float value)
        {
            if (auto *component = FindParticleSystem(entityId))
                component->SetEmissionRateOverTime(value);
        }
        NativeVector3 GetParticleSystemStartColor(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            const auto value = component ? component->GetStartColor() : glm::vec4{1.0f};
            return NativeVector3{value.r, value.g, value.b};
        }
        void SetParticleSystemStartColor(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindParticleSystem(entityId); component && IsFiniteVector3(value))
            {
                const float alpha = component->GetStartColor().a;
                component->SetStartColor(glm::vec4(value.x, value.y, value.z, alpha));
            }
        }
        NativeVector3 GetParticleSystemShapeSize(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            const auto value = component ? component->GetShapeSize() : glm::vec3{1.0f};
            return NativeVector3{value.x, value.y, value.z};
        }
        void SetParticleSystemShapeSize(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindParticleSystem(entityId); component && IsFiniteVector3(value))
            {
                component->SetShapeSize(glm::vec3(value.x, value.y, value.z));
            }
        }
        int32_t GetParticleSystemSimulationSpace(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? static_cast<int32_t>(component->GetSimulationSpace()) : 0;
        }
        void SetParticleSystemSimulationSpace(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindParticleSystem(entityId))
            {
                component->SetSimulationSpace(value == 1   ? scene::ParticleSimulationSpace::World
                                              : value == 2 ? scene::ParticleSimulationSpace::CameraVolume
                                                           : scene::ParticleSimulationSpace::Local);
            }
        }
        int32_t GetParticleSystemShape(uint32_t entityId)
        {
            auto *component = FindParticleSystem(entityId);
            return component ? static_cast<int32_t>(component->GetShape()) : 0;
        }
        void SetParticleSystemShape(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindParticleSystem(entityId))
            {
                component->SetShape(static_cast<scene::ParticleShape>(std::clamp(value, 0, 3)));
            }
        }

        scene::SoundEmitterComponent *FindSoundEmitter(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::SoundEmitterComponent>() : nullptr;
        }

        int32_t GetSoundEmitterPlaying(uint32_t entityId)
        {
            auto *component = FindSoundEmitter(entityId);
            return component && component->IsPlaying() ? 1 : 0;
        }
        void SoundEmitterPlay(uint32_t entityId)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->Play();
        }
        void SoundEmitterPlayOneShot(uint32_t entityId)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->PlayOneShot();
        }
        void SoundEmitterPlayOneShotScaled(uint32_t entityId, float volumeScale, float pitchScale)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->PlayOneShot(volumeScale, pitchScale);
        }
        void SoundEmitterPause(uint32_t entityId)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->Pause();
        }
        void SoundEmitterStop(uint32_t entityId)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->Stop();
        }
        int32_t BeginScriptCpuScope(const char *name)
        {
            if (!name || !core::CpuTrace::current) return -1;
            try { return core::CpuTrace::current->Begin(name, core::CpuCategory::Scripts); }
            catch (...) { return -1; }
        }
        void EndScriptCpuScope(int32_t token)
        {
            if (token >= 0 && core::CpuTrace::current) core::CpuTrace::current->End(token);
        }

        int32_t PreloadAudioClip(const char *reference)
        {
            if (!reference || !*reference) return 0;
            try
            {
                auto &engine = core::Engine::GetInstance();
                return engine.GetAudioSystem().PreloadClip(engine.GetAssetManager().ResolveAssetPath(reference));
            }
            catch (...) { return 0; } // Never unwind native exceptions across the managed boundary.
        }
        void PrewarmAudioVoices(int32_t count)
        {
            if (count <= 0) return;
            try { core::Engine::GetInstance().GetAudioSystem().PrewarmVoicePool(static_cast<std::size_t>(count)); }
            catch (...) {} // Preparation is optional; normal playback can still allocate on demand.
        }
        float GetAudioOutputVolume()
        {
            try { return core::Engine::GetInstance().GetAudioSystem().GetOutputVolume(); }
            catch (...) { return 1.0f; }
        }
        void SetAudioOutputVolume(float volume)
        {
            try { core::Engine::GetInstance().GetAudioSystem().SetOutputVolume(volume); }
            catch (...) {} // Never unwind native exceptions across the managed boundary.
        }

        const char *GetSoundEmitterClipReference(uint32_t entityId)
        {
            thread_local std::string assetReferenceStorage;
            assetReferenceStorage.clear();
            if (auto *component = FindSoundEmitter(entityId))
            {
                assetReferenceStorage = component->GetClipReference();
            }
            return assetReferenceStorage.c_str();
        }
        void SetSoundEmitterClipReference(uint32_t entityId, const char *assetReference)
        {
            if (auto *component = FindSoundEmitter(entityId))
            {
                component->SetClipReference(assetReference ? assetReference : "");
            }
        }
        int32_t GetSoundEmitterLooping(uint32_t entityId)
        {
            auto *component = FindSoundEmitter(entityId);
            return component && component->GetLooping() ? 1 : 0;
        }
        void SetSoundEmitterLooping(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->SetLooping(value != 0);
        }
        int32_t GetSoundEmitterSpatialized(uint32_t entityId)
        {
            auto *component = FindSoundEmitter(entityId);
            return component && component->IsSpatialized() ? 1 : 0;
        }
        void SetSoundEmitterSpatialized(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->SetSpatialized(value != 0);
        }
        int32_t GetSoundEmitterPlayOnAwake(uint32_t entityId)
        {
            auto *component = FindSoundEmitter(entityId);
            return component && component->GetPlayOnAwake() ? 1 : 0;
        }
        void SetSoundEmitterPlayOnAwake(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->SetPlayOnAwake(value != 0);
        }
        // Rollback resimulation: see Scene::BeginPhysicsResimulationStep.
        int32_t BeginPhysicsResimulationStep()
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            return scene && scene->BeginPhysicsResimulationStep() ? 1 : 0;
        }
        void EndPhysicsResimulationStep()
        {
            if (auto *scene = core::Engine::GetInstance().GetScene())
                scene->EndPhysicsResimulationStep();
        }
        void ForgetPhysicsContacts(uint32_t entityId)
        {
            if (auto *scene = core::Engine::GetInstance().GetScene())
                scene->ForgetCollisionContacts(entityId);
        }
        // Distance attenuation: 0 = minimum distance, 1 = maximum (silent beyond), 2 = rolloff.
        float GetSoundEmitterRange(uint32_t entityId, int32_t property)
        {
            const auto *component = FindSoundEmitter(entityId);
            if (!component) return 0.0f;
            return property == 0 ? component->GetMinDistance() : property == 1 ? component->GetMaxDistance() : component->GetRolloff();
        }
        void SetSoundEmitterRange(uint32_t entityId, int32_t property, float value)
        {
            auto *component = FindSoundEmitter(entityId);
            if (!component || !std::isfinite(value)) return;
            if (property == 0) component->SetMinDistance(value);
            else if (property == 1) component->SetMaxDistance(value);
            else if (property == 2) component->SetRolloff(value);
        }
        float GetSoundEmitterVolume(uint32_t entityId)
        {
            auto *component = FindSoundEmitter(entityId);
            return component ? component->GetVolume() : 0.0f;
        }
        void SetSoundEmitterVolume(uint32_t entityId, float value)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->SetVolume(value);
        }
        float GetSoundEmitterPitch(uint32_t entityId)
        {
            auto *component = FindSoundEmitter(entityId);
            return component ? component->GetPitch() : 1.0f;
        }
        void SetSoundEmitterPitch(uint32_t entityId, float value)
        {
            if (auto *component = FindSoundEmitter(entityId))
                component->SetPitch(value);
        }

        scene::CanvasComponent *FindCanvas(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::CanvasComponent>() : nullptr;
        }
        scene::RectTransformComponent *FindRectTransform(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::RectTransformComponent>() : nullptr;
        }
        scene::UIImageComponent *FindUIImage(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::UIImageComponent>() : nullptr;
        }
        scene::UITextComponent *FindUIText(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::UITextComponent>() : nullptr;
        }
        scene::UIButtonComponent *FindUIButton(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            return entity ? entity->GetComponent<scene::UIButtonComponent>() : nullptr;
        }

        float GetCanvasScaleFactor(uint32_t entityId)
        {
            auto *component = FindCanvas(entityId);
            return component ? component->GetScaleFactor() : 1.0f;
        }
        void SetCanvasScaleFactor(uint32_t entityId, float value)
        {
            if (auto *component = FindCanvas(entityId))
                component->SetScaleFactor(value);
        }
        int32_t GetCanvasSortingOrder(uint32_t entityId)
        {
            auto *component = FindCanvas(entityId);
            return component ? component->GetSortingOrder() : 0;
        }
        void SetCanvasSortingOrder(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindCanvas(entityId))
                component->SetSortingOrder(value);
        }

        NativeVector3 GetRectAnchoredPosition(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            const auto value = component ? component->GetAnchoredPosition() : glm::vec2{0.0f};
            return NativeVector3{value.x, value.y, 0.0f};
        }
        void SetRectAnchoredPosition(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindRectTransform(entityId); component && std::isfinite(value.x) && std::isfinite(value.y))
            {
                component->SetAnchoredPosition(glm::vec2(value.x, value.y));
            }
        }
        NativeVector3 GetRectSizeDelta(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            const auto value = component ? component->GetSizeDelta() : glm::vec2{0.0f};
            return NativeVector3{value.x, value.y, 0.0f};
        }
        void SetRectSizeDelta(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindRectTransform(entityId); component && std::isfinite(value.x) && std::isfinite(value.y))
            {
                component->SetSizeDelta(glm::vec2(value.x, value.y));
            }
        }
        int32_t GetRectAnchorPreset(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            return component ? static_cast<int32_t>(component->GetAnchorPreset()) : 4;
        }
        void SetRectAnchorPreset(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindRectTransform(entityId))
            {
                component->SetAnchorPreset(static_cast<scene::UIAnchorPreset>(std::clamp(value, 0, 9)));
            }
        }

        NativeVector3 GetUIImageColor(uint32_t entityId)
        {
            auto *component = FindUIImage(entityId);
            const auto value = component ? component->GetColor() : glm::vec4{1.0f};
            return NativeVector3{value.r, value.g, value.b};
        }
        void SetUIImageColor(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindUIImage(entityId); component && IsFiniteVector3(value))
            {
                const float alpha = component->GetColor().a;
                component->SetColor(glm::vec4(value.x, value.y, value.z, alpha));
            }
        }
        float GetUIImageAlpha(uint32_t entityId)
        {
            auto *component = FindUIImage(entityId);
            return component ? component->GetColor().a : 1.0f;
        }
        void SetUIImageAlpha(uint32_t entityId, float value)
        {
            if (auto *component = FindUIImage(entityId); component && std::isfinite(value))
            {
                auto color = component->GetColor();
                color.a = value;
                component->SetColor(color);
            }
        }
        const char *GetUIImageTexture(uint32_t entityId)
        {
            thread_local std::string textureStorage;
            auto *component = FindUIImage(entityId);
            textureStorage = component ? component->GetTexturePath() : std::string{};
            return textureStorage.c_str();
        }
        void SetUIImageTexture(uint32_t entityId, const char *value)
        {
            if (auto *component = FindUIImage(entityId))
            {
                component->SetTexturePath(value ? value : "");
            }
        }
        int32_t GetUIImagePreserveAspect(uint32_t entityId)
        {
            auto *component = FindUIImage(entityId);
            return component && component->GetPreserveAspect() ? 1 : 0;
        }
        void SetUIImagePreserveAspect(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindUIImage(entityId))
            {
                component->SetPreserveAspect(value != 0);
            }
        }
        float GetUIImageFillAmount(uint32_t entityId)
        {
            auto *component = FindUIImage(entityId);
            return component ? component->GetFillAmount() : 1.0f;
        }
        void SetUIImageFillAmount(uint32_t entityId, float value)
        {
            if (auto *component = FindUIImage(entityId); component && std::isfinite(value))
            {
                component->SetFillAmount(value);
            }
        }

        const char *GetUIText(uint32_t entityId)
        {
            thread_local std::string textStorage;
            auto *component = FindUIText(entityId);
            textStorage = component ? component->GetText() : std::string{};
            return textStorage.c_str();
        }
        void SetUIText(uint32_t entityId, const char *text)
        {
            if (auto *component = FindUIText(entityId))
            {
                component->SetText(text ? text : "");
            }
        }
        NativeVector3 GetUITextColor(uint32_t entityId)
        {
            auto *component = FindUIText(entityId);
            const auto value = component ? component->GetColor() : glm::vec4{1.0f};
            return NativeVector3{value.r, value.g, value.b};
        }
        void SetUITextColor(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindUIText(entityId); component && IsFiniteVector3(value))
            {
                const float alpha = component->GetColor().a;
                component->SetColor(glm::vec4(value.x, value.y, value.z, alpha));
            }
        }
        float GetUITextFontSize(uint32_t entityId)
        {
            auto *component = FindUIText(entityId);
            return component ? component->GetFontSize() : 0.0f;
        }
        void SetUITextFontSize(uint32_t entityId, float value)
        {
            if (auto *component = FindUIText(entityId))
                component->SetFontSize(value);
        }

        int32_t GetUIButtonInteractable(uint32_t entityId)
        {
            auto *component = FindUIButton(entityId);
            return component && component->IsInteractable() ? 1 : 0;
        }
        void SetUIButtonInteractable(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindUIButton(entityId))
                component->SetInteractable(value != 0);
        }
        int32_t GetUIButtonHovered(uint32_t entityId)
        {
            auto *component = FindUIButton(entityId);
            return component && component->IsHovered() ? 1 : 0;
        }
        int32_t GetUIButtonPressed(uint32_t entityId)
        {
            auto *component = FindUIButton(entityId);
            return component && component->WasPressed() ? 1 : 0;
        }
        int32_t GetUIButtonReleased(uint32_t entityId)
        {
            auto *component = FindUIButton(entityId);
            return component && component->WasReleased() ? 1 : 0;
        }
        int32_t GetUIButtonClicked(uint32_t entityId)
        {
            auto *component = FindUIButton(entityId);
            return component && component->WasClicked() ? 1 : 0;
        }

        int32_t GetKeyDown(int32_t keyCode)
        {
            if (!IsScriptInputEnabled() ||
                (keyCode != static_cast<int32_t>(platform::KeyCode::Escape) &&
                 IsUIKeyboardCaptured()))
            {
                return 0;
            }

            const auto &inputState = GetInputState();
            return keyCode >= 0 && keyCode < static_cast<int32_t>(inputState.keys.size()) && inputState.keys[static_cast<size_t>(keyCode)] ? 1 : 0;
        }

        int32_t GetKeyPressed(int32_t keyCode)
        {
            if (!IsScriptInputEnabled() ||
                (keyCode != static_cast<int32_t>(platform::KeyCode::Escape) &&
                 IsUIKeyboardCaptured()))
            {
                return 0;
            }

            const auto &inputState = GetInputState();
            return keyCode >= 0 && keyCode < static_cast<int32_t>(inputState.keys.size()) &&
                           inputState.keys[static_cast<size_t>(keyCode)] && !inputState.previousKeys[static_cast<size_t>(keyCode)]
                       ? 1
                       : 0;
        }

        int32_t GetKeyReleased(int32_t keyCode)
        {
            if (!IsScriptInputEnabled() ||
                (keyCode != static_cast<int32_t>(platform::KeyCode::Escape) &&
                 IsUIKeyboardCaptured()))
            {
                return 0;
            }

            const auto &inputState = GetInputState();
            return keyCode >= 0 && keyCode < static_cast<int32_t>(inputState.keys.size()) &&
                           !inputState.keys[static_cast<size_t>(keyCode)] && inputState.previousKeys[static_cast<size_t>(keyCode)]
                       ? 1
                       : 0;
        }

        int32_t GetMouseButtonDown(int32_t button)
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured())
            {
                return 0;
            }

            const auto &inputState = GetInputState();
            return button >= 0 && button < 8 && inputState.mouseState.buttons[button] ? 1 : 0;
        }

        int32_t GetMouseButtonPressed(int32_t button)
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured())
            {
                return 0;
            }

            const auto &inputState = GetInputState();
            return button >= 0 && button < 8 && inputState.mouseState.buttons[button] && !inputState.mouseState.previousButtons[button] ? 1 : 0;
        }

        int32_t GetMouseButtonReleased(int32_t button)
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured())
            {
                return 0;
            }

            const auto &inputState = GetInputState();
            return button >= 0 && button < 8 && !inputState.mouseState.buttons[button] && inputState.mouseState.previousButtons[button] ? 1 : 0;
        }

        int32_t GetGamepadConnected(int32_t gamepad)
        { return gamepad >= 0 && gamepad < static_cast<int32_t>(platform::MaxGamepads) && GetInputState().gamepads[gamepad].connected ? 1 : 0; }
        int32_t GetGamepadButtonDown(int32_t packed)
        { return GetInputState().IsGamepadButtonDown(static_cast<uint16_t>(packed >> 16), static_cast<uint16_t>(packed)) ? 1 : 0; }
        int32_t GetGamepadButtonPressed(int32_t packed)
        { return GetInputState().IsGamepadButtonPressed(static_cast<uint16_t>(packed >> 16), static_cast<uint16_t>(packed)) ? 1 : 0; }
        float GetGamepadAxis(int32_t packed)
        { return GetInputState().GetGamepadAxis(static_cast<uint16_t>(packed >> 16), static_cast<uint16_t>(packed)); }
        int32_t GetActiveInputDevice() { return static_cast<int32_t>(GetInputState().activeDevice); }
        int32_t SetGamepadVibration(int32_t pad, float low, float high, float seconds)
        { return core::Engine::GetInstance().GetWindow().SetGamepadVibration(pad, low, high, seconds) ? 1 : 0; }
        int32_t GetActiveGamepad() { return GetInputState().activeGamepad; }
        float GetPreviousGamepadAxis(int32_t packed)
        { return GetInputState().GetPreviousGamepadAxis(static_cast<uint16_t>(packed >> 16), static_cast<uint16_t>(packed)); }

        NativeVector3 GetMousePosition()
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured())
            {
                return {};
            }

            const auto &inputState = GetInputState();
            return NativeVector3{static_cast<float>(inputState.mouseState.x), static_cast<float>(inputState.mouseState.y), 0.0f};
        }

        NativeVector3 GetMouseDelta()
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured())
            {
                return {};
            }

            const auto &inputState = GetInputState();
            return NativeVector3{static_cast<float>(inputState.mouseState.deltaX), static_cast<float>(inputState.mouseState.deltaY), 0.0f};
        }

        NativeVector3 GetMouseScrollDelta()
        {
            if (!IsScriptInputEnabled() || IsUIPointerCaptured())
            {
                return {};
            }

            const auto &inputState = GetInputState();
            return NativeVector3{static_cast<float>(inputState.mouseState.scrollDeltaX), static_cast<float>(inputState.mouseState.scrollDeltaY), 0.0f};
        }

        int32_t GetQuitRequested()
        {
            return GetInputState().quitRequested ? 1 : 0;
        }

        int32_t GetCursorLocked()
        {
            const auto &window = core::Engine::GetInstance().GetWindow();
            return IsScriptInputEnabled() && (window.IsCursorLocked() || window.IsCursorLockRequested()) ? 1 : 0;
        }

        void SetCursorLocked(int32_t locked)
        {
            core::Engine::GetInstance().GetWindow().SetCursorLocked(locked != 0);
        }

        void LogMessageWithContext(int32_t severity, const char *message, uint32_t entityId, const char *file, int32_t line)
        {
            if (!message)
                return;
            const auto level = severity == 2 ? ScriptLogSeverity::Error : severity == 1 ? ScriptLogSeverity::Warning : ScriptLogSeverity::Info;
            DispatchScriptLog(level, message, ScriptLogContext{.entityId = entityId, .file = file ? std::string_view(file) : std::string_view{},
                                                               .line = line});
        }

        uint64_t PlaySceneSound(const char *clipReference, NativeVector3 position, float volume, float pitch, int32_t spatial,
                                float minDistance, float maxDistance)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            if (!activeScene || !clipReference || !IsFiniteVector3(position))
                return 0;
            return activeScene->PlayOneShotSound(scene::Scene::SoundPlayback{
                .clipReference = clipReference,
                .position = glm::vec3(position.x, position.y, position.z),
                .spatial = spatial != 0,
                .volume = std::isfinite(volume) ? volume : 1.0f,
                .pitch = std::isfinite(pitch) ? pitch : 1.0f,
                .minDistance = std::isfinite(minDistance) ? minDistance : 1.0f,
                .maxDistance = std::isfinite(maxDistance) ? maxDistance : 25.0f,
            });
        }

        void StopSceneSound(uint64_t handle)
        {
            if (auto *activeScene = core::Engine::GetInstance().GetScene())
                activeScene->StopOneShotSound(handle);
        }

        int32_t IsEntityAlive(uint32_t entityId)
        {
            const auto *activeScene = core::Engine::GetInstance().GetScene();
            return activeScene && activeScene->IsEntityAlive(entityId) ? 1 : 0;
        }

        scene::PhysicsQueryOptions MakeQueryOptions(uint32_t ignoredEntityId, const char *tag)
        {
            scene::PhysicsQueryOptions options;
            options.ignoredEntityId = ignoredEntityId;
            if (tag && tag[0] != '\0')
                options.includeTags.emplace_back(tag);
            return options;
        }

        // Overlap and multi-hit queries fill up to `capacity` results and return how many there were in total,
        // so the caller can retry with a larger buffer.
        int32_t PhysicsOverlapSphere(NativeVector3 center, float radius, uint32_t ignoredEntityId, const char *tag,
                                     uint32_t *results, int32_t capacity)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene || !IsFiniteVector3(center))
                return 0;
            const auto found = scene->OverlapSphere(glm::vec3(center.x, center.y, center.z), radius, MakeQueryOptions(ignoredEntityId, tag));
            for (int32_t index = 0; results && index < capacity && index < static_cast<int32_t>(found.size()); ++index)
                results[index] = found[static_cast<std::size_t>(index)];
            return static_cast<int32_t>(found.size());
        }

        int32_t PhysicsOverlapBox(NativeVector3 center, NativeVector3 halfExtents, NativeQuaternion rotation, uint32_t ignoredEntityId,
                                  const char *tag, uint32_t *results, int32_t capacity)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene || !IsFiniteVector3(center) || !IsFiniteVector3(halfExtents))
                return 0;
            const auto found = scene->OverlapBox(glm::vec3(center.x, center.y, center.z), glm::vec3(halfExtents.x, halfExtents.y, halfExtents.z),
                                                 glm::quat(rotation.w, rotation.x, rotation.y, rotation.z), MakeQueryOptions(ignoredEntityId, tag));
            for (int32_t index = 0; results && index < capacity && index < static_cast<int32_t>(found.size()); ++index)
                results[index] = found[static_cast<std::size_t>(index)];
            return static_cast<int32_t>(found.size());
        }

        int32_t PhysicsRaycastAll(NativeVector3 origin, NativeVector3 direction, float maxDistance, uint32_t ignoredEntityId,
                                  const char *tag, NativeRaycastHit *results, int32_t capacity)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene || !IsFiniteVector3(origin) || !IsFiniteVector3(direction) || !std::isfinite(maxDistance))
                return 0;
            const auto hits = scene->RaycastAll(glm::vec3(origin.x, origin.y, origin.z), glm::vec3(direction.x, direction.y, direction.z),
                                                maxDistance, MakeQueryOptions(ignoredEntityId, tag));
            for (int32_t index = 0; results && index < capacity && index < static_cast<int32_t>(hits.size()); ++index)
            {
                results[index] = ToNativeRaycastHit(hits[static_cast<std::size_t>(index)]);
            }
            return static_cast<int32_t>(hits.size());
        }

        int32_t PhysicsSphereCast(NativeVector3 origin, NativeVector3 direction, float radius, float maxDistance,
                                  uint32_t ignoredEntityId, NativeRaycastHit *nativeHit)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene || !nativeHit || !IsFiniteVector3(origin) || !IsFiniteVector3(direction) || !std::isfinite(maxDistance))
                return 0;
            const glm::vec3 from(origin.x, origin.y, origin.z);
            glm::vec3 heading(direction.x, direction.y, direction.z);
            if (glm::dot(heading, heading) <= 1e-12f || maxDistance <= 0.0f)
                return 0;
            heading = glm::normalize(heading);
            scene::PhysicsRaycastHit hit;
            if (!scene->SweepSphere(from, from + heading * maxDistance, radius, hit, ignoredEntityId))
                return 0;
            *nativeHit = ToNativeRaycastHit(hit);
            return 1;
        }

        int32_t PhysicsRaycast(NativeVector3 origin,
                               NativeVector3 direction,
                               float maxDistance,
                               uint32_t ignoredEntityId,
                               NativeRaycastHit *nativeHit)
        {
            if (!nativeHit ||
                !IsFiniteVector3(origin) ||
                !IsFiniteVector3(direction) ||
                !std::isfinite(maxDistance))
            {
                return 0;
            }

            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene)
            {
                return 0;
            }

            scene::PhysicsRaycastHit hit;
            if (!scene->Raycast(glm::vec3(origin.x, origin.y, origin.z),
                                glm::vec3(direction.x, direction.y, direction.z),
                                maxDistance,
                                hit,
                                ignoredEntityId))
            {
                return 0;
            }

            *nativeHit = ToNativeRaycastHit(hit);
            return 1;
        }

        scene::NavigationSystem *GetNavigationSystem(uint32_t entityId)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            auto *entity = activeScene ? activeScene->FindEntityByID(entityId) : nullptr;
            auto *mesh = entity ? entity->GetComponent<scene::NavigationMeshComponent>() : nullptr;
            if (!mesh)
                return nullptr;
            // A bake spread over frames is not forced: queries wait for it (or use the previous bake meanwhile).
            if (!mesh->GetNavigation().IsBaked() && mesh->ShouldHaveBake() && !mesh->IsBaking())
                mesh->Bake();
            return mesh->GetNavigation().IsBaked() ? &mesh->GetNavigation() : nullptr;
        }

        int32_t NavigationProjectPoint(uint32_t entityId, NativeVector3 point, float agentRadius,
                                       float agentHeight, NativeVector3 *projected)
        {
            auto *navigation = GetNavigationSystem(entityId);
            if (!navigation || !projected)
                return 0;
            glm::vec3 result{};
            if (!navigation->ProjectPoint({point.x, point.y, point.z}, result, agentRadius, agentHeight))
                return 0;
            *projected = {result.x, result.y, result.z};
            return 1;
        }

        int32_t NavigationFindPath(uint32_t entityId, NativeVector3 start, NativeVector3 end,
                                   float agentRadius, float agentHeight, NativeVector3 *points,
                                   int32_t capacity, int32_t *complete)
        {
            auto *navigation = GetNavigationSystem(entityId);
            if (!navigation)
                return 0;
            const auto path = navigation->FindPath({start.x, start.y, start.z}, {end.x, end.y, end.z},
                                                   agentRadius, agentHeight);
            if (complete)
                *complete = path.complete ? 1 : 0;
            const auto count = static_cast<int32_t>(path.points.size());
            if (points && capacity > 0)
            {
                const auto copyCount = (std::min)(count, capacity);
                for (int32_t index = 0; index < copyCount; ++index)
                    points[index] = {path.points[index].x, path.points[index].y, path.points[index].z};
            }
            return count;
        }

        // Managed Navigation operations on a NavigationMeshComponent (NavigationControlOp in ScriptBridge.cs).
        int64_t NavigationControl(uint32_t entityId, int32_t operation, NativeVector3 a, NativeVector3 b, float value)
        {
            auto *activeScene = core::Engine::GetInstance().GetScene();
            auto *entity = activeScene ? activeScene->FindEntityByID(entityId) : nullptr;
            auto *mesh = entity ? entity->GetComponent<scene::NavigationMeshComponent>() : nullptr;
            if (!mesh)
                return 0;
            switch (operation)
            {
            case 0: // RequestBake
                mesh->RequestBake();
                return 1;
            case 1: // InvalidateRegion(a, b)
                if (!IsFiniteVector3(a) || !IsFiniteVector3(b))
                    return 0;
                mesh->InvalidateRegion({a.x, a.y, a.z}, {b.x, b.y, b.z});
                return 1;
            case 2: // IsBaked
                return mesh->GetNavigation().IsBaked() ? 1 : 0;
            case 3: // IsBaking
                return mesh->IsBaking() ? 1 : 0;
            case 4: // Revision
                return static_cast<int64_t>(mesh->GetNavigation().GetRevision());
            case 5: // SetBounds(a, b), and the cell size when value > 0; applies at the next bake
            {
                if (!IsFiniteVector3(a) || !IsFiniteVector3(b) || !std::isfinite(value))
                    return 0;
                auto &settings = mesh->GetSettings();
                settings.boundsMin = (glm::min)(glm::vec3{a.x, a.y, a.z}, glm::vec3{b.x, b.y, b.z});
                settings.boundsMax = (glm::max)(glm::vec3{a.x, a.y, a.z}, glm::vec3{b.x, b.y, b.z});
                if (value > 0.0f)
                    settings.cellSize = value;
                return 1;
            }
            case 6: // SetBakeTimeSlice(value)
                if (!std::isfinite(value))
                    return 0;
                mesh->SetBakeTimeSlice(value);
                return 1;
            default:
                return 0;
            }
        }

        int32_t PhysicsRaycastTagged(NativeVector3 origin,
                                     NativeVector3 direction,
                                     float maxDistance,
                                     uint32_t ignoredEntityId,
                                     const char *tag,
                                     NativeRaycastHit *nativeHit)
        {
            if (!nativeHit ||
                !IsFiniteVector3(origin) ||
                !IsFiniteVector3(direction) ||
                !std::isfinite(maxDistance))
            {
                return 0;
            }

            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene)
            {
                return 0;
            }

            scene::PhysicsRaycastHit hit;
            if (!scene->RaycastByTag(glm::vec3(origin.x, origin.y, origin.z),
                                     glm::vec3(direction.x, direction.y, direction.z),
                                     maxDistance,
                                     tag ? std::string(tag) : std::string{},
                                     hit,
                                     ignoredEntityId))
            {
                return 0;
            }

            *nativeHit = ToNativeRaycastHit(hit);
            return 1;
        }

        int32_t PhysicsQueryCapsule(NativeVector3 center, NativeVector3 displacement, float radius, float height,
                                    uint32_t ignoredEntityId, NativeRaycastHit *nativeHit)
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            if (!scene || !nativeHit) return 0;
            scene::PhysicsRaycastHit hit;
            if (!scene->QueryCapsule({center.x, center.y, center.z}, {displacement.x, displacement.y, displacement.z},
                                     radius, height, hit, ignoredEntityId)) return 0;
            *nativeHit = ToNativeRaycastHit(hit);
            return 1;
        }

        NativeVector3 PhysicsMoveKinematic(uint32_t entityId, NativeVector3 displacement, float skinWidth)
        {
            if (!IsFiniteVector3(displacement) || !std::isfinite(skinWidth))
            {
                return {};
            }

            auto *scene = core::Engine::GetInstance().GetScene();
            auto *entity = FindEntity(entityId);
            if (!scene || !entity)
            {
                return {};
            }

            const auto applied = scene->MoveKinematic(*entity, glm::vec3(displacement.x, displacement.y, displacement.z), skinWidth);
            return NativeVector3{applied.x, applied.y, applied.z};
        }

        int32_t GetCanvasScaleMode(uint32_t entityId)
        {
            auto *component = FindCanvas(entityId);
            return component ? static_cast<int32_t>(component->GetScaleMode()) : 0;
        }
        void SetCanvasScaleMode(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindCanvas(entityId))
                component->SetScaleMode(static_cast<scene::CanvasScaleMode>(std::clamp(value, 0, 2)));
        }
        NativeVector3 GetCanvasReferenceResolution(uint32_t entityId)
        {
            auto *component = FindCanvas(entityId);
            const glm::vec2 value = component ? component->GetReferenceResolution() : glm::vec2(1920.0f, 1080.0f);
            return {value.x, value.y, 0.0f};
        }
        void SetCanvasReferenceResolution(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindCanvas(entityId); component && std::isfinite(value.x) && std::isfinite(value.y))
                component->SetReferenceResolution({value.x, value.y});
        }
        float GetRectRotation(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            return component ? component->GetRotation() : 0.0f;
        }
        void SetRectRotation(uint32_t entityId, float value)
        {
            if (auto *component = FindRectTransform(entityId); component && std::isfinite(value))
                component->SetRotation(value);
        }
        float GetRectOpacity(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            return component ? component->GetOpacity() : 1.0f;
        }
        void SetRectOpacity(uint32_t entityId, float value)
        {
            if (auto *component = FindRectTransform(entityId); component && std::isfinite(value))
                component->SetOpacity(value);
        }
        NativeVector3 GetRectLocalScale(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            const glm::vec2 value = component ? component->GetLocalScale() : glm::vec2(1.0f);
            return {value.x, value.y, 0.0f};
        }
        void SetRectLocalScale(uint32_t entityId, NativeVector3 value)
        {
            if (auto *component = FindRectTransform(entityId); component && std::isfinite(value.x) && std::isfinite(value.y))
                component->SetLocalScale({value.x, value.y});
        }
        int32_t GetRectLayoutMode(uint32_t entityId)
        {
            auto *component = FindRectTransform(entityId);
            return component ? static_cast<int32_t>(component->GetLayoutMode()) : 0;
        }
        void SetRectLayoutMode(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindRectTransform(entityId))
                component->SetLayoutMode(static_cast<scene::UILayoutMode>(std::clamp(value, 0, 3)));
        }
        int32_t GetUIImageType(uint32_t entityId)
        {
            auto *component = FindUIImage(entityId);
            return component ? static_cast<int32_t>(component->GetImageType()) : 0;
        }
        void SetUIImageType(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindUIImage(entityId))
                component->SetImageType(static_cast<scene::UIImageType>(std::clamp(value, 0, 8)));
        }
        float GetUIImageThickness(uint32_t entityId)
        {
            auto *component = FindUIImage(entityId);
            return component ? component->GetThickness() : 2.0f;
        }
        void SetUIImageThickness(uint32_t entityId, float value)
        {
            if (auto *component = FindUIImage(entityId); component && std::isfinite(value))
                component->SetThickness(value);
        }
        int32_t GetUITextAlignment(uint32_t entityId)
        {
            auto *component = FindUIText(entityId);
            return component ? static_cast<int32_t>(component->GetAlignment()) : 4;
        }
        void SetUITextAlignment(uint32_t entityId, int32_t value)
        {
            if (auto *component = FindUIText(entityId))
                component->SetAlignment(static_cast<scene::UITextAlignment>(std::clamp(value, 0, 8)));
        }
        uint64_t GetUIUpdateSequence()
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            return scene ? scene->GetUpdateSequence() : 0;
        }

        int32_t RmlShowDocument(const char *document, int32_t visible)
        {
            return document && render::RmlUiRuntime::Get().ShowDocument(document, visible != 0);
        }
        const char *GetRmlWidgetSource(uint32_t entityId)
        {
            thread_local std::string value;
            auto *entity = FindEntity(entityId);
            auto *widget = entity ? entity->GetComponent<scene::RmlWidgetComponent>() : nullptr;
            value = widget ? widget->GetSource() : std::string{};
            return value.c_str();
        }
        void SetRmlWidgetSource(uint32_t entityId, const char *source)
        {
            if (auto *entity = FindEntity(entityId))
                if (auto *widget = entity->GetComponent<scene::RmlWidgetComponent>())
                    widget->SetSource(source ? source : "");
        }
        int32_t GetRmlWidgetVisible(uint32_t entityId)
        {
            auto *entity = FindEntity(entityId);
            auto *widget = entity ? entity->GetComponent<scene::RmlWidgetComponent>() : nullptr;
            return widget && widget->IsVisible();
        }
        void SetRmlWidgetVisible(uint32_t entityId, int32_t visible)
        {
            if (auto *entity = FindEntity(entityId))
                if (auto *widget = entity->GetComponent<scene::RmlWidgetComponent>())
                    widget->SetVisible(visible != 0);
        }
        int32_t RmlReloadDocument(const char *document)
        {
            return document && render::RmlUiRuntime::Get().ReloadDocument(document);
        }
        int32_t RmlSetText(const char *document, const char *id, const char *value)
        {
            return document && id && value && render::RmlUiRuntime::Get().SetElementText(document, id, value);
        }
        const char *RmlGetText(const char *document, const char *id)
        {
            thread_local std::string value;
            value = document && id ? render::RmlUiRuntime::Get().GetElementText(document, id) : std::string{};
            return value.c_str();
        }
        int32_t RmlScrollIntoView(const char *document, const char *id)
        { return document && id && render::RmlUiRuntime::Get().ScrollElementIntoView(document, id); }
        int32_t RmlSetAttribute(const char *document, const char *id, const char *name, const char *value)
        {
            return document && id && name && value &&
                   render::RmlUiRuntime::Get().SetElementAttribute(document, id, name, value);
        }
        const char *RmlGetAttribute(const char *document, const char *id, const char *name)
        {
            thread_local std::string value;
            value = document && id && name
                        ? render::RmlUiRuntime::Get().GetElementAttribute(document, id, name)
                        : std::string{};
            return value.c_str();
        }
        int32_t RmlSetClass(const char *document, const char *id, const char *name, int32_t enabled)
        {
            return document && id && name &&
                   render::RmlUiRuntime::Get().SetElementClass(document, id, name, enabled != 0);
        }
        float GetInterfaceScale() { return render::RmlUiRuntime::Get().GetInterfaceScale(); }
        int32_t SetInterfaceScale(float scale) { return render::RmlUiRuntime::Get().SetInterfaceScale(scale); }

        int32_t RmlSetStyle(const char *document, const char *id, const char *name, const char *value)
        {
            return document && id && name && value &&
                   render::RmlUiRuntime::Get().SetElementStyle(document, id, name, value);
        }
        int32_t RmlSubscribeEvent(const char *document, const char *id, const char *event)
        {
            return document && id && event && render::RmlUiRuntime::Get().SubscribeEvent(document, id, event);
        }
        int32_t RmlConsumeEvent(const char *document, const char *id, const char *event)
        {
            return document && id && event && render::RmlUiRuntime::Get().ConsumeEvent(document, id, event);
        }
        float GetSceneTimeScale()
        {
            auto *scene = core::Engine::GetInstance().GetScene();
            return scene ? scene->GetTimeScale() : 1.0f;
        }
        void SetSceneTimeScale(float value)
        {
            if (auto *scene = core::Engine::GetInstance().GetScene(); scene && std::isfinite(value))
                scene->SetTimeScale(value < 0.0f ? 0.0f : value);
        }

        uint32_t SpawnDecal(NativeVector3 point,
                            NativeVector3 normal,
                            const char *materialAssetReference,
                            NativeVector3 sizeAndDepth,
                            float lifetime,
                            float fadeDuration)
        {
            if (!IsFiniteVector3(point) || !IsFiniteVector3(normal) || !IsFiniteVector3(sizeAndDepth) ||
                !std::isfinite(lifetime) || !std::isfinite(fadeDuration) ||
                !materialAssetReference || materialAssetReference[0] == '\0')
            {
                return 0;
            }

            auto *activeScene = core::Engine::GetInstance().GetScene();
            if (!activeScene)
            {
                return 0;
            }

            scene::PhysicsRaycastHit hit{
                .point = glm::vec3(point.x, point.y, point.z),
                .normal = glm::vec3(normal.x, normal.y, normal.z),
            };
            auto *decal = activeScene->SpawnDecal(
                hit,
                materialAssetReference,
                glm::vec2(sizeAndDepth.x, sizeAndDepth.y),
                sizeAndDepth.z,
                lifetime,
                fadeDuration);
            return decal ? decal->GetID() : 0;
        }

        struct NativeSurfaceResponse
        {
            float friction;
            char sound[4096], particles[4096], decal[4096];
        };
        static_assert(sizeof(NativeSurfaceResponse) == 12292);
        int ResolveSurfaceResponse(uint32_t entity, int32_t event, NativeSurfaceResponse *output)
        {
            if (!output) return 0;
            *output = {};
            output->friction = 0.5f;
            if (event < 0 || event > 1) return 0;
            try
            {
                auto &engine = core::Engine::GetInstance();
                auto *scene = engine.GetScene();
                if (!engine.IsRuntimeRunning() || !scene) return 0;
                bool loaded = false;
                const auto asset = scene->ResolveSurfaceResponse(entity, &loaded);
                const auto &response = asset.GetResponse(static_cast<assets::SurfaceEvent>(event));
                output->friction = asset.friction;
                std::memcpy(output->sound, response.sound.c_str(), response.sound.size() + 1);
                std::memcpy(output->particles, response.particles.c_str(), response.particles.size() + 1);
                std::memcpy(output->decal, response.decalMaterial.c_str(), response.decalMaterial.size() + 1);
                return loaded ? 1 : 0;
            }
            catch (...) { return 0; }
        }

        struct NativeCameraRigRequest
        {
            int32_t operation;
            uint32_t camera, target;
            int32_t mode, followHeading;
            NativeVector3 offset, focusOffset;
            float yaw, pitch, distance, smoothing, radius, padding, seconds, amplitude, frequency;
        };
        static_assert(sizeof(NativeCameraRigRequest) == 80);
        int ControlCameraRig(const NativeCameraRigRequest *request)
        {
            if (!request || !core::Engine::GetInstance().IsRuntimeRunning()) return 0;
            try
            {
                auto *entity = FindEntity(request->camera);
                auto *rig = entity ? entity->GetComponent<scene::CameraRigComponent>() : nullptr;
                if (!rig) return 0;
                switch (request->operation)
                {
                case 0:
                {
                    scene::CameraRigSettings settings;
                    settings.target = request->target;
                    settings.mode = static_cast<scene::CameraRigMode>(request->mode);
                    settings.followHeading = request->followHeading != 0;
                    settings.offset = {request->offset.x, request->offset.y, request->offset.z};
                    settings.focusOffset = {request->focusOffset.x, request->focusOffset.y, request->focusOffset.z};
                    settings.yaw = request->yaw; settings.pitch = request->pitch; settings.distance = request->distance;
                    settings.smoothing = request->smoothing; settings.collisionRadius = request->radius; settings.collisionPadding = request->padding;
                    return rig->SetSettings(settings) ? 1 : 0;
                }
                case 1:
                {
                    auto settings = rig->GetSettings();
                    settings.mode = scene::CameraRigMode::Orbit;
                    settings.yaw = request->yaw; settings.pitch = request->pitch; settings.distance = request->distance;
                    return rig->SetSettings(settings) ? 1 : 0;
                }
                case 2: return rig->BlendTo(request->target, request->seconds) ? 1 : 0;
                case 3: return rig->Shake(request->amplitude, request->seconds, request->frequency) ? 1 : 0;
                case 4: rig->ResetRuntime(); return 1;
                default: return 0;
                }
            }
            catch (...) { return 0; }
        }

        struct NativeDebugDrawRequest
        {
            int32_t kind;
            NativeVector3 start, end;
            float r, g, b, a, radius, duration;
        };
        static_assert(sizeof(NativeDebugDrawRequest) == 52);
        int SubmitDebugDraw(const NativeDebugDrawRequest *request, const char *category, const char *label)
        {
            if (!request || !core::Engine::GetInstance().IsRuntimeRunning()) return 0;
            try
            {
                const auto bounded = [](const char *value, std::size_t limit) {
                    std::string text;
                    if (value) for (std::size_t i = 0; i <= limit && value[i]; ++i) text.push_back(value[i]);
                    return text;
                };
                render::DebugDrawCommand command;
                command.primitive = static_cast<render::DebugPrimitive>(request->kind);
                command.start = {request->start.x, request->start.y, request->start.z};
                command.end = {request->end.x, request->end.y, request->end.z};
                command.color = {request->r, request->g, request->b, request->a};
                command.radius = request->radius;
                command.duration = request->duration;
                command.category = bounded(category, 64);
                command.text = bounded(label, 256);
                return render::DebugDraw::Get().Add(std::move(command)) ? 1 : 0;
            }
            catch (...) { return 0; }
        }
        void ClearDebugDraw() { render::DebugDraw::Get().Clear(); }

        void LogScriptMessage(int32_t severity, const char *message)
        {
            if (!message)
            {
                return;
            }

            ScriptLogSeverity logSeverity = ScriptLogSeverity::Info;
            switch (severity)
            {
            case 1:
                logSeverity = ScriptLogSeverity::Warning;
                break;
            case 2:
                logSeverity = ScriptLogSeverity::Error;
                break;
            case 0:
            default:
                logSeverity = ScriptLogSeverity::Info;
                break;
            }

            DispatchScriptLog(logSeverity, message);
        }
#endif
    }

    struct HostFxrScriptRuntime::Impl
    {
        // Scene update sequence whose UI events managed OnUpdate last dispatched.
        std::uint64_t frameEventSequence = UINT64_MAX;
#if defined(_WIN32) || defined(__linux__)
#ifdef _WIN32
        HMODULE hostfxrLibrary = nullptr;
#else
        void *hostfxrLibrary = nullptr;
#endif
        std::filesystem::path dotnetRoot;
        hostfxr_initialize_for_runtime_config_fn initializeForRuntimeConfig = nullptr;
        hostfxr_get_runtime_delegate_fn getRuntimeDelegate = nullptr;
        hostfxr_close_fn closeHostContext = nullptr;
        load_assembly_and_get_function_pointer_fn loadAssemblyAndGetFunctionPointer = nullptr;

        load_script_assembly_fn loadScriptAssembly = nullptr;
        // Loading from memory (a game's content pack); null with a ScriptCore that predates it.
        register_script_assembly_image_fn registerScriptAssemblyImage = nullptr;
        load_registered_script_assembly_fn loadRegisteredScriptAssembly = nullptr;
        unload_script_assembly_fn unloadScriptAssembly = nullptr;
        get_marshaled_string_fn getScriptMetadata = nullptr;
        get_field_data_fn getFieldData = nullptr;
        free_marshaled_string_fn freeMarshaledString = nullptr;
        get_marshaled_string_fn getLastError = nullptr;
        create_script_instance_fn createScriptInstance = nullptr;
        destroy_script_instance_fn destroyScriptInstance = nullptr;
        invoke_on_create_fn invokeOnCreate = nullptr;
        invoke_on_update_fn invokeOnUpdate = nullptr;
        invoke_on_fixed_update_fn invokeOnFixedUpdate = nullptr;
        invoke_on_late_update_fn invokeOnLateUpdate = nullptr;
        invoke_on_destroy_fn invokeOnDestroy = nullptr;
        invoke_on_collision_fn invokeOnCollisionEnter = nullptr;
        invoke_on_collision_fn invokeOnCollisionExit = nullptr;
        // Optional (older ScriptCore builds lack them): collisions with contact data, trigger enter/exit.
        int(PLUTO_HOST_CALL *invokeOnCollisionContact)(int64_t, uint32_t, NativeVector3, NativeVector3, float) = nullptr;
        int(PLUTO_HOST_CALL *invokeOnTrigger)(int64_t, uint32_t, int32_t) = nullptr;
        int(PLUTO_HOST_CALL *invokePlayStateChanged)(int32_t) = nullptr; // Optional.
        invoke_on_animation_event_fn invokeOnAnimationEvent = nullptr;
        int(PLUTO_HOST_CALL *invokeServerCommand)(int64_t, const char *) = nullptr;
        apply_field_data_fn applyFieldData = nullptr;
        set_entity_id_fn setEntityId = nullptr;
        register_game_object_api_fn registerGameObjectApi = nullptr;
        register_prefab_api_fn registerPrefabApi = nullptr;
        register_window_api_fn registerWindowApi = nullptr;
        register_window_api_fn registerAudioPreparationApi = nullptr;
        register_window_api_fn registerAudioOutputApi = nullptr;
        register_window_api_fn registerProfilingApi = nullptr;
        int(PLUTO_HOST_CALL *registerPointerApi)(void *, void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerWindowSizeApi)(void *, void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerGraphicsQualityApi)(void *, void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerDisplayApi)(void *, void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerFramePacingApi)(void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerHdrOutputApi)(void *, void *, void *, void *, void *) = nullptr;
        register_scene_api_fn registerSceneApi = nullptr;
        int(PLUTO_HOST_CALL *registerSceneStreamingApi)(void *) = nullptr;
        register_scriptable_object_api_fn registerScriptableObjectApi = nullptr;
        register_component_api_fn registerComponentApi = nullptr;
        register_camera_component_api_fn registerCameraComponentApi = nullptr;
        register_camera_component_api_fn registerCameraProjectionApi = nullptr;
        register_entity_tag_api_fn registerEntityTagApi = nullptr;
        int(PLUTO_HOST_CALL *registerComponentQueryApi)(void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerSoundEmitterRangeApi)(void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerPhysicsResimulationApi)(void *, void *, void *) = nullptr;
        register_light_component_api_fn registerLightComponentApi = nullptr;
        register_mesh_component_api_fn registerMeshComponentApi = nullptr;
        register_mesh_geometry_api_fn registerMeshGeometryApi = nullptr; // Optional: older ScriptCore builds lack it.
        int(PLUTO_HOST_CALL *registerFractureApi)(void *) = nullptr;    // Optional: older ScriptCore builds lack it.
        int(PLUTO_HOST_CALL *registerTerrainVolumeApi)(void *) = nullptr; // Optional: older ScriptCore builds lack it.
        register_prefab_spawn_api_fn registerPrefabSpawnApi = nullptr;   // Optional: older ScriptCore builds lack it.
        register_mesh_camera_hidden_joints_api_fn registerMeshCameraHiddenJointsApi = nullptr; // Optional, likewise.
        register_time_api_fn registerTimeApi = nullptr;                  // Optional: older ScriptCore builds lack it.
        register_physics_query_api_fn registerPhysicsQueryApi = nullptr; // Optional: older ScriptCore builds lack it.
        register_entity_lifetime_api_fn registerEntityLifetimeApi = nullptr; // Optional: older ScriptCore builds lack it.
        register_sound_api_fn registerSoundApi = nullptr;                // Optional: older ScriptCore builds lack it.
        register_log_context_api_fn registerLogContextApi = nullptr;     // Optional: older ScriptCore builds lack it.
        register_animation_component_api_fn registerAnimationComponentApi = nullptr;
        register_rigidbody_component_api_fn registerRigidbodyComponentApi = nullptr;
        register_collider_component_api_fn registerColliderComponentApi = nullptr;
        register_particle_system_component_api_fn registerParticleSystemComponentApi = nullptr;
        register_sound_emitter_component_api_fn registerSoundEmitterComponentApi = nullptr;
        register_runtime_ui_api_fn registerRuntimeUIApi = nullptr;
        register_advanced_ui_api_fn registerAdvancedUIApi = nullptr;
        register_rml_ui_api_fn registerRmlUiApi = nullptr;
        int(PLUTO_HOST_CALL *registerUISettingsApi)(void *, void *) = nullptr;
        int(PLUTO_HOST_CALL *registerRmlNavigationApi)(void *) = nullptr;
        register_input_api_fn registerInputApi = nullptr;
        int(PLUTO_HOST_CALL *registerGamepadVibrationApi)(void *) = nullptr;
        int(PLUTO_HOST_CALL *registerInputHistoryApi)(void *, void *, void *) = nullptr;
        register_physics_api_fn registerPhysicsApi = nullptr;
        register_animation_blend_api_fn registerAnimationBlendApi = nullptr;
        register_animation_pose_rate_api_fn registerAnimationPoseRateApi = nullptr;
        register_capsule_query_api_fn registerCapsuleQueryApi = nullptr;
        register_navigation_api_fn registerNavigationApi = nullptr;
        register_debug_api_fn registerDebugApi = nullptr;
        register_surface_response_api_fn registerSurfaceResponseApi = nullptr;
        register_terrain_api_fn registerTerrainApi = nullptr;
        register_foliage_api_fn registerFoliageApi = nullptr;
        int(PLUTO_HOST_CALL *registerUpscalerApi)(void *) = nullptr;
        int(PLUTO_HOST_CALL *registerLoadingScreenApi)(void *) = nullptr;
        register_component_property_api_fn registerComponentPropertyApi = nullptr;
        register_camera_rig_api_fn registerCameraRigApi = nullptr;
        register_debug_draw_api_fn registerDebugDrawApi = nullptr;
        register_skeletal_api_fn registerSkeletalApi = nullptr;
        std::filesystem::path bridgeSourceAssemblyPath;
        std::filesystem::path bridgeSourceRuntimeConfigPath;
        std::filesystem::path bridgeAssemblyPath;
        std::filesystem::path runtimeConfigPath;
        std::filesystem::path bridgeShadowDirectory;
        std::filesystem::path shadowManagedDirectory;
        std::filesystem::path shadowAssemblyPath;
#endif

        std::filesystem::path loadedAssemblyPath;
        std::vector<ScriptClassDefinition> scriptClasses;
        std::string lastError;
        bool loaded = false;
    };

    namespace
    {
#if defined(_WIN32) || defined(__linux__)
        std::string TakeManagedString(HostFxrScriptRuntime::Impl &impl, get_marshaled_string_fn getter)
        {
            if (!getter || !impl.freeMarshaledString)
            {
                return {};
            }

            const char *managedText = getter();
            if (!managedText)
            {
                return {};
            }

            const std::string result(managedText);
            impl.freeMarshaledString(managedText);
            return result;
        }

        void CleanupShadowCopy(HostFxrScriptRuntime::Impl &impl)
        {
            if (impl.shadowManagedDirectory.empty())
            {
                return;
            }

            std::error_code errorCode;
            std::filesystem::remove_all(impl.shadowManagedDirectory, errorCode);
            impl.shadowManagedDirectory.clear();
            impl.shadowAssemblyPath.clear();
        }

        void CleanupBridgeShadowCopy(HostFxrScriptRuntime::Impl &impl)
        {
            if (!impl.bridgeShadowDirectory.empty())
            {
                std::error_code errorCode;
                std::filesystem::remove_all(impl.bridgeShadowDirectory, errorCode);
            }

            impl.bridgeShadowDirectory.clear();
            impl.bridgeAssemblyPath.clear();
            impl.runtimeConfigPath.clear();
        }

        void ResetManagedBridge(HostFxrScriptRuntime::Impl &impl)
        {
            impl.loadAssemblyAndGetFunctionPointer = nullptr;
            impl.loadScriptAssembly = nullptr;
            impl.registerScriptAssemblyImage = nullptr;
            impl.loadRegisteredScriptAssembly = nullptr;
            impl.unloadScriptAssembly = nullptr;
            impl.getScriptMetadata = nullptr;
            impl.getFieldData = nullptr;
            impl.freeMarshaledString = nullptr;
            impl.getLastError = nullptr;
            impl.createScriptInstance = nullptr;
            impl.destroyScriptInstance = nullptr;
            impl.invokeOnCreate = nullptr;
            impl.invokeOnUpdate = nullptr;
            impl.invokeOnFixedUpdate = nullptr;
            impl.invokeOnLateUpdate = nullptr;
            impl.invokeOnDestroy = nullptr;
            impl.invokeOnCollisionEnter = nullptr;
            impl.invokeOnCollisionExit = nullptr;
            impl.invokeOnCollisionContact = nullptr;
            impl.invokeOnTrigger = nullptr;
            impl.invokePlayStateChanged = nullptr;
            impl.applyFieldData = nullptr;
            impl.setEntityId = nullptr;
            impl.registerGameObjectApi = nullptr;
            impl.registerPrefabApi = nullptr;
            impl.registerWindowApi = nullptr;
            impl.registerAudioPreparationApi = nullptr;
            impl.registerAudioOutputApi = nullptr;
            impl.registerProfilingApi = nullptr;
            impl.registerPointerApi = nullptr;
            impl.registerWindowSizeApi = nullptr;
            impl.registerGraphicsQualityApi = nullptr;
            impl.registerDisplayApi = nullptr;
            impl.registerFramePacingApi = nullptr;
            impl.registerHdrOutputApi = nullptr;
            impl.registerSceneApi = nullptr;
            impl.registerSceneStreamingApi = nullptr;
            impl.registerScriptableObjectApi = nullptr;
            impl.registerComponentApi = nullptr;
            impl.registerCameraComponentApi = nullptr;
            impl.registerCameraProjectionApi = nullptr;
            impl.registerEntityTagApi = nullptr;
            impl.registerComponentQueryApi = nullptr;
            impl.registerSoundEmitterRangeApi = nullptr;
            impl.registerPhysicsResimulationApi = nullptr;
            impl.registerLightComponentApi = nullptr;
            impl.registerMeshComponentApi = nullptr;
            impl.registerMeshGeometryApi = nullptr;
            impl.registerFractureApi = nullptr;
            impl.registerTerrainVolumeApi = nullptr;
            impl.registerPrefabSpawnApi = nullptr;
            impl.registerMeshCameraHiddenJointsApi = nullptr;
            impl.registerTimeApi = nullptr;
            impl.registerPhysicsQueryApi = nullptr;
            impl.registerEntityLifetimeApi = nullptr;
            impl.registerSoundApi = nullptr;
            impl.registerLogContextApi = nullptr;
            impl.registerAnimationComponentApi = nullptr;
            impl.registerRigidbodyComponentApi = nullptr;
            impl.registerColliderComponentApi = nullptr;
            impl.registerParticleSystemComponentApi = nullptr;
            impl.registerSoundEmitterComponentApi = nullptr;
            impl.registerRuntimeUIApi = nullptr;
            impl.registerAdvancedUIApi = nullptr;
            impl.registerRmlUiApi = nullptr;
            impl.registerUISettingsApi = nullptr;
            impl.registerRmlNavigationApi = nullptr;
            impl.registerInputApi = nullptr;
            impl.registerGamepadVibrationApi = nullptr;
            impl.registerPhysicsApi = nullptr;
            impl.registerAnimationBlendApi = nullptr;
            impl.registerAnimationPoseRateApi = nullptr;
            impl.registerCapsuleQueryApi = nullptr;
            impl.registerNavigationApi = nullptr;
            impl.registerDebugApi = nullptr;
            impl.registerSurfaceResponseApi = nullptr;
            impl.registerTerrainApi = nullptr;
            impl.registerFoliageApi = nullptr;
            impl.registerUpscalerApi = nullptr;
            impl.registerLoadingScreenApi = nullptr;
            impl.registerComponentPropertyApi = nullptr;
            impl.registerCameraRigApi = nullptr;
            impl.registerDebugDrawApi = nullptr;
            impl.registerSkeletalApi = nullptr;
            impl.bridgeSourceAssemblyPath.clear();
            impl.bridgeSourceRuntimeConfigPath.clear();
            CleanupBridgeShadowCopy(impl);
        }

        // The managed assemblies beside a packed script assembly (its dependencies), except ScriptCore, which hostfxr
        // has already loaded from disk.
        std::vector<std::filesystem::path> PackedScriptAssemblies(const std::filesystem::path &assemblyPath)
        {
            // Mounted paths come back spelled from the mount root (case-folded on Windows): compare folders that way.
            const auto folded = [](const std::filesystem::path &path) {
                auto text = std::filesystem::absolute(path).lexically_normal().generic_string();
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                return text;
            };
            const auto directory = folded(assemblyPath.parent_path());
            std::vector<std::filesystem::path> assemblies;
            for (const auto &file : content::Files(assemblyPath.parent_path()))
            {
                auto name = file.filename().string();
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                if (name.ends_with(".dll") && name != "plutoge.scriptcore.dll" && folded(file.parent_path()) == directory)
                    assemblies.push_back(file);
            }
            return assemblies;
        }

        // Hands every assembly (and its debug symbols, when packed) to ScriptCore as an image in memory.
        bool RegisterPackedScriptAssemblies(HostFxrScriptRuntime::Impl &impl, const std::filesystem::path &assemblyPath)
        {
            for (const auto &assembly : PackedScriptAssemblies(assemblyPath))
            {
                std::string image, symbols, readError;
                if (!content::ReadFile(assembly, image, &readError))
                {
                    impl.lastError = "Cannot read packed script assembly " + assembly.filename().string() + ": " + readError;
                    return false;
                }
                auto symbolsPath = assembly;
                symbolsPath.replace_extension(".pdb");
                if (content::Exists(symbolsPath)) (void)content::ReadFile(symbolsPath, symbols);
                const auto name = assembly.stem().string();
                if (impl.registerScriptAssemblyImage(name.c_str(), image.data(), static_cast<int>(image.size()),
                                                     symbols.empty() ? nullptr : symbols.data(), static_cast<int>(symbols.size())) == 0)
                {
                    impl.lastError = TakeManagedString(impl, impl.getLastError);
                    if (impl.lastError.empty()) impl.lastError = "ScriptCore refused script assembly " + name;
                    return false;
                }
            }
            return true;
        }

        // An older ScriptCore loads only files: extract the packed assemblies (and symbols) where it looks for them.
        bool MaterializePackedScriptAssemblies(HostFxrScriptRuntime::Impl &impl, const std::filesystem::path &assemblyPath)
        {
            for (const auto &assembly : PackedScriptAssemblies(assemblyPath))
            {
                std::string error;
                auto symbols = assembly;
                symbols.replace_extension(".pdb");
                if (!content::Materialize(assembly, &error) || (content::Exists(symbols) && !content::Materialize(symbols, &error)))
                {
                    impl.lastError = "Cannot extract packed script assembly " + assembly.filename().string() + ": " + error;
                    return false;
                }
            }
            return true;
        }

        bool PrepareShadowCopy(HostFxrScriptRuntime::Impl &impl,
                               const std::filesystem::path &assemblyPath,
                               std::filesystem::path &shadowAssemblyPath)
        {
            CleanupShadowCopy(impl);

            std::error_code errorCode;
            const auto tempRoot = std::filesystem::temp_directory_path(errorCode);
            if (errorCode)
            {
                impl.lastError = "Failed to locate a temporary directory for managed script shadow copy.";
                return false;
            }

            const auto sourceDirectory = assemblyPath.parent_path();
            const auto uniqueDirectoryName = assemblyPath.stem().string() + "-" + std::to_string(GetProcessIdValue()) + "-" + std::to_string(GetMonotonicTimestamp());
            const auto shadowDirectory = (tempRoot / "PlutoGE" / "ManagedShadow" / uniqueDirectoryName).lexically_normal();

            std::filesystem::create_directories(shadowDirectory, errorCode);
            if (errorCode)
            {
                impl.lastError = "Failed to create managed script shadow directory: " + shadowDirectory.string();
                return false;
            }

            for (std::filesystem::recursive_directory_iterator iterator(sourceDirectory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 iterator != end;
                 iterator.increment(errorCode))
            {
                if (errorCode)
                {
                    impl.lastError = "Failed to enumerate managed script outputs for shadow copy.";
                    CleanupShadowCopy(impl);
                    return false;
                }

                const auto relativePath = std::filesystem::relative(iterator->path(), sourceDirectory, errorCode);
                if (errorCode)
                {
                    impl.lastError = "Failed to resolve managed shadow-copy path.";
                    CleanupShadowCopy(impl);
                    return false;
                }

                const auto destinationPath = (shadowDirectory / relativePath).lexically_normal();
                if (iterator->is_directory())
                {
                    std::filesystem::create_directories(destinationPath, errorCode);
                }
                else if (iterator->is_regular_file())
                {
                    std::filesystem::create_directories(destinationPath.parent_path(), errorCode);
                    if (!errorCode)
                    {
                        std::filesystem::copy_file(iterator->path(), destinationPath, std::filesystem::copy_options::overwrite_existing, errorCode);
                    }
                }

                if (errorCode)
                {
                    impl.lastError = "Failed to copy managed script outputs into shadow directory.";
                    CleanupShadowCopy(impl);
                    return false;
                }
            }

            shadowAssemblyPath = (shadowDirectory / assemblyPath.filename()).lexically_normal();
            if (!std::filesystem::exists(shadowAssemblyPath))
            {
                impl.lastError = "Managed shadow copy is missing the script assembly: " + shadowAssemblyPath.string();
                CleanupShadowCopy(impl);
                return false;
            }

            impl.shadowManagedDirectory = shadowDirectory;
            impl.shadowAssemblyPath = shadowAssemblyPath;
            return true;
        }

        bool PrepareBridgeShadowCopy(HostFxrScriptRuntime::Impl &impl,
                                     const std::filesystem::path &assemblyPath,
                                     const std::filesystem::path &runtimeConfigPath)
        {
            CleanupBridgeShadowCopy(impl);

            std::error_code errorCode;
            const auto tempRoot = std::filesystem::temp_directory_path(errorCode);
            if (errorCode)
            {
                impl.lastError = "Failed to locate a temporary directory for the managed bridge shadow copy.";
                return false;
            }

            const auto sourceDirectory = assemblyPath.parent_path();
            const auto uniqueDirectoryName = assemblyPath.stem().string() + "-bridge-" + std::to_string(GetProcessIdValue()) + "-" + std::to_string(GetMonotonicTimestamp());
            const auto shadowDirectory = (tempRoot / "PlutoGE" / "ManagedShadow" / uniqueDirectoryName).lexically_normal();

            std::filesystem::create_directories(shadowDirectory, errorCode);
            if (errorCode)
            {
                impl.lastError = "Failed to create managed bridge shadow directory: " + shadowDirectory.string();
                return false;
            }

            for (std::filesystem::recursive_directory_iterator iterator(sourceDirectory, std::filesystem::directory_options::skip_permission_denied, errorCode), end;
                 iterator != end;
                 iterator.increment(errorCode))
            {
                if (errorCode)
                {
                    impl.lastError = "Failed to enumerate managed bridge outputs for shadow copy.";
                    CleanupBridgeShadowCopy(impl);
                    return false;
                }

                const auto relativePath = std::filesystem::relative(iterator->path(), sourceDirectory, errorCode);
                if (errorCode)
                {
                    impl.lastError = "Failed to resolve managed bridge shadow-copy path.";
                    CleanupBridgeShadowCopy(impl);
                    return false;
                }

                const auto destinationPath = (shadowDirectory / relativePath).lexically_normal();
                if (iterator->is_directory())
                {
                    std::filesystem::create_directories(destinationPath, errorCode);
                }
                else if (iterator->is_regular_file())
                {
                    std::filesystem::create_directories(destinationPath.parent_path(), errorCode);
                    if (!errorCode)
                    {
                        std::filesystem::copy_file(iterator->path(), destinationPath, std::filesystem::copy_options::overwrite_existing, errorCode);
                    }
                }

                if (errorCode)
                {
                    impl.lastError = "Failed to copy managed bridge outputs into the shadow directory.";
                    CleanupBridgeShadowCopy(impl);
                    return false;
                }
            }

            impl.bridgeShadowDirectory = shadowDirectory;
            impl.bridgeAssemblyPath = (shadowDirectory / assemblyPath.filename()).lexically_normal();
            impl.runtimeConfigPath = (shadowDirectory / runtimeConfigPath.filename()).lexically_normal();
            if (!std::filesystem::exists(impl.bridgeAssemblyPath))
            {
                impl.lastError = "Managed bridge shadow copy is missing the bridge assembly: " + impl.bridgeAssemblyPath.string();
                CleanupBridgeShadowCopy(impl);
                return false;
            }

            if (!std::filesystem::exists(impl.runtimeConfigPath))
            {
                impl.lastError = "Managed bridge shadow copy is missing the runtime config: " + impl.runtimeConfigPath.string();
                CleanupBridgeShadowCopy(impl);
                return false;
            }

            return true;
        }

        template <typename DelegateType>
        bool LoadManagedExport(HostFxrScriptRuntime::Impl &impl, const char_t *methodName, DelegateType &delegate)
        {
            void *functionPointer = nullptr;
            const int result = impl.loadAssemblyAndGetFunctionPointer(
                impl.bridgeAssemblyPath.c_str(),
                kScriptBridgeType.data(),
                methodName,
                GetUnmanagedCallersOnlyMethodMarker(),
                nullptr,
                &functionPointer);

            if (result != 0 || !functionPointer)
            {
                impl.lastError = "Failed to load managed bridge export '" + HostStringToUtf8(methodName) +
                                 "' from " + impl.bridgeAssemblyPath.string() +
                                 " (hostfxr result " + std::to_string(result) + ")";
                return false;
            }

            delegate = reinterpret_cast<DelegateType>(functionPointer);
            return true;
        }

        bool EnsureHostFxrLoaded(HostFxrScriptRuntime::Impl &impl)
        {
            if (impl.loadAssemblyAndGetFunctionPointer)
            {
                return true;
            }

            const auto hostFxrLocation = FindHostFxrLibrary();
            if (!hostFxrLocation)
            {
                impl.lastError = "Failed to locate the .NET hostfxr library";
                return false;
            }

            impl.dotnetRoot = hostFxrLocation->dotnetRoot;
#ifdef _WIN32
            impl.hostfxrLibrary = LoadLibraryW(hostFxrLocation->libraryPath.c_str());
#else
            impl.hostfxrLibrary = dlopen(hostFxrLocation->libraryPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
#endif
            if (!impl.hostfxrLibrary)
            {
                impl.lastError = "Failed to load hostfxr library";
#ifndef _WIN32
                if (const char *loaderError = dlerror())
                {
                    impl.lastError += ": " + std::string(loaderError);
                }
#endif
                return false;
            }

#ifdef _WIN32
            impl.initializeForRuntimeConfig = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(GetProcAddress(impl.hostfxrLibrary, "hostfxr_initialize_for_runtime_config"));
            impl.getRuntimeDelegate = reinterpret_cast<hostfxr_get_runtime_delegate_fn>(GetProcAddress(impl.hostfxrLibrary, "hostfxr_get_runtime_delegate"));
            impl.closeHostContext = reinterpret_cast<hostfxr_close_fn>(GetProcAddress(impl.hostfxrLibrary, "hostfxr_close"));
#else
            impl.initializeForRuntimeConfig = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(dlsym(impl.hostfxrLibrary, "hostfxr_initialize_for_runtime_config"));
            impl.getRuntimeDelegate = reinterpret_cast<hostfxr_get_runtime_delegate_fn>(dlsym(impl.hostfxrLibrary, "hostfxr_get_runtime_delegate"));
            impl.closeHostContext = reinterpret_cast<hostfxr_close_fn>(dlsym(impl.hostfxrLibrary, "hostfxr_close"));
#endif

            if (!impl.initializeForRuntimeConfig || !impl.getRuntimeDelegate || !impl.closeHostContext)
            {
                impl.lastError = "hostfxr exports were not available";
                return false;
            }

            return true;
        }

        bool EnsureManagedBridgeLoaded(HostFxrScriptRuntime::Impl &impl, const std::filesystem::path &assemblyPath)
        {
            if (!EnsureHostFxrLoaded(impl))
            {
                return false;
            }

            const auto scriptCorePaths = FindScriptCorePaths(assemblyPath);
            if (!scriptCorePaths)
            {
                impl.lastError = "Failed to locate PlutoGE.ScriptCore.dll and runtimeconfig.json";
                return false;
            }

            const auto &[bridgeAssemblyPath, runtimeConfigPath] = *scriptCorePaths;
            if (impl.loadAssemblyAndGetFunctionPointer &&
                impl.bridgeSourceAssemblyPath == bridgeAssemblyPath &&
                impl.bridgeSourceRuntimeConfigPath == runtimeConfigPath)
            {
                return true;
            }

            if (!PrepareBridgeShadowCopy(impl, bridgeAssemblyPath, runtimeConfigPath))
            {
                return false;
            }

            impl.bridgeSourceAssemblyPath = bridgeAssemblyPath;
            impl.bridgeSourceRuntimeConfigPath = runtimeConfigPath;

            hostfxr_handle hostContext = nullptr;
            hostfxr_initialize_parameters initializeParameters{};
            initializeParameters.size = sizeof(initializeParameters);
            initializeParameters.host_path = nullptr;
            initializeParameters.dotnet_root = impl.dotnetRoot.empty() ? nullptr : impl.dotnetRoot.c_str();
            const int initializeResult = impl.initializeForRuntimeConfig(impl.runtimeConfigPath.c_str(), &initializeParameters, &hostContext);
            if (initializeResult < 0)
            {
                impl.lastError = "hostfxr failed to initialize the managed runtime (status " + std::to_string(initializeResult) + ")";
                return false;
            }

            if (!hostContext)
            {
                impl.lastError = "hostfxr initialized without a host context (status " + std::to_string(initializeResult) + ")";
                return false;
            }

            void *loadAssemblyDelegate = nullptr;
            const int delegateResult = impl.getRuntimeDelegate(hostContext, hdt_load_assembly_and_get_function_pointer, &loadAssemblyDelegate);
            impl.closeHostContext(hostContext);

            if (delegateResult != 0 || !loadAssemblyDelegate)
            {
                impl.lastError = "hostfxr failed to retrieve load_assembly_and_get_function_pointer";
                return false;
            }

            impl.loadAssemblyAndGetFunctionPointer = reinterpret_cast<load_assembly_and_get_function_pointer_fn>(loadAssemblyDelegate);

            const bool requiredExportsLoaded =
                LoadManagedExport(impl, HOST_TEXT("LoadScriptAssembly"), impl.loadScriptAssembly) &&
                LoadManagedExport(impl, HOST_TEXT("GetScriptMetadata"), impl.getScriptMetadata) &&
                LoadManagedExport(impl, HOST_TEXT("GetFieldData"), impl.getFieldData) &&
                LoadManagedExport(impl, HOST_TEXT("FreeNativeString"), impl.freeMarshaledString) &&
                LoadManagedExport(impl, HOST_TEXT("GetLastError"), impl.getLastError) &&
                LoadManagedExport(impl, HOST_TEXT("CreateScriptInstance"), impl.createScriptInstance) &&
                LoadManagedExport(impl, HOST_TEXT("DestroyScriptInstance"), impl.destroyScriptInstance) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnCreate"), impl.invokeOnCreate) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnUpdate"), impl.invokeOnUpdate) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnFixedUpdate"), impl.invokeOnFixedUpdate) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnLateUpdate"), impl.invokeOnLateUpdate) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnDestroy"), impl.invokeOnDestroy) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnCollisionEnter"), impl.invokeOnCollisionEnter) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnCollisionExit"), impl.invokeOnCollisionExit) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeOnAnimationEvent"), impl.invokeOnAnimationEvent) &&
                LoadManagedExport(impl, HOST_TEXT("InvokeServerCommand"), impl.invokeServerCommand) &&
                LoadManagedExport(impl, HOST_TEXT("ApplyFieldData"), impl.applyFieldData) &&
                LoadManagedExport(impl, HOST_TEXT("SetEntityId"), impl.setEntityId) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterGameObjectApi"), impl.registerGameObjectApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterPrefabApi"), impl.registerPrefabApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterWindowApi"), impl.registerWindowApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterAudioPreparationApi"), impl.registerAudioPreparationApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterAudioOutputApi"), impl.registerAudioOutputApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterProfilingApi"), impl.registerProfilingApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterPointerApi"), impl.registerPointerApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterWindowSizeApi"), impl.registerWindowSizeApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterGraphicsQualityApi"), impl.registerGraphicsQualityApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterDisplayApi"), impl.registerDisplayApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterFramePacingApi"), impl.registerFramePacingApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterHdrOutputApi"), impl.registerHdrOutputApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterSceneApi"), impl.registerSceneApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterScriptableObjectApi"), impl.registerScriptableObjectApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterComponentApi"), impl.registerComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterCameraComponentApi"), impl.registerCameraComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterCameraProjectionApi"), impl.registerCameraProjectionApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterEntityTagApi"), impl.registerEntityTagApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterComponentQueryApi"), impl.registerComponentQueryApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterSoundEmitterRangeApi"), impl.registerSoundEmitterRangeApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterPhysicsResimulationApi"), impl.registerPhysicsResimulationApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterLightComponentApi"), impl.registerLightComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterMeshComponentApi"), impl.registerMeshComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterAnimationComponentApi"), impl.registerAnimationComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterRigidbodyComponentApi"), impl.registerRigidbodyComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterColliderComponentApi"), impl.registerColliderComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterParticleSystemComponentApi"), impl.registerParticleSystemComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterSoundEmitterComponentApi"), impl.registerSoundEmitterComponentApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterRuntimeUIApi"), impl.registerRuntimeUIApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterAdvancedUIApi"), impl.registerAdvancedUIApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterRmlUiApi"), impl.registerRmlUiApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterUISettingsApi"), impl.registerUISettingsApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterRmlNavigationApi"), impl.registerRmlNavigationApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterInputApi"), impl.registerInputApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterGamepadVibrationApi"), impl.registerGamepadVibrationApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterInputHistoryApi"), impl.registerInputHistoryApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterPhysicsApi"), impl.registerPhysicsApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterAnimationBlendApi"), impl.registerAnimationBlendApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterAnimationPoseRateApi"), impl.registerAnimationPoseRateApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterCapsuleQueryApi"), impl.registerCapsuleQueryApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterNavigationApi"), impl.registerNavigationApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterDebugApi"), impl.registerDebugApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterSurfaceResponseApi"), impl.registerSurfaceResponseApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterTerrainApi"), impl.registerTerrainApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterFoliageApi"), impl.registerFoliageApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterUpscalerApi"), impl.registerUpscalerApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterLoadingScreenApi"), impl.registerLoadingScreenApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterComponentPropertyApi"), impl.registerComponentPropertyApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterCameraRigApi"), impl.registerCameraRigApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterSceneStreamingApi"), impl.registerSceneStreamingApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterDebugDrawApi"), impl.registerDebugDrawApi) &&
                LoadManagedExport(impl, HOST_TEXT("RegisterSkeletalApi"), impl.registerSkeletalApi);

            if (!requiredExportsLoaded)
            {
                const std::string exportError = impl.lastError;
                ResetManagedBridge(impl);
                impl.lastError = exportError;
                return false;
            }

            if (!LoadManagedExport(impl, HOST_TEXT("UnloadScriptAssembly"), impl.unloadScriptAssembly))
            {
                impl.unloadScriptAssembly = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterScriptAssemblyImage"), impl.registerScriptAssemblyImage) ||
                !LoadManagedExport(impl, HOST_TEXT("LoadRegisteredScriptAssembly"), impl.loadRegisteredScriptAssembly))
            {
                impl.registerScriptAssemblyImage = nullptr;
                impl.loadRegisteredScriptAssembly = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterPrefabSpawnApi"), impl.registerPrefabSpawnApi))
            {
                impl.registerPrefabSpawnApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterMeshCameraHiddenJointsApi"), impl.registerMeshCameraHiddenJointsApi))
            {
                impl.registerMeshCameraHiddenJointsApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterTimeApi"), impl.registerTimeApi))
            {
                impl.registerTimeApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterPhysicsQueryApi"), impl.registerPhysicsQueryApi))
            {
                impl.registerPhysicsQueryApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterEntityLifetimeApi"), impl.registerEntityLifetimeApi))
            {
                impl.registerEntityLifetimeApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterSoundApi"), impl.registerSoundApi))
            {
                impl.registerSoundApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterLogContextApi"), impl.registerLogContextApi))
            {
                impl.registerLogContextApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("InvokeOnCollisionContact"), impl.invokeOnCollisionContact))
            {
                impl.invokeOnCollisionContact = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("InvokeOnTrigger"), impl.invokeOnTrigger))
            {
                impl.invokeOnTrigger = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("InvokePlayStateChanged"), impl.invokePlayStateChanged))
            {
                impl.invokePlayStateChanged = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterMeshGeometryApi"), impl.registerMeshGeometryApi))
            {
                impl.registerMeshGeometryApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterFractureApi"), impl.registerFractureApi))
            {
                impl.registerFractureApi = nullptr;
                impl.lastError.clear();
            }
            if (!LoadManagedExport(impl, HOST_TEXT("RegisterTerrainVolumeApi"), impl.registerTerrainVolumeApi))
            {
                impl.registerTerrainVolumeApi = nullptr;
                impl.lastError.clear();
            }

            return true;
        }

        class ManagedScriptInstance final : public ScriptInstance
        {
        public:
            ManagedScriptInstance(std::shared_ptr<HostFxrScriptRuntime::Impl> impl,
                                  int64_t instanceHandle,
                                  ScriptClassDefinition scriptClass)
                : m_impl(std::move(impl)), m_instanceHandle(instanceHandle), m_scriptClass(std::move(scriptClass)),
                  m_loadingScreen(std::find(m_scriptClass.assignableTypeNames.begin(), m_scriptClass.assignableTypeNames.end(),
                                            "PlutoGE.ScriptCore.LoadingScreenController") != m_scriptClass.assignableTypeNames.end())
            {
            }

            [[nodiscard]] bool IsFaulted() const override { return m_faulted; }

            [[nodiscard]] bool Implements(ScriptCallback callback) const override
            {
                // Update stays reachable: a skipped OnUpdate may still owe the frame's UI events.
                return callback == ScriptCallback::Update || m_scriptClass.Implements(callback);
            }

            [[nodiscard]] std::optional<ScriptFieldValue> GetFieldValue(std::string_view fieldName) const override
            {
                if (!m_impl || !m_impl->getFieldData || !m_impl->freeMarshaledString)
                {
                    return ScriptInstance::GetFieldValue(fieldName);
                }

                const char *managedText = m_impl->getFieldData(m_instanceHandle);
                if (!managedText)
                {
                    return ScriptInstance::GetFieldValue(fieldName);
                }

                const std::string wireData(managedText);
                m_impl->freeMarshaledString(managedText);

                const auto fieldValues = ParseFieldData(wireData, m_scriptClass.fields);
                const auto iterator = fieldValues.find(std::string(fieldName));
                if (iterator == fieldValues.end())
                {
                    return ScriptInstance::GetFieldValue(fieldName);
                }

                return iterator->second;
            }

            [[nodiscard]] std::unordered_map<std::string, ScriptFieldValue> GetFieldValuesSnapshot() const override
            {
                if (!m_impl || !m_impl->getFieldData || !m_impl->freeMarshaledString)
                {
                    return ScriptInstance::GetFieldValuesSnapshot();
                }

                const char *managedText = m_impl->getFieldData(m_instanceHandle);
                if (!managedText)
                {
                    return ScriptInstance::GetFieldValuesSnapshot();
                }

                const std::string wireData(managedText);
                m_impl->freeMarshaledString(managedText);
                return ParseFieldData(wireData, m_scriptClass.fields);
            }

            ~ManagedScriptInstance() override
            {
                if (m_impl && m_instanceHandle != 0 && m_impl->destroyScriptInstance)
                {
                    m_impl->destroyScriptInstance(m_instanceHandle);
                }
            }

            void OnCreate() override
            {
                if (m_impl && m_impl->invokeOnCreate)
                {
                    const auto result = m_impl->invokeOnCreate(m_instanceHandle);
                    if (!result && (std::find(m_scriptClass.assignableTypeNames.begin(), m_scriptClass.assignableTypeNames.end(),
                        "PlutoGE.ScriptCore.LoadingScreenController") != m_scriptClass.assignableTypeNames.end() ||
                        std::find(m_scriptClass.assignableTypeNames.begin(), m_scriptClass.assignableTypeNames.end(),
                        "PlutoGE.ScriptCore.Authoring.EditorCommand") != m_scriptClass.assignableTypeNames.end()))
                        throw std::runtime_error(TakeManagedString(*m_impl, m_impl->getLastError));
                    if (!result)
                    {
                        m_faulted = true;
                        ReportFailure("OnCreate");
                    }
                }
            }

            void OnUpdate(float deltaTime) override
            {
                if (m_impl && m_impl->invokeOnUpdate)
                {
                    // Managed OnUpdate dispatches UI events once per scene update, ahead of the
                    // script body. Empty overrides are skipped once that has happened this frame.
                    if (!m_loadingScreen)
                    {
                        const auto sequence = GetUIUpdateSequence();
                        if (!m_scriptClass.Implements(ScriptCallback::Update) && m_impl->frameEventSequence == sequence)
                            return;
                        m_impl->frameEventSequence = sequence;
                    }
                    const auto result = m_impl->invokeOnUpdate(m_instanceHandle, deltaTime);
                    if (!result && m_loadingScreen)
                        throw std::runtime_error(TakeManagedString(*m_impl, m_impl->getLastError));
                    if (!result)
                        ReportFailure("OnUpdate");
                }
            }

            void OnLateUpdate(float deltaTime) override
            {
                if (!m_scriptClass.Implements(ScriptCallback::LateUpdate))
                    return;
                if (m_impl && m_impl->invokeOnLateUpdate)
                {
                    if (!m_impl->invokeOnLateUpdate(m_instanceHandle, deltaTime))
                        ReportFailure("OnLateUpdate");
                }
            }

            void OnFixedUpdate(float fixedDeltaTime) override
            {
                if (!m_scriptClass.Implements(ScriptCallback::FixedUpdate))
                    return;
                if (m_impl && m_impl->invokeOnFixedUpdate)
                {
                    if (!m_impl->invokeOnFixedUpdate(m_instanceHandle, fixedDeltaTime))
                        ReportFailure("OnFixedUpdate");
                }
            }

            void OnDestroy() override
            {
                if (m_impl && m_impl->invokeOnDestroy)
                {
                    const auto result = m_impl->invokeOnDestroy(m_instanceHandle);
                    if (!result && std::find(m_scriptClass.assignableTypeNames.begin(), m_scriptClass.assignableTypeNames.end(),
                        "PlutoGE.ScriptCore.LoadingScreenController") != m_scriptClass.assignableTypeNames.end())
                        throw std::runtime_error(TakeManagedString(*m_impl, m_impl->getLastError));
                    if (!result)
                        ReportFailure("OnDestroy");
                }
            }

            void OnCollisionEnter(uint32_t otherEntityId) override
            {
                if (m_impl && m_impl->invokeOnCollisionEnter)
                {
                    if (!m_impl->invokeOnCollisionEnter(m_instanceHandle, otherEntityId))
                        ReportFailure("OnCollisionEnter");
                }
            }

            void OnCollisionEnter(uint32_t otherEntityId, const scene::CollisionContact &contact) override
            {
                if (!m_impl || !m_impl->invokeOnCollisionContact)
                {
                    OnCollisionEnter(otherEntityId);
                    return;
                }
                if (!m_impl->invokeOnCollisionContact(m_instanceHandle, otherEntityId,
                                                      NativeVector3{contact.point.x, contact.point.y, contact.point.z},
                                                      NativeVector3{contact.normal.x, contact.normal.y, contact.normal.z},
                                                      contact.impulse))
                    ReportFailure("OnCollisionEnter");
            }

            void OnCollisionExit(uint32_t otherEntityId) override
            {
                if (m_impl && m_impl->invokeOnCollisionExit)
                {
                    if (!m_impl->invokeOnCollisionExit(m_instanceHandle, otherEntityId))
                        ReportFailure("OnCollisionExit");
                }
            }

            void OnTriggerEnter(uint32_t otherEntityId) override
            {
                if (m_impl && m_impl->invokeOnTrigger && !m_impl->invokeOnTrigger(m_instanceHandle, otherEntityId, 1))
                    ReportFailure("OnTriggerEnter");
            }

            void OnTriggerExit(uint32_t otherEntityId) override
            {
                if (m_impl && m_impl->invokeOnTrigger && !m_impl->invokeOnTrigger(m_instanceHandle, otherEntityId, 0))
                    ReportFailure("OnTriggerExit");
            }

            bool OnServerCommand(std::string_view command) override
            {
                const std::string text(command);
                return m_impl && m_impl->invokeServerCommand &&
                    m_impl->invokeServerCommand(m_instanceHandle, text.c_str()) != 0;
            }

            void OnAnimationEvent(std::string_view name, std::string_view stringParameter,
                                  float floatParameter, int intParameter) override
            {
                if (m_impl && m_impl->invokeOnAnimationEvent)
                {
                    const std::string eventName(name);
                    const std::string eventString(stringParameter);
                    if (!m_impl->invokeOnAnimationEvent(m_instanceHandle, eventName.c_str(), eventString.c_str(),
                                                        floatParameter, intParameter))
                        ReportFailure("OnAnimationEvent");
                }
            }

            void ApplyFieldValues(const std::unordered_map<std::string, ScriptFieldValue> &fieldValues) override
            {
                ScriptInstance::ApplyFieldValues(fieldValues);

                if (!m_impl || !m_impl->applyFieldData)
                {
                    return;
                }

                const std::string wireData = SerializeFieldData(fieldValues, m_scriptClass.fields);
                m_impl->applyFieldData(m_instanceHandle, wireData.c_str());
            }

        protected:
            void OnOwnerAssigned(scene::Entity *owner) override
            {
                if (!m_impl || !m_impl->setEntityId || !owner)
                {
                    return;
                }

                m_impl->setEntityId(m_instanceHandle, owner->GetID());
            }

        private:
            // Takes the managed exception left by a failed callback and reports it with this script's context.
            void ReportFailure(const char *callback)
            {
                std::string exception = TakeManagedString(*m_impl, m_impl->getLastError);
                const uint64_t occurrences = m_errorThrottle.Record(callback, exception);
                if (occurrences == 0)
                    return;

                ScriptErrorReport report;
                report.scriptClass = m_scriptClass.className;
                report.callback = callback;
                if (const auto *owner = GetOwner())
                {
                    report.entityId = owner->GetID();
                    report.entityName = owner->GetName();
                }
                report.exception = std::move(exception);
                report.occurrences = occurrences;
                DispatchScriptError(report);
            }

            std::shared_ptr<HostFxrScriptRuntime::Impl> m_impl;
            int64_t m_instanceHandle = 0;
            ScriptClassDefinition m_scriptClass;
            ScriptErrorThrottle m_errorThrottle;
            bool m_loadingScreen = false;
            bool m_faulted = false;
        };
#endif
    }

    void HostFxrScriptRuntime::OnPlayStateChanged(bool playing)
    {
#if defined(_WIN32) || defined(__linux__)
        if (!m_impl || !m_impl->loaded || !m_impl->invokePlayStateChanged)
            return;
        if (!m_impl->invokePlayStateChanged(playing ? 1 : 0))
        {
            ScriptErrorReport report;
            report.scriptClass = "Application";
            report.callback = playing ? "PlayStarted" : "PlayStopped";
            report.exception = TakeManagedString(*m_impl, m_impl->getLastError);
            DispatchScriptError(report);
        }
#else
        (void)playing;
#endif
    }

    HostFxrScriptRuntime::HostFxrScriptRuntime()
        : m_impl(std::make_shared<Impl>())
    {
    }

    HostFxrScriptRuntime::~HostFxrScriptRuntime()
    {
#if defined(_WIN32) || defined(__linux__)
        if (m_impl && m_impl->unloadScriptAssembly && m_impl->loaded)
        {
            m_impl->unloadScriptAssembly();
        }

        if (m_impl)
        {
            CleanupShadowCopy(*m_impl);
            CleanupBridgeShadowCopy(*m_impl);
        }
#endif
    }

    bool HostFxrScriptRuntime::LoadAssembly(const std::filesystem::path &assemblyPath)
    {
#if defined(_WIN32) || defined(__linux__)
        m_impl->scriptClasses.clear();
        m_impl->loaded = false;
        m_impl->lastError.clear();

        auto setManagedBridgeFailure = [&](std::string_view stepName)
        {
            m_impl->lastError = TakeManagedString(*m_impl, m_impl->getLastError);
            if (!m_impl->lastError.empty())
            {
                return;
            }

            m_impl->lastError = "Managed bridge call failed at step '" + std::string(stepName) + "'.";
        };

        if (!EnsureManagedBridgeLoaded(*m_impl, assemblyPath))
        {
            return false;
        }

        // A game's scripts inside its content pack load from memory: no copy of them is written to disk. Otherwise
        // (the editor, loose builds, an older ScriptCore) they load from a shadow copy, so the files stay replaceable.
        const bool packed = content::IsMounted(assemblyPath);
        const bool fromMemory = packed && m_impl->registerScriptAssemblyImage && m_impl->loadRegisteredScriptAssembly;
        std::filesystem::path shadowAssemblyPath;
        if (fromMemory)
        {
            if (!RegisterPackedScriptAssemblies(*m_impl, assemblyPath))
                return false;
        }
        else
        {
            if (packed && !MaterializePackedScriptAssemblies(*m_impl, assemblyPath))
                return false;
            if (!PrepareShadowCopy(*m_impl, std::filesystem::absolute(assemblyPath), shadowAssemblyPath))
            {
                return false;
            }
        }

        if (!m_impl->registerGameObjectApi ||
            m_impl->registerGameObjectApi(
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityPosition)),
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityWorldPosition)),
                reinterpret_cast<void *>(static_cast<set_entity_vector3_fn>(&SetEntityPosition)),
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityRotation)),
                reinterpret_cast<void *>(static_cast<set_entity_vector3_fn>(&SetEntityRotation)),
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityScale)),
                reinterpret_cast<void *>(static_cast<set_entity_vector3_fn>(&SetEntityScale)),
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityForward)),
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityRight)),
                reinterpret_cast<void *>(static_cast<get_entity_active_fn>(&GetEntityActive)),
                reinterpret_cast<void *>(static_cast<set_entity_active_fn>(&SetEntityActive)),
                reinterpret_cast<void *>(static_cast<get_entity_tag_count_fn>(&GetEntityTagCount)),
                reinterpret_cast<void *>(static_cast<get_entity_tag_fn>(&GetEntityTag)),
                reinterpret_cast<void *>(static_cast<destroy_entity_fn>(&DestroyEntity)),
                reinterpret_cast<void *>(static_cast<get_entity_name_fn>(&GetEntityName)),
                reinterpret_cast<void *>(static_cast<find_entity_by_name_fn>(&FindEntityByName)),
                reinterpret_cast<void *>(static_cast<get_entity_count_by_tag_fn>(&GetEntityCountByTag)),
                reinterpret_cast<void *>(static_cast<get_entity_by_tag_fn>(&GetEntityByTag)),
                reinterpret_cast<void *>(static_cast<set_entity_vector3_fn>(&SetEntityWorldPosition)),
                reinterpret_cast<void *>(static_cast<get_entity_vector3_fn>(&GetEntityWorldRotation)),
                reinterpret_cast<void *>(static_cast<set_entity_vector3_fn>(&SetEntityWorldRotation)),
                reinterpret_cast<void *>(static_cast<get_entity_quaternion_fn>(&GetEntityRotationQuaternion)),
                reinterpret_cast<void *>(static_cast<set_entity_quaternion_fn>(&SetEntityRotationQuaternion))) == 0)
        {
            setManagedBridgeFailure("RegisterGameObjectApi");
            return false;
        }

        if (!m_impl->registerPrefabApi ||
            m_impl->registerPrefabApi(
                reinterpret_cast<void *>(static_cast<instantiate_prefab_fn>(&InstantiatePrefab)),
                reinterpret_cast<void *>(static_cast<preload_prefab_fn>(&PreloadPrefab)),
                reinterpret_cast<void *>(static_cast<is_prefab_ready_fn>(&IsPrefabReady))) == 0)
        {
            setManagedBridgeFailure("RegisterPrefabApi");
            return false;
        }

        if (!m_impl->registerProfilingApi || m_impl->registerProfilingApi(
                reinterpret_cast<void *>(&BeginScriptCpuScope), reinterpret_cast<void *>(&EndScriptCpuScope)) == 0)
        {
            setManagedBridgeFailure("RegisterProfilingApi");
            return false;
        }

        if (!m_impl->registerAudioPreparationApi || m_impl->registerAudioPreparationApi(
                reinterpret_cast<void *>(&PreloadAudioClip), reinterpret_cast<void *>(&PrewarmAudioVoices)) == 0)
        {
            setManagedBridgeFailure("RegisterAudioPreparationApi");
            return false;
        }

        if (!m_impl->registerAudioOutputApi || m_impl->registerAudioOutputApi(
                reinterpret_cast<void *>(&GetAudioOutputVolume), reinterpret_cast<void *>(&SetAudioOutputVolume)) == 0)
        {
            setManagedBridgeFailure("RegisterAudioOutputApi");
            return false;
        }

        if (!m_impl->registerWindowApi || m_impl->registerWindowApi(
                reinterpret_cast<void *>(&GetWindowFullscreen),
                reinterpret_cast<void *>(&SetWindowFullscreen)) == 0)
        {
            setManagedBridgeFailure("RegisterWindowApi");
            return false;
        }

        if (!m_impl->registerPointerApi || m_impl->registerPointerApi(
                reinterpret_cast<void *>(&GetViewportPointer), reinterpret_cast<void *>(&ViewportToWorldRay),
                reinterpret_cast<void *>(&WorldToViewport)) == 0)
        {
            setManagedBridgeFailure("RegisterPointerApi");
            return false;
        }

        if (!m_impl->registerWindowSizeApi || m_impl->registerWindowSizeApi(
                reinterpret_cast<void *>(&GetWindowedSize),
                reinterpret_cast<void *>(&GetWindowedSizeLimit),
                reinterpret_cast<void *>(&SetWindowedSize)) == 0)
        {
            setManagedBridgeFailure("RegisterWindowSizeApi");
            return false;
        }

        if (!m_impl->registerGraphicsQualityApi || m_impl->registerGraphicsQualityApi(
                reinterpret_cast<void *>(&DescribeGraphicsQuality), reinterpret_cast<void *>(&GetGraphicsQuality),
                reinterpret_cast<void *>(&SetGraphicsQuality)) == 0)
        {
            setManagedBridgeFailure("RegisterGraphicsQualityApi");
            return false;
        }

        if (!m_impl->registerDisplayApi || m_impl->registerDisplayApi(
                reinterpret_cast<void *>(&GetDisplayVSync),
                reinterpret_cast<void *>(&SetDisplayVSync),
                reinterpret_cast<void *>(&SetSceneShadowResolution)) == 0)
        {
            setManagedBridgeFailure("RegisterDisplayApi");
            return false;
        }

        if (!m_impl->registerFramePacingApi || m_impl->registerFramePacingApi(
                reinterpret_cast<void *>(&GetFrameRateLimit),
                reinterpret_cast<void *>(&SetFrameRateLimit)) == 0)
        {
            setManagedBridgeFailure("RegisterFramePacingApi");
            return false;
        }

        if (!m_impl->registerHdrOutputApi || m_impl->registerHdrOutputApi(
                reinterpret_cast<void *>(&GetHdrOutput),
                reinterpret_cast<void *>(&IsHdrOutputSupported),
                reinterpret_cast<void *>(&SetHdrOutput),
                reinterpret_cast<void *>(&GetHdrLuminance),
                reinterpret_cast<void *>(&SetHdrLuminance)) == 0)
        {
            setManagedBridgeFailure("RegisterHdrOutputApi");
            return false;
        }

        if (!m_impl->registerSceneApi ||
            m_impl->registerSceneApi(
                reinterpret_cast<void *>(static_cast<load_scene_fn>(&LoadScene)),
                reinterpret_cast<void *>(static_cast<get_marshaled_string_fn>(&GetActiveScenePath)),
                reinterpret_cast<void *>(static_cast<quit_application_fn>(&QuitApplication))) == 0)
        {
            setManagedBridgeFailure("RegisterSceneApi");
            return false;
        }

        if (!m_impl->registerScriptableObjectApi ||
            m_impl->registerScriptableObjectApi(
                reinterpret_cast<void *>(static_cast<load_scriptable_object_asset_fn>(&LoadScriptableObjectAsset))) == 0)
        {
            setManagedBridgeFailure("RegisterScriptableObjectApi");
            return false;
        }

        if (!m_impl->registerComponentApi ||
            m_impl->registerComponentApi(
                reinterpret_cast<void *>(static_cast<has_entity_component_fn>(&HasEntityComponent)),
                reinterpret_cast<void *>(static_cast<get_component_enabled_fn>(&GetComponentEnabled)),
                reinterpret_cast<void *>(static_cast<set_component_enabled_fn>(&SetComponentEnabled))) == 0)
        {
            setManagedBridgeFailure("RegisterComponentApi");
            return false;
        }

        if (!m_impl->registerCameraComponentApi ||
            m_impl->registerCameraComponentApi(
                reinterpret_cast<void *>(static_cast<get_camera_main_fn>(&GetCameraMain)),
                reinterpret_cast<void *>(static_cast<set_camera_main_fn>(&SetCameraMain)),
                reinterpret_cast<void *>(static_cast<get_camera_fov_fn>(&GetCameraFov)),
                reinterpret_cast<void *>(static_cast<set_camera_fov_fn>(&SetCameraFov))) == 0)
        {
            setManagedBridgeFailure("RegisterCameraComponentApi");
            return false;
        }

        if (!m_impl->registerCameraProjectionApi ||
            m_impl->registerCameraProjectionApi(
                reinterpret_cast<void *>(static_cast<get_camera_main_fn>(&GetCameraProjection)),
                reinterpret_cast<void *>(static_cast<set_camera_main_fn>(&SetCameraProjection)),
                reinterpret_cast<void *>(static_cast<get_camera_fov_fn>(&GetCameraOrthographicHeight)),
                reinterpret_cast<void *>(static_cast<set_camera_fov_fn>(&SetCameraOrthographicHeight))) == 0)
        {
            setManagedBridgeFailure("RegisterCameraProjectionApi");
            return false;
        }

        if (!m_impl->registerEntityTagApi ||
            m_impl->registerEntityTagApi(
                reinterpret_cast<void *>(static_cast<change_entity_tag_fn>(&AddEntityTag)),
                reinterpret_cast<void *>(static_cast<change_entity_tag_fn>(&RemoveEntityTag))) == 0)
        {
            setManagedBridgeFailure("RegisterEntityTagApi");
            return false;
        }

        if (!m_impl->registerComponentQueryApi ||
            m_impl->registerComponentQueryApi(
                reinterpret_cast<void *>(static_cast<find_entities_with_component_fn>(&FindEntitiesWithComponent)),
                reinterpret_cast<void *>(static_cast<get_entity_world_matrix_fn>(&GetEntityWorldMatrix))) == 0)
        {
            setManagedBridgeFailure("RegisterComponentQueryApi");
            return false;
        }

        if (!m_impl->registerSoundEmitterRangeApi ||
            m_impl->registerSoundEmitterRangeApi(
                reinterpret_cast<void *>(static_cast<get_sound_emitter_range_fn>(&GetSoundEmitterRange)),
                reinterpret_cast<void *>(static_cast<set_sound_emitter_range_fn>(&SetSoundEmitterRange))) == 0)
        {
            setManagedBridgeFailure("RegisterSoundEmitterRangeApi");
            return false;
        }

        if (!m_impl->registerPhysicsResimulationApi ||
            m_impl->registerPhysicsResimulationApi(
                reinterpret_cast<void *>(static_cast<begin_physics_resimulation_fn>(&BeginPhysicsResimulationStep)),
                reinterpret_cast<void *>(static_cast<end_physics_resimulation_fn>(&EndPhysicsResimulationStep)),
                reinterpret_cast<void *>(static_cast<forget_physics_contacts_fn>(&ForgetPhysicsContacts))) == 0)
        {
            setManagedBridgeFailure("RegisterPhysicsResimulationApi");
            return false;
        }

        if (!m_impl->registerLightComponentApi ||
            m_impl->registerLightComponentApi(
                reinterpret_cast<void *>(static_cast<get_light_intensity_fn>(&GetLightIntensity)),
                reinterpret_cast<void *>(static_cast<set_light_intensity_fn>(&SetLightIntensity)),
                reinterpret_cast<void *>(static_cast<get_light_color_fn>(&GetLightColor)),
                reinterpret_cast<void *>(static_cast<set_light_color_fn>(&SetLightColor))) == 0)
        {
            setManagedBridgeFailure("RegisterLightComponentApi");
            return false;
        }

        if (!m_impl->registerMeshComponentApi ||
            m_impl->registerMeshComponentApi(
                reinterpret_cast<void *>(static_cast<get_mesh_static_fn>(&GetMeshStatic)),
                reinterpret_cast<void *>(static_cast<set_mesh_static_fn>(&SetMeshStatic)),
                reinterpret_cast<void *>(static_cast<get_mesh_color_fn>(&GetMeshColor)),
                reinterpret_cast<void *>(static_cast<set_mesh_color_fn>(&SetMeshColor)),
                reinterpret_cast<void *>(static_cast<get_mesh_color_fn>(&GetMeshEmission)),
                reinterpret_cast<void *>(static_cast<set_mesh_color_fn>(&SetMeshEmission))) == 0)
        {
            setManagedBridgeFailure("RegisterMeshComponentApi");
            return false;
        }

        if (m_impl->registerLogContextApi &&
            m_impl->registerLogContextApi(reinterpret_cast<void *>(&LogMessageWithContext)) == 0)
        {
            setManagedBridgeFailure("RegisterLogContextApi");
            return false;
        }

        if (m_impl->registerSoundApi &&
            m_impl->registerSoundApi(reinterpret_cast<void *>(&PlaySceneSound), reinterpret_cast<void *>(&StopSceneSound)) == 0)
        {
            setManagedBridgeFailure("RegisterSoundApi");
            return false;
        }

        if (m_impl->registerEntityLifetimeApi &&
            m_impl->registerEntityLifetimeApi(reinterpret_cast<void *>(&IsEntityAlive)) == 0)
        {
            setManagedBridgeFailure("RegisterEntityLifetimeApi");
            return false;
        }

        if (m_impl->registerPhysicsQueryApi &&
            m_impl->registerPhysicsQueryApi(reinterpret_cast<void *>(&PhysicsOverlapSphere), reinterpret_cast<void *>(&PhysicsOverlapBox),
                                            reinterpret_cast<void *>(&PhysicsRaycastAll), reinterpret_cast<void *>(&PhysicsSphereCast)) == 0)
        {
            setManagedBridgeFailure("RegisterPhysicsQueryApi");
            return false;
        }

        if (m_impl->registerTimeApi &&
            m_impl->registerTimeApi(reinterpret_cast<void *>(&GetRuntimeClock)) == 0)
        {
            setManagedBridgeFailure("RegisterTimeApi");
            return false;
        }

        if (m_impl->registerPrefabSpawnApi &&
            m_impl->registerPrefabSpawnApi(
                reinterpret_cast<void *>(static_cast<instantiate_prefab_prepared_fn>(&InstantiatePrefabPrepared)),
                reinterpret_cast<void *>(static_cast<start_entity_scripts_fn>(&StartEntityScripts))) == 0)
        {
            setManagedBridgeFailure("RegisterPrefabSpawnApi");
            return false;
        }

        if (m_impl->registerMeshCameraHiddenJointsApi &&
            m_impl->registerMeshCameraHiddenJointsApi(
                reinterpret_cast<void *>(static_cast<get_mesh_camera_hidden_joints_fn>(&GetMeshCameraHiddenJoints)),
                reinterpret_cast<void *>(static_cast<set_mesh_camera_hidden_joints_fn>(&SetMeshCameraHiddenJoints))) == 0)
        {
            setManagedBridgeFailure("RegisterMeshCameraHiddenJointsApi");
            return false;
        }

        if (m_impl->registerMeshGeometryApi &&
            m_impl->registerMeshGeometryApi(
                reinterpret_cast<void *>(static_cast<set_mesh_geometry_fn>(&SetMeshGeometry)),
                reinterpret_cast<void *>(static_cast<clear_mesh_geometry_fn>(&ClearMeshGeometry))) == 0)
        {
            setManagedBridgeFailure("RegisterMeshGeometryApi");
            return false;
        }

        if (m_impl->registerFractureApi && m_impl->registerFractureApi(reinterpret_cast<void *>(&ShatterEntity)) == 0)
        {
            setManagedBridgeFailure("RegisterFractureApi");
            return false;
        }

        if (m_impl->registerTerrainVolumeApi &&
            m_impl->registerTerrainVolumeApi(reinterpret_cast<void *>(&ControlTerrainVolume)) == 0)
        {
            setManagedBridgeFailure("RegisterTerrainVolumeApi");
            return false;
        }

        if (!m_impl->registerAnimationComponentApi ||
            m_impl->registerAnimationComponentApi(
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetAnimationClipCount)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetAnimationClipIndex)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetAnimationClipIndex)),
                reinterpret_cast<void *>(static_cast<get_component_string_by_index_fn>(&GetAnimationClipName)),
                reinterpret_cast<void *>(static_cast<get_component_float_by_index_fn>(&GetAnimationClipDuration)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetAnimationPlaying)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetAnimationPlaying)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetAnimationLooping)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetAnimationLooping)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetAnimationAutoplay)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetAnimationAutoplay)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetAnimationSpeed)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetAnimationSpeed)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetAnimationTime)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetAnimationTime)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&AnimationPlay)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&AnimationPause)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&AnimationStop)),
                reinterpret_cast<void *>(static_cast<set_animation_bool_parameter_fn>(&SetAnimationBoolParameter)),
                reinterpret_cast<void *>(static_cast<set_animation_float_parameter_fn>(&SetAnimationFloatParameter)),
                reinterpret_cast<void *>(static_cast<set_animation_int_parameter_fn>(&SetAnimationIntParameter)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&SetAnimationTriggerParameter)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&ResetAnimationTriggerParameter)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&AnimationPlayState)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetRagdollEnabled)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetRagdollEnabled)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRagdollWeight)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRagdollWeight)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&AddRagdollImpulse)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&ResetRagdoll)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetActiveRagdollPositionStrength)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetActiveRagdollPositionStrength)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetActiveRagdollRotationStrength)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetActiveRagdollRotationStrength)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetActiveRagdollDamping)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetActiveRagdollDamping))) == 0)
        {
            setManagedBridgeFailure("RegisterAnimationComponentApi");
            return false;
        }

        if (!m_impl->registerRigidbodyComponentApi ||
            m_impl->registerRigidbodyComponentApi(
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRigidbodyMass)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRigidbodyMass)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRigidbodyLinearDrag)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRigidbodyLinearDrag)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRigidbodyAngularDrag)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRigidbodyAngularDrag)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRigidbodyFriction)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRigidbodyFriction)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetRigidbodyUseGravity)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetRigidbodyUseGravity)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetRigidbodyKinematic)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetRigidbodyKinematic)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetRigidbodyFreezeRotation)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetRigidbodyFreezeRotation)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetRigidbodyCenterOfMass)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetRigidbodyCenterOfMass)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetRigidbodyVelocity)),
                reinterpret_cast<void *>(&GetRigidbodyVelocityAtPoint),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetRigidbodyVelocity)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetRigidbodyAngularVelocity)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetRigidbodyAngularVelocity)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&AddRigidbodyForce)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&AddRigidbodyImpulse)),
                reinterpret_cast<void *>(static_cast<rigidbody_force_at_position_fn>(&AddRigidbodyForceAtPosition)),
                reinterpret_cast<void *>(static_cast<rigidbody_force_at_position_fn>(&AddRigidbodyImpulseAtPosition))) == 0)
        {
            setManagedBridgeFailure("RegisterRigidbodyComponentApi");
            return false;
        }

        if (!m_impl->registerColliderComponentApi ||
            m_impl->registerColliderComponentApi(
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetColliderShape)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetColliderShape)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetColliderCenter)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetColliderCenter)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetColliderSize)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetColliderSize)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetColliderRadius)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetColliderRadius)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetColliderHeight)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetColliderHeight)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetColliderTrigger)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetColliderTrigger)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetColliderBlocksAudio)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetColliderBlocksAudio))) == 0)
        {
            setManagedBridgeFailure("RegisterColliderComponentApi");
            return false;
        }

        if (!m_impl->registerParticleSystemComponentApi ||
            m_impl->registerParticleSystemComponentApi(
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetParticleSystemPlaying)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetParticleSystemParticleCount)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&ParticleSystemPlay)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&ParticleSystemPause)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&ParticleSystemStop)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&ParticleSystemClear)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&ParticleSystemEmit)),
                reinterpret_cast<void *>(static_cast<particle_emit_at_fn>(&ParticleSystemEmitAt)),
                reinterpret_cast<void *>(static_cast<get_component_string_fn>(&GetParticleSystemAssetReference)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&SetParticleSystemAssetReference)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetParticleSystemLooping)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetParticleSystemLooping)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetParticleSystemPlayOnAwake)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetParticleSystemPlayOnAwake)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetParticleSystemDuration)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetParticleSystemDuration)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetParticleSystemStartLifetime)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetParticleSystemStartLifetime)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetParticleSystemStartSpeed)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetParticleSystemStartSpeed)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetParticleSystemStartSize)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetParticleSystemStartSize)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetParticleSystemGravityModifier)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetParticleSystemGravityModifier)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetParticleSystemEmissionRate)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetParticleSystemEmissionRate)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetParticleSystemStartColor)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetParticleSystemStartColor)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetParticleSystemShapeSize)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetParticleSystemShapeSize)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetParticleSystemSimulationSpace)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetParticleSystemSimulationSpace)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetParticleSystemShape)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetParticleSystemShape)),
                reinterpret_cast<void *>(static_cast<particle_emit_at_velocity_fn>(&ParticleSystemEmitAtVelocity))) == 0)
        {
            setManagedBridgeFailure("RegisterParticleSystemComponentApi");
            return false;
        }

        if (!m_impl->registerSoundEmitterComponentApi ||
            m_impl->registerSoundEmitterComponentApi(
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetSoundEmitterPlaying)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&SoundEmitterPlay)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&SoundEmitterPlayOneShot)),
                reinterpret_cast<void *>(static_cast<component_action_with_two_floats_fn>(&SoundEmitterPlayOneShotScaled)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&SoundEmitterPause)),
                reinterpret_cast<void *>(static_cast<component_action_fn>(&SoundEmitterStop)),
                reinterpret_cast<void *>(static_cast<get_component_string_fn>(&GetSoundEmitterClipReference)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&SetSoundEmitterClipReference)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetSoundEmitterLooping)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetSoundEmitterLooping)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetSoundEmitterSpatialized)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetSoundEmitterSpatialized)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetSoundEmitterPlayOnAwake)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetSoundEmitterPlayOnAwake)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetSoundEmitterVolume)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetSoundEmitterVolume)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetSoundEmitterPitch)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetSoundEmitterPitch))) == 0)
        {
            setManagedBridgeFailure("RegisterSoundEmitterComponentApi");
            return false;
        }

        if (!m_impl->registerRuntimeUIApi ||
            m_impl->registerRuntimeUIApi(
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetCanvasScaleFactor)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetCanvasScaleFactor)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetCanvasSortingOrder)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetCanvasSortingOrder)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetRectAnchoredPosition)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetRectAnchoredPosition)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetRectSizeDelta)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetRectSizeDelta)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetRectAnchorPreset)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetRectAnchorPreset)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetUIImageColor)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetUIImageColor)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetUIImageAlpha)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetUIImageAlpha)),
                reinterpret_cast<void *>(static_cast<get_component_string_fn>(&GetUIImageTexture)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&SetUIImageTexture)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetUIImagePreserveAspect)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetUIImagePreserveAspect)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetUIImageFillAmount)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetUIImageFillAmount)),
                reinterpret_cast<void *>(static_cast<get_component_string_fn>(&GetUIText)),
                reinterpret_cast<void *>(static_cast<set_component_string_fn>(&SetUIText)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetUITextColor)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetUITextColor)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetUITextFontSize)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetUITextFontSize)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetUIButtonInteractable)),
                reinterpret_cast<void *>(static_cast<set_component_bool_fn>(&SetUIButtonInteractable)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetUIButtonHovered)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetUIButtonPressed)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetUIButtonReleased)),
                reinterpret_cast<void *>(static_cast<get_component_bool_fn>(&GetUIButtonClicked))) == 0)
        {
            setManagedBridgeFailure("RegisterRuntimeUIApi");
            return false;
        }

        if (!m_impl->registerAdvancedUIApi ||
            m_impl->registerAdvancedUIApi(
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetCanvasScaleMode)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetCanvasScaleMode)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetCanvasReferenceResolution)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetCanvasReferenceResolution)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRectRotation)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRectRotation)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetRectOpacity)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetRectOpacity)),
                reinterpret_cast<void *>(static_cast<get_component_vector3_fn>(&GetRectLocalScale)),
                reinterpret_cast<void *>(static_cast<set_component_vector3_fn>(&SetRectLocalScale)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetRectLayoutMode)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetRectLayoutMode)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetUIImageType)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetUIImageType)),
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetUIImageThickness)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetUIImageThickness)),
                reinterpret_cast<void *>(static_cast<get_component_int_fn>(&GetUITextAlignment)),
                reinterpret_cast<void *>(static_cast<set_component_int_fn>(&SetUITextAlignment)),
                reinterpret_cast<void *>(&GetUIUpdateSequence)) == 0)
        {
            setManagedBridgeFailure("RegisterAdvancedUIApi");
            return false;
        }

        if (!m_impl->registerUISettingsApi || m_impl->registerUISettingsApi(
                reinterpret_cast<void *>(&GetInterfaceScale), reinterpret_cast<void *>(&SetInterfaceScale)) == 0)
        {
            setManagedBridgeFailure("RegisterUISettingsApi");
            return false;
        }

        if (!m_impl->registerRmlNavigationApi || m_impl->registerRmlNavigationApi(reinterpret_cast<void *>(&RmlScrollIntoView)) == 0)
        {
            setManagedBridgeFailure("RegisterRmlNavigationApi");
            return false;
        }

        if (!m_impl->registerRmlUiApi ||
            m_impl->registerRmlUiApi(
                reinterpret_cast<void *>(&RmlShowDocument),
                reinterpret_cast<void *>(&RmlReloadDocument),
                reinterpret_cast<void *>(&RmlSetText),
                reinterpret_cast<void *>(&RmlGetText),
                reinterpret_cast<void *>(&RmlSetAttribute),
                reinterpret_cast<void *>(&RmlGetAttribute),
                reinterpret_cast<void *>(&RmlSetClass),
                reinterpret_cast<void *>(&RmlSetStyle),
                reinterpret_cast<void *>(&RmlSubscribeEvent),
                reinterpret_cast<void *>(&RmlConsumeEvent),
                reinterpret_cast<void *>(&GetSceneTimeScale),
                reinterpret_cast<void *>(&SetSceneTimeScale),
                reinterpret_cast<void *>(&GetRmlWidgetSource),
                reinterpret_cast<void *>(&SetRmlWidgetSource),
                reinterpret_cast<void *>(&GetRmlWidgetVisible),
                reinterpret_cast<void *>(&SetRmlWidgetVisible)) == 0)
        {
            setManagedBridgeFailure("RegisterRmlUiApi");
            return false;
        }

        if (!m_impl->registerInputApi ||
            m_impl->registerInputApi(
                reinterpret_cast<void *>(static_cast<get_input_key_fn>(&GetKeyDown)),
                reinterpret_cast<void *>(static_cast<get_input_key_fn>(&GetKeyPressed)),
                reinterpret_cast<void *>(static_cast<get_input_key_fn>(&GetKeyReleased)),
                reinterpret_cast<void *>(static_cast<get_input_mouse_button_fn>(&GetMouseButtonDown)),
                reinterpret_cast<void *>(static_cast<get_input_mouse_button_fn>(&GetMouseButtonPressed)),
                reinterpret_cast<void *>(static_cast<get_input_mouse_button_fn>(&GetMouseButtonReleased)),
                reinterpret_cast<void *>(static_cast<get_input_mouse_vector2_fn>(&GetMousePosition)),
                reinterpret_cast<void *>(static_cast<get_input_mouse_vector2_fn>(&GetMouseDelta)),
                reinterpret_cast<void *>(static_cast<get_input_mouse_vector2_fn>(&GetMouseScrollDelta)),
                reinterpret_cast<void *>(static_cast<get_input_quit_requested_fn>(&GetQuitRequested)),
                reinterpret_cast<void *>(static_cast<get_input_cursor_locked_fn>(&GetCursorLocked)),
                reinterpret_cast<void *>(static_cast<set_input_cursor_locked_fn>(&SetCursorLocked)),
                reinterpret_cast<void *>(static_cast<get_input_key_fn>(&GetGamepadConnected)),
                reinterpret_cast<void *>(static_cast<get_input_key_fn>(&GetGamepadButtonDown)),
                reinterpret_cast<void *>(static_cast<get_input_key_fn>(&GetGamepadButtonPressed)),
                reinterpret_cast<void *>(static_cast<float (*)(int32_t)>(&GetGamepadAxis))) == 0)
        {
            setManagedBridgeFailure("RegisterInputApi");
            return false;
        }

        if (!m_impl->registerGamepadVibrationApi ||
            m_impl->registerGamepadVibrationApi(reinterpret_cast<void *>(&SetGamepadVibration)) == 0)
        {
            setManagedBridgeFailure("RegisterGamepadVibrationApi");
            return false;
        }
        if (!m_impl->registerInputHistoryApi ||
            m_impl->registerInputHistoryApi(reinterpret_cast<void *>(static_cast<float (*)(int32_t)>(&GetPreviousGamepadAxis)),
                reinterpret_cast<void *>(&GetActiveInputDevice), reinterpret_cast<void *>(&GetActiveGamepad)) == 0)
        {
            setManagedBridgeFailure("RegisterInputHistoryApi");
            return false;
        }

        if (!m_impl->registerPhysicsApi ||
            m_impl->registerPhysicsApi(
                reinterpret_cast<void *>(static_cast<physics_raycast_fn>(&PhysicsRaycast)),
                reinterpret_cast<void *>(static_cast<physics_raycast_tagged_fn>(&PhysicsRaycastTagged)),
                reinterpret_cast<void *>(static_cast<physics_move_kinematic_fn>(&PhysicsMoveKinematic)),
                reinterpret_cast<void *>(static_cast<spawn_decal_fn>(&SpawnDecal))) == 0)
        {
            setManagedBridgeFailure("RegisterPhysicsApi");
            return false;
        }

        if (!m_impl->registerAnimationBlendApi || m_impl->registerAnimationBlendApi(
                reinterpret_cast<void *>(&AnimationCrossFadeState), reinterpret_cast<void *>(&SeekBlendedAnimation)) == 0)
        {
            setManagedBridgeFailure("RegisterAnimationBlendApi");
            return false;
        }

        if (!m_impl->registerAnimationPoseRateApi || m_impl->registerAnimationPoseRateApi(
                reinterpret_cast<void *>(static_cast<get_component_float_fn>(&GetAnimationPoseUpdateRate)),
                reinterpret_cast<void *>(static_cast<set_component_float_fn>(&SetAnimationPoseUpdateRate))) == 0)
        {
            setManagedBridgeFailure("RegisterAnimationPoseRateApi");
            return false;
        }

        if (!m_impl->registerCapsuleQueryApi || m_impl->registerCapsuleQueryApi(
                reinterpret_cast<void *>(&PhysicsQueryCapsule)) == 0)
        {
            setManagedBridgeFailure("RegisterCapsuleQueryApi");
            return false;
        }

        if (!m_impl->registerNavigationApi ||
            m_impl->registerNavigationApi(
                reinterpret_cast<void *>(static_cast<navigation_project_point_fn>(&NavigationProjectPoint)),
                reinterpret_cast<void *>(static_cast<navigation_find_path_fn>(&NavigationFindPath)),
                reinterpret_cast<void *>(static_cast<navigation_control_fn>(&NavigationControl))) == 0)
        {
            setManagedBridgeFailure("RegisterNavigationApi");
            return false;
        }

        if (!m_impl->registerDebugApi ||
            m_impl->registerDebugApi(
                reinterpret_cast<void *>(static_cast<script_log_fn>(&LogScriptMessage))) == 0)
        {
            setManagedBridgeFailure("RegisterDebugApi");
            return false;
        }

        if (!m_impl->registerSurfaceResponseApi || m_impl->registerSurfaceResponseApi(reinterpret_cast<void *>(&ResolveSurfaceResponse)) == 0)
        {
            setManagedBridgeFailure("RegisterSurfaceResponseApi");
            return false;
        }
        if (!m_impl->registerTerrainApi || m_impl->registerTerrainApi(reinterpret_cast<void *>(&ControlTerrain)) == 0)
        {
            setManagedBridgeFailure("RegisterTerrainApi");
            return false;
        }
        if (!m_impl->registerFoliageApi || m_impl->registerFoliageApi(reinterpret_cast<void *>(&ControlFoliage)) == 0)
        {
            setManagedBridgeFailure("RegisterFoliageApi");
            return false;
        }
        if (!m_impl->registerUpscalerApi || m_impl->registerUpscalerApi(reinterpret_cast<void *>(&ControlUpscaler)) == 0)
        {
            setManagedBridgeFailure("RegisterUpscalerApi");
            return false;
        }
        if (!m_impl->registerComponentPropertyApi ||
            m_impl->registerComponentPropertyApi(reinterpret_cast<void *>(&ControlComponents)) == 0)
        {
            setManagedBridgeFailure("RegisterComponentPropertyApi");
            return false;
        }
        if (!m_impl->registerSceneStreamingApi || m_impl->registerSceneStreamingApi(reinterpret_cast<void *>(&ControlSceneStreaming)) == 0)
        {
            setManagedBridgeFailure("RegisterSceneStreamingApi");
            return false;
        }
        if (!m_impl->registerLoadingScreenApi ||
            m_impl->registerLoadingScreenApi(reinterpret_cast<void *>(&ControlLoadingScreens)) == 0)
        {
            setManagedBridgeFailure("RegisterLoadingScreenApi");
            return false;
        }
        if (!m_impl->registerCameraRigApi || m_impl->registerCameraRigApi(reinterpret_cast<void *>(&ControlCameraRig)) == 0)
        {
            setManagedBridgeFailure("RegisterCameraRigApi");
            return false;
        }
        if (!m_impl->registerDebugDrawApi || m_impl->registerDebugDrawApi(
                reinterpret_cast<void *>(&SubmitDebugDraw), reinterpret_cast<void *>(&ClearDebugDraw)) == 0)
        {
            setManagedBridgeFailure("RegisterDebugDrawApi");
            return false;
        }
        if (!m_impl->registerSkeletalApi || m_impl->registerSkeletalApi(reinterpret_cast<void *>(&ControlSkeleton)) == 0)
        {
            setManagedBridgeFailure("RegisterSkeletalApi");
            return false;
        }
        render::DebugDraw::Get().Clear();

        const std::string assemblyPathUtf8 = shadowAssemblyPath.string();
        const std::string sourceAssemblyPathUtf8 = std::filesystem::absolute(assemblyPath).string();
        if (fromMemory)
        {
            const auto name = assemblyPath.stem().string();
            if (m_impl->loadRegisteredScriptAssembly(name.c_str(), sourceAssemblyPathUtf8.c_str()) == 0)
            {
                setManagedBridgeFailure("LoadRegisteredScriptAssembly");
                return false;
            }
        }
        else if (!m_impl->loadScriptAssembly ||
            m_impl->loadScriptAssembly(
                assemblyPathUtf8.c_str(),
                sourceAssemblyPathUtf8.c_str()) == 0)
        {
            setManagedBridgeFailure("LoadScriptAssembly");
            return false;
        }

        m_impl->loadedAssemblyPath = assemblyPath;
        m_impl->scriptClasses = ParseMetadata(TakeManagedString(*m_impl, m_impl->getScriptMetadata));
        m_impl->loaded = true;
        return true;
#else
        (void)assemblyPath;
        return false;
#endif
    }

    bool HostFxrScriptRuntime::IsLoaded() const
    {
        return m_impl->loaded;
    }

    std::vector<ScriptClassDefinition> HostFxrScriptRuntime::GetScriptClasses() const
    {
        return m_impl->scriptClasses;
    }

    std::string HostFxrScriptRuntime::GetLastError() const
    {
        return m_impl->lastError;
    }

    std::unique_ptr<ScriptInstance> HostFxrScriptRuntime::CreateInstance(const ScriptClassDefinition &scriptClass) const
    {
#if defined(_WIN32) || defined(__linux__)
        if (!m_impl->loaded || !m_impl->createScriptInstance)
        {
            return nullptr;
        }

        const int64_t instanceHandle = m_impl->createScriptInstance(scriptClass.GetFullName().c_str(), 0);
        if (instanceHandle == 0)
        {
            return nullptr;
        }

        return std::make_unique<ManagedScriptInstance>(m_impl, instanceHandle, scriptClass);
#else
        (void)scriptClass;
        return nullptr;
#endif
    }
}
