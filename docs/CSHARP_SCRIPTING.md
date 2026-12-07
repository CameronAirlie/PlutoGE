# PlutoGE C# Scripting Specification

This document is the source-of-truth guide for humans and AI agents writing C# gameplay scripts for PlutoGE. It describes the public managed API implemented in `engine/scripting/managed/PlutoGE.ScriptCore`.

For editor setup, complete gameplay examples, and system-by-system workflows,
start with the [game developer manual](README.md). This page is a reference
summary; the public managed source defines the exact API for your checkout.

## Quick start

Project scripts use .NET 8 and normally live in the project's `Assets/Scripts` directory. The editor creates and maintains the project `.csproj` and a per-machine `<Project>.sln` (open the project folder in Visual Studio, Rider or VS Code for IntelliSense; see [Editor workflows](EDITOR_WORKFLOWS.md#projects-in-version-control)), builds the assembly into `Assets/Managed`, and reloads it after a successful build.

```csharp
using System.Numerics;
using PlutoGE.ScriptCore;

public sealed class MovingPlatform : ScriptBehaviour
{
    [SerializedField] private float speed = 2.0f;
    [SerializedField] private Vector3 direction = Vector3.UnitX;
    [SerializedField] private GameObject? target;

    public override void OnCreate()
    {
        Debug.Log($"Created on {GameObject.Name}");
    }

    public override void OnUpdate(float deltaTime)
    {
        GameObject.Position += direction * speed * deltaTime;

        if (target is not null && Input.IsKeyPressed(KeyCode.Space))
            target.Active = !target.Active;
    }
}
```

Rules:

- Import `PlutoGE.ScriptCore`; import `System.Numerics` for `Vector2`, `Vector3`, and `Quaternion`.
- An attachable script must be a non-abstract class derived from `ScriptBehaviour`.
- The type must be constructible without arguments. A public or non-public parameterless constructor is accepted.
- Use `[SerializedField]` for every field or property that must appear in the editor and persist in scenes/prefabs.
- Use `deltaTime` for frame-rate-independent movement.
- Treat engine references as nullable and check the result of `Find`, `GetComponent`, raycasts, prefab instantiation, and serialized object references.
- Do not call the internal `Native.ScriptBridge` API. Use the public wrappers documented here.

## Lifecycle

Override only the callbacks needed by the script:

```csharp
public override void OnCreate() {}
public override void OnUpdate(float deltaTime) {}
public override void OnFixedUpdate(float fixedDeltaTime) {}
public override void OnLateUpdate(float deltaTime) {}
public override void OnDestroy() {}
public override void OnEnable() {}
public override void OnDisable() {}
public override void OnCollisionEnter(GameObject other) {}
public override void OnCollisionExit(GameObject other) {}
```

- Serialized values are applied before `OnCreate`.
- `Enabled` switches a script off without removing it. A disabled script receives no update, collision or
  animation-event callbacks, but its timers keep running. `OnEnable` runs after `OnCreate` (when the script
  starts enabled) and whenever `Enabled` becomes true. `OnDisable` runs whenever it becomes false, and before
  `OnDestroy` if the script is still enabled. Use it, for example, to stop a dead enemy's AI.
- Scripts start in two phases. When Play starts, and when a prefab is spawned, every script instance is created
  and its serialized fields applied first, and only then does each `OnCreate` run. `OnCreate` can therefore
  safely look up other scripts with `GetComponent<OtherScript>()`, whatever order the entities are in.
- `OnCreate` runs when Play/runtime starts and the attached script instance is started.
- `OnUpdate` runs once per runtime frame.
- `OnLateUpdate` runs after normal script updates, physics presentation, and built-in camera rigs. Camera-relative aiming and reticles can use the final rig pose here.
- `OnDestroy` runs once after a started script is stopped, including when Play
  mode ends or its script component is destroyed. Use it to unsubscribe events
  and dispose resources created by the script.
- Collision callbacks receive the other entity as a `GameObject`.
- `OnFixedUpdate` runs before each fixed physics step, currently at 60 Hz with at
  most eight substeps per render frame. A frame may contain zero or multiple fixed
  callbacks. Capture button edges in `OnUpdate` and consume queued physics actions
  once in `OnFixedUpdate`; see the [impulse example](guide/gameplay.md#example-apply-one-impulse-per-press).
- Trigger colliders call `OnTriggerEnter` and `OnTriggerExit`; see [Collisions and triggers](#collisions-and-triggers).
- The engine skips `OnUpdate`, `OnFixedUpdate` and `OnLateUpdate` for classes
  that do not override them, so leaving an empty callback out costs nothing per
  frame. Override only the callbacks a script needs.
- Scripts run only as instances attached through an entity's `ScriptComponent`.

### Exceptions

An exception thrown from any callback is caught, so one broken script does not stop the game. It is reported
as an error naming the class, callback and entity, with the full stack trace:

```text
PlayerInput.OnUpdate on 'Player' (entity 4) threw: System.NullReferenceException: Object reference not set...
```

- In the editor the report appears in the **Console**. Select it to see the stack trace; double-click opens
  the first frame in your project's code in the configured script editor (**Preferences > External Tools**).
  **Select Entity** in its details selects the entity.
- Turn on **Error Pause** in the Console toolbar to pause Play when a script throws.
- A script whose `OnCreate` throws is left half-initialised, so it receives no further update, fixed update,
  late update, collision or animation-event callbacks. `OnDestroy` still runs so it can undo what it registered.
- A script that throws every frame keeps running. Its error is reported on the 1st, 10th, 100th, ... occurrence,
  and the Console shows the total count.
- Standalone players and dedicated servers print the same report to the error log.

## Play sessions and static state

The script assembly stays loaded between play sessions in the editor, so `static` fields keep last session's
values. Use these to start each session clean:

```csharp
public static class EnemyRegistry
{
    [ResetOnPlay] public static readonly List<Enemy> Active = [];   // cleared when Play starts
    [ResetOnPlay] public static int KillCount;                      // back to 0

    static EnemyRegistry() => Application.PlayStarted += () => Difficulty = 1.0f; // non-default starting values
    public static float Difficulty;
}
```

- `[ResetOnPlay]` clears collections in place, so readonly registries work, and returns other fields and
  settable properties to their type's default.
- `Application.PlayStarted` runs before any script's `OnCreate`; `Application.PlayStopped` runs after every
  `OnDestroy`. A handler that throws is logged and does not stop the others.
- `Application.IsPlaying` reports whether a session is running.
- The engine also resets its own session state: `GamePause.IsPaused` is cleared and every timer is cancelled
  when Play starts and stops.

### Launch arguments

The runtime passes each `--arg=<name>=<value>` on its command line to scripts, for choosing a start point, a test or a
demo mode without a separate scene:

```csharp
if (Application.TryGetLaunchArgument("start", out var start))
    spawn = GameObject.FindChild(start) ?? spawn;
```

`Application.LaunchArguments` holds them all (later ones win). In the editor there are none, so give the script an
inspector field for the same choice. The runtime's other launch switches: `--scene=<scene reference>` starts in another
scene than the project's startup scene, and `--record-audio=<file.wav>` writes the final audio mix to a WAV file as it
plays. All three work with a plain run (`PlutoGERuntime <project> ...`) and with `--benchmark-project`, which also
prints the frame time and the most expensive GPU passes when it finishes.

## Time and timers

`Time` reports game time since Play started:

| Member | Meaning |
|---|---|
| `Time.DeltaTime` | Seconds since the previous frame, scaled by `TimeScale` (what `OnUpdate` receives) |
| `Time.UnscaledDeltaTime` | Real seconds since the previous frame, also while `TimeScale` is 0 |
| `Time.FixedDeltaTime` | Seconds per physics step (what `OnFixedUpdate` receives) |
| `Time.TimeSinceStart`, `Time.UnscaledTimeSinceStart` | Scaled and real seconds since Play started |
| `Time.FrameCount` | Frames since Play started |
| `Time.TimeScale` | Game speed (same as `GamePause.TimeScale`): 1 normal, 0 stopped |

Use unscaled time for anything that must keep moving while the game is paused with `TimeScale = 0`, such as
pause-menu animation. A `Stopwatch` is no longer needed for that.

Timers run code later without hand-written countdowns:

```csharp
public override void OnCreate()
{
    After(3.0f, () => door.Open());              // once, in 3 s of game time
    var beacon = Every(0.5f, ToggleBeaconLight); // every 0.5 s
    After(10.0f, beacon.Cancel);
    After(1.0f, ShowHint, unscaled: true);       // keeps running while paused
}
```

- `After` and `Every` inside a `ScriptBehaviour` are owned by that script and stop when it is destroyed. Outside
  a script, use `Timers.After(seconds, action, owner, unscaled)` and `Timers.Every(...)`;
  `Timers.CancelAll(owner)` stops all of a script's timers.
- Timers fire once per frame before scripts update, in the order they became due. A repeating timer fires at
  most once per frame, so a long frame does not replay missed ticks.
- Every timer stops when Play stops or the scene is replaced.
- A timer that throws is logged and cancelled.

## Multiplayer networking

Dedicated-server scripts can implement `IServerCommandHandler.HandleServerCommand(string)`
to receive local console commands on the simulation thread. Return `false` for
unknown commands and `true` after handling a command (including invalid arguments).
Use `Debug.Log` for responses. The server dispatches to the first started script
that handles the command; `help` is also forwarded so games can list their commands.
Built-in `status` and shutdown commands stay with the native host. This is a local
administration API, not a network RPC. Rebuild ScriptCore and native hosts together
when updating the bridge, and include both in exported server packages.

Import `PlutoGE.ScriptCore.Networking` to use the built-in reliable networking
module. It provides one server accepting multiple clients and a client that
connects to one server. Messages are length-framed TCP packets with a `ushort`
channel and a byte payload. A payload is limited to 1 MiB by default.

Network I/O runs in the background, but all public events are queued. Call
`Poll()` from `OnUpdate` to invoke events safely on the gameplay thread:

```csharp
using PlutoGE.ScriptCore.Networking;

private readonly NetworkServer server = new();

public override void OnCreate()
{
    server.ClientConnected += peerId => Debug.Log($"Peer {peerId} joined");
    server.ClientDisconnected += peerId => Debug.Log($"Peer {peerId} left");
    server.MessageReceived += message =>
    {
        Debug.Log(message.GetString());
        server.Broadcast(message.Channel, message.Payload.Span,
            exceptPeerId: message.PeerId);
    };
    server.Error += exception => Debug.LogError(exception.Message);
    server.Start(7777);
}

public override void OnUpdate(float deltaTime) => server.Poll();
```

Client:

```csharp
private readonly NetworkClient client = new();

public override void OnCreate()
{
    client.Connected += () => client.SendString(1, "hello");
    client.MessageReceived += message => Debug.Log(message.GetString());
    client.Error += exception => Debug.LogError(exception.Message);
    _ = client.ConnectAsync("127.0.0.1", 7777);
}

public override void OnUpdate(float deltaTime) => client.Poll();
```

The channel is an application-defined message type. Reserve constants so both
sides agree, for example `const ushort PlayerMove = 10`. For structured data,
use `SendJson`, `BroadcastJson`, and `message.GetJson<T>()`. Use raw `Send` for
compact binary snapshots.

Key API:

```csharp
server.Start(ushort port, int backlog = 128, string bindAddress = "0.0.0.0");
server.Send(int peerId, ushort channel, ReadOnlySpan<byte> payload);
server.Broadcast(ushort channel, ReadOnlySpan<byte> payload, int exceptPeerId = 0);
await server.StopAsync();

await client.ConnectAsync(string host, ushort port);
client.Send(ushort channel, ReadOnlySpan<byte> payload);
await client.DisconnectAsync();
```

`NetworkServer` and `NetworkClient` implement both `IDisposable` and
`IAsyncDisposable`. Stop or dispose them when leaving a multiplayer session.
TCP is ordered and reliable, which suits connection state, chat, and initial
gameplay replication. High-rate transform snapshots may later use a separate
unreliable transport without changing channel payload formats.

Entity replication is also implemented in this namespace. Use
`EntityReplicationAuthority`/`EntityReplicationReplica` for bounded full
snapshots and interpolation, `ReplicationServerSession`/`ReplicationClientSession`
for session negotiation and late join, and `ReplicatedScene` for prefab bindings.
See [Entity replication](ENTITY_REPLICATION.md) for limits, ownership, lifecycle
and cooperative examples. Prediction, UDP transport and authentication are not
provided by these classes.

`ScriptBehaviour` provides:

- `public uint EntityId { get; }` — native entity ID.
- `public GameObject GameObject` — the entity owning this script.
- `protected Vector3 Rotation` — shorthand for the owner's local Euler rotation. Prefer `GameObject` for the full transform API.

## Serialized fields

Supported `[SerializedField]` member types:

| Category | Types |
|---|---|
| Scalars | `bool`, `int`, `float`, `double`, `string`, any `enum` |
| Vectors | `Vector2`, `Vector3`, `Vector4`, `Quaternion`, `Color` |
| Entity | `uint`, `GameObject` |
| Components | `MeshComponent`, `CameraComponent`, `LightComponent`, `RigidbodyComponent`, `ColliderComponent`, `AnimationComponent`, `CanvasComponent`, `RectTransformComponent`, `UIImageComponent`, `UITextComponent`, `UIButtonComponent`, `ParticleSystemComponent`, `SoundEmitterComponent` |
| Assets | `Prefab`, `InputActionMap`, `Material`, `Shader`, `Texture`, `Mesh`, `Model`, `AudioClip`, `SceneAsset`, `Animation`, `AnimationClip`, `AnimationGraph`, `ParticleSystem`, `PostProcessPreset`, `RmlDocumentAsset`, `SurfaceResponseAsset`, `LoadingScreen`, any concrete class derived from `ScriptableObject` |
| Asset references | `string` with `[AssetReference(AssetType.X)]`, for any project asset type |
| Arrays | `T[]` or `List<T>` of any scalar, vector, enum or asset type above (not entity or component references) |

Examples:

```csharp
[SerializedField] private float speed = 5.0f;
[SerializedField] private GameObject? target;
[SerializedField] private RigidbodyComponent? body;
[SerializedField] private Prefab? projectile;
[SerializedField] private WeaponSettings? settings;
[SerializedField] private InputActionMap? controls;
[SerializedField] private Material? highlight;
[SerializedField] private Shader? dissolve;
[SerializedField, AssetReference(AssetType.Audio)] private string hitSound = "";
[SerializedField, AssetReference(AssetType.Scene)] private string nextLevel = "";
[SerializedField] private Prefab?[] enemyVariants = [];
[SerializedField] private List<WeaponSettings?> loadouts = [];
[SerializedField, AssetReference(AssetType.Audio)] private string[] footsteps = [];

[SerializedField] private DamageType damageType = DamageType.Fire;
[SerializedField] private Color tint = Color.White;
[SerializedField] private Quaternion spawnFacing = Quaternion.Identity;
[SerializedField] private int[] waveSizes = [3, 5, 8];
[SerializedField] private List<string> barks = ["Over here!", "Found you."];

[SerializedField]
private string DisplayName { get; set; } = "Player";
```

### Inspector attributes

```csharp
[SerializedField, Header("Movement")]
[Tooltip("Metres per second while walking.")]
[Range(0, 10)] public float Speed = 4;

[SerializedField, FormerlySerializedAs("speed")] public float WalkSpeed = 4;
```

- `[Header("Title")]` starts a titled group above the field.
- `[Tooltip("text")]` shows text when the pointer rests on the field.
- `[Range(min, max)]` turns `int`, `float` and `double` fields into sliders.
- `[FormerlySerializedAs("oldName")]` keeps values saved under an earlier name when you rename a field. Scenes,
  prefabs and scriptable assets load the old value; the next save writes the new name. Repeat the attribute
  for several old names.

The Inspector shows field names as readable labels (`walkSpeed` and `m_walkSpeed` both show as "Walk Speed").
Enums are saved by member name, so you can reorder or insert members without breaking saved data. A saved
name the enum no longer has is shown as "(missing)" until you choose a member. `Color` is a linear RGBA value
from 0 to 1; it converts implicitly to and from `Vector4`, and `Color.TryParseHex("#ff8800", out var c)` reads
design-tool hex. `Quaternion` fields are edited as Euler angles in degrees.

Every asset field shows a dropdown of matching project assets in the Inspector (and in the ScriptableObject
editor), accepts drag-and-drop from the Content Browser, and is kept as a cook dependency, so the asset
ships with builds and survives renames. `[MaterialAsset]` and `[InputMappingAsset]` remain as shorthands for
`[AssetReference(AssetType.Material)]` and `[AssetReference(AssetType.InputMapping)]`.

Typed asset handles (`Material`, `Shader`, `Texture`...) derive from `Asset`. They expose `AssetReference`
and convert implicitly to it, so they can be passed to any API that takes a reference string, such as
`Decals.Spawn(hit, highlight, ...)`. `Shader` references shader graph assets.

To add a typed asset of your own, game code included, derive a sealed class and name its asset type:

```csharp
[AssetKind(AssetType.Texture)] public sealed class Decal : Asset;
```

Classes that load their own data (as `InputActionMap` does) are registered in `SerializedAssetTypes` instead,
with their `AssetType`, a load function and a way to read their reference back.

Important serialization behavior:

- The attribute works on instance fields and properties, including private members.
- Static members are ignored.
- A serialized property must have both a getter and setter.
- Members of unsupported types (dictionaries, arrays of entity or component references, and classes that do not derive from `ScriptableObject`) are skipped, and the Console shows a warning naming each one when scripts load.
- Initializers provide editor defaults because PlutoGE creates a default instance during reflection.
- Component references select an entity containing the matching native component.
- `GameObject` and component references may be `null`.
- A `Prefab` stores an asset reference and offers `Instantiate` methods.
- A `ScriptableObject` reference is loaded from its asset and materialized as the declared derived type.
- Arrays appear as reorderable lists (drag the handle to reorder, add and remove elements). Unassigned asset elements are kept as `null` (or `""` for strings), so indices stay stable.
- A scriptable object asset saved before a field existed loads with that field's initializer value; you do not
  need to add the field to the asset file by hand. The ScriptableObject editor shows it and saves it with the
  asset on the next edit.
- Saved numbers use the shortest text that reads back exactly (`17.7`, not `17.700001`).
- An `InputActionMap` is loaded from its `.plutoinput` asset when the script is created; `AssetReference` names its source. A missing or invalid asset logs a warning and leaves the field `null`.

## GameObject and transforms

The owning object is available through the public `GameObject` property, so other scripts can reach it as
`otherScript.GameObject`. Other entities can be found or referenced as `GameObject`.

- **Equality.** Two `GameObject` handles to the same entity are equal (`==`, `Equals`, `GetHashCode`), so
  they work as dictionary and set keys; there is no need to compare `EntityId`.
- **Liveness.** `IsAlive` is false once the entity has been destroyed, including by `Destroy()` earlier in the
  same frame. `IsValid` only checks that the handle is not empty.
- **World rotation.** `WorldRotationQuaternion` gets and sets world rotation without the Euler-angle flips
  near ±90° pitch.
- **Hierarchy lookups.** `GetComponentInParent<T>()`, `GetComponentInChildren<T>()` and
  `GetComponentsInChildren<T>()` search up or down the hierarchy (including this entity unless
  `includeSelf: false`).

Properties:

```csharp
uint EntityId
bool IsValid
string Name
Vector3 Position          // local
Vector3 WorldPosition
Vector3 Rotation          // local Euler angles
Vector3 WorldRotation     // world Euler angles
Quaternion RotationQuaternion
Vector3 Scale             // local
Vector3 Forward
Vector3 Right
bool Active               // get/set
string[] Tags
```

Methods:

```csharp
bool HasTag(string tag)
bool HasComponent<T>() where T : class
T? GetComponent<T>() where T : class
bool TryInvoke(string methodName, params object?[] args)
bool Destroy()

static bool Destroy(GameObject? gameObject)
static GameObject? Find(string name)
static GameObject[] FindByTag(string tag)
static GameObject? FindWithTag(string tag)
static GameObject[] FindGameObjectsWithTag(string tag)
static GameObject[] FindWithComponent<T>(bool includeInactive = false) where T : class
static T[] FindComponents<T>(bool includeInactive = false) where T : class
Matrix4x4 WorldMatrix { get; }
```

`FindWithComponent<T>()` and `FindComponents<T>()` walk the active scene in hierarchy order
for a native component wrapper or a script type. Inactive entities and disabled components are
skipped unless `includeInactive` is true. Each call walks the whole scene, so cache the result
on load or when the scene changes rather than calling it every frame. `WorldMatrix` is the full
world transform, including scale, in System.Numerics layout (`Vector3.Transform(point, matrix)`).
`ColliderComponent.TryGetWorldCorners(Span<Vector3>)` and `TryGetWorldBounds` give a collider's
world-space box; spheres and capsules use their bounding box. Together these let scripts build
runtime overviews, such as a minimap from colliders, without an offline bake.

`GetComponent<T>()` supports every component wrapper listed below. For other class types it searches for another C# script of type `T` attached to the entity.

`TryInvoke` invokes a named method on a script attached to the target entity. Prefer normal typed script references when possible; use this for loose message-style communication. It returns `false` if no compatible target method is found.

PlutoGE's conventional local forward axis is `-Z`; use `GameObject.Forward` instead of hard-coding it when possible.

## Components

All component wrappers inherit `ComponentReference`:

```csharp
uint EntityId
bool IsValid
GameObject GameObject
bool Enabled { get; set; }
```

Components are references to existing native components. The C# API does not currently add or remove native components.

`GameObject.IsValid` and `ComponentReference.IsValid` currently test only for a
nonzero entity ID. They are not scene-existence checks; clear references when
their objects are destroyed and reacquire them after scene replacement.

### RigidbodyComponent

Properties: `Mass`, `LinearDrag`, `AngularDrag`, `Friction`, `UseGravity`, `IsKinematic`, `FreezeRotation`, `Velocity`, and `AngularVelocity`.

`CenterOfMass` sets the local center of mass. `GetVelocityAtPoint(Vector3
worldPosition)` returns velocity at a world-space point, including angular motion.

A kinematic body does not move itself, but contacts see its `Velocity` and
`AngularVelocity`: a kinematic body posed every step and given the velocity it
is moving at (a network replica, a moving platform) pushes the dynamic bodies it
touches as a moving body would. Leave them at zero for a static-like body.

Moving a rigidbody's entity (`WorldPosition`, `WorldRotation`) teleports the body at the next physics step, from
`OnUpdate`, `OnLateUpdate` or between frames alike, and setting `IsKinematic` in the same frame freezes it at the new
pose. Between steps the window draws dynamic bodies slightly extrapolated along their motion; a body moved since the last
step is drawn where it was put instead.

Methods:

```csharp
void AddForce(Vector3 force)
void AddImpulse(Vector3 impulse)
void AddForceAtPosition(Vector3 force, Vector3 worldPosition)
void AddImpulseAtPosition(Vector3 impulse, Vector3 worldPosition)
```

### ColliderComponent

Properties: `Shape`, `Center`, `Size`, `Radius`, `Height`, `IsTrigger`, and `BlocksAudio`.

`ColliderShape` values: `Box` (0), `Sphere` (1), `Capsule` (2), `Terrain` (3), `Mesh` (4), `ConvexHull` (5).

`Terrain` and `Mesh` take their geometry from the entity's TerrainComponent and MeshComponent (or a spline's
generated collision mesh) and only suit static colliders. `ConvexHull` wraps the same mesh geometry in its convex
hull (simplified to at most 64 points, centred on the entity's origin), so it works on dynamic rigidbodies:
fracture debris, rocks and props whose shape a box describes badly. Size, Radius, Height and Center do not apply to
them. While the mesh has no geometry yet the collider has no body. Hosts built before `ConvexHull` clamp it to
`Capsule`; see [Fracture](FRACTURE.md).

### CameraComponent

Properties: `IsMainCamera`, `Fov`.

Methods:

```csharp
bool TryViewportToWorldRay(Vector2 point, out Vector3 origin, out Vector3 direction)
bool TryWorldToViewport(Vector3 world, out Vector3 viewport)
bool TryGetPointerRay(out Vector3 origin, out Vector3 direction)
```

Viewport points are normalized to the game viewport: (0,0) top-left, (1,1) bottom-right. `TryWorldToViewport` is the
inverse of `TryViewportToWorldRay`: `viewport.X`/`Y` say where a world point appears (outside 0..1 when it is off
screen) and `viewport.Z` is its distance in front of the camera. It returns false for points level with or behind the
camera. For HUD markers on a native canvas, place an element by anchor at `(viewport.X, 1 - viewport.Y)`: anchors are
viewport units, so the marker stays on its target at any resolution and interface scale. Project in `OnLateUpdate`,
after the camera has moved for the frame (or the marker trails it by a frame).

### LightComponent

Properties: `Intensity`, `Color`.

### OutlineComponent

Outlines everything its entity renders, and by default everything its children render ([outlines](OUTLINES.md)). It
is reached through the generic property bridge. Properties: `Color` (linear RGBA), `Width` (pixels on a 1080-line
output, 0.5 to 6), `HiddenOpacity` (0 to 1: how much shows through walls) and `IncludeChildren`. Switch it with
`Enabled`; that is cheaper than adding and removing the component. Every outline keeps its own style; outlines with
the same style share a layer, and up to four distinct styles draw in one frame.

```csharp
var outline = pickup.GetComponent<OutlineComponent>() ?? pickup.AddComponent<OutlineComponent>();
if (outline is not null)
{
    outline.Color = new Vector4(1.0f, 0.82f, 0.36f, 0.9f);
    outline.Enabled = true;
}
```

`Enabled` works on every `RegisteredComponent`, including components that do not serialize an `Enabled` property
(the property bridge falls back to the component's own enabled flag).

### WindComponent

The scene's wind ([foliage wind](FOLIAGE_WIND.md)), reached through the generic property bridge. Foliage types with
wind enabled bend with it every frame, shadows included.

Properties: `Direction` (degrees the wind blows toward: 0 is +X, 90 is +Z), `Speed` (m/s, 0 to 40), `Gustiness`
(0 to 1) and `GustSize` (metres between gust fronts). Values are clamped as in the inspector.

```csharp
public sealed class Gale : ScriptBehaviour
{
    private WindComponent? _wind;
    private float _time;

    public override void OnCreate() => _wind = GameObject.Find("Wind")?.GetComponent<WindComponent>();

    public override void OnUpdate(float deltaTime)
    {
        if (_wind is null) return;
        _time += deltaTime;
        // A storm that builds and fades over a minute.
        var storm = 0.5f - 0.5f * System.MathF.Cos(_time * System.MathF.Tau / 60.0f);
        _wind.Speed = 4.0f + 16.0f * storm;
        _wind.Gustiness = 0.3f + 0.6f * storm;
    }
}
```

### VolumetricCloudComponent

A cloud volume, reached through the generic property bridge (`RegisteredComponent`). Cloud shadows and overcast
light follow its settings every frame ([cloud shadows](CLOUD_SHADOWS.md)), so a weather script can drive the sky
directly.

Properties: `Size`, `Coverage`, `Density`, `Extinction`, `ScatteringAlbedo`, `Anisotropy`, `AmbientLight`,
`CloudColor`, `BaseNoiseScale`, `DetailNoiseScale`, `DetailErosion`, `CloudHeight`, `WeatherVariation`, `WindDirection`, `WindSpeed`, `RenderScale`,
`PrimarySteps`, `LightSteps`, `CastShadows`, `ShadowDistance`, `ShadowDensity`. Values are clamped as in the
inspector. `Enabled` is not available for this component.

```csharp
public sealed class Weather : ScriptBehaviour
{
    [SerializedField] public float Storminess; // 0 fair, 1 overcast
    private VolumetricCloudComponent? _clouds;

    public override void OnCreate() => _clouds = GameObject.Find("Clouds")?.GetComponent<VolumetricCloudComponent>();

    public override void OnUpdate(float deltaTime)
    {
        if (_clouds is null) return;
        _clouds.Coverage = 0.35f + 0.65f * Storminess;
        _clouds.Density = 0.4f + 0.4f * Storminess;
        _clouds.WindSpeed = 6.0f + 10.0f * Storminess;
    }
}
```

### WeatherComponent

The scene's weather state ([weather](WEATHER.md)), reached through the generic property bridge. `Wetness` (0 to 1)
darkens porous surfaces and makes surfaces glossier where they face the sky; `Precipitation` (0 to 1) is the rain's
strength for particles, audio and gameplay to read (the renderer does not draw it). Drive both with the clouds and
wind above.

### HeightFogComponent and FogVolumeComponent

The scene's fog ([fog](FOG.md)), reached through the generic property bridge. The height fog's base is its entity's
height: move the entity to raise or lower the fog, and ease `Density` to thicken or clear it. Small changes from frame
to frame keep the fog's temporal smoothing. Other properties: `HeightFalloff`, `MaxOpacity`, `Color`, `Scattering`,
`Anisotropy`, the `AmbientContribution`, `DirectionalContribution` and `LocalLightContribution`, `HorizonHaze` with
`HazeDistance` and `HazeHeight`, the noise and `VolumetricDistance`.

A `FogVolumeComponent` adds fog in a box or ellipsoid (`Blend = FogVolumeBlend.Add`) or scales the fog inside it
(`Multiply`, where a `Density` of 0 clears it). Put a Multiply volume on a torch's entity to clear the murk around
whoever carries it. `LightComponent.VolumetricScattering` (0 to 16) sets how much a light glows in the fog.

### AudioEnvironmentVolumeComponent

A space with its own acoustics (reverb, echo, muffling) for a listener inside it, reached through the generic property
bridge. Properties: `Preset` (`AudioEnvironmentPreset`: Custom, Cave, Forest, City, Field, Room, Hall, Underwater),
`Shape` (Box or Sphere), `Size`, `Radius`, `BlendDistance`, `Priority`, `ReverbWet`, `ReverbDecay`, `ReverbDensity`,
`ReverbDiffusion`, `EchoWet`, `EchoDelay`, `EchoFeedback`, `LowPass`, `Gain`. A script can move a volume with what it
describes (a hut the player built, a tent) or toggle its entity, for example to muffle the world while indoors.

### TwoBoneIK

Analytic two-bone IK for chains a script builds from entities (procedural legs, arms, cranes), the same geometry the
engine's skeletal IK uses. `TwoBoneIK.Solve(root, upperLength, lowerLength, target, pole)` returns a `TwoBoneSolution`
with the `Middle` joint (knee, elbow), the `Tip` and whether the target was `Reached`; out of reach, the chain points at
the target as far as it can. `TwoBoneIK.Between(from, to)` is the shortest-arc rotation that aims a bone whose rest
axis is `from` along `to`. Both are pure functions, safe to call anywhere.

```csharp
var leg = TwoBoneIK.Solve(hip.WorldPosition, 0.45f, 0.42f, footTarget, hip.WorldPosition + forward);
thigh.WorldRotation = TwoBoneIK.Between(-Vector3.UnitY, leg.Middle - hip.WorldPosition);
shin.WorldRotation = TwoBoneIK.Between(-Vector3.UnitY, leg.Tip - leg.Middle);
```

### MeshComponent

Properties: `Static`, `Color`, `Emission`, `CameraHiddenJoints`.

`CameraHiddenJoints` keeps a skinned mesh's listed joints, and every joint below them, out of every camera, while
the mesh still casts its whole shadow and bone reads still see the full pose. A first-person body hides its own head
with `mesh.CameraHiddenJoints = new[] { "Head" };`. Names resolve like bone queries (exact names, then humanoid
aliases). An empty array draws the mesh normally. Hosts built before the API read it as empty and ignore writes;
`MeshComponent.SupportsCameraHiddenJoints` reports which. See [Skeletal IK](SKELETAL_IK.md#hiding-joints-from-cameras).

`Color` and `Emission` tint every material the mesh draws with, including submesh override materials and
material assets. The first write gives the instance its own copies of shared or asset-backed materials, so other
entities using the same material are unaffected. Reading returns the first drawn material's value.

`SetGeometry(positions, indices, normals = default, uvs = default)` replaces the drawn mesh with a script-built
triangle list in the entity's local space, for geometry rebuilt at runtime (vision cones, trails, area markers).
The component keeps its materials. The first call creates a mesh owned by the component; later calls replace its
contents in place (renderers re-upload through the content revision), so rebuilding several times a second is
fine. Normals and uvs are optional; missing normals are smoothed from the triangles and tangents are always
generated. An empty triangle list draws nothing. `ClearGeometry()` restores the mesh the component had before.
The geometry is not saved with the scene. Spans let you pass pooled lists without copying:

```csharp
var mesh = marker.GetComponent<MeshComponent>()!;
mesh.SetGeometry(CollectionsMarshal.AsSpan(positions), CollectionsMarshal.AsSpan(indices),
                 uvs: CollectionsMarshal.AsSpan(uvs));
```

`SetGeometry` returns false for invalid input (an index past the vertices, a partial triangle, non-finite
positions, normal/uv counts that differ from the positions) and on hosts built before the API;
`MeshComponent.SupportsGeometry` reports which. Native: `MeshComponent::SetRuntimeGeometry` and
`render::Mesh::ReplaceGeometry` (tested by `PlutoGEMeshRuntimeGeometryTests`); natively it also takes submeshes,
each index range drawing with its own material slot.

To break a mesh into physics debris, use `Fracture.Shatter` ([Fracture](FRACTURE.md)).

### AnimationComponent

Properties: `ClipCount` (read-only), `ClipIndex`, `Playing`, `Looping`, `Autoplay`, `Speed`, and `Time`.

Ragdoll controls also include `RagdollEnabled`, `RagdollWeight`,
`AddRagdollImpulse(Vector3 impulse)`, and `ResetRagdoll()`. See
[ragdolls](RAGDOLLS.md) for setup and the `ActiveRagdollComponent` wrapper.

Methods:

```csharp
string GetClipName(int clipIndex)
float GetClipDuration(int clipIndex)
void Play()
bool Play(string clipName)
void Pause()
void Stop()
void PlayState(string stateName)
void SetBool(string parameterName, bool value)
void SetFloat(string parameterName, float value)
void SetInteger(string parameterName, int value)
void SetTrigger(string parameterName)
void ResetTrigger(string parameterName)
```

### ParticleSystemComponent

Properties: `Playing` and `ParticleCount` (read-only), plus `ParticleSystemAsset`, `Looping`, `PlayOnAwake`, `Duration`, `StartLifetime`, `StartSpeed`, `StartSize`, `GravityModifier`, `EmissionRateOverTime`, `StartColor`, `ShapeSize`, `SimulationSpace`, and `Shape`.

Methods:

```csharp
void Play()
void Pause()
void Stop(bool clear = true)
void Clear()
void Emit(int count = 1)
void Emit(Vector3 worldPosition, int count = 1)
void EmitAt(Vector3 worldPosition, int count = 1)
void Emit(Vector3 worldPosition, Vector3 velocity, int count = 1)
```

The last adds `velocity` to each particle's own start velocity (its shape's direction times Start Speed): tracer
rounds, sparks thrown off a moving target, flares leaving an aircraft. With Start Speed 0 and a Point shape the
particles move exactly at `velocity`; their Drag (`v *= exp(-Drag * dt)`) and Gravity Modifier then carry them, so a
tracer can follow the same ballistics as a simulated round.

Enums:

- `ParticleSimulationSpace`: `Local`, `World`
- `ParticleShape`: `Point`, `Sphere`, `Box`, `Cone`

### SoundEmitterComponent

Properties: `Playing` (read-only), `Clip`, `Looping`, `Spatialized`, `PlayOnAwake`, `Volume`, and `Pitch`.

Spatialized range: `MinDistance` (full volume within it), `MaxDistance` (silent beyond it) and
`Rolloff` (falloff steepness in between). Set them before `PlayOneShot` to give one shared
emitter different ranges per sound, for example loud and suppressed gunfire.

Methods:

```csharp
void Play()
void PlayOneShot()
void PlayOneShot(float volumeScale, float pitchScale)
void Pause()
void Stop()
```

#### Sounds without an emitter

For impacts, footsteps, pickups and interface clicks, play a clip directly; no emitter entity or pool is
needed:

```csharp
[SerializedField, AssetReference(AssetType.Audio)] private string impactSound = "";

Audio.PlayAt(impactSound, collision.Point, volume: 0.8f, pitch: 0.9f + Random.Shared.NextSingle() * 0.2f);
var click = Audio.Play2D(uiClick);   // not positional
click.Stop();                        // optional
```

- `PlayAt` is positional and uses the same distance attenuation (`minDistance`, `maxDistance`), occlusion and
  voice pool as sound emitters. Occlusion is measured once, when the sound starts.
- `Play2D` plays at full volume wherever the listener is.
- Both return a `SoundHandle`. `IsValid` is false when nothing started: the game is not running, or the
  reference is empty or missing.
- Every sound stops when Play stops.

### TerrainComponent

The ground under a point, and its [material layers](TERRAIN_LAYERS.md) (dust, grass, rock...): use it to pick
footstep sounds or effects by surface, keep AI on roads, or paint tyre tracks and scorch marks during play.
Runtime painting lasts for the play session and is not saved. Positions are world space; layer indices follow
the inspector's order.

Properties: `LayerCount`.

Methods:

```csharp
string GetLayerName(int layer)
int FindLayer(string name)                          // case-insensitive; -1 when missing
bool TryGetSurface(Vector3 worldPosition, out float height, out Vector3 normal)
float[] GetLayerWeights(Vector3 worldPosition)      // per layer, summing to 1; empty off the terrain
int GetDominantLayer(Vector3 worldPosition)         // -1 off the terrain or without layers
bool PaintLayer(Vector3 worldPosition, int layer, float radius, float opacity = 1, float hardness = 0.5f)
```

```csharp
var terrain = ground.GetComponent<TerrainComponent>();
var surface = terrain.GetLayerName(terrain.GetDominantLayer(transform.Position)); // "Gravel" -> gravel footsteps
terrain.PaintLayer(wheelPosition, terrain.FindLayer("Road"), radius: 0.4f, opacity: 0.3f);
```

### TerrainVolumes and TerrainVolumeComponent

Digging, filling and painting the 3D ground of terrains that have a Terrain Volume ([Terrain volumes](TERRAIN_VOLUMES.md)).
The static `TerrainVolumes` class takes world-space shapes and edits every terrain under them (a world's tiles too). It
refuses shapes wider than 32 m unless you pass `maxExtent`, and a dig removes the foliage it carves out. The ground
changes over the next few frames; `Flush()` lands it now. `IsSupported` is false on hosts from before terrain volumes.

```csharp
TerrainVolumeEditResult Dig(Vector3 centre, float radius)
TerrainVolumeEditResult Fill(Vector3 centre, float radius, int layer = 0)
TerrainVolumeEditResult Tunnel(Vector3 start, Vector3 end, float radius)
TerrainVolumeEditResult Paint(Vector3 centre, float radius, int layer)
TerrainVolumeEditResult Edit(TerrainVolumeShape shape, TerrainVolumeEditMode mode, int layer = 0, float? maxExtent = null)
void Flush()
byte[] CaptureEdits()            // every terrain's edits, for a save game
bool RestoreEdits(byte[] edits)  // terrains the bytes do not name go back to their files
void ClearEdits()                // a new game
```

`TerrainVolumeShape.Sphere/Capsule/Box` build shapes. The result has `Changed`, `Refused`, `RockRemoved` and
`RockAdded` (cubic metres), `MainLayer` (the layer most of the removed rock was), `TerrainsChanged`, `FoliageRemoved`
and `Debris` (the pieces a `debrisPieces` dig broke the rock into; yours to settle and clear).

`TerrainVolumeEdit` holds an edit as data: `ToBytes` / `TryRead`, and `TerrainVolumes.Apply(edit)`. For multiplayer:
- `Networking.TerrainVolumeServerReplicator(server)` applies edits, sends them to clients, and sends a joining client
  the whole state. Its `Accept` vets clients' requests.
- `TerrainVolumeClientReplicator(client)` applies what the server sends; `Request(edit)` asks the server for an edit. `TerrainVolumeComponent` (from `GetComponent`) edits one terrain only and has `IsUpToDate`,
`ChunkCount`, `Flush()` and `Save()`. Dug ground is drawn by child entities tagged `TerrainVolumeChunk`, which carry the
terrain's tags.

```csharp
var dug = TerrainVolumes.Dig(hit.Point, 0.8f);
if (dug.RockRemoved > 0) inventory.Add(dug.MainLayer == stoneLayer ? "Stone" : "Dirt", (int)MathF.Ceiling(dug.RockRemoved * 4));
```

### FoliageComponent

Painted foliage: many copies of a few plants, drawn and collided with as instances rather than entities. A
`FoliageInstance` names one of them by its stable ID. Types with a proxy prefab can be **promoted**: the instance
leaves the foliage and an entity spawned from the prefab takes its place, scripts and all, until the proxy is
released. See [Interactive foliage](FOLIAGE.md#interactive-foliage-proxies).

```csharp
// FoliageComponent
FoliageInstance GetInstance(ulong instanceId)
FoliageInstance[] FindInstances(Vector3 center, float radius)   // pivots within radius, nearest first

// Foliage (static): the whole scene's foliage at once, terrain-world tiles included
FoliageInstance[] Foliage.FindInstances(Vector3 center, float radius, string? interactionTag = null, bool requireProxy = false)

// FoliageInstance (a value type; RaycastHit.FoliageInstance on any query hit)
ulong Id; uint FoliageEntityId; GameObject Foliage
bool IsValid                                   // refers to an instance at all
bool Exists                                    // still placed (false once promoted)
bool TryGetInfo(out FoliageInstanceInfo info)  // TypeIndex, TypeName, Position, Rotation, Scale, HasProxyPrefab,
                                               // BoundsMin, BoundsMax (world box round what it draws)
bool TryPromote(out GameObject proxy)
bool TryPromote(out GameObject proxy, out string error)

// FoliageProxyComponent, on a promoted instance's proxy
FoliageInstance Instance
bool Release()                                 // puts the instance back and destroys the proxy
```

```csharp
var target = hit.FoliageInstance.TryPromote(out var tree) ? tree : hit.Entity;
// Plants the player can gather here: types tagged "Gather" in their Interaction section.
var nearest = Foliage.FindInstances(eye, 2.5f, "Gather", requireProxy: true).FirstOrDefault();
```

### Runtime UI

- `CanvasComponent`: `ScaleFactor`, `SortingOrder`
- `RectTransformComponent`: `AnchoredPosition`, `SizeDelta`, `AnchorPreset`
- `UIImageComponent`: `Color`, `Alpha`, `Texture`, `PreserveAspect`, `FillAmount`
- `UITextComponent`: `Text`, `Color`, `FontSize`
- `UIButtonComponent`: `Interactable`; read-only `IsHovered`, `WasPressed`, `WasReleased`, `WasClicked`

`UIAnchorPreset` values: `TopLeft`, `TopCenter`, `TopRight`, `MiddleLeft`, `MiddleCenter`, `MiddleRight`, `BottomLeft`, `BottomCenter`, `BottomRight`, `Stretch`.

## Input

```csharp
bool Input.IsKeyDown(KeyCode key)          // held
bool Input.IsKeyPressed(KeyCode key)       // went down this frame
bool Input.IsKeyReleased(KeyCode key)      // went up this frame
bool Input.IsMouseButtonDown(MouseButton button)
bool Input.IsMouseButtonPressed(MouseButton button)
bool Input.IsMouseButtonReleased(MouseButton button)

Vector2 Input.MousePosition
Vector2 Input.MouseDelta
Vector2 Input.ScrollDelta
bool Input.QuitRequested
bool Input.CursorLocked { get; set; }
```

`KeyCode` covers letters `A`–`Z`, digits `D0`–`D9`, punctuation, arrows/navigation, modifiers, `Space`, `Escape`, `Enter`, `Tab`, `Backspace`, and `F1`–`F12`.

`MouseButton` values: `Left`, `Right`, `Middle`, `Button4` through `Button8`.

Gamepad input is also available through `Input` using `GamepadButton` and
`GamepadAxis`. Like the keyboard and mouse, it only reaches the focused window: while the game window is in the
background, connected pads stay connected but read as released and centred. `InputActionMap` maps named actions to keyboard, mouse, and controller bindings:

| Query | Use |
|---|---|
| `GetAxis(action)` | Sum of the bindings, clamped to -1..1 (sticks, triggers, WASD) |
| `GetAxisRaw(action)` | Unclamped sum: mouse look and scrolling, whose per-frame deltas exceed 1 |
| `GetVector2(xAction, yAction)` | Movement direction with length at most 1, so diagonals are not faster |
| `IsDown`, `WasPressed`, `WasReleased` | Held, started this frame, stopped this frame |

The `Input` statics (`GetAxis`, `GetAxisRaw`, `GetVector2`, `GetAction`, `GetActionPressed`, `GetActionReleased`)
read the map applied with `Input.ApplyActionMap`.

- Bindings can read keys, mouse buttons, mouse movement (`MouseAxis`), the scroll wheel (`MouseScroll`, X or
  Y), gamepad buttons and gamepad axes.
- A binding's optional `Trigger` (`Tap`, `Hold`, `MultiTap`) lets actions share a control.
- The engine advances every map once per frame before scripts update, so triggers work without calling
  `Update`. Existing `Update(deltaTime)` calls are harmless, since a second update in the same frame does
  nothing.
- **Copy C# constants** in the Input Mapping editor's toolbar copies a class such as
  `public static class PlayerActions { public const string Jump = "Jump"; ... }`. Paste it into a script so the
  compiler checks action names.

See [input examples and edge semantics](guide/gameplay.md#keyboard-mouse-controllers-and-action-maps).

## Physics

```csharp
bool Physics.Raycast(
    Vector3 origin, Vector3 direction, float maxDistance,
    out RaycastHit hit)

bool Physics.Raycast(
    Vector3 origin, Vector3 direction, float maxDistance,
    GameObject? ignoredEntity, out RaycastHit hit)

bool Physics.RaycastTagged(
    Vector3 origin, Vector3 direction, float maxDistance,
    string tag, out RaycastHit hit)

bool Physics.RaycastTagged(
    Vector3 origin, Vector3 direction, float maxDistance,
    string tag, GameObject? ignoredEntity, out RaycastHit hit)

Vector3 Physics.MoveKinematic(
    GameObject gameObject, Vector3 displacement, float skinWidth = 0.02f)
```

`RaycastHit` has read-only `Entity`, `Point`, `Normal`, `Distance` and `FoliageInstance`. For a hit on painted foliage, `Entity` is the entity with the `FoliageComponent` and `FoliageInstance` names the plant that was hit (see [FoliageComponent](#foliagecomponent)); otherwise `FoliageInstance.IsValid` is false. Directions are normalized by the wrapper. Zero-length directions and non-positive distances return `false`.

`MoveKinematic` performs collision-aware movement and returns the displacement actually applied. There is also a `uint entityId` overload.

Area and multi-hit queries:

```csharp
GameObject[] Physics.OverlapSphere(Vector3 center, float radius, GameObject? ignoredEntity = null, string? tag = null)
GameObject[] Physics.OverlapBox(Vector3 center, Vector3 halfExtents, Quaternion rotation, GameObject? ignoredEntity = null, string? tag = null)
RaycastHit[] Physics.RaycastAll(Vector3 origin, Vector3 direction, float maxDistance, GameObject? ignoredEntity = null, string? tag = null)
bool Physics.SphereCast(Vector3 origin, Vector3 direction, float radius, float maxDistance, out RaycastHit hit, GameObject? ignoredEntity = null)
```

- Overlaps report each entity once. `RaycastAll` is ordered nearest first, with one hit per collider (per instance for foliage).
- `tag` keeps only colliders whose entity has that tag, so it can act as a layer: tag enemies `"Damageable"` and
  pass that tag to an explosion's `OverlapSphere`.
- `ignoredEntity` skips that entity and its children, usually the caller's own character.
- Trigger colliders are never returned by queries.
- `SphereCast` reports how far the sphere's centre travelled before it touched something.

### Collisions and triggers

```csharp
public override void OnCollisionEnter(Collision collision)
{
    if (collision.Impulse > 5.0f)
        PlayImpactSound(collision.Point);
}

public override void OnTriggerEnter(GameObject other) { if (other.HasTag("Player")) OpenDoor(); }
public override void OnTriggerExit(GameObject other) { }
```

- `Collision` carries `Other`, the contact `Point`, the other surface's `Normal` (pointing towards this entity),
  and the solver `Impulse`. Overriding the older `OnCollisionEnter(GameObject other)` still works.
- A collider marked **Is Trigger** reports `OnTriggerEnter` and `OnTriggerExit` when a moving body (a dynamic or
  kinematic rigidbody) starts or stops overlapping it. Both the trigger's scripts and the body's scripts receive
  the call. Static level geometry inside a trigger never produces events.
- A polling volume script is no longer needed for this.

### Resimulation (rollback netcode)

```csharp
const float Physics.FixedTimeStep            // 1/60 s, one OnFixedUpdate
bool Physics.Resimulate(Action fixedStep)    // one extra physics step, now
void Physics.ForgetContacts(GameObject entity)
```

For client-side prediction with rollback: rewind your predicted bodies (set their transforms and rigidbody
velocities, and restore your scripts' own state), then call `Resimulate` once per step to replay. `fixedStep` runs as if
in `OnFixedUpdate`: forces and impulses apply at once, to the rewound bodies, and raycasts see them where they were
rewound to. Call your replayed scripts' fixed-step logic from it. The whole world then advances by `FixedTimeStep` and
collision callbacks fire, so contacts (and anything your scripts do in `OnCollisionEnter`) replay too.

- Call it from `OnUpdate` or `OnLateUpdate`, never from `OnFixedUpdate`; it returns false (without calling
  `fixedStep`) outside play or when nested.
- Every dynamic body advances, so rewind all of them; place kinematic bodies where they were at each step.
- `ForgetContacts` drops an entity's touching contacts so a contact that existed at the rewound moment reports
  `OnCollisionEnter` again; call it after rewinding.
- Bullet keeps contact caches across a rewind, so long replays through contacts drift slightly (about 6 mm over 30
  steps in RocketLeg's driving tests); prediction should keep correcting from later server states.

RocketLeg's `Net/RollbackPrediction.cs` is a worked example.

## Navigation

Navigation queries use an entity containing a `NavigationMeshComponent`. Passing the navigation mesh explicitly supports scenes containing more than one navigation mesh.

```csharp
bool Navigation.ProjectPoint(
    GameObject navigationMesh, Vector3 point, out Vector3 projected,
    float agentRadius = 0.0f, float agentHeight = 0.0f)

NavigationPath Navigation.FindPath(
    GameObject navigationMesh, Vector3 start, Vector3 end,
    float agentRadius = 0.0f, float agentHeight = 0.0f)
```

`ProjectPoint` finds the nearest walkable point (in three dimensions, so a point on an upper floor projects onto that floor rather than the one beneath it) that accommodates the requested agent dimensions. It returns `false` when the object is invalid, does not contain a navigation mesh, the mesh is unavailable, or no suitable point exists.

`FindPath` returns a `NavigationPath` with read-only `Points` and `Complete` properties. `Points` contains world-space waypoints, including the requested start and end positions when a route is found. `Complete` is `false` and `Points` is empty when no route can be found or the navigation mesh is unavailable. Negative agent radius and height values are clamped to zero.

### Changing navigation at runtime

A mesh can be moved, rebaked and patched while the game runs:

| Call | Effect |
| --- | --- |
| `Navigation.SetBounds(mesh, min, max, cellSize = 0)` | Sets the world box (and cell size when above zero) for the next bake. |
| `Navigation.SetBakeTimeSlice(mesh, ms)` | Spreads requested bakes over frames, `ms` of work per frame; 0 bakes in one go. |
| `Navigation.RequestBake(mesh)` | Bakes on the mesh's next update. The previous bake keeps answering queries until the new one is complete. |
| `Navigation.InvalidateRegion(mesh, min, max)` | Re-samples only the columns in a world box (plus a cell's margin) on the next update. Use it when something is built, removed, opened or closed. Boxes queued during a bake are applied after it. |
| `Navigation.IsBaked` / `IsBaking` | Whether queries can be answered, and whether a bake is still under way. |
| `Navigation.Revision(mesh)` | Changes whenever the walkable data does. Re-plan a path planned on an older revision. |

A scene's baked meshes are baked in one go when the scene starts, whatever their time slice.


```csharp
[SerializedField] private GameObject? navigationMesh;
[SerializedField] private GameObject? target;
[SerializedField] private float agentRadius = 0.4f;
[SerializedField] private float agentHeight = 1.8f;

public override void OnUpdate(float deltaTime)
{
    if (navigationMesh is null || target is null)
        return;

    var path = Navigation.FindPath(
        navigationMesh,
        GameObject.WorldPosition,
        target.WorldPosition,
        agentRadius,
        agentHeight);

    if (path.Complete && path.Points.Count > 1)
    {
        Vector3 nextWaypoint = path.Points[1];
        // Move toward nextWaypoint.
    }
}
```

## Prefabs, scenes, and data assets

Prefab use:

```csharp
[SerializedField] private Prefab? enemyPrefab;

var enemy = enemyPrefab?.Instantiate(position, rotation);
var other = Prefab.Instantiate("project://Prefabs/Enemy.plutoprefab");
```

Available overloads accept no transform, a position, a position and Euler rotation, or a position, `Quaternion`
rotation and optional parent. Instantiation returns `null` on failure.

The new object is placed and parented before any of its scripts run `OnCreate`, so `OnCreate` sees the final
transform. To hand data to a spawned script, use `Instantiate<T>` with a `configure` callback. It runs after
the object's scripts are created and their serialized fields applied, but before any `OnCreate`:

```csharp
[SerializedField] private Prefab? bulletPrefab;

var bullet = bulletPrefab?.Instantiate<Bullet>(muzzle.Position, muzzle.RotationQuaternion, b =>
{
    b.Damage = damage;
    b.Owner = GameObject;
});
```

`T` can be a script or an engine component on the prefab's root; the call returns that component, or `null`
(with a warning) when the root has none. There is no need to pass data through static "pending" dictionaries
keyed by entity ID.

`Prefab.Preload(reference)` parses and caches a prefab ahead of its first instantiation (for example in a
spawner's `OnCreate`, while the scene loads); `Prefab.IsReady(reference)` reports whether the cached copy is
current.

Scene loading:

```csharp
bool accepted = SceneManager.LoadScene("Game");
bool accepted = SceneManager.LoadScene("Scenes/Game.plutoscene");
bool accepted = SceneManager.LoadScene("project://Scenes/Game.plutoscene");
```

The transition is requested for the end of the current frame.

The engine has no built-in loading screen. A transition shows the screen passed with it, else the play session
default, else the project's (Project Settings), else black frames:

```csharp
SceneManager.LoadScene("Forest", LoadingScreenOptions.For<TipsLoadingScreen>()
    .WithParameter("title", "Whispering Woods")
    .WithMinimumDisplayTime(2f));
SceneManager.LoadScene("Dungeon", LoadingScreenOptions.FromAsset(dungeonScreen)); // [SerializedField] LoadingScreen
SceneManager.LoadScene("Credits", LoadingScreenOptions.None);
LoadingScreenOptions.SetDefault(LoadingScreenOptions.FromDocument("UI/Loading/Night.rml"));
```

Screens are scripted with `LoadingScreenController` (`Document`, `Parameters`, `ElapsedSeconds`, `TargetScene`,
`KeepOpen`). See [Scene loading](scene-loading.md#choosing-the-screen).

For additive loading, `SceneManager.LoadAdditive(string sceneAssetReference,
bool activateWhenReady = true)` returns a nullable `SceneSection`. Its `Status`
contains `State`, `Progress` and `Error`; `Activate`, `Cancel`, `Unload` and
`Forget` return whether the requested operation was accepted. `Forget` releases
a completed request; unload an active section first. Reads run asynchronously,
while parsing and activation run on the scene thread. Handles are scoped to
`SceneManager.RuntimeGeneration` and become stale after scene replacement.
See [Scene streaming](SCENE_STREAMING.md) for reference remapping, ownership,
navigation and cooked content constraints.

Reusable data assets derive from `ScriptableObject`:

```csharp
public sealed class WeaponSettings : ScriptableObject
{
    [SerializedField] public float Damage { get; set; } = 10.0f;
    [SerializedField] public float Cooldown { get; set; } = 0.25f;
}
```

`ScriptableObject` provides `AssetReference` and `IsValid`. It is data, not a component, and has no lifecycle callbacks.

`ScriptableObject.Load<T>(assetReference)` materializes a data asset at runtime, for example to
restore an item definition recorded in a save file. It returns null for empty or missing
references and for assets of a different type; each call creates a new instance, so cache the result.

Scriptable objects held in serialized fields follow edits to their asset while the game runs: before a
script's update its scriptable fields are polled about every quarter second. A loose `project://` asset is
only re-read when its file's write time changes; other references are re-read on each poll, and assets with
no loose file (packaged content) every few seconds.

## Project files and save data

Use `ProjectStorage` instead of constructing paths from the working directory.
All method paths are relative; rooted paths and `..` paths that escape the
selected storage directory are rejected.

```csharp
// Per-user data: genomes, checkpoints, savegames, and settings.
ProjectStorage.WriteUserDataJson("Evolution/latest-checkpoint.json", checkpoint);
var loaded = ProjectStorage.ReadUserDataJson<EvolutionCheckpoint>(
    "Evolution/latest-checkpoint.json");

// Generated project content during development.
ProjectStorage.WriteAssetText("Generated/best-genome.json", genomeJson);
```

Writes create missing directories and replace the destination atomically.
Absolute roots are available as `Application.AssetsPath` and
`Application.PersistentDataPath`. Prefer user data for runtime-created files;
Assets may be read-only in installed or exported builds.

## Logging

```csharp
Debug.Log("Information");
Debug.LogWarning("Low ammo", GameObject);   // optional context entity
Debug.LogError("Error");
try { Load(); } catch (Exception exception) { Debug.LogException(exception, GameObject); }
```

- Messages appear in the editor Console labelled **Script**, and in the log of a built game.
- Every message records the line that logged it, so double-clicking it in the Console opens that line.
  `LogException` opens the exception's own line instead: the first frame in your code.
- With a context entity, **Select Entity** in the Console's details selects it.

## Debugging scripts

Scripts run in the editor process (and in the game executable of a build), so any .NET debugger can attach:

- **Visual Studio:** **Debug > Attach to Process**, choose `PlutoGEEditor.exe`, and set **Attach to** to
  **Managed (.NET Core, .NET 5+)**.
- **VS Code** (C# Dev Kit or the C# extension): add this configuration to `.vscode/launch.json`, then run it:

  ```json
  { "name": "Attach to PlutoGE", "type": "coreclr", "request": "attach", "processName": "PlutoGEEditor.exe" }
  ```

- **Rider:** **Run > Attach to Process**, then pick `PlutoGEEditor.exe`.

Breakpoints bind once the script assembly loads. Scripts are built in Debug, so stepping and variable
inspection work. PlutoGE.ScriptCore ships its XML documentation beside the DLL, so IntelliSense shows API
descriptions.

## Common patterns

### Cache components in OnCreate

```csharp
private RigidbodyComponent? _body;

public override void OnCreate()
{
    _body = GameObject.GetComponent<RigidbodyComponent>();
    if (_body is null)
        Debug.LogError("This script requires a RigidbodyComponent.");
}
```

### Collision handling

```csharp
public override void OnCollisionEnter(GameObject other)
{
    if (other.HasTag("Enemy"))
        other.TryInvoke("TakeDamage", 10);
}
```

### Animation events

Add named markers to a `.plutoclip` in the Animation Clip Editor. Every script
attached to the animated entity can listen for them:

```csharp
public override void OnAnimationEvent(AnimationEvent animationEvent)
{
    if (animationEvent.Name == "Footstep")
        Debug.Log($"Footstep surface: {animationEvent.StringParameter}");
}
```

An event also carries `FloatParameter` and `IntParameter`. Markers fire when
playback crosses their time, including across a looping clip boundary.

### Late-follow camera

```csharp
[SerializedField] private GameObject? target;
[SerializedField] private Vector3 offset = new(0.0f, 3.0f, 6.0f);

public override void OnLateUpdate(float deltaTime)
{
    if (target is not null)
        GameObject.WorldPosition = target.WorldPosition + offset;
}
```

## AI authoring checklist

When generating a PlutoGE script:

1. Use only APIs documented here or verified in `PlutoGE.ScriptCore`; do not assume Unity APIs such as `Transform`, `MonoBehaviour`, coroutines, or unqualified `Instantiate`/`Destroy` exist. Use `Time` and `After`/`Every` timers for timing. Use `OnFixedUpdate` for fixed-step callbacks and `InputActionMap.GetAxis` for named input axes.
2. Derive attachable scripts from `ScriptBehaviour`.
3. Add `[SerializedField]` to editor-configurable members and use only supported serialized types.
4. Use nullable references and guard them before access.
5. Cache repeatedly used components in `OnCreate`.
6. Multiply per-second movement and rates by `deltaTime`.
7. Use `System.Numerics` vectors/quaternions, not Unity types.
8. Use `GameObject.Position` for local space and `WorldPosition` for world space deliberately.
9. Avoid modifying a dynamic rigidbody's transform every frame; use forces/impulses, or make it kinematic and use `Physics.MoveKinematic`.
10. Pass the intended navigation-mesh entity to `Navigation.ProjectPoint` and `Navigation.FindPath`; do not assume a global navigation mesh.
11. Build scripts through the editor after changes and fix all C# build errors before expecting the class in the Script Component picker.

## Implementation references

- Public managed API: `engine/scripting/managed/PlutoGE.ScriptCore/*.cs`
- Example scripts: `engine/scripting/managed/PlutoGE.ScriptCore/Examples`
- Managed/native bridge: `engine/scripting/managed/PlutoGE.ScriptCore/Native/ScriptBridge.cs`
- Runtime host: `engine/scripting/src/HostFxrScriptRuntime.cpp`
- Script component lifecycle: `engine/scene/src/components/ScriptComponent.cpp`

Pointer-ray queries in hosted game viewports sample the current OS cursor using the viewport's host-window logical bounds. Call `CameraComponent.TryGetPointerRay` during `OnLateUpdate` for camera-relative aiming. Runtime UI event coordinates remain frame snapshots so UI processing is deterministic. A rendered world reticle still incurs normal rendering/presentation latency.

Dedicated servers accept `--mode <name>` and `--map <name>` as application-defined
startup settings (`PLUTOGE_SERVER_MODE` / `PLUTOGE_SERVER_MAP`). Game scripts own
mode/map validation and defaults. Headless hosts now honor `SceneManager.LoadScene`
requests at the end of a simulation tick, constructing the next scene before
stopping the old runtime and starting the new one. A failed construction leaves
the current scene running. Scene changes reset simulation components and network
sessions; games must arrange reconnection where needed.
