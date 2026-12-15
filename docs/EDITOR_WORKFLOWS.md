# Editor iteration tools

## Console

The Console lists editor, script, compiler, import and build messages.

- **Filtering.** The toolbar toggles show the message, warning and error counts and hide or show each severity.
  **Sources** chooses which origins appear (Editor, Script, Compiler, Import, Build). Search matches message text.
- **Collapse** shows each distinct message once with its total count. Identical messages in a row always merge
  into one row with a count.
- **Details.** Select a message to see its full text or stack trace in the pane below the list, which you can
  resize by dragging the divider. Its buttons open the source line, select the entity or show the asset the
  message refers to. Double-click a message to do the first of those that applies. **Ctrl+C** copies the
  selected message.
- **Error Pause** pauses Play when a script throws. See
  [C# scripting exceptions](CSHARP_SCRIPTING.md#exceptions).
- **Compiler messages.** Each script build replaces the previous build's compiler messages, so fixed errors
  disappear. **Scripts > Script Build Diagnostics** still shows the full build output.
- Filter, collapse and Error Pause choices are saved for your user account.

## Commands, shortcuts and the command palette

Ctrl+P (Help > Command Palette) finds any editor command by typing part of its name, for example "dup" for
Duplicate Entity or "show con" for the Console. Type an asset name to open it in its editor; assets without an
editor (textures, models, sounds) are shown in the Content Browser. Up/Down select, Enter runs, Esc closes.

Shortcuts can be changed in Preferences > Keyboard (Help > Keyboard Shortcuts): click a shortcut, then press the
new keys. Esc cancels, the cross removes the shortcut and the arrow restores the default. A warning shows when two
commands share keys. Bindings are saved per user, not in the project. Menus always show the current binding.

Code that adds an editor action registers it once with `EditorShell::GetCommands().Register(...)` and binds a
handler each frame with `Bind(id, handler, enabled)`; the palette and shortcut list pick it up automatically.

## Where shortcuts apply

Scene shortcuts act on the scene only while you are working in it: when the Scene Hierarchy or Editor Viewport
has focus, when the pointer is over the Editor Viewport, or when no panel has focus. This covers Esc (clear
selection), Ctrl+C / Ctrl+V / Ctrl+D, Delete, Ctrl+G, Ctrl+Shift+N (create an empty entity at the scene root) and
Alt+Shift+N (create an empty child of the selection). In the Inspector, Console or an asset editor those keys
belong to that panel.

- Gizmo keys (W, E, R) and F (frame selection) work while the pointer is over the Editor Viewport or it has
  focus, and never with Ctrl held. F and Enter also frame the selection from the Scene Hierarchy.
- Undo and redo (Ctrl+Z, Ctrl+Y, Ctrl+Shift+Z) and Play (F5) work everywhere except in text fields.
- Backspace does not delete entities, so it is safe to press after leaving a text field. Use Delete.

## Creating, placing and framing

- **New objects appear in view.** Objects from the Scene Hierarchy's Create menu appear on the first surface
  under the centre of the Editor Viewport (within 50 m), or 8 m in front of the camera. Sky, Ocean, Terrain and
  Directional Light keep their usual origin placement. Children are created at their parent.
- **Drag to place.** Dropping a prefab, model or mesh from the Content Browser onto the Editor Viewport places it
  at the preview position in one step. Hold **Shift** when releasing to keep the placement tool armed and click
  to place more copies; **Esc** or **Finish / Cancel** ends it.
- **Frame Selected (F)** fits every selected entity and the meshes under it, so imported models and
  multi-selections frame correctly. The camera glides to the new view; looking or panning interrupts it.
- **Copy and paste** take the whole selection. Pasted entities keep their names and become siblings of the
  current selection.
- **Duplicates** are named `Crate (1)`, `Crate (2)` and so on, skipping numbers a sibling already uses.
- **Play** focuses the Game view so input reaches the game immediately. Turn this off in
  **Preferences > Behaviour**.

## Moving around the Editor Viewport

| Input | Action |
| --- | --- |
| Right drag + W A S D Q E | Fly. Shift is faster; the wheel changes speed and the new speed shows briefly. |
| Alt + left drag | Orbit around the last framed point (F), or the surface under the view centre when that point is out of view. |
| Middle drag, or Alt + Shift + left drag | Pan. |
| Wheel | Move toward the focus point in perspective, a share of the distance per notch; zoom in orthographic views. |
| F | Frame the selection; it also becomes the orbit point. |

Trackpad users without a right button can turn off **Preferences > Behaviour > Alt + left drag orbits** so
Alt + left drag looks around as before.

Holding **Ctrl** while dragging a gizmo switches snapping for that drag (on when off, off when on). The chosen
tool (Move, Rotate, Scale), space, snapping, snap increments and grid are remembered per user.

## Component actions and Inspector search

Right-click a component header in the Inspector for:

- **Copy Values / Paste Values.** Copies every value of the component; pastes onto a component of the same type on
  any entity. Pasted values count as prefab overrides, like edits.
- **Paste as New Component.** Adds a copy of the copied component to this entity.
- **Reset.** Restores the values of a newly added component. Not available for scripts, whose defaults come from
  the script class.
- **Move Up / Move Down.** Shown when an entity has several components of one type (for example several
  scripts); orders them, and the order is saved. Components of different types stay grouped by type.
- **Remove Component.**

Each action is one undo step. The **Search** box above the components matches component names and property
names: searching "shadow" shows lights and meshes with only their shadow properties, opened for the search.

## Unsaved changes

Closing the editor, opening another project or scene, or restoring a recovery backup first asks about every
unsaved document in one dialog: the scene and project settings, and any asset editor with edits (material,
particle system, shader graph, animation clip, animation graph, mesh, foliage type, input mapping, post-process
preset, UI theme, UI document, loading screen). **Save** saves them all; if one fails, the editor stops, shows
that editor and reports why. **Don't Save** discards them, and **Cancel** goes back.

- **Switching assets.** Selecting another asset while its editor has unsaved edits keeps the editor on the
  edited asset and asks Save / Don't Save / Cancel before switching. Select the other asset again to be asked
  again after Cancel.
- **Ctrl+S** saves the asset editor that has keyboard focus when it has unsaved edits, and otherwise saves the
  project and scene.
- On Linux the dialog uses zenity or kdialog. Without either, the editor refuses to continue and says so rather
  than discarding anything.

## Live reload of edited assets

Textures (PNG, JPG, TGA, BMP, HDR, PSD, GIF), materials and sounds (WAV, OGG, MP3, FLAC) changed outside the
editor are reloaded in place within about a second, while editing and during Play:

- Changed textures update everywhere they are used.
- Changed materials rebind on every object that uses them.
- Changed sounds stop any voice playing the old version, and the next play decodes the new file.

The Console lists what was reloaded. A file is reloaded only after it stops changing, so a save that takes a moment
is not picked up half-written. Models keep using the import watch described above.

## Build profiles

**Project Settings > Build > Profile** chooses what **Build Project** produces:

- **Development** compiles scripts in Debug and includes the script SDK, so you can attach a debugger to the built
  game.
- **Shipping** compiles optimised (Release) scripts and leaves the SDK out. Afterwards the editor runs the
  optimised scripts until you next change a script, which rebuilds Debug.

The build location is remembered for the next build. Any failure is reported in the Console as "Build failed: ...".

## Projects in version control

New projects come ready for Git:

- `.gitignore` excludes regenerated and per-user files: `Library/`, `Build/`, `Assets/Managed/`, `.plutoge-editor/`,
  IDE folders, `*.engine.props` and the editor-generated solution (`/*.sln`).
- `.gitattributes` sends large binary sources (FBX, glTF binaries, images, audio) to Git LFS when LFS is installed,
  and keeps `.plutometa` identity files as plain text in Git.
- `.vscode/launch.json` attaches the debugger to the editor.

Existing files are never overwritten. Older projects can copy these files from a newly created project.

The generated `<Project>.Scripts.csproj` contains no machine-specific paths and can be committed. This machine's
engine location goes into `<Project>.Scripts.engine.props`, which the editor rewrites and Git ignores. To add
NuGet packages, analyzers or other MSBuild settings, create `<Project>.Scripts.custom.props` (or
`.custom.targets`) next to it. The editor imports these files and never changes them.

The editor also keeps `<Project>.sln` beside the script project, so Visual Studio, Rider and VS Code (C# Dev
Kit) load the scripts with IntelliSense when you open the project folder. In an engine source checkout, the
solution also lists the engine's `PlutoGE.ScriptCore` project, so go-to-definition reaches engine source. That
path is specific to this machine, so the solution is regenerated when you open or save the project, and Git
ignores it. The editor rewrites the solution only when it lists nothing but the script and ScriptCore
projects. Add your own projects (tests, tools) and it leaves the file alone from then on. Projects created
before this change get the solution on their next open; add `/*.sln` to their `.gitignore` by hand.

Personal editor state, such as the editor camera, font and viewport effects, is saved in
`.plutoge-editor/<Project>.editor-state` rather than in the shared `.plutoproject`.

## External script editor

**Preferences > External Tools** chooses the program that opens C# files from the Console and the script
build diagnostics: the system default application, Visual Studio Code, Visual Studio, JetBrains Rider, or a
custom command. The command's `{file}`, `{line}`, `{column}`, `{projectRoot}` and `{solution}` placeholders
are replaced, and it runs without a shell, so paths with spaces need no extra quoting. An argument made only of
placeholders that expand to nothing (for example `{solution}` before a solution exists) is left out. The VS
Code preset opens the project folder along with the file, so C# Dev Kit loads the solution. The program must be on `PATH` or given as a full
path. The setting is saved per user in `editor-settings.ini` in the PlutoGE settings folder
(`%APPDATA%\PlutoGE` on Windows, `~/.config/PlutoGE` on Linux).

## Asset processing before Play

Opening a source project validates model inputs and cached generations. Current
models are reused; changed inputs or missing disposable Library state queue an
import. The **Asset processing** window shows the current model and phase,
validation counts, elapsed time and queued imports. Remaining time is unknown
because model sizes and import costs vary. Cancel stops pending processing.

Clicking Play during processing queues the request and starts automatically once
validation and imports finish. Routine file watching yields to Play. The Console
records validation results and import failures. After cache loss, each model can
recover independently even while other model generations are unavailable.

## Keep selected play-mode changes

1. Enter play mode and tune entity transforms or serialized component properties.
2. Choose **Play > Stop and Keep Changes...**.
3. Review the original and captured values. Nothing is selected initially.
4. Check the individual values to retain and choose **Apply Selected**, or choose
   **Discard** to keep the original scene.
5. Undo/redo the retained values as one **Keep Play Mode Changes** history entry.

Ordinary **Stop** / **Shift+F5** still restores the pre-play scene. The editor
preserves the authoring undo/redo history and discards temporary play history on
stop. Discarding a review preserves the pre-play scene's dirty state.

The review includes name, active state, local position/rotation/scale, component
enabled state, and properties exposed by component serialization. Script values
follow that serialization contract: inspector-authored serialized fields are
included; arbitrary managed runtime state is not copied.

This workflow retains values on existing objects. It does not retain entity
creation/deletion, parenting, component layout changes, script class changes,
tags, scene-wide settings, or shared asset edits. Replacing the play scene (through
a scene load or a snapshot-based runtime undo) disables retention for that session.
Local transforms on reparented entities and references to runtime-only entities
are unavailable. Existing prefab override paths support only the first component
of a repeated type on a prefab instance; additional instances are excluded.

Application validates against the restored scene and stages changes on a detached
scene before publishing. A validation failure leaves the active scene untouched
and reports the problem in the review. The tool does not save the scene to disk;
use the normal scene save workflow afterward.

## Viewport bookmarks

Open **Window > Tools > Viewport Bookmarks** with a project loaded. Enter a name and choose
**Save Current View**. Select a saved view to **Recall**, **Replace View**,
**Rename** using the name field, or **Delete** it.

Bookmarks include position, yaw/pitch, lens clipping planes and field of view,
movement speed, and perspective/orthographic projection with orthographic size.
Recall affects the editor viewport camera. Scene cameras and post-process settings
are unaffected.

Changes save immediately to
`.plutoge-editor/<project-manifest-filename>.bookmarks` beside the project's asset
directory. This file is editor data and is outside the runtime asset registry.
Each project supports 128 unique named views. Existing scene and project formats
are unchanged.

The file has a versioned header, bounded input size, finite camera-value checks,
and validation of names and lens ranges. Saves write a temporary file before
replacing the existing file. A failed save retains the previous collection; a
malformed file disables bookmark editing until it is repaired and **Retry loading**
succeeds. Back up the sidecar if you want to recover intentionally deleted views.

## Drop selection onto ground

Select an entity, then choose **Edit > Drop Selection onto Ground...**. Configure
the maximum search distance, surface offset, normal alignment, and optional yaw
and scale variation, then choose **Drop Selection**. The action is available in
edit mode while no scene bake is running. Undo/redo covers the entire transform.

The downward query starts just above the selected pivot and excludes the selected
entity and its descendants. Target terrain or geometry must have enabled,
non-trigger colliders. No hit leaves the selection unchanged.

By default the selected hierarchy's static mesh bounds and primitive colliders
determine contact with the plane at the hit. **Place pivot on surface** bypasses
those bounds, and is also the fallback when the hierarchy has no supported bounds.
This is a placement tool for static props: it does not evaluate animated poses,
simulate settling, or fit every corner to uneven terrain.

Normal alignment points the local up axis toward the surface normal. Placement
preserves the pivot's world X/Z coordinates and converts the final position back
into parent space. Singular parent transforms are rejected.

Scale factors multiply the existing local scale; a range of 1–1 leaves scale
unchanged. Random yaw is bounded by the configured angle on either side of the
current orientation. The seed gives reproducible planning from the same original
transform and advances after each successful drop. Repeated drops with scale
variation therefore compound scale; undo before retrying if that is unwanted.

## Find asset references

Right-click an asset in the Content Browser and choose **Find References...**.
The Asset References window groups incoming references by owning file, showing
the first text line (or **Binary**) and the number of occurrences. **Show in
Browser** reveals the owner; **Open** also opens its existing asset editor when
one is available. Imported model manifests navigate to their source model.

Results describe saved files under the current project's Assets directory. Save
scene and asset edits before searching. A cancellable background worker checks
for additions, edits, moves, and deletions approximately once per second after
each scan. Unchanged files reuse cached results. **Rescan all** bypasses file size
and modification-time checks, including for external tools that preserve both.
Closing the search or changing projects cancels its worker. Searching does not
write metadata, reimport assets, or modify scenes.

Extraction covers native scene, prefab, material, mesh, animation, graph,
particle, post-process, scriptable-object, input, and model-manifest formats.
It preserves spaces and punctuation in references, resolves asset-relative
material textures, and streams binary reference strings even beyond 16 MiB.
Quoted literal references in C#, RML, RCSS, and glTF are also searchable; RML
`src`/`href` and glTF `uri` paths resolve relative to their owner.

This is a saved-reference search, not a complete dependency validator. It does
not evaluate computed script paths, CSS URL syntax, external files, or references
from other projects. Binary matches recognize length-prefixed reference strings;
text matches recognize serialized fields and literals. Malformed structures are
not fully validated. Read failures, interrupted file changes, truncated reference
strings, and text records over 1 MiB (64 MiB for scenes/prefabs) appear under **Scan issues**, with an explicit
incomplete-results message. A result count of zero is not proof an asset is unused.

The cooker shares this extraction logic. Pruned cooking refuses to proceed when
a reachable asset has scan errors, to avoid silently dropping dependencies;
include-all cooking remains available.

## Autosave and recovery

The recovery window opens by itself only when the previous editor session did not close normally (a crash, or
the process was killed) and backups exist. Open it any time from the menu to browse backups.

Open **File > Autosave and Recovery...** to configure autosave or recover a backup.
Autosave defaults to every 120 seconds with ten backups retained per project.
The interval supports 10–3600 seconds and retention supports 1–50 backups. Changes
apply for the current session; **Save Settings** persists them. **Back Up Now**
also backs up a clean scene. Unchanged scene/source pairs skip duplicate backups.

Backups live in `.plutoge-editor/<manifest-filename>.recovery` beside the project
manifest. They include untitled scenes and remain available after normal exits.
The recovery window opens when an opened project has backups or storage issues;
it does not infer whether the previous session crashed. Retention is shared across
the project's scenes, so save important recovered work into a regular scene file.

Select a dated backup and choose **Recover as Unsaved Scene**. The editor checks
its length, checksum, scene header, and deserialization result before replacing
the current scene, using the normal unsaved-changes prompt. Recovery starts a new
history and keeps the backup. Saving a recovered scene, including through Save
Project, requires choosing a path. Original scene files are never overwritten by
autosave or the recovery action.

Autosave runs only with an open project, a dirty authoring scene, and no active
play session, bake, or editing gesture. It waits for the gesture to finish. Scene
capture and file publication run on the editor thread, so very large scenes can
briefly pause the editor. Individual scene payloads are limited to 256 MiB.
Backups use a temporary file followed by atomic publication. Interrupted temporary
files are ignored; missing, truncated, or corrupt backups report errors. Rotation
runs only after a new backup is published. Malformed-header files are retained for
manual investigation. Malformed settings disable autosave until settings are saved.
Backups cover serialized scenes, not unsaved external material/texture/script files.

## Undo and redo coverage

**Ctrl+Z** undoes; **Ctrl+Y** or **Ctrl+Shift+Z** redoes. Scene history includes
existing explicit actions and now collects serialized changes that mark the scene
dirty but previously bypassed history: inspector names, transforms, component
properties/enabled states, scene environment settings, and other serialized scene
edits. A continuous drag or text edit forms one entry when interaction ends.
Explicit gizmo, canvas, ground-placement, structure, and foliage commands keep
their existing gesture labels and command boundaries.

Undo/redo completes a pending gesture first. A new edit clears the redo branch;
failed snapshot/command application retains the entry for retry. Snapshot restores
preserve selection by entity ID when that entity exists and avoid refreshing
prefabs over the restored state. History is retained across scene/project saves;
returning to the saved serialized state clears the scene's dirty indicator. Opening
another scene resets history, and play-mode history stays separate from authoring.

Coverage follows scene serialization. Asset-file writes, texture-paint pixels,
project settings, editor camera changes, and generated bake files are not restored
by scene snapshots. Existing dedicated foliage commands handle instance data.
History retains up to 80 entries with a 256 MiB snapshot/command budget, retaining
at least the newest entry; baseline/savepoint snapshots add memory outside that
budget. Undo/redo is unavailable during play or baking.

## Project validation

Open **Build > Project Validation...**, then choose **Validate Project**. The panel
checks saved assets under the project's Assets directory and the current scene's
serialized state, including unsaved edits. The current scene replaces its saved
version for that run. Results show severity, a stable diagnostic code, owning
asset, entity ID, and line where available. **Show warnings** filters warnings.

**Show Asset** reveals the owner in the Content Browser. **Select Entity** selects
it in the current scene or opens the owning scene/prefab through the normal
unsaved-changes prompt. Results are snapshots: rerun after edits, scene switches,
imports, or script builds. Navigation from a changed untitled scene requires a
fresh validation so IDs cannot point into an unrelated untitled scene.

The initial checks cover:

- Missing startup scene references, configured script assemblies, and explicit
  project/engine asset references. Built-in assets are recognized without files.
  Non-scene dependencies use the M04 extractor, including relative material paths.
- Missing script classes when the current assembly's class catalogue is available.
  Empty script assignments and unavailable catalogues are warnings. Build/reload
  scripts before relying on class diagnostics; script source code is not compiled
  by an on-demand validation run.
- Scenes without an enabled camera on an active parent hierarchy. This is a
  warning because gameplay can create cameras dynamically; prefabs are exempt.
- Invalid collider shape, center, dimensions, capsule proportions, zero/non-finite
  hierarchy scale, or missing enabled terrain/mesh source components.
- Invalid scene headers, malformed records, missing component owners, duplicate
  entity IDs, missing parents, cycles, and incomplete scans.

Game and dedicated-server builds show a centered build screen with a stage progress
bar, animated activity indicator, and elapsed time. Stages cover saving, script
compilation, validation, runtime copying, asset cooking, compression, and finishing.
The bar measures completed stages rather than estimating time remaining. Build and
Run launches only after a successful export; failures return to the editor with
status and existing diagnostics. Editing and gameplay stay suspended during export.

**Build Project**, **Build and Run Project**, and **Run Test Build** validate saved project data after
saving and building scripts, before rebuilding/copying the runtime. Errors stop
export and open the panel. Warnings permit export. By default all saved assets are
checked, including unused assets. In **Project Settings**, enable **Build used
assets only** to validate and package the startup scene, loading screen, script
assembly and their transitive dependencies. **Always include in builds** adds
roots for additional scenes, prefabs, UI, sounds or other content selected
dynamically by scripts. Computed paths and scene names in scripts cannot be
inferred automatically; include those assets explicitly. These settings are saved
in the project manifest and apply to all three editor build commands. On-demand
**Validate Project** continues to check the entire project and unsaved scene.
Missing included dependencies still stop the build. Fix errors and build again;
there is no stale-result bypass. Other callers of the low-level export API must
invoke validation themselves.

**Build > Run Test Build** exports to a unique `PlutoGE-TestBuild-*` folder in the
system temporary directory without an output-path dialog, then launches the
standalone game with its own Runtime Profiler window. The profiler measures the
game process and supports frame captures, CPU timelines, and copying metrics.
Game frame timings exclude the profiler window's rendering. Closing the profiler
does not stop the game. Successful exports remain in the temporary directory for
log inspection (the editor console shows the path); failed exports are removed.
The runtime also accepts `--profiler` when launching an exported game directly.

Validation is read-only and does not instantiate scenes, start scripts, write
metadata, or repair files. It runs synchronously on demand, so large projects can
pause the editor during the scan. Scene files are limited to 256 MiB and individual
scene/prefab records to 64 MiB (to accommodate inline terrain samples); exceeding either produces an export-blocking incomplete-scan
diagnostic. The checks do not prove runtime correctness, validate every component
property, inspect mesh collision geometry, or resolve computed script references.
Legacy external/relative scene paths outside explicit asset-reference syntax are
not checked. A clean report means these available checks found no issues.

## Gameplay debug drawing

Use `PlutoGE.ScriptCore.DebugDraw` during Play to submit world-space lines, wire
spheres, and labels. They appear in both editor Scene and Game views. Open
**Window > Tools > Debug Drawing...** to toggle all overlays, filter named
categories, inspect native rejection counts, or clear the drawings/categories.
The Game view needs an active scene camera.

```csharp
using System.Numerics;
using PlutoGE.ScriptCore;

public sealed class DebugDrawingExample : ScriptBehaviour
{
    public override void OnCreate()
    {
        DebugDraw.Label(Vector3.UnitY, "Spawn point", Vector4.One, 2, "Spawns");
    }

    public override void OnUpdate(float deltaTime)
    {
        if (deltaTime <= 0) return;
        DebugDraw.Line(Vector3.Zero, Vector3.UnitY * 2,
                       new Vector4(0, 1, 0, 1), category: "Physics");
        DebugDraw.Sphere(Vector3.Zero, 0.5f,
                         new Vector4(1, 0.5f, 0, 1), category: "Physics");
    }
}
```

Colors are RGBA and clamp to [0,1]. Duration zero lasts through the current editor
frame. Positive durations use simulation seconds and age once after the editor
frame, independent of how many viewports are visible. Time scale zero freezes
both timed and one-frame drawings. Avoid submitting repeatedly while paused.
Hidden drawings still expire when simulation advances. A command submitted by a
background thread after viewport rendering may miss that frame; submit frame-only
drawings from gameplay callbacks. Closed viewports do not defer expiry.

The store accepts at most 4096 commands and 64 named categories. Categories stay
registered until cleared, even after their commands expire. Category names are
limited to 64 UTF-8 bytes and labels to 256; embedded nulls are rejected. Durations
must be finite and between zero and 3600 seconds, sphere radii in (0, 1000000],
and position coordinates within ±1000000000. Submission returns `false` when
invalid, full, unregistered, or outside Play. Native rejections increment the
counter; managed text-length checks reject before crossing the bridge.

Play start/stop, scene replacement, and script shutdown/reload clear commands and
category state. Global overlay visibility persists within the editor process.
`DebugDraw.Clear()` also clears commands/categories. The storage copies command
data under a mutex; no scene pointers or managed string pointers are retained.

Rendering reuses clipped world-space drawing helpers and the existing ImGui
compositor for OpenGL and Vulkan. Spheres are three wire circles; labels are
screen-facing text. Overlays draw through geometry and do not perform depth tests.
This milestone supplies editor gameplay visualization, not a standalone-player
debug overlay or persistent scene data. Standalone native hosts can consume the
same command store through a future renderer. Rebuild the scripting SDK and game
scripts together to pick up the new managed/native registration entry point.

## Surface placement for buildings and props

Drag an imported model, mesh or prefab from Content Browser over the editor viewport. A cyan ghost follows the nearest terrain, rigid mesh or collidable surface. Release the drag to keep the placement panel open, adjust its settings, then click a surface to place the first instance. With **Repeat placement** enabled, further viewport clicks stamp copies. **Finish / Cancel** or Escape ends the tool. Releasing over the viewport, the placement panel or empty space creates nothing and leaves the tool open.

Use **Yaw**, **Scale** and **Surface offset** to adjust placement. Each new asset starts at 1× scale. **cm to m (0.01x)** applies an explicit centimeter conversion; **1x** resets it. The world-size readout shows the current ghost bounds, including parent scale and yaw. Source geometry is not automatically resized based on its filename or apparent size. **Align to surface normal** is optional and off by default; existing authored rotation is preserved when it is off. **Place pivot on surface** bypasses the hierarchy's support bounds. **Snap world X/Z** rounds the target coordinates and queries the surface again; it requires an upward-facing surface. Each successful stamp has its own undo entry.

Placement starts at the scene root. **Parent to selection** captures the current selection as parent; **Scene root** clears it. Rotated and scaled parent transforms are handled in placement calculations. A deleted parent disables stamping until you choose another parent. Scene replacement, project changes, undo/redo scene restoration and entering play end the session.

Prefab stamps retain their source and transform overrides. Preview loads mesh geometry in its authored bind pose and support colliders; scripts, lights, audio, animation controllers and procedural effects appear only on actual instances. Skinned meshes and meshes with animation clips have a static bind-pose ghost. Model files use the same surface-placement session, preferring the editable mesh beside the source while retaining importer material bindings. Import a source model first; unimported models report an error. Mesh/model stamps retain a sibling animation asset when available.

## Input mappings

Open a `.plutoinput` asset to edit it in the **Input Mapping** panel. The panel edits the
JSON document in place, so fields and values it does not list survive saving. An unlisted
key shows as "(unlisted)" and is not rewritten. A file that is not valid JSON is shown
read-only, so it can never be overwritten with an empty mapping. Saving writes a temporary
file and then replaces the asset; **Revert** reloads it.

- **Filter** matches action names and binding labels.
- **Listen** on a binding assigns the next key or gamepad button you press (Esc cancels).
  Mouse buttons and axes are chosen from the lists.
- **Duplicate Action** copies an action and its bindings.
- **Trigger** on a binding chooses Press (default), Tap, Hold or MultiTap and shows only that
  kind's settings (max hold, hold time, presses, window, Exclusive). Press bindings are saved
  without a trigger; changing the kind drops settings the new kind does not read.
- **Mapping Report** lists empty or duplicate action names (the runtime resolves actions by
  name), gamepad buttons and keys no action uses (candidates for a new action), and inputs
  shared by several actions. Sharing is often intentional, such as a menu action on the same
  button as a gameplay action, so it is reported rather than rejected. An input whose bindings
  all use different triggers (tap vs hold, single vs double tap) is marked "told apart by triggers".

## Top-down maps

**Scene > Bake Top-Down Map** turns the open scene's solid box colliders into a north-up
outline image (`Assets/Maps/<Scene>.tga`) and a layout (`<Scene>.plutomap`). Thin or flat
slabs become faint floors, triggers and entities tagged `MapIgnore` are skipped, and the result
is cropped to the navigation mesh when the scene has one. Both files are registered and added
to the build's always-include list. `PlutoGEBakeMap <project.plutoproject> <scene>...` does the
same headlessly. `PlutoGERenderSceneShot <root> <scene> <out.tga> --top-down <scene>.plutomap`
renders a lit orthographic image of the same square. See the RmlUi authoring guide's
"Tactical maps" section for runtime use.
