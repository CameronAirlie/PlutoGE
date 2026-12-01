using System.Numerics;
using System.Text.Json;
using RocketLeg.Scripts;
using PlutoGE.ScriptCore;

try
{
static void Check(bool ok,string message) {if(!ok)throw new Exception(message);}
// Read actual GLB stadium triangles, bypassing only the renderer/import cache.
var vertices = new List<float>();
foreach(var name in new[]{"ArenaBanks","ArenaShell","GoalCheeks"}) {
 var bytes=File.ReadAllBytes(Path.Combine(args[0],name+".glb"));
 int jsonLength=BitConverter.ToInt32(bytes,12), binaryOffset=28+jsonLength;
 using var doc=JsonDocument.Parse(bytes.AsMemory(20,jsonLength)); var root=doc.RootElement;
 var views=root.GetProperty("bufferViews");
 int positions=binaryOffset+views[0].GetProperty("byteOffset").GetInt32();
 int indices=binaryOffset+views[2].GetProperty("byteOffset").GetInt32();
 int count=root.GetProperty("accessors")[2].GetProperty("count").GetInt32();
 for(int i=0;i<count;i++) {int vertex=BitConverter.ToInt32(bytes,indices+i*4);for(int j=0;j<3;j++)vertices.Add(BitConverter.ToSingle(bytes,positions+vertex*12+j*4));}
}
Native.Initialize(vertices.ToArray(),vertices.Count,ArenaLayout.FloorHalfLength,ArenaLayout.FloorHalfWidth,ArenaLayout.CeilingHeight);
const float WallStart=ArenaLayout.BankRadius+1;
ArcadeCarController Car(Vector3 position,CarHitbox hitbox=CarHitbox.Octane) {
 Native.SetRayMask(15);Native.SetBall(new(0,-100,0));
 Native.Clear(); Native.SetPosition(position); Native.SetRotation(0,1,0,0); Native.SetVelocity(Vector3.Zero);Native.SetAngularVelocity(Vector3.Zero);
 InputActionMap.Boost=false;InputActionMap.Jump=false;InputActionMap.Throttle=0;InputActionMap.Steer=0;InputActionMap.Pitch=0;InputActionMap.Roll=0;InputActionMap.Powerslide=false;
 var c=new ArcadeCarController();c.GameObject.Components[typeof(RigidbodyComponent)]=new RigidbodyComponent();c.GameObject.Components[typeof(ColliderComponent)]=new ColliderComponent();
 typeof(ArcadeCarController).GetField("hitbox",System.Reflection.BindingFlags.NonPublic|System.Reflection.BindingFlags.Instance)!.SetValue(c,hitbox);c.OnCreate();c.InputSource=new StubCarInput();return c;
}
void Tick(ArcadeCarController c,float dt) {var b=c.GameObject.GetComponent<RigidbodyComponent>()!;b.SyncIn();c.OnUpdate(dt);c.OnFixedUpdate(dt);b.SyncOut();Native.Step(dt);}
// Inside the stadium shell (plan-view rounded wall, roof, or a goal), with a small margin.
bool InsideArena(Vector3 p) {
 const float cornerRadius=ArenaLayout.CornerRadius;
 if(p.Y>ArenaLayout.CeilingHeight+.5f||p.Y<-1)return false;
 if(MathF.Abs(p.Z)<ArenaLayout.GoalHalfWidth&&MathF.Abs(p.X)<ArenaLayout.GoalLine+ArenaLayout.GoalDepth+.5f&&p.Y<ArenaLayout.GoalHeight+.5f)return true;
 float dx=MathF.Max(MathF.Abs(p.X)-(ArenaLayout.FloorHalfLength-cornerRadius),0),dz=MathF.Max(MathF.Abs(p.Z)-(ArenaLayout.FloorHalfWidth-cornerRadius),0);
 return MathF.Sqrt(dx*dx+dz*dz)<cornerRadius+ArenaLayout.BankRadius+.5f;
}
// Shell containment: points on the play side are left alone, points past it come back.
Check(!ArenaLayout.TryContain(new(0,.34f,0),.4f,out _,out _) && !ArenaLayout.TryContain(new(0,15,ArenaLayout.FloorHalfWidth+ArenaLayout.BankRadius-.4f),.4f,out _,out _) &&
      !ArenaLayout.TryContain(new(ArenaLayout.GoalLine+3,2,0),.4f,out _,out _),"containment ignores legal positions and goals");
Check(ArenaLayout.TryContain(new(0,15,ArenaLayout.FloorHalfWidth+ArenaLayout.BankRadius+.3f),.4f,out var backInside,out var wallInward) &&
      MathF.Abs(backInside.Z-(ArenaLayout.FloorHalfWidth+ArenaLayout.BankRadius-.4f))<.01f && wallInward.Z< -.99f,"containment returns a car behind the side wall");
Check(ArenaLayout.TryContain(new(0,ArenaLayout.CeilingHeight+.2f,0),.4f,out var underRoof,out var roofInward) &&
      MathF.Abs(underRoof.Y-(ArenaLayout.CeilingHeight-.4f))<.01f && roofInward.Y< -.99f,"containment returns a car above the roof");
// Every car in the scene has a box collider (its hitbox type sizes it at runtime) and a known hitbox type.
var sceneCars=0;
foreach(var entity in File.ReadAllText(Path.Combine(args[0],"..","Scenes","Main.plutoscene")).Replace("\r","").Split("\nENTITY\t").Skip(1)) {
 var lines=entity.Split('\n');
 if(!lines.Any(line=>line.StartsWith("TAGS\t") && line.Split('\t').Skip(3).Contains("car")))continue;
 var name=lines[0].Split('\t')[3];
 var collider=lines.SkipWhile(line=>!line.EndsWith("\tColliderComponent\t1")).TakeWhile(line=>line!="END_COMPONENT")
  .Where(line=>line.StartsWith("PROPERTY\t")).Select(line=>line.Split('\t')).ToDictionary(fields=>fields[1],fields=>fields[3]);
 var hitboxField=lines.FirstOrDefault(line=>line.StartsWith("PROPERTY\thitbox\t"))?.Split('\t')[3]??"Octane";
 Check(collider["Shape"]=="0" && Enum.TryParse<CarHitbox>(hitboxField,out _),$"{name} has a box collider and a known hitbox type ({hitboxField})");
 sceneCars++;
}
Check(sceneCars==2,$"both scene cars are checked ({sceneCars})");
// Every hitbox encloses the chassis origin the wheel rays start from: a box floating above it let hard landings
// sink the wheels into the floor. Sizes are RL's (Octane 118 x 84 x 36 uu).
foreach(var type in Enum.GetValues<CarHitbox>()) {
 var (center,size)=CarHitboxes.Collider(type,ColliderComponent.ChassisScale);
 Check(center.Y-size.Y/2<0 && center.Y+size.Y/2>0,$"{type} hitbox encloses the chassis origin");
}
Check(MathF.Abs(CarHitboxes.SizeMetres(CarHitbox.Octane).Z-118.0074f*36/2300)<1e-4f &&
      CarHitboxes.SizeMetres(CarHitbox.Plank).Y<CarHitboxes.SizeMetres(CarHitbox.Merc).Y,"hitbox sizes follow Rocket League's");
// Each hitbox lands from a fall near the speed cap riding on its wheels, and jumps cleanly from the floor.
foreach(var type in Enum.GetValues<CarHitbox>()) {
 var lander=Car(new(0,8,0),type);Native.SetVelocity(new(0,-34,0));
 for(int i=0;i<180;i++)Tick(lander,1/120f);
 Check(lander.Grounded && Native.Position().Y>.27f && Native.Position().Y<.45f,$"{type}: a hard landing ends at ride height ({Native.Position().Y:0.00} m)");
 for(int i=0;i<60;i++)Tick(lander,1/120f);
 var rideHeight=Native.Position().Y;InputActionMap.Jump=true;float peak=0;
 for(int i=0;i<120;i++){Tick(lander,1/120f);if(i==24)InputActionMap.Jump=false;peak=MathF.Max(peak,Native.Position().Y);}
 Console.WriteLine($"{type}: ride height {rideHeight:0.000} m, jump peak {peak:0.00} m");
 Check(peak>3.2f && peak<4.2f,$"{type}: a held jump from the floor reaches full height ({peak:0.00} m)");
}
// A hard landing near the speed cap ends riding on the wheels, not with the chassis sunk into the floor.
foreach(float dt in new[]{1/60f,1/120f}) {
 var lander=Car(new(0,8,0));Native.SetVelocity(new(0,-34,0));
 for(int i=0;i<1.5f/dt;i++)Tick(lander,dt);
 Check(lander.Grounded && Native.Position().Y>.27f && Native.Position().Y<.45f,$"a hard landing ends at ride height ({Native.Position().Y:0.00} m)");
}
foreach(float dt in new[]{1/60f,1/120f})
foreach(bool boost in new[]{false,true}) {
 var c=Car(new(0,.75f,12));
 for(int i=0;i<2/dt;i++)Tick(c,dt);
 Check(c.Grounded && Native.Position().Y>.27f && Native.Position().Y<.45f,"stable suspension ride height");
 InputActionMap.Throttle=1; InputActionMap.Boost=boost;
 float maxY=0;bool wall=false,ceiling=false;
 for(int i=0;i<6/dt;i++) {
  var before=Native.Position();var beforeVelocity=Native.Velocity();
  Tick(c,dt); var pos=Native.Position();maxY=MathF.Max(maxY,pos.Y);
  if(!InsideArena(pos)) Check(false,$"car left the stadium at t={i*dt:0.00}s: {before} -> {pos}, velocity {beforeVelocity}, grounded={c.Grounded}");
  wall |= c.Grounded && pos.Y>WallStart && MathF.Abs(c.SurfaceNormal.Y)<.2f;
  ceiling |= c.Grounded && c.SurfaceNormal.Y<-.9f;
 }
 Console.WriteLine($"dt={dt}, boost={boost}: max height={maxY}, wall={wall}, ceiling={ceiling}, position={Native.Position()}");
 Check(wall,"drive from floor through concave bank onto vertical wall");
 // Roof contact deliberately releases the suspension now.
 Check(maxY>ArenaLayout.WallTop,"reach upper bank");
 Check(maxY<ArenaLayout.CeilingHeight,"stay inside the roof at top speed");
}

// Approach the rounded plan-view corner obliquely, not just a straight bank.
var corner=Car(new(34,.75f,15));
var cornerRotation=Quaternion.CreateFromAxisAngle(Vector3.UnitY,MathF.PI*1.25f);
Native.SetRotation(cornerRotation.X,cornerRotation.Y,cornerRotation.Z,cornerRotation.W);
InputActionMap.Throttle=1;
bool cornerWall=false;
for(int i=0;i<480;i++) {Tick(corner,1/60f);cornerWall |= corner.Grounded && Native.Position().Y>ArenaLayout.BankRadius && MathF.Abs(corner.SurfaceNormal.Y)<.3f;}
Check(cornerWall,"oblique rounded-corner traversal");

// Jump away from a vertical wall; suspension must not reattach immediately.
var jumper=Car(new(0,.75f,16));InputActionMap.Throttle=1;
for(int i=0;i<360 && !(jumper.Grounded && Native.Position().Y>WallStart && MathF.Abs(jumper.SurfaceNormal.Y)<.1f);i++) Tick(jumper,1/60f);
Check(jumper.Grounded && Native.Position().Y>WallStart,"wall jump setup");
var wallNormal=jumper.SurfaceNormal;InputActionMap.Jump=true;
Tick(jumper,1/60f);
Check(!jumper.Grounded && Vector3.Dot(Native.Velocity(),wallNormal)>4,"wall jump impulse away from surface");
for(int i=0;i<8;i++){Tick(jumper,1/60f);Check(!jumper.Grounded,"jump detachment lockout");}

var airborne=Car(new(0,10,0));
for(int i=0;i<12;i++)Tick(airborne,1/60f);
Check(!airborne.Grounded && Native.Velocity().Y < -1,"airborne gravity without surface magnetism");
for(int i=0;i<48;i++)Tick(airborne,1/60f);
Check(MathF.Abs(Native.Velocity().Y+Gravity.Stadium)<.6f,"cars fall at stadium gravity");

// Tyre grip removes side slip; steering reverses when driving backwards.
foreach(float drive in new[]{1f,-1f}) {
 var steering=Car(new(0,.75f,0));
 for(int i=0;i<90;i++)Tick(steering,1/60f);
 Native.SetVelocity(Native.Forward()*drive*8);InputActionMap.Throttle=drive;InputActionMap.Steer=.5f;
 for(int i=0;i<30;i++)Tick(steering,1/60f);
 Check(steering.Grounded && Native.AngularVelocity().Y*drive<-.1f,"forward/reverse surface steering");
}
var grip=Car(new(0,.75f,0));for(int i=0;i<90;i++)Tick(grip,1/60f);
Native.SetVelocity(new(5,0,0));for(int i=0;i<30;i++)Tick(grip,1/60f);
Check(MathF.Abs(Native.Velocity().X)<.3f,"lateral tyre grip");

// A stationary upside-down car must release the ceiling under gravity.
var roof=Car(new(0,ArenaLayout.CeilingHeight-.34f,0));Native.SetRotation(0,0,1,0);
for(int i=0;i<45;i++)Tick(roof,1/60f);
Check(!roof.Grounded && Native.Position().Y<ArenaLayout.CeilingHeight-2 && Native.Velocity().Y<-5,"ceiling falls rather than sticks");

void PressJump(ArcadeCarController c,float pitch=0,float steer=0,float dt=1/120f,float roll=0) {
 InputActionMap.Jump=false;Tick(c,dt);
 InputActionMap.Pitch=pitch;InputActionMap.Steer=steer;InputActionMap.Roll=roll;
 InputActionMap.Jump=true;Tick(c,dt);
 InputActionMap.Jump=false;InputActionMap.Pitch=0;InputActionMap.Steer=0;InputActionMap.Roll=0;
}
ArcadeCarController JumpFromFloor() {
 var c=Car(new(0,.34f,0));for(int i=0;i<30;i++)Tick(c,1/120f);
 Check(c.ResetWheelContacts>=3,"three-wheel grounded setup");
 PressJump(c);Check(c.FlipAvailable && !c.Grounded,"first jump retains flip");
 return c;
}
var doubleJump=JumpFromFloor();float firstSpeed=Native.Velocity().Y;
PressJump(doubleJump);Check(!doubleJump.FlipAvailable && !doubleJump.IsFlipping && Native.Velocity().Y>firstSpeed+4,"neutral second jump");
var beforeThird=Native.Velocity().Y;PressJump(doubleJump);Check(Native.Velocity().Y<beforeThird,"third jump blocked");

foreach(float flipDt in new[]{1/60f,1/120f})
foreach(var input in new[]{new Vector2(0,-1),new Vector2(0,1),new Vector2(-1,0),new Vector2(1,0),new Vector2(1,-1)}) {
 var flip=JumpFromFloor();Native.SetPosition(new(0,10,0));
 var up=Vector3.Normalize(Vector3.Cross(Native.Right(),Native.Forward()));
 var direction=Vector3.Normalize(Native.Forward()*-input.Y+Native.Right()*input.X);
 var axis=Vector3.Normalize(Vector3.Cross(up,direction));
 var initialVelocity=Native.Velocity();PressJump(flip,input.Y,input.X,flipDt);
 var dodged=Vector3.Dot(Native.Velocity()-initialVelocity,direction);
 Check(flip.IsFlipping && !flip.FlipAvailable && dodged>7.4f && dodged<8.6f,$"directional dodge impulse ({dodged} m/s)");
 float rotation=0;
 for(int i=0;i<(int)MathF.Round(1/flipDt);i++){Tick(flip,flipDt);rotation+=Vector3.Dot(Native.AngularVelocity(),axis)*flipDt;}
 Console.WriteLine($"Flip {input}, dt={flipDt}: radians={rotation}");
 // As in Rocket League: 0.65 s of spin capped at 5.5 rad/s, then it winds down short of a full turn.
 Check(!flip.IsFlipping && rotation>4.3f && rotation<5.8f,"directional flip turns most of the way round");
}

var timely=JumpFromFloor();Native.SetPosition(new(0,25,0));
for(int i=0;i<140;i++)Tick(timely,1/120f);
Check(timely.FlipAvailable,"flip retained inside the 1.25 second window after a jump");
PressJump(timely,-1);Check(timely.IsFlipping,"late valid flip succeeds");
var held=JumpFromFloor();InputActionMap.Jump=true;
for(int i=0;i<30;i++)Tick(held,1/120f);
Check(held.FlipAvailable && !held.IsFlipping,"holding jump cannot consume second jump");

var dropped=Car(new(0,25,0));for(int i=0;i<181;i++)Tick(dropped,1/120f);
Check(dropped.FlipAvailable,"a car that left the ground without jumping keeps its dodge");
var expired=JumpFromFloor();Native.SetPosition(new(0,25,0));for(int i=0;i<160;i++)Tick(expired,1/120f);
Check(!expired.FlipAvailable,"flip expires 1.25 seconds after a jump");
float expiredSpeed=Native.Velocity().Y;PressJump(expired,-1);Check(!expired.IsFlipping && Native.Velocity().Y<expiredSpeed,"expired dodge denied");

// Mask individual wheel rays to verify the requested 3-of-4 threshold.
Native.SetPosition(new(0,.34f,0));Native.SetRotation(0,1,0,0);Native.SetVelocity(Vector3.Zero);Native.SetAngularVelocity(Vector3.Zero);
Native.SetRayMask(3);Tick(expired,1/120f);Check(expired.ResetWheelContacts==2 && !expired.FlipAvailable,"two floor wheels cannot reset flip");
Native.SetRayMask(7);Tick(expired,1/120f);Check(expired.ResetWheelContacts==3 && expired.FlipAvailable,"three floor wheels reset flip");

var ballReset=JumpFromFloor();Native.SetPosition(new(0,25,0));for(int i=0;i<160;i++)Tick(ballReset,1/120f);
Native.SetPosition(new(0,10,0));Native.SetRotation(0,1,0,0);Native.SetVelocity(Vector3.Zero);Native.SetAngularVelocity(Vector3.Zero);
Native.SetBall(new(0,8.785f,0));Native.SetRayMask(3);
Tick(ballReset,1/120f);Check(ballReset.ResetWheelContacts==2 && !ballReset.FlipAvailable,"two ball wheels cannot reset flip");
Native.SetRayMask(7);Tick(ballReset,1/120f);Check(ballReset.ResetWheelContacts==3 && ballReset.FlipAvailable && !ballReset.Grounded,"three ball wheels restore flip without ball traction");
PressJump(ballReset,-1);Check(ballReset.IsFlipping,"ball reset grants usable dodge");

// Powerslide retains more side slip; rear-only contacts cannot steer the car.
float SideSlip(bool sliding) {
 var c=Car(new(0,.34f,0));for(int i=0;i<30;i++)Tick(c,1/120f);
 InputActionMap.Powerslide=sliding;Native.SetVelocity(new(5,0,0));
 for(int i=0;i<30;i++)Tick(c,1/120f);
 return MathF.Abs(Native.Velocity().X);
}
Check(SideSlip(true)>SideSlip(false)*2,"powerslide reduces tyre grip");
var rearSteer=Car(new(0,.34f,0));Native.SetRayMask(12);Native.SetVelocity(new(0,0,8));InputActionMap.Steer=1;
Tick(rearSteer,1/120f);Check(MathF.Abs(Native.AngularVelocity().Y)<.001f,"no artificial steering without front tyre contacts");
Native.SetRayMask(15);

// Boost remains finite and freezes/resets independently of suspension.
var tank=Car(new(0,10,0)); InputActionMap.Boost=true;
for(int i=0;i<240;i++)Tick(tank,1/60f);
Check(tank.BoostAmount<.001f,"finite boost");Tick(tank,1/60f);Tick(tank,1/60f);Check(!tank.IsBoosting,"empty boost");
Check(tank.CollectBoost(35) && MathF.Abs(tank.BoostAmount-35)<.001f,"pickup");
tank.SetFrozen(true);tank.OnFixedUpdate(1);Check(tank.BoostAmount==35 && !tank.IsBoosting,"frozen boost");
tank.ResetCar();Check(tank.BoostAmount==100,"reset boost");

// A held jump keeps pushing briefly, so it peaks higher than a tap.
float JumpPeak(int heldTicks) {
 var c=Car(new(0,.34f,0));for(int i=0;i<30;i++)Tick(c,1/120f);
 InputActionMap.Jump=true;for(int i=0;i<heldTicks;i++)Tick(c,1/120f);
 InputActionMap.Jump=false;float peak=Native.Position().Y;
 for(int i=0;i<150;i++){Tick(c,1/120f);peak=MathF.Max(peak,Native.Position().Y);}
 return peak;
}
float tapPeak=JumpPeak(1),heldPeak=JumpPeak(36);
Console.WriteLine($"Jump peak: tap={tapPeak}, held={heldPeak}");
Check(heldPeak>tapPeak+0.4f,"held jump rises higher than a tap");
// Rocket League heights at this scale: a tap hops about 1.3 m, a full hold reaches about 3.6 m.
Check(tapPeak>1.1f && tapPeak<1.8f && heldPeak>3.2f && heldPeak<4.2f,$"jump heights follow Rocket League (tap {tapPeak} m, held {heldPeak} m)");

// Rocket League's ground curves: throttle fades linearly to a tenth near top speed, braking is full whatever the
// deflection, coasting is a constant slowdown, and a powerslide builds over 0.2 s and lets go over 0.5 s.
Check(MathF.Abs(CarHandling.ThrottleCurve(0)-1)<1e-5f && MathF.Abs(CarHandling.ThrottleCurve(.5f)-.547f)<.01f &&
      MathF.Abs(CarHandling.ThrottleCurve(1400/1410f)-.1f)<1e-3f && CarHandling.ThrottleCurve(1)==0,"Rocket League throttle curve");
Check(CarHandling.DriveAcceleration(-.2f,10,22,25,54.8f,8.2f)==-54.8f && CarHandling.DriveAcceleration(0,10,22,25,54.8f,8.2f)==-8.2f &&
      MathF.Abs(CarHandling.DriveAcceleration(0,.1f,22,25,54.8f,8.2f)+1)<1e-4f,"full braking and constant coasting");
var handbrake=0f;for(int i=0;i<24;i++)handbrake=CarHandling.Handbrake(handbrake,true,5,2,1/120f);
var released=handbrake;for(int i=0;i<30;i++)released=CarHandling.Handbrake(released,false,5,2,1/120f);
Check(handbrake==1 && MathF.Abs(released-.5f)<.01f,"powerslide builds in 0.2 s and fades over 0.5 s");
Check(CarHandling.PowerslideTurnScale(0)<.8f && CarHandling.PowerslideTurnScale(1)>2.2f,"powerslide tightens fast turns as in Rocket League");
Check(CarHandling.LateralFriction(0,20)==1 && MathF.Abs(CarHandling.LateralFriction(10,0)-.2f)<1e-5f,"tyres slide sideways at a fifth of their grip");

// Boosting along the floor reaches supersonic; coasting drops out of it.
var sonic=Car(new(-50,.34f,0));var east=Quaternion.CreateFromAxisAngle(Vector3.UnitY,-MathF.PI*0.5f);
Native.SetRotation(east.X,east.Y,east.Z,east.W);for(int i=0;i<30;i++)Tick(sonic,1/60f);
InputActionMap.Throttle=1;InputActionMap.Boost=true;
for(int i=0;i<150 && !sonic.IsSupersonic;i++)Tick(sonic,1/60f);
Check(sonic.IsSupersonic,"boost reaches supersonic");
InputActionMap.Throttle=0;InputActionMap.Boost=false;
for(int i=0;i<120;i++)Tick(sonic,1/60f);
Check(!sonic.IsSupersonic,"coasting leaves supersonic");

// Demolition parks the car, survives a match unfreeze, and respawns with full boost.
var wreck=Car(new(0,.34f,0));wreck.RespawnPosition=new(-30,.75f,4);
InputActionMap.Boost=true;for(int i=0;i<30;i++)Tick(wreck,1/60f);InputActionMap.Boost=false;
bool demolishedEvent=false,respawnedEvent=false;
wreck.Demolished+=_=>demolishedEvent=true;wreck.Respawned+=()=>respawnedEvent=true;
wreck.Demolish(new ArcadeCarController());
Check(wreck.IsDemolished && wreck.IsFrozen && demolishedEvent && Native.Position().Y>100,"demolition parks the car");
wreck.SetFrozen(false);Check(wreck.IsFrozen,"unfreezing keeps a wreck parked");
for(int i=0;i<170;i++)wreck.OnUpdate(1/60f);
Check(wreck.IsDemolished && wreck.RespawnTimeRemaining>0,"respawn waits for its delay");
for(int i=0;i<20;i++)wreck.OnUpdate(1/60f);
Check(!wreck.IsDemolished && respawnedEvent && !wreck.IsFrozen && wreck.BoostAmount==100 &&
      Vector3.Distance(Native.Position(),wreck.RespawnPosition)<.01f,"respawn at team position with full boost");
// Full steer at top speed carves a circle instead of spinning out.
var carve=Car(new(-50,.34f,0));Native.SetRotation(east.X,east.Y,east.Z,east.W);for(int i=0;i<30;i++)Tick(carve,1/60f);
InputActionMap.Throttle=1;InputActionMap.Boost=true;for(int i=0;i<90;i++)Tick(carve,1/60f);
InputActionMap.Steer=1;float worstSlip=0,worstYaw=0;
for(int i=0;i<120;i++){
 Tick(carve,1/60f);
 var side=Vector3.Dot(Native.Velocity(),Native.Right());worstSlip=MathF.Max(worstSlip,MathF.Abs(side));
 worstYaw=MathF.Max(worstYaw,MathF.Abs(Native.AngularVelocity().Y));
}
Console.WriteLine($"Carve at speed: worst side slip={worstSlip}, worst yaw rate={worstYaw}");
Check(carve.Grounded && worstSlip<4 && worstYaw<3,"full steer at speed does not spin out");
InputActionMap.Boost=false;InputActionMap.Steer=0;InputActionMap.Throttle=0;

// Rocket League's vertical damping: a dodge keeps the jump's rise for 0.15 s, kills it by 0.21 s, then hangs.
var rise=JumpFromFloor();for(int i=0;i<10;i++)Tick(rise,1/120f);
Check(Native.Velocity().Y>2,"rising before the dodge");
PressJump(rise,-1);var riseAtDodge=Native.Velocity().Y;
for(int i=0;i<10;i++)Tick(rise,1/120f);
Check(rise.IsFlipping && Native.Velocity().Y>riseAtDodge*.5f,"a dodge keeps its rise for its first 0.15 s");
for(int i=0;i<16;i++)Tick(rise,1/120f);
Check(MathF.Abs(Native.Velocity().Y)<1,$"the dodge's vertical speed is damped away by 0.21 s ({Native.Velocity().Y} m/s)");
for(int i=0;i<40;i++)Tick(rise,1/120f);
Check(rise.IsFlipping && Native.Velocity().Y>-2,$"a dodge hangs instead of falling ({Native.Velocity().Y} m/s at 0.55 s)");

// A front flip off the floor lands back on its wheels, travelling forwards.
foreach(int wait in new[]{6,18}) {
 var hop=JumpFromFloor();for(int i=0;i<wait;i++)Tick(hop,1/120f);var hopForward=Native.Forward();PressJump(hop,-1);
 // A late flip can land on the rear bumper; the car tips straight back onto its wheels rather than balancing there.
 bool landed=false;for(int i=0;i<360 && !landed;i++){Tick(hop,1/120f);landed=hop.Grounded && !hop.IsFlipping;}
 for(int i=0;i<30;i++)Tick(hop,1/120f);
 Console.WriteLine($"Floor front flip after {wait} ticks: grounded={hop.Grounded} up={Vector3.Cross(Native.Right(),Native.Forward()).Y} forward speed={Vector3.Dot(Native.Velocity(),hopForward)}");
 Check(hop.Grounded && Vector3.Cross(Native.Right(),Native.Forward()).Y>.9f && Vector3.Dot(Native.Velocity(),hopForward)>3,"a front flip off the floor ends on its wheels, still moving forwards");
}

// Flip cancel: pulling back right after a front flip takes its pitch spin away; what spin it built is then damped
// (RL's 2.88/s), so the car stops short. Rocket League's dodge torque reaches the 5.5 rad/s cap within three
// ticks, so a cancel has to come at once, and a partial stick barely slows it.
float FlipPitch(float cancelPitch) {
 var c=JumpFromFloor();Native.SetPosition(new(0,15,0));PressJump(c,-1);
 var pitchAxis=-Native.Right();float pitched=0;
 for(int i=0;i<1;i++){Tick(c,1/120f);pitched+=Vector3.Dot(Native.AngularVelocity(),pitchAxis)/120;}
 InputActionMap.Pitch=cancelPitch;
 for(int i=0;i<119;i++){Tick(c,1/120f);pitched+=Vector3.Dot(Native.AngularVelocity(),pitchAxis)/120;}
 InputActionMap.Pitch=0;return pitched;
}
float fullFlip=FlipPitch(0),fullCancel=FlipPitch(1),halfCancel=FlipPitch(.5f);
Console.WriteLine($"Flip cancel: front flip pitched {fullFlip} rad, half-stick cancel {halfCancel}, full cancel {fullCancel}");
Check(fullCancel<1.5f && fullCancel<fullFlip-2.5f,"pulling back at once cancels a front flip");
var pushedIn=JumpFromFloor();Native.SetPosition(new(0,15,0));PressJump(pushedIn,-1);
InputActionMap.Pitch=-1;var pitchLockAxis=-Native.Right();float pushPitched=0;
for(int i=0;i<120;i++){Tick(pushedIn,1/120f);pushPitched+=Vector3.Dot(Native.AngularVelocity(),pitchLockAxis)/120;}
InputActionMap.Pitch=0;
Check(MathF.Abs(pushPitched-fullFlip)<.6f,"pitch along the flip is locked out: it neither cancels nor speeds it");

// Half flip: a back dodge, cancelled after a beat, with air roll, turns the car round and upright.
// Cancel about 0.18 s in: the Octane-sized hitbox carries more inertia into the roll than the old box.
var half=JumpFromFloor();Native.SetPosition(new(0,15,0));var startForward=Native.Forward();PressJump(half,1);
for(int i=0;i<22;i++)Tick(half,1/120f);
// Cancel, and air roll until the wheels face down again, as a player would.
InputActionMap.Pitch=-1;InputActionMap.Roll=1;
for(int i=0;i<90 && (i<10 || Vector3.Cross(Native.Right(),Native.Forward()).Y<.85f);i++)Tick(half,1/120f);
InputActionMap.Roll=0;for(int i=0;i<20;i++)Tick(half,1/120f);
InputActionMap.Pitch=0;InputActionMap.Roll=0;for(int i=0;i<30;i++)Tick(half,1/120f);
var halfFacing=Vector3.Dot(Native.Forward(),startForward);var halfUp=Vector3.Cross(Native.Right(),Native.Forward()).Y;
Console.WriteLine($"Half flip: facing {halfFacing}, up {halfUp}, velocity {Native.Velocity()}");
Check(Vector3.Dot(Native.Velocity(),startForward)< -7,"a back dodge carries the car backwards");
Check(halfFacing< -.5f && halfUp>.5f,"a cancelled back flip with air roll is a half flip: turned round and upright");

// Stall: yaw against an equal air roll dodges with no direction, spending the dodge without spin or push.
var stall=JumpFromFloor();Native.SetPosition(new(0,15,0));var stallVelocity=Native.Velocity();
PressJump(stall,0,1,1/120f,-1);
Check(stall.IsFlipping && !stall.FlipAvailable && Vector2.Distance(new(Native.Velocity().X,Native.Velocity().Z),new(stallVelocity.X,stallVelocity.Z))<.3f,
      "a stall spends the dodge without pushing the car");
for(int i=0;i<20;i++)Tick(stall,1/120f);
Check(Native.AngularVelocity().Length()<.5f,"a stall does not spin");

// Dodging against the car's motion is stronger: the backward-dodge scale grows with speed.
float DodgeAtSpeed(float speed,float pitch,float steer) {
 var c=JumpFromFloor();Native.SetPosition(new(0,15,0));Native.SetVelocity(Native.Forward()*speed);
 var before=Native.Velocity();PressJump(c,pitch,steer);return (Native.Velocity()-before).Length();
}
float frontFast=DodgeAtSpeed(25,-1,0),backFast=DodgeAtSpeed(25,1,0),sideFast=DodgeAtSpeed(25,0,1),sideSlow=DodgeAtSpeed(0,0,1);
Console.WriteLine($"Dodge at 25 m/s: front {frontFast}, back {backFast}, side {sideFast} (side at rest {sideSlow})");
Check(MathF.Abs(frontFast-7.8f)<.4f && backFast>frontFast*1.9f && sideFast>sideSlow*1.6f,"dodge strength follows speed as in Rocket League");

// Lying on the roof, a jump hops and rolls the car back onto its wheels.
var turtle=Car(new(0,.6f,0));Native.SetRotation(0,0,1,0);for(int i=0;i<30;i++)Tick(turtle,1/60f);
Check(Vector3.Cross(Native.Right(),Native.Forward()).Y<-.9f && !turtle.Grounded,"turtle setup: resting on the roof");
PressJump(turtle,0,0,1/60f);for(int i=0;i<50;i++)Tick(turtle,1/60f);
Check(turtle.Grounded && Vector3.Cross(Native.Right(),Native.Forward()).Y>.95f,"jump rights a car stuck on its roof");

// Left alone on its roof or side, the car rights itself after a moment.
foreach(var (rotation,label) in new[]{(new Quaternion(0,0,1,0),"roof"),(Quaternion.CreateFromAxisAngle(Vector3.UnitZ,MathF.PI/2),"side")}) {
 var still=Car(new(0,.8f,0));Native.SetRotation(rotation.X,rotation.Y,rotation.Z,rotation.W);
 for(int i=0;i<60;i++)Tick(still,1/60f);
 Check(!still.Grounded,$"{label} setup: lying off the wheels");
 for(int i=0;i<150;i++)Tick(still,1/60f);
 Check(still.Grounded && Vector3.Cross(Native.Right(),Native.Forward()).Y>.95f,$"a car left on its {label} rights itself");
}

// Turning circle: radius = speed / yaw rate once the turn has settled.
(float Speed,float Radius) TurnRadius(float speed) {
 var c=Car(new(-40,.34f,-20));Native.SetRotation(east.X,east.Y,east.Z,east.W);for(int i=0;i<30;i++)Tick(c,1/60f);
 InputActionMap.Throttle=1;Native.SetVelocity(Native.Forward()*speed);
 for(int i=0;i<10;i++)Tick(c,1/60f);
 // Part throttle holds the slow turn near its speed against the constant coasting brake.
 InputActionMap.Throttle=speed>20?1:.02f;InputActionMap.Steer=1;
 for(int i=0;i<45;i++)Tick(c,1/60f);
 var settled=Native.Velocity().Length();
 var radius=settled/MathF.Max(MathF.Abs(Native.AngularVelocity().Y),1e-3f);
 InputActionMap.Steer=0;InputActionMap.Throttle=0;
 return (settled,radius);
}
var slowTurn=TurnRadius(8);var fastTurn=TurnRadius(22);
Console.WriteLine($"Turning radius: {slowTurn.Radius} m at {slowTurn.Speed} m/s, {fastTurn.Radius} m at {fastTurn.Speed} m/s");
// Rocket League's curve at this scale: about 4 m at 8 m/s (251 uu at 500 uu/s) and 10 m at top drive speed.
static float RlRadius(float speed)=>1/CarHandling.Curvature(speed/36,.441f,.0562f);
Check(slowTurn.Speed>5 && MathF.Abs(slowTurn.Radius/RlRadius(slowTurn.Speed)-1)<.15f &&
      fastTurn.Speed>20 && fastTurn.Radius>8.5f && fastTurn.Radius<12 && MathF.Abs(fastTurn.Radius/RlRadius(fastTurn.Speed)-1)<.15f,
      "turning circle follows Rocket League's curve");
Check(MathF.Abs(1/CarHandling.Curvature(500/2300f,.441f,.0562f)-251*0.015652f)<.1f,"Rocket League's turning radius at 500 uu/s");

// Steering helpers: the optional stick curve leaves full lock alone but softens small
// deflections, and the steering ramp turns a one-frame tap into a nudge.
Check(MathF.Abs(CarHandling.ShapeInput(1,.45f)-1)<1e-5f && MathF.Abs(CarHandling.ShapeInput(-1,.45f)+1)<1e-5f &&
      CarHandling.ShapeInput(.3f,.45f)<.2f && CarHandling.ShapeInput(.3f,0)==.3f,"steering stick curve");
Check(CarHandling.SlewSteering(0,1,6,10,1/60f)<.11f && CarHandling.SlewSteering(.5f,-1,6,10,1/60f)<.5f &&
      CarHandling.SlewSteering(.2f,1,0,10,1/60f)==1,"steering ramp");
float SettledYaw(float steer) {
 var c=Car(new(-40,.34f,-20));Native.SetRotation(east.X,east.Y,east.Z,east.W);for(int i=0;i<30;i++)Tick(c,1/60f);
 InputActionMap.Throttle=1;Native.SetVelocity(Native.Forward()*15);InputActionMap.Steer=steer;
 for(int i=0;i<30;i++)Tick(c,1/60f);
 var yaw=MathF.Abs(Native.AngularVelocity().Y);InputActionMap.Steer=0;InputActionMap.Throttle=0;
 return yaw;
}
float fullYaw=SettledYaw(1),thirdYaw=SettledYaw(.33f);
Console.WriteLine($"Steering at 15 m/s: full lock yaw={fullYaw}, one-third stick yaw={thirdYaw}");
// Rocket League steering is linear: a third of the stick turns a third as hard.
Check(fullYaw>1 && MathF.Abs(thirdYaw/fullYaw-1/3f)<.07f,"steering is proportional to the stick");

// Air control: a held input spins up, and releasing it lets the car coast to a stop.
var air=Car(new(0,25,0));InputActionMap.Pitch=1;for(int i=0;i<30;i++)Tick(air,1/60f);
var spinning=Native.AngularVelocity().Length();InputActionMap.Pitch=0;
// Rocket League lets a released pitch drift down over about a second (damping 2.88/s) rather than stopping dead.
for(int i=0;i<60;i++)Tick(air,1/60f);
Console.WriteLine($"Air control: held={spinning}, released={Native.AngularVelocity().Length()}");
Check(spinning>3 && Native.AngularVelocity().Length()<.6f,"air rotation responds and settles on release");
// Rollback: rewinding to a recorded step and replaying the recorded inputs must land where the original run did,
// so capture/restore/replay miss no simulation state (jump and steering timers, surface memory, boost). Its second
// jump is a double jump so the run ends on its wheels; the mid-air replay below covers dodge state.
Quaternion BodyRotation() {
 var right=Native.Right(); var forward=Native.Forward(); var up=Vector3.Cross(right,forward);
 return Quaternion.Normalize(Quaternion.CreateFromRotationMatrix(new Matrix4x4(right.X,right.Y,right.Z,0, up.X,up.Y,up.Z,0, -forward.X,-forward.Y,-forward.Z,0, 0,0,0,1)));
}
{
 var probe=Quaternion.CreateFromYawPitchRoll(.7f,.2f,-.3f); Native.SetRotation(probe.X,probe.Y,probe.Z,probe.W);
 Check(MathF.Abs(MathF.Abs(Quaternion.Dot(BodyRotation(),probe))-1)<1e-4f,"rotation read back from the body basis");
}
var rollback=Car(new(0,.75f,-15)); var rollbackBody=rollback.GameObject.GetComponent<RigidbodyComponent>()!;
for(int i=0;i<90;i++)Tick(rollback,1/60f);
var recorded=new List<(CarStepInput Input,CarSimulationState State,float Boost,Vector3 Position,Quaternion Rotation,Vector3 Velocity,Vector3 Angular)>();
rollback.FixedStepStarting+=input=>recorded.Add((input,rollback.CaptureSimulation(),rollback.BoostAmount,Native.Position(),BodyRotation(),rollbackBody.Velocity,rollbackBody.AngularVelocity));
for(int i=0;i<150;i++) {
 InputActionMap.Throttle=i<100?1:-.4f; InputActionMap.Steer=MathF.Sin(i*.07f); InputActionMap.Boost=i>20&&i<70;
 InputActionMap.Jump=i>=60&&i<66 || i>=80&&i<83; InputActionMap.Pitch=0; InputActionMap.Powerslide=i>110&&i<130;
 Tick(rollback,1/60f);
}
InputActionMap.Throttle=0;InputActionMap.Steer=0;InputActionMap.Boost=false;InputActionMap.Jump=false;InputActionMap.Pitch=0;InputActionMap.Powerslide=false;
var original=(Position:Native.Position(),Velocity:Native.Velocity(),Rotation:BodyRotation(),Boost:rollback.BoostAmount,Grounded:rollback.Grounded);
Check(recorded.Count==150,$"every fixed step is recorded ({recorded.Count})");
Check(recorded.Count(step=>step.Input.JumpPressed)==2,"jump presses are recorded once each");
// Rewind a round trip's worth of steps (12 is 200 ms) and replay. Long replays through contacts drift a little
// (Bullet's contact caches outlive the rewind); the next snapshot's rollback absorbs that.
float ReplayFrom(int start, Vector3 nudge) {
 var from=recorded[start];
 rollback.RestoreSimulation(from.State,from.Boost,from.Position+nudge,from.Rotation,from.Velocity,from.Angular);
 Native.SetVelocity(from.Velocity);Native.SetAngularVelocity(from.Angular);
 for(int step=start;step<recorded.Count;step++) {
  rollback.ReplayFixedStep(recorded[step].Input,1/60f); rollbackBody.SyncOut(); Native.Step(1/60f); rollbackBody.SyncIn();
 }
 return Vector3.Distance(Native.Position(),original.Position);
}
var replayError=ReplayFrom(recorded.Count-12,Vector3.Zero);
var replayVelocityError=Vector3.Distance(Native.Velocity(),original.Velocity);
var longReplayError=ReplayFrom(recorded.Count-30,Vector3.Zero);
Console.WriteLine($"Rollback replay: 12 steps {replayError} m / {replayVelocityError} m/s, 30 steps {longReplayError} m");
Check(replayError<.001f && replayVelocityError<.01f && MathF.Abs(MathF.Abs(Quaternion.Dot(BodyRotation(),original.Rotation))-1)<1e-3f &&
      MathF.Abs(rollback.BoostAmount-original.Boost)<.01f && rollback.Grounded==original.Grounded,
      "replaying recorded inputs from a rewound step reproduces the run");
Check(longReplayError<.02f,"a 30-step (500 ms) replay through a powerslide stays within 2 cm");
Check(recorded.Count==150,"replayed steps are not recorded again");
{
 var midAir=Car(new(0,20,0));var midAirBody=midAir.GameObject.GetComponent<RigidbodyComponent>()!;
 var airSteps=new List<(CarStepInput Input,CarSimulationState State,float Boost,Vector3 Position,Quaternion Rotation,Vector3 Velocity,Vector3 Angular)>();
 midAir.FixedStepStarting+=input=>airSteps.Add((input,midAir.CaptureSimulation(),midAir.BoostAmount,Native.Position(),BodyRotation(),midAirBody.Velocity,midAirBody.AngularVelocity));
 for(int i=0;i<60;i++) {
  InputActionMap.Jump=i>=4&&i<7; InputActionMap.Pitch=i<10?1:i<30?-1:0; InputActionMap.Roll=i>=30&&i<50?1:0;
  Tick(midAir,1/60f);
 }
 InputActionMap.Jump=false;InputActionMap.Pitch=0;InputActionMap.Roll=0;
 var airEnd=(Position:Native.Position(),Rotation:BodyRotation());
 var airFrom=airSteps[8];
 midAir.RestoreSimulation(airFrom.State,airFrom.Boost,airFrom.Position,airFrom.Rotation,airFrom.Velocity,airFrom.Angular);
 Native.SetVelocity(airFrom.Velocity);Native.SetAngularVelocity(airFrom.Angular);
 for(int step=8;step<airSteps.Count;step++){midAir.ReplayFixedStep(airSteps[step].Input,1/60f);midAirBody.SyncOut();Native.Step(1/60f);midAirBody.SyncIn();}
 Check(Vector3.Distance(Native.Position(),airEnd.Position)<.001f && MathF.Abs(MathF.Abs(Quaternion.Dot(BodyRotation(),airEnd.Rotation))-1)<1e-4f,
       "a replay from mid-dodge (back flip, cancel, air roll) reproduces it exactly");
}
var correctedError=ReplayFrom(recorded.Count-12,new Vector3(0,0,1));
Check(correctedError>.5f,$"a corrected start state carries through the replay ({correctedError} m)");
// A goal replay poses the car as a puppet: no simulation, no collisions, recorded presentation, handed back intact.
var puppet=Car(new(0,.75f,-15));
for(int i=0;i<90;i++)Tick(puppet,1/60f);
var puppetBody=puppet.GameObject.GetComponent<RigidbodyComponent>()!;var puppetCollider=puppet.GameObject.GetComponent<ColliderComponent>()!;
Check(puppet.Grounded && !puppetBody.IsKinematic && puppetCollider.Enabled,"puppet setup");
puppet.BeginPuppet();
Check(puppet.IsPuppet && puppetBody.IsKinematic && !puppetCollider.Enabled,"a puppet's body is kinematic and its collider off");
var shown=new CarStatus(12,CarStatusFlags.Boosting|CarStatusFlags.Supersonic,.3f,0,0,new(30,0,0),new(.5f,.5f,.5f,.5f));
puppet.ShowPuppetStatus(shown);
Check(puppet.PresentedStatus==shown,"a puppet presents the recorded state");
InputActionMap.Jump=true;InputActionMap.Throttle=1;
var puppetStart=Native.Position();
for(int i=0;i<30;i++){var b=puppetBody;b.SyncIn();puppet.OnUpdate(1/60f);puppet.OnFixedUpdate(1/60f);}
Check(puppet.BoostAmount==100 && !puppet.IsBoosting,"a puppet does not simulate");
Native.SetPosition(puppetStart);Native.SetVelocity(Vector3.Zero);
puppet.EndPuppet();
Check(!puppet.IsPuppet && !puppetBody.IsKinematic && puppetCollider.Enabled && puppet.PresentedStatus.Boost==100,"the car is handed back as it was");
InputActionMap.Jump=true;InputActionMap.Throttle=0;
for(int i=0;i<10;i++)Tick(puppet,1/60f);
Check(Native.Position().Y<1.0f,"a jump held through the replay does not fire when play resumes");
InputActionMap.Jump=false;
Console.WriteLine("PASS: Bullet ride height, 60/120 Hz boosted and unboosted floor-bank-wall traversal and ceiling release, rounded corner, wall jump, airborne gravity, front tyre steering, powerslide, Rocket League dodges (1.25s window after a jump, kept when leaving the ground without one, speed-scaled impulses, vertical damping, flip cancel, pitch lock, half flip, stall), 3-wheel floor/ball resets, finite boost, variable jump height, supersonic, demolition respawn, carving without spin-out, air control, stadium gravity, turtle righting, auto-righting, turning radius, fine steering, rollback replay, replay puppets");


return 0;
}
catch (Exception exception)
{
    Console.Error.WriteLine(exception);
    return 1;
}
