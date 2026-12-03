# RocketLeg

RocketLeg is a two-player car-football sample for PlutoGE, played on one
machine or online: timed matches with kickoffs, boost, aerials, dodges,
supersonic demolitions and golden-goal overtime, in a lit stadium with a
native-UI HUD, main menu, pause menu and settings. The geometry is generated
(`generate_arena.py`) or built in; the surface textures are CC0 photo-scanned
sets from ambientCG (see [Stadium surfaces](#stadium-surfaces)).

## Play

1. Build `RocketLeg.Scripts.csproj` (or use **Runtime -> Build Scripts**).
2. Open `RocketLeg.plutoproject` in PlutoGEEditor.
3. Open `Scenes/MainMenu.plutoscene` (the startup scene) and press **F5**.
   Opening `Scenes/Main.plutoscene` and pressing F5 skips the menu and starts a
   local match.

The main menu offers **Play Local** (two players on one machine),
**Host Online Match**, **Join Online Match**, **Settings** and **Quit**. Menus
work with the mouse, the keyboard (arrows, Enter, Esc) or a gamepad (d-pad,
A, B).

### Controls

| Player | Drive / steer | Air pitch / yaw | Air roll | Boost | Jump / flip | Powerslide |
|---|---|---|---|---|---|---|
| Blue | W/S and A/D | W/S and A/D | Q/E | Left Shift | Space | Left Ctrl |
| Orange | Arrow keys | Arrow keys | Comma/Period | Right Shift | Enter | Right Ctrl |

Gamepads are assigned by player: controller 1 controls Blue and controller 2
controls Orange. Right trigger drives forwards and left trigger brakes/reverses.
The left stick steers left/right and pitches up/down in the air. Hold left bumper
to powerslide on the ground or change stick left/right from yaw to free air roll
in the air. A jumps, B boosts, and X air-rolls right.

Press jump a second time within **1.25 seconds** of the end of a jump: a
centred stick performs a double jump; a stick direction (or air roll) performs a
forward, backward, side or diagonal flip. A car that leaves a surface without
jumping (driving off a wall, a ball touch) keeps its flip until it lands, as in
Rocket League. Holding jump does not repeat it. The second jump/flip is spent
once used and is restored when **at least three of the four wheels** touch a
surface or the ball. Two wheels or a body-only ball collision cannot reset it.
Tap jump for a hop; hold it for up to 0.2 s to jump higher. Throttle still
nudges the car forwards in the air. Each player's boost gauge shows flip
availability/countdown, powerslide, supersonic and demolition state.

### Handling

Ground and air handling replicate Rocket League's, using RocketSim's constants and RLBot's measurements. Distances
are scaled by this car's 36 m/s top speed against RL's 2300 uu/s (1 uu = 1.565 cm), and times are RL's.

- **Turning** follows RL's curvature against speed: about 2.3 m radius when nearly stopped, 4 m at 8 m/s, 10 m at
  top drive speed and 18 m at full boost. The car carves a line instead of spinning out.
- **Steering** is linear and immediate, as in RL: a third of the stick turns a third as hard, and a key press is
  full lock at once (only the tyres' yaw response smooths it in). `steeringExpo`, `airInputExpo` and the
  `steerRiseRate`/`steerReturnRate` ramp are still there if you want a softer response, but they are off.
- **Powerslide** builds over 0.2 s and lets go over 0.5 s, so grip comes back gradually after a slide. It turns
  slightly wider than normal when nearly stopped, but about 1.6x tighter at mid speed and 2.4x near top speed,
  so it swings the car round at speed.
- **Tyre slip**: grip falls to a fifth as the car moves sideways (RL's friction curve), so a car that lands or
  slides sideways keeps sliding instead of snapping straight.
- **Throttle** gives 25 m/s² at rest, fading linearly to a tenth just short of the 22 m/s drive limit. Throttle
  against the motion brakes at a full 55 m/s², however lightly pressed. Letting go coasts down at a constant
  8.2 m/s². Boost counts as full throttle and adds 15.5 m/s² on the ground (16.6 in the air) up to 36 m/s.
  Supersonic starts at 34.4 m/s and is kept down to 32.9 m/s.
- **Jumps**: a 4.6 m/s impulse, then 22.8 m/s² while jump is held, for up to 0.2 s (at least 0.025 s). A tap
  hops about 1.3 m and a full hold reaches about 3.6 m. A double jump is another 4.6 m/s.
- **Air control** is RL's: pitch 12.5, yaw 9.1 and roll 38.3 rad/s², up to 5.5 rad/s. A held input keeps
  rotating. Released pitch and yaw damp at 2.9/s and 1.9/s, so the car drifts to a stop over about a second
  rather than stopping dead. Roll always damps (4.8/s). Air throttle nudges the car at 1 m/s².
- **Dodges** follow Rocket League's, using the values RocketSim (an open
  recreation of its physics) uses. Times and spin rates are RL's; speeds are
  scaled by this car's 36 m/s top speed against RL's 23 m/s.
  - **Direction** comes from the stick when jump is pressed: stick forward/back
    flips forward/back, and yaw and air roll both flip sideways. A second jump is
    a flip once |yaw| + |pitch| + |roll| reaches 0.5, otherwise a double jump.
  - **Push**: 7.8 m/s along the car's heading flattened to the ground, so a
    nose-up car still dodges forwards. Side dodges grow to 1.9x at top speed.
    A dodge against the car's motion counts as backward: it grows to 2.5x at top
    speed and is always 16/15 stronger, so a back flip at speed brakes hard.
  - **Spin**: the dodge drives its spin (capped at 5.5 rad/s) for 0.65 s and
    takes air control away meanwhile. The car keeps turning as that spin is
    damped, so a dodge turns most of the way round (about 250-270 degrees).
  - **Vertical speed**: the jump's rise carries on for 0.15 s, is damped away by
    0.21 s, and the dodge then hangs, damping any fall until it ends.
  - **Flip cancel**: pitch held against a forward or backward dodge removes that
    share of its pitch spin and hands back air control. Pulled back at once, a
    front flip keeps its forward speed and barely turns. A **half flip** is a
    back flip, cancelled after a beat with stick forward, then air-rolled upright
    (diagonal dodges keep their roll part when cancelled).
  - **Pitch lock**: pitch input does nothing during the dodge and for 0.3 s
    after it, so a held stick cannot add to the flip.
  - **Stall**: yaw against an equal air roll (with no pitch) is a dodge with no
    direction. It spends the dodge, does not push or spin the car, damps its
    vertical speed and leaves air control on.
- **Gravity** in the stadium is RL's, 10.17 m/s², for cars and ball (`Core/Gravity.cs`).
  The engine supplies 9.81 m/s² and each body adds the rest.
- **Stuck on the roof or a side?** Press jump, or just wait a second: the car
  hops and rolls back onto its wheels.

All keyboard and controller bindings are configured in
`Assets/Input/RocketLeg.plutoinput`. The car, camera, and match scripts reference
that asset through an Input Mapping Asset field in the scene.

Press **Esc** (or Start) for the in-match menu, **R** to restart the match
(local play and the host only) and **H** (or Back) to show or hide the controls
panel.

### Camera

| Action | Keyboard | Gamepad (controller 1) |
|---|---|---|
| Ball cam (toggle, or hold: see settings) | C | Y |
| Rear view (hold) | X | Right stick click |
| Swivel round the car | | Right stick |
| Cycle view: player / overview | V | D-pad up |
| Switch the followed car | Tab | |

- **Car cam** sits behind the car along the surface it drives on, so it stays
  behind the car up and down the walls too. It never rolls: the horizon stays
  level on the floor, the walls and in the air. On the ground it follows the
  car's nose; in the air it faces the direction of travel, so air rolls, spins
  and flips leave the view alone until the car lands. Like the real thing, the
  camera may pass outside the arena: the walls and ceiling are one-sided, so
  they disappear from outside rather than pushing the camera in close. It stops
  2.3 m behind the net, short of the stands.
- **Ball cam** swings round the car (never through it) so the car is between
  the camera and the ball, backing off as the ball climbs. It works across the
  arena rather than along the car's surface, so with the car on a wall the
  camera goes behind the net and looks through it at the car and the ball. The kickoff starts
  in ball cam or car cam per the settings.
- **Rear view** looks back past the car's nose while held. **Swivel** orbits the
  camera round the car and springs back when the stick is released.
- **Overview** is a broadcast camera high on the sideline tracking the ball:
  handy when two players share the screen.
- The field of view widens while the followed car boosts or is supersonic.
  Goals, demolitions and hard hits shake the camera (it can be turned off).
  When the followed car jumps across the arena (a kickoff, a respawn) the
  camera cuts to it; while it is a wreck the camera watches the ball.
- A small tag above the bottom hint names the current camera mode.

## Match rules

- Matches last **5:00**. Each kickoff counts down 3-2-1 from one of five
  mirrored positions (two diagonal, two off-centre, one straight back), so both
  cars are always equidistant from the ball.
- The clock starts with the first touch after each kickoff. At 0:00 play
  continues until the ball next touches the floor.
- A tied match goes to **golden-goal overtime**: the clock counts up and the
  next goal wins.
- The whole ball must cross the goal line. The last car to touch it gets the
  goal (or an own goal). The ball bursts in the scoring team's colour, and cars
  can keep driving for three seconds. Then the goal is replayed (see
  [Goal replays](#goal-replays)) before the next kickoff.
- Hitting an opponent nose-first at **supersonic** speed (34.4 m/s or more, shown by
  a white trail) demolishes it. The wreck respawns near its own goal after three
  seconds with a full tank.
- Slower nose-first hits (closing at 6 m/s or more) **bump** the other car: on
  top of the collision it is knocked away from the hitter and lifted, by about
  half the closing speed (`bumpMinimumSpeed`, `bumpStrength`, `bumpLift` on the
  cars). Team-mates bump each other too.
- A touch that sends the ball on target for the opponent's goal is a **shot**; a
  touch on a ball that was going into the toucher's own goal is a **save**. Both
  show in the event feed. "On target" follows the ball's flight under stadium
  gravity, with floor bounces, for three seconds (`Match/GoalPrediction.cs`);
  balls that would only go in off a wall do not count. Every goal counts as a
  shot.
- Players earn **points**: goal 100, save 50, demolition 25, shot 20, touch 2.
  The end-of-match card shows each player's score, goals, shots, saves and
  demolitions, and names the winner MVP.

## Goal replays

After each goal's three-second celebration, play is held for a **7-second goal
replay** (`goalReplaySeconds` on the Match Manager; 0 turns replays off):

- The build-up plays at normal speed, filmed from behind the scorer the way
  their ball cam shows it. When nobody on the scoring team touched the ball (an
  own goal), the camera follows the ball instead.
- 0.8 s before the goal the camera cuts to an angle in front of the goal and
  the replay drops to 40% speed until 0.3 s after the goal. The explosion
  plays again as the ball crosses, then a short tail runs at normal speed.
- Cars show their recorded boost flames, wheels, supersonic trails and
  demolitions. The HUD shows a blinking **REPLAY** tag (with SLOW MOTION) and
  hides the boost gauges.
- **Jump skips it.** In a local match one press from any player skips. Online
  every player must vote: the prompt shows the votes so far (1/2), and the
  replay ends for everyone once all have voted.

It works the same in every session:

| Piece | Role |
|---|---|
| `RocketLegMatch` | Owns the flow: the `MatchPhase.Replay` phase freezes the cars and ball, and the time left and skip votes (`ReplaySkipVote`) travel in `MatchSnapshot.Replay`, so clients follow the host's replay and skip. |
| `IReplayFeed` | What each machine records. Local play and the host record their simulated world every frame (`LiveWorldFeed`). A client records the host's snapshots (`SnapshotReplayFeed`), so its replay shows the authoritative match, not its own prediction. |
| `ReplayBuffer` | The last 14 s of frames. The goal is the last moment the ball was in play. |
| `ReplayTimeline` | Fits the replay to the time the match holds: it keeps the slow-motion finish and trims the build-up, using only what was recorded. |
| `ReplayStage` | Turns the scene's own cars and ball into puppets (`BeginPuppet`: no simulation, no collisions, recorded `PresentedStatus`) and hands them back afterwards. |
| `ReplayCamera` | Takes the camera from the chase camera and frames `IReplayShot`s (`ChaseShot`, `BallShot`, `GoalShot`). |
| `ReplayDirector` | Ties these together and asks the session to skip (`IArenaMode.RequestReplaySkip`). |

A new camera angle is an `IReplayShot`, and different pacing is a
`ReplayPacing`.

## Scene structure

- A panelled physics ball (2.86 m across, RL's 91.25 uu radius) with a faint ball-sized circle on the pitch under it (its x/z), hidden over the banks and walls
- Two rigidbody cars with a generated low-poly body, glass, trim, spinning and
  steering wheels, a team-coloured boost flame and a supersonic trail. Each car picks one of RL's six
  hitbox types with its `hitbox` field (Octane, Dominus, Plank, Breakout, Hybrid, Merc; `Car/CarHitbox.cs`),
  which sizes and places its collision box when it spawns: Octane is 1.85 x 1.32 x 0.57 m (RL's
  118 x 84 x 36 uu), Dominus and Plank are longer and flatter, Merc is tall. Blue drives an Octane and
  Orange a Dominus. The wheels and suspension are shared, so the types differ only in the box.
- RL's weights: 180 kg cars and a 30 kg ball
- An enclosed stadium proportioned like RL's standard arena at the handling scale (1 uu = 1.565 cm):
  160 x 128 m between the walls (146 x 114 m floor) and 32 m high, with 28 x 10 m goals 13.8 m deep,
  recessed in tinted glass with team-coloured goal lights. Boost pads and kickoff spots are scaled
  with the field. `Scripts/Core/ArenaLayout.cs` holds the dimensions. The banks are cut
  away in front of each goal; curved cheek plates close the cut's sides flush
  with the bank, and a glowing team frame outlines the mouth in the end wall.
- Seven-metre concave floor/ceiling banks and 12 m rounded plan-view corners
- Walls and ceiling of translucent diamond netting (`Shaders/ArenaNet.plutoshadergraph`: the
  `Textures/ArenaNet.png` net projected from world position, since the shell mesh has no UVs),
  one-sided so it vanishes when the camera is outside the arena
- Team-tinted field halves, field markings, and emissive trim strips along each
  team's half of the walls
- Stadium scenery outside the glass (the `Set Dressing` group): a two-tier
  seating bowl with team-coloured seats and a crowd leaning to each half's
  colours, LED ribbons, a roof ring with floodlights, big screens over the ends,
  a lit facade, a paved concourse and a city skyline. It is visual only: no
  colliders, and shadowless apart from the roof, which shadows the stands and
  the edge of the pitch. It is Static and lightmapped at a quarter of the arena's
  texel density (Lightmap Scale 0.25); the far plaza and skyline are Static with
  Lightmap Scale 0.
- Third-person chase/ball camera
- Baked arena lighting: the pitch, banks, goals, goal frames and boost pads are
  lightmapped (bounce light and the sun's static shadows), while the cars and
  ball are lit by the realtime sun and cast realtime shadows. The sun is
  **Mixed** and the Baked Lighting object uses **Moving Objects Only
  (Shadowmask)**. The Ambient Light Volume is off: it gives moving objects baked
  bounce light and the goal roofs' shade, but costs 6-8 ms per frame on the
  target iGPU. Re-bake with Scene > Lighting > Bake Lighting after moving
  static geometry. The banks, field lines and wall trims bake at half texel
  density (Lightmap Scale 0.5) so the pitch keeps most of its resolution. Their
  models' import settings generate lightmap UVs, which needs project format 2
  (`PLUTOPROJECT 2`). Under shadowmask every static mesh that can be in shadow
  needs lightmap texels (or the ambient volume): one with Lightmap Scale 0 shows
  static shadows only in patches around the cars.
- Native-UI HUD (see below)

All gameplay tuning values are serialized fields and can be changed in the
Inspector after selecting a car or the Match Manager.

## Boost and stadium

Each car starts with 100 boost. Holding boost spends 25 points per second, even
at the speed limit; an empty tank supplies no thrust. Six **big pads** (corners
and midfield sides, with a floating orb) fill the tank and recharge after 10 s;
twenty-four **small pads** add 12 and recharge after 4 s. Pads dim when collected and
recharge only during live play. Full cars leave pickups for the other player.
Kickoffs, rematches and respawns refill the tank; kickoffs also reset all pads.

Car touches give the ball an extra "hit assist" impulse proportional to the
closing speed, aimed partly along the car's travel. A hit's power therefore
depends on how fast the car arrives rather than on the car/ball mass ratio.

Cars ride on four raycast spring/damper contacts. A smaller, low-friction chassis
box handles car/ball impacts while the suspension keeps the belly clear of the
track. Visible wheels follow the suspension travel, and the front wheels turn.
The scripts never overwrite the cars' or ball's Collider and Rigidbody values:
edit size, centre, mass, drag, friction and bounce on the components. The car
reads its collider box for rotational inertia. It warns if Angular Drag is above
0 or Friction above 0.2, since its handling relies on both staying low.
Steering drives yaw towards the curvature target, and authority scales with the
number of front tyres in contact, so a car on its rear wheels alone cannot turn.
Tyre grip acts along the chassis axes and only removes side-slip. Powerslide
reduces rear grip more than front grip, letting the rear slide while the front
holds the line. The pure handling maths is in `Car/CarHandling.cs`.
Surface alignment and curvature support carry the car through banks and walls.
Ceiling-facing surfaces release suspension and alignment: the car retains its
momentum and **falls from the ceiling** under gravity.
Jumping pushes away from that surface and temporarily disables suspension, so
wall jumps detach cleanly. Airborne cars retain gravity and manual air control.
These are genre-style arcade controls with their own tuning, not a
reproduction of any particular game's vehicle physics.

The stadium shell is a thin triangle mesh. A body whose centre crosses it,
such as a car crawling over the roof edge, would be pushed out of the wrong side.
`ArenaLayout.TryContain` describes the shell's profile, and the car and ball use
it as a safety net to return to the inside. A solid slab above the roof backs
the mesh up.

The engine now sizes continuous-collision sweep spheres to fit the actual
collider and centre of mass, including thin box chassis. Rebuild/restart the
editor after updating the engine. Suspension, steering, and adhesion settings
are exposed on each car's script in the Inspector.

The stadium uses the engine's existing static Mesh collider
support (Bullet concave triangle meshes), sharing geometry with the visuals.
Run `python samples/RocketLeg/generate_arena.py` to regenerate every procedural
mesh (stadium, field lines, trims, car, ball) and the generated scene entities:
stadium pieces, pads, effects, and the car and ball visual rigs. Generated
entities carry the `generated` tag and are replaced on each run. Everything else
(cars, ball, match, camera, HUD, your own additions) is kept with its tuning.
Missing materials are created, but existing ones are never overwritten.

A full run lays the generated entities out flat and gives them new IDs, which
loses hand organisation of them (such as the `Arena`, goal and `Boost Pads`
groups) and invalidates the baked lighting. To change only meshes, run it with
`--meshes-only`. To also refresh the stadium scenery, use `--set-dressing`, which
replaces just the entities tagged `set-dressing`; `--pitch-grass` does the same
for the pitch grass. Re-bake lighting after changing any static arena geometry.
ArenaShell and the car models have older import metadata that the command-line
importer refuses (`Persistent model correspondence is missing`), so after a
regenerate keep their previous `.glb` files or reimport them in the editor.

## Stadium surfaces

The arena's materials use CC0 textures from [ambientCG](https://ambientcg.com)
(public domain: no attribution required, kept here for reference), 1K JPG,
colour and OpenGL normal maps (plus roughness where noted), in
`Assets/Textures/Surfaces`:

| Material | Texture set | Notes |
|---|---|---|
| FieldBlue / FieldOrange, GoalFloorBlue / GoalFloorOrange | Grass001 | Team-tinted turf; the goal floors have their own UvScale for the smaller cube |
| Wall (banks, goal cheeks) | MetalPlates006 | Diamond plate |
| StandConcrete, Skyline | Concrete034 | |
| RoofSteel | CorrugatedSteel005 | With roughness map |
| StandSeatsBlue / StandSeatsOrange | Plastic010 | With roughness map |
| Paving (concourse) | PavingStones070 | |
| Plaza | Asphalt031 | |

Material Color tints the texture (values above 1 are deliberate: the grass and
diamond-plate textures are dark). Roughness maps multiply the material's
Roughness and these sets average about 0.5, so most materials leave the map out
and keep a constant roughness. The generated meshes carry UVs in metres (a
world-space box projection; the banks run round the arena and up the curve), so
a material's UvScale is repeats per metre. The pitch halves and goal floors are
built-in cubes, whose UvScale is their size over the 2.5 m tile.

### Pitch grass

The pitch also grows real grass blades: the engine's Detail Grass on **flat
ground** (no terrain), one `DetailGrassComponent` per half (`Pitch Grass`
group). Each grows a short lawn (5-10 cm, 16 ten-blade clumps/m², fading out by 40 m;
about 1.4 ms of GPU time on a Vega 8 iGPU, against 21 ms for the engine's Lawn preset)
over its half's floor, masked by `Textures/PitchGrassBlue.png` /
`PitchGrassOrange.png` so the field lines and boost pads stay clear. The masks
and the entities come from `generate_arena.py` (`--pitch-grass` replaces just
those entities). The **Pitch Grass** graphics setting turns it off
(`Arena/PitchGrassSetting.cs` deactivates the group's children); the textured
turf stays either way. The engine's quality tiers also thin it (Low and Medium
scale density and distance).

## Effects

Boost is a team-coloured flame of glowing streaks around a white-hot core, with thin smoke trailing behind
(`CarVisuals` adds the core and smoke under each car's `Boost Flame`). A goal sets off a flash, a fireball and
sparks in the scorer's colour, lit smoke and drifting embers (`Ball/GoalExplosion.cs`). Hard hits throw sparks,
dust and a flash: cars on the arena, cars on cars, and cars on the ball (a burst in the toucher's colour), reported
by `CarVisuals`, and the ball on the arena, reported by `RocketBall`. `Effects/ImpactEffects.cs` holds the
thresholds and pools the emitters. Goal replays move bodies kinematically and can raise fewer contacts, so they
may show fewer impacts than live play.

The effects, their glow materials (`Materials/Fx*`) and soft sprite textures (`Textures/Fx*`) come from
`python samples/RocketLeg/generate_effects.py` (numpy and Pillow). It keeps asset IDs but overwrites edits made to
those files in the editor, so tune the values in the script.

## HUD

The HUD is built in code with the native UI (`Scripts/UI`) on the `HUD`
entity's canvas. Its look comes from `Assets/UI/Themes/RocketLeg.plutotheme`,
so colours, fonts and corner radii can be restyled in the UI Theme Editor
without touching code. It shows:

- the scoreboard and clock (with KICKOFF / OVERTIME / FINAL captions)
- a radial boost gauge for each player on this machine, with a car status line
  (online, nobody sees the opponent's boost)
- centre banners for the countdown, GO, goals and own goals
- the goal replay overlay: REPLAY tag, slow-motion note and skip prompt with votes
- an event feed for goals, demolitions, shots and saves
- the controls panel, which closes after ten seconds of play or on **H**
- the end-of-match card

Online, a session line in the top-left corner shows hosting or connection
state, the live ping (see [Ping](#ping)), and whether the match is waiting for an
opponent, and the boost gauge carries the player's name.

`RocketLegHud` only presents state. It reads the session's `IMatchState`
(`Snapshot`, `PhaseChanged`, `GoalScored`, `Demolition`), so it works unchanged
whether this machine runs the match or mirrors a host's.

## Online play

One player hosts and the other joins:

- **Host Online Match**: enter a name and port (default 7777) and start. The
  host drives the blue car. Others join with the host's IP address and port;
  across the internet, forward the port (TCP) on the router and allow the game
  through the firewall. The match restarts from a kickoff whenever a player
  joins.
- **Join Online Match**: enter a name, the host's address (an IP, a host name,
  or `host:port`) and the port, then **Connect**. Connection errors ("No match is
  hosted at...", "The match is full.", version mismatch) show on the page.
- **Dedicated server**: the project's Dedicated Server settings use the arena
  scene and the five simulation scripts, so **Build > Dedicated Server** produces
  a headless host with no local player (port from `ROCKETLEG_PORT`). To run one
  from source:
  `PlutoGEServer.exe --project samples/RocketLeg/RocketLeg.plutoproject`.

Leaving (pause menu **Leave Match**) returns to the main menu; if the host
leaves, clients return to the menu with the reason. A local match pauses while
its menu is open; an online match keeps running, and only this player's controls
are held.

Launch options skip the menu, which is handy for testing: set `ROCKETLEG_MODE`
to `local`, `host`, `join` or `server`, plus `ROCKETLEG_ADDRESS`,
`ROCKETLEG_PORT` and `ROCKETLEG_NAME` as needed.

### How it works

The host is authoritative: it runs the physics and the rules, drives each
remote car from the input its client sends, and streams snapshots (60 per
second, about 280 bytes each) over the engine's TCP transport. Clients
predict their own car and the ball and roll back on divergence (below). Clients
acknowledge snapshots in their input messages; a client more than two seconds
behind (loading, a long hitch) gets no more until it catches up, so a stall
cannot overflow its receive queue.

### Rollback prediction

A joining player plays in the present, not a round trip behind
(`Net/RollbackPrediction.cs`):

- **Own car and ball** simulate locally with real physics, so driving answers at
  once and touching the ball reacts immediately, hit assist included.
- **Every fixed step is recorded**: the car's input and the state of the car and
  ball (`Net/RollbackHistory.cs`).
- **Each snapshot is placed on the client's timeline.** Inputs carry sequence
  numbers, and snapshots echo each driver's last input and how long the host has
  applied it. The input's send time plus that age is the client moment the
  snapshot describes, so latency cancels without synchronised clocks
  (`ServerClock`).
- **On divergence it rolls back.** If the car or ball differs from the recorded
  step at that moment by more than a few centimetres, a few degrees or about
  1 m/s (a different contact, a boost pickup, the other player's hit), both rewind
  to the host's state and the recorded steps replay to the present with the
  engine's `Physics.Resimulate`, re-running contacts and hit assists. A typical
  rollback replays one round trip's worth of steps (4–12 at LAN-to-200 ms pings).
- **The other cars** are extrapolated from their newest snapshot to the present,
  posed with their velocity before every physics step (recorded or replayed),
  so the predicted ball bounces off them where they are now. They keep dynamic
  bodies without gravity, so a bump pushes the own car as the host's equal-mass
  collision does; whatever the step does to them is replaced by the next pose.
  A bump knock on the own car is predicted; the other car's is the host's.
- **Demolitions by the own car are predicted**: the wrecked car turns into a
  ghost (its collider off) from that step until the host confirms the
  demolition, so the car drives on through as it does on the host instead of
  bouncing off and snapping. If no confirmation comes within 0.5 s it is solid
  again.
- **Corrections are smoothed on screen**: each car's and the ball's
  `Visual Root` carries the jump and eases it out over about 0.1 s.
- **While the host holds something** (car frozen at kickoff, demolished, match
  over; ball frozen at kickoff or parked after a goal) it follows the host's
  newest state, and prediction resumes from it when released.

Match state, pads and goal and demolition events apply as soon as the snapshot
that reflects them is reconciled.

Limits: the other player's inputs are not predicted, only their motion. Long replays through
contacts drift slightly because Bullet keeps its contact caches across a rewind
(about 6 mm over 30 steps in the driving tests), and the next snapshot corrects
that.

To compare, untick **Client Prediction** on the `Session` entity's
`ArenaSession`: every car and the ball then become replicas played back about
60 ms in the past, and the own car answers one round trip plus that delay late.

### Ping

The session line in the top-left corner shows the live round trip, measured
twice a second and coloured green (under 60 ms), amber (under 130 ms) or red. A
client sees its own ping; the host sees the slowest joined player's, labelled
with their name, because clients report their measurements in their ping
messages. The pause menu shows it too.

## Settings

Settings are shared by the main and pause menus and saved to
`settings.json` in the per-user project data folder
(`%LOCALAPPDATA%/PlutoGE/RocketLeg`). Tabs:

- **Graphics**: quality (Default keeps the scene's authored look; Low to Ultra
  use the project's presets), shadows, ambient occlusion, global illumination,
  reflections, volumetric lighting, contact shadows, bloom, motion blur, depth
  of field, pitch grass, upscaling (FSR 2 or DLSS where supported). Changing
  one of the preset's options turns it into Custom (pitch grass is not part of
  the presets).
- **Display**: fullscreen, VSync, frame-rate limit (built games; the editor
  ignores these).
- **Audio**: master volume.
- **Camera**: field of view, distance, height, angle, stiffness (how firmly
  the camera stays behind a fast car), swivel speed, transition speed (car cam
  to ball cam), ball cam button (toggle or hold), ball cam at kickoff, roll on
  walls, camera shake.
- **Gameplay**: show the controls at the start.

Changes apply immediately and are saved when the settings screen closes.

## Scripts

| Folder | Responsibility |
|---|---|
| `Car` | `ArcadeCarController` (physics, boost, jumps, supersonic, demolition, bumps; replica and replay-puppet modes), `CarInput`/`ICarInputSource` and `ActionMapCarInput` (where driving input comes from), `CarStatus` (the state presentation reads), and `CarVisuals` (wheels, flame, trail, burst), which only reads the car's `PresentedStatus` |
| `Ball` | `RocketBall` (limits, hit assist, last touch; replica mode; meshes under its `Visual Root`), `BallMarker`, `GoalExplosion` |
| `Arena` | `BoostPad` |
| `Match` | `RocketLegMatch` (rules, clock, shots and saves), `GoalPrediction` (is the ball going in?), `IMatchState` (what presenters read), `ReplicatedMatch` (a client's view of the host's match), `KickoffLayout` (mirrored spawns), shared match types |
| `Camera` | `RocketChaseCamera` (car/ball cam, rear view, swivel, overview), `CameraShake` (jolts from arena events) and `CameraMath` (aiming and smoothing shared with the replay camera) |
| `Replay` | Goal replays: `ReplayDirector`, `ReplayBuffer`, `ReplayTimeline`, feeds, `ReplayStage`, `ReplayCamera` and its shots (see [Goal replays](#goal-replays)) |
| `Session` | `ArenaSession`, the arena's composition root; one `IArenaMode` per kind of session (`LocalArenaMode`, `HostArenaMode`, `ClientArenaMode`); `ArenaWorld` (replicated objects in a stable order), `PlayerRoster`, `GameSession` (menu-to-arena hand-over) and `LaunchOptions` |
| `Net` | The wire protocol (`NetProtocol`, `PacketCodec`, `WorldSnapshot`), `MatchServer`, `MatchClient`, `SnapshotTimeline` (interpolated playback without prediction), `RemoteCarInput`, and rollback prediction (`RollbackPrediction`, engine-free `RollbackHistory`, `ServerClock`, `BodyExtrapolation`) |
| `Settings` | `GameSettings` (saved data), `SettingsService` (load, change, save), `SettingsApplier` (pushes to the engine) and `SettingsCatalog` (every option; the settings screen is generated from it) |
| `Core` | Stadium layout, gravity, teams and `PlayerInputGate` (holds gameplay input while a menu has the controls) |
| `UI` | `RocketLegHud` presenter, one view class per widget, and the `Kit` node/screen helpers |
| `UI/Menus` | `MainMenu` and `PauseMenu` controllers, their pages, `SettingsPage`, `MenuStack`/`MenuPage` navigation and `MenuKit` controls (buttons, toggles, sliders, dropdowns, text fields) |

Extending it:

- **A new session kind** (bots, more local players online) is a new
  `IArenaMode`; the HUD, cars and menus do not change.
- **A new setting** is a property on `GameSettings`, an entry in
  `SettingsCatalog` and, if the engine needs telling, a line in
  `SettingsApplier`.
- **A new replicated value** goes in `CarStatus` or `WorldSnapshot` (bump
  `NetProtocol.Version`); **a new one-off event** is a `MatchEventKind`.
- **More cars** need only more `car`-tagged cars in the scene: roster slots
  follow them, in team then player-number order.

### Driving regression checks (Windows GCC build)

Run `powershell -ExecutionPolicy Bypass -File samples/RocketLeg/Tests/run.ps1` from the repository root
after building the engine. This runs the production car controller in a headless
Bullet host against the actual stadium GLB triangles. It checks suspension ride
height, boosted/unboosted wall driving at 60/120 Hz, ceiling release, rounded
corners, wall jumps, Rocket League dodges (impulse scaling, vertical damping, flip
cancel, pitch lock, half flip, stall, window and its expiry), three-wheel floor/ball resets,
front-wheel steering, powerslide, airborne gravity, boost limits, variable jump
height, supersonic entry/exit, demolition respawn, carving at top speed without spin-out,
air-control settling, shell containment, stadium gravity, hard landings at
the speed cap and turtle righting. It also checks that every car in
`Main.plutoscene` uses the collider it models (a box enclosing the chassis
origin, where the wheel rays start). Engine CCD sizing has a separate
`PlutoGEColliderCcdTests` CTest target.

The driving checks also cover rollback: they drive with steering, boost, a jump, a
dodge and a powerslide, rewind 12 and 30 steps, replay the recorded inputs, and
require the replay to land where the run did (0.2 mm and 6 mm), proving that the
car's captured simulation state is complete. They also check that a goal-replay
puppet stops simulating and colliding, shows the recorded state, and is handed
back intact.

### Online play checks

`dotnet run --project samples/RocketLeg/Tests/Net/RocketLeg.NetTests.csproj -c Release`
compiles the game's scripts against the built ScriptCore and checks every
message codec (round trips, truncation, malformed and non-finite data, name
sanitising), snapshot playback (interpolation, late packets, resync), remote
input expiry, rollback history (step stamps, window, nearest step), the server
clock mapping (jitter, stalled echoes), extrapolation and divergence tolerances,
ping reports, goal replays (recording window, sampling, teleports, finding the goal,
timeline pacing and trimming, skip votes, the skip message), menu address
parsing, and `MatchClient` against a scripted host
over real TCP (handshake, roster, snapshot acknowledgement, rejection, bad data,
dropped connections).
