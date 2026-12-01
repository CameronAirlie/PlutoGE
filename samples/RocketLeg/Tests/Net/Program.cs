// RocketLeg online play: protocol codecs, malformed-input rejection, snapshot playback, menu address parsing and the
// MatchClient handshake against a scripted host over real TCP. Run:
//   dotnet run --project samples/RocketLeg/Tests/Net/RocketLeg.NetTests.csproj -c Release
using System.IO;
using System.Numerics;
using PlutoGE.ScriptCore.Networking;
using RocketLeg.Scripts;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Replay;
using RocketLeg.Scripts.UI.Menus;

var failures = 0;
void Check(bool condition, string name)
{
    Console.WriteLine($"{(condition ? "ok  " : "FAIL")}  {name}");
    if (!condition) failures++;
}
bool Throws(Action action)
{
    try { action(); return false; }
    catch (InvalidDataException) { return true; }
}
byte[] Bytes(Action<PacketWriter> write)
{
    var writer = new PacketWriter();
    write(writer);
    return writer.Written.ToArray();
}

// ---- Messages ---------------------------------------------------------------------------------------------------

var hello = HelloMessage.Read(Bytes(new HelloMessage(NetProtocol.Version, "ALEX").Write));
Check(hello == new HelloMessage(NetProtocol.Version, "ALEX"), "hello round trip");
var foreign = Bytes(new HelloMessage(NetProtocol.Version, "X").Write);
foreign[0] ^= 0xFF;
Check(Throws(() => HelloMessage.Read(foreign)), "hello from another game is rejected");

var input = new CarInput(1.0f, -0.5f, 0.25f, -1.0f, CarButtons.Jump | CarButtons.Boost, 200);
var inputMessage = InputMessage.Read(Bytes(new InputMessage(input, 4_000_000_000, 123_456).Write));
var decoded = inputMessage.Input;
Check(inputMessage.AckTick == 4_000_000_000 && inputMessage.Sequence == 123_456, "input carries the snapshot acknowledgement and its sequence");
Check(MathF.Abs(decoded.Steer + 0.5f) < 0.01f && decoded.Throttle == 1.0f && decoded.Roll == -1.0f &&
      decoded.Buttons == input.Buttons && decoded.JumpPresses == 200, "input quantises to within 1%");
var badButtons = Bytes(new InputMessage(input, 1, 1).Write);
badButtons[12] = 0xFF;
Check(InputMessage.Read(badButtons).Input.Buttons == (CarButtons.Jump | CarButtons.Boost | CarButtons.Powerslide | CarButtons.FreeAirRoll),
      "unknown input buttons are masked off");
Check(Throws(() => InputMessage.Read(badButtons.AsSpan(0, 5))), "truncated input is rejected");
Check(Throws(() => InputMessage.Read(badButtons.Concat(new byte[] { 0 }).ToArray())), "trailing bytes are rejected");

var welcome = WelcomeMessage.Read(Bytes(new WelcomeMessage(1, 2, 60).Write));
Check(welcome == new WelcomeMessage(1, 2, 60), "welcome round trip");
Check(Throws(() => WelcomeMessage.Read(Bytes(new WelcomeMessage(2, 2, 60).Write))), "seat outside the roster is rejected");

var roster = RosterMessage.Read(Bytes(new RosterMessage(new[] { new RosterEntry(true, "HOST"), new RosterEntry(false, "") }).Write));
Check(roster.Entries.Length == 2 && roster.Entries[0] == new RosterEntry(true, "HOST") && !roster.Entries[1].Occupied, "roster round trip");

var goal = new NetMatchEvent(MatchEventKind.Goal, 12.5, Team.Orange, 1, NetProtocol.NoSlot, 31.0f, false, true, new Vector3(57, 2, 3));
Check(NetMatchEvent.Read(Bytes(goal.Write)) == goal, "match event round trip");
var save = new NetMatchEvent(MatchEventKind.Save, 14.0, Team.Blue, 0, NetProtocol.NoSlot, 0.0f, false, false, new Vector3(-50, 2, 1));
Check(NetMatchEvent.Read(Bytes(save.Write)) == save, "save event round trip");

// Shots and saves: is the ball, left alone, going into a goal?
var blueGoalMouth = new Vector3(-ArenaLayout.GoalLine + 20, 1.5f, 0);
Check(GoalPrediction.IsOnTarget(blueGoalMouth, new Vector3(-25, 2, 0), 1.5f, Team.Blue), "a ball driven at the blue goal is on target for it");
Check(!GoalPrediction.IsOnTarget(blueGoalMouth, new Vector3(-25, 2, 0), 1.5f, Team.Orange), "the same ball is not on target for the orange goal");
Check(!GoalPrediction.IsOnTarget(blueGoalMouth, new Vector3(-25, 2, 18), 1.5f, Team.Blue), "a ball heading wide of the post misses");
Check(!GoalPrediction.IsOnTarget(blueGoalMouth, new Vector3(-25, 20, 0), 1.5f, Team.Blue), "a ball lobbed over the crossbar misses");
Check(GoalPrediction.IsOnTarget(new Vector3(ArenaLayout.GoalLine - 40, 1.5f, 0), new Vector3(20, 6, 0), 1.5f, Team.Orange),
      "a bouncing ball at the orange goal is on target");
Check(!GoalPrediction.IsOnTarget(Vector3.Zero + Vector3.UnitY * 1.5f, new Vector3(2, 0, 0), 1.5f, Team.Orange),
      "a slow roller is not a shot");

Check(NetProtocol.SanitizeName("<b>al ex</b>") == "BAL EXB" && NetProtocol.SanitizeName("a#b=c/d") == "ABCD",
      "names lose markup characters");
Check(NetProtocol.SanitizeName("  ") == "PLAYER" && NetProtocol.SanitizeName(new string('a', 40)).Length == NetProtocol.MaxNameLength,
      "names fall back when empty and are capped");

// ---- Snapshots --------------------------------------------------------------------------------------------------

WorldSnapshot Snapshot(double time, float x, MatchPhase phase = MatchPhase.Playing) => new()
{
    Tick = (uint)(time * 60),
    Time = time,
    Match = new MatchSnapshot(phase, 2, 1, 123.5f, false, true, 0.0f, null, new ReplayStatus(4.5f, 1, 2)),
    Stats = new[] { new PlayerStatsData(2, 1, 9, 5, 3), new PlayerStatsData(1, 0, 4, 2, 0) },
    Cars = new[]
    {
        new CarFrame(new BodyFrame(new Vector3(x, 0.4f, 0), Quaternion.CreateFromAxisAngle(Vector3.UnitY, 0.5f), new Vector3(20, 0, 0),
                                   new Vector3(0, 1.5f, 0)),
                     new CarStatus(42.0f, CarStatusFlags.Boosting | CarStatusFlags.Grounded | CarStatus.WheelFlag(2), 0.2f, 1.25f, 0.0f,
                                   new Vector3(20, 0, 0), new Vector4(0.6f, 0.7f, 0.8f, 0.9f)), 77, 0.025f),
        new CarFrame(new BodyFrame(new Vector3(-x, 0.4f, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero),
                     new CarStatus(100.0f, CarStatusFlags.Demolished, 0.0f, 0.0f, 2.5f, Vector3.Zero, Vector4.One)),
    },
    Ball = new BodyFrame(new Vector3(0, 1.5f, 4), Quaternion.Identity, new Vector3(0, 5, 0), new Vector3(3, 0, 0)),
    PadCount = 34,
    PadsReady = (1UL << 34) - 1 - (1UL << 3),
    BallFrozen = true,
};

var original = Snapshot(3.0, 10.0f);
var payload = Bytes(original.Write);
var copy = WorldSnapshot.Read(payload);
Check(copy.Tick == original.Tick && copy.Time == original.Time && copy.Match == original.Match, "snapshot match state round trip");
Check(copy.Stats.SequenceEqual(original.Stats) && copy.Cars[0].Body == original.Cars[0].Body && copy.Ball == original.Ball,
      "snapshot bodies (with angular velocity) and stats round trip");
Check(copy.Cars[0].InputSequence == 77 && copy.Cars[0].InputAge == 0.025f && copy.Cars[1].InputSequence == 0,
      "snapshot echoes each driver's last input and its age");
var status = copy.Cars[0].Status;
Check(status.Flags == original.Cars[0].Status.Flags && MathF.Abs(status.Boost - 42.0f) < 0.05f &&
      MathF.Abs(status.FlipTimeRemaining - 1.25f) < 0.01f && status.IsWheelTouching(2) && !status.IsWheelTouching(1) &&
      MathF.Abs(status.GetWheelExtension(3) - 0.9f) < 0.005f, "car status survives half-float packing");
Check(copy.Cars[1].Status.Has(CarStatusFlags.Demolished) && MathF.Abs(copy.Cars[1].Status.RespawnTimeRemaining - 2.5f) < 0.01f,
      "demolition state round trip");
Check(copy.PadCount == 34 && copy.IsPadReady(0) && !copy.IsPadReady(3) && copy.IsPadReady(33), "pad mask round trip");
var liveBall = new WorldSnapshot { Tick = 2, Time = 3.5, Stats = original.Stats, Cars = original.Cars, Ball = original.Ball, BallFrozen = false };
Check(copy.BallFrozen && !WorldSnapshot.Read(Bytes(liveBall.Write)).BallFrozen, "ball frozen flag round trip");
Check(payload.Length < 300, $"snapshot stays small ({payload.Length} bytes)");
var truncatedEverywhere = true;
for (var length = 0; length < payload.Length; length++)
    truncatedEverywhere &= Throws(() => WorldSnapshot.Read(payload.AsSpan(0, length)));
Check(truncatedEverywhere, "every truncation of a snapshot is rejected");
var poisoned = (byte[])payload.Clone();
BitConverter.GetBytes(float.NaN).CopyTo(poisoned, 4 + 8 + 1 + 2 + 2); // the match clock
Check(Throws(() => WorldSnapshot.Read(poisoned)), "non-finite numbers are rejected");
var badPhase = (byte[])payload.Clone();
badPhase[12] = 99;
Check(Throws(() => WorldSnapshot.Read(badPhase)), "unknown match phase is rejected");

// ---- Playback ---------------------------------------------------------------------------------------------------

// ---- Goal replays ------------------------------------------------------------------------------------------------

Check(copy.Match.Replay == new ReplayStatus(4.5f, 1, 2), "replay progress and skip votes round trip");
var fromSnapshot = ReplayFrame.From(original);
Check(fromSnapshot.Time == 3.0 && !fromSnapshot.BallLive && fromSnapshot.Cars.Length == 2 &&
      fromSnapshot.Cars[0].Body == original.Cars[0].Body && fromSnapshot.Cars[1].Status == original.Cars[1].Status,
      "a snapshot records as a replay frame on the server's clock");

ReplayFrame Frame(double time, float x, bool live = true, CarStatusFlags flags = CarStatusFlags.None) => new(
    time,
    new[] { new ReplayCarFrame(new BodyFrame(new Vector3(x, 0.4f, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero),
                               new CarStatus(50.0f, flags, 0.0f, 0.0f, 0.0f, Vector3.Zero, Vector4.One)) },
    new BodyFrame(new Vector3(x * 2, 1.5f, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero), live);

var recording = new ReplayBuffer(2.0);
for (var step = 0; step <= 300; step++) recording.Add(Frame(step / 60.0, step * 0.01f));
Check(recording.EndTime == 5.0 && recording.StartTime >= 3.0 - 1e-9 && recording.StartTime < 3.0 + 1.0 / 60.0,
      $"the recording keeps only its last seconds ({recording.StartTime:0.000}-{recording.EndTime:0.000})");
var between = recording.Sample(4.0 + 0.5 / 60.0)!;
Check(MathF.Abs(between.Cars[0].Body.Position.X - (240.5f * 0.01f)) < 1e-4f && Math.Abs(between.Time - (4.0 + 0.5 / 60.0)) < 1e-9,
      "sampling blends between recorded frames");
Check(recording.Sample(-1.0)!.Time == recording.StartTime && recording.Sample(99.0)!.Time == 5.0, "sampling clamps to the recording");
Check(!recording.TryFindGoal(out _), "no goal is found while the ball stays in play");

var jump = ReplayFrame.Interpolate(Frame(0.0, 0.0f), Frame(0.1, 50.0f, flags: CarStatusFlags.Boosting), 0.4f);
Check(jump.Cars[0].Body.Position.X == 0.0f && !jump.Cars[0].Status.Has(CarStatusFlags.Boosting),
      "a teleport between frames snaps, and discrete state comes from the nearer frame");
Check(ReplayFrame.Interpolate(Frame(0.0, 0.0f), Frame(0.1, 1.0f, flags: CarStatusFlags.Boosting), 0.6f).Cars[0].Status.Has(CarStatusFlags.Boosting),
      "the later frame's state shows past the midpoint");

var goalRecording = new ReplayBuffer(14.0);
for (var step = 0; step <= 600; step++) goalRecording.Add(Frame(step / 60.0, 0.0f, live: step <= 420));
Check(goalRecording.TryFindGoal(out var foundGoal) && Math.Abs(foundGoal - 7.0) < 1e-9, $"the goal is the last moment the ball was in play ({foundGoal})");
goalRecording.Add(Frame(1.0, 0.0f));
Check(goalRecording.Count == 1, "a clock that went back starts the recording afresh");

var pacing = ReplayPacing.Default;
var plan = ReplayTimeline.Plan(7.0, 0.0, 10.0, 7.0f, pacing);
var slowPlayback = (pacing.SlowLead + pacing.SlowTail) / pacing.SlowRate;
Check(MathF.Abs(plan.Duration - 7.0f) < 1e-4f, $"the replay fills the time the match holds ({plan.Duration:0.000} s)");
Check(Math.Abs(plan.EndTime - (7.0 + pacing.Tail)) < 1e-6 && Math.Abs(plan.RecordedTime(plan.Duration) - plan.EndTime) < 1e-6,
      "it ends a short tail after the goal");
var leadIn = 7.0 - slowPlayback - (pacing.Tail - pacing.SlowTail);
Check(Math.Abs(plan.StartTime - (7.0 - pacing.SlowLead - leadIn)) < 1e-5, $"the build-up takes what time is left (starts {plan.StartTime:0.000})");
var goalPlayback = leadIn + pacing.SlowLead / pacing.SlowRate;
Check(Math.Abs(plan.RecordedTime(goalPlayback) - 7.0) < 1e-5 && plan.Rate(goalPlayback - 0.1) < 1.0f && plan.Rate(0.5) == 1.0f &&
      plan.Rate(plan.Duration - 0.05) == 1.0f, "slow motion runs through the goal and normal speed either side");
var monotonic = true;
for (var t = 0.0; t < plan.Duration; t += 0.01) monotonic &= plan.RecordedTime(t + 0.01) >= plan.RecordedTime(t);
Check(monotonic, "replay time never runs backwards");
var shortRecording = ReplayTimeline.Plan(7.0, 6.0, 10.0, 7.0f, pacing);
Check(shortRecording.StartTime == 6.0 && shortRecording.Duration < 7.0f && Math.Abs(shortRecording.RecordedTime(0) - 6.0) < 1e-9,
      "a goal soon after recording began replays what there is");
var rushed = ReplayTimeline.Plan(7.0, 0.0, 10.0, 1.0f, pacing);
Check(MathF.Abs(rushed.Duration - 1.0f) < 1e-4f && Math.Abs(rushed.EndTime - (7.0 + pacing.Tail)) < 1e-6,
      "a short hold cuts the build-up and keeps the finish");
var cutTail = ReplayTimeline.Plan(7.0, 0.0, 7.2, 7.0f, pacing);
Check(Math.Abs(cutTail.EndTime - 7.2) < 1e-9, "the tail stops where the recording does");

var skip = new ReplaySkipVote { VotersNeeded = 2 };
Check(skip.Vote(0) && !skip.Vote(0) && skip.Votes == 1 && !skip.Passed, "each player votes once");
Check(skip.Vote(1) && skip.Passed, "the replay is skipped once every player has voted");
skip.Clear();
Check(skip.Votes == 0 && !skip.Passed && !new ReplaySkipVote().Passed, "votes clear, and nobody to vote means no skip");

var timeline = new SnapshotTimeline(0.05f);
Check(!timeline.Advance(0.016f, out _, out _, out _), "no playback before the first snapshot");
timeline.Add(Snapshot(1.0, 0.0f));
timeline.Add(Snapshot(1.1, 10.0f));
Check(timeline.Advance(0.0f, out var from, out var to, out var amount) && from.Time == 1.0 && to.Time == 1.1 &&
      MathF.Abs(amount - 0.5f) < 0.01f, "first sample starts the delay behind the newest snapshot");
timeline.Add(Snapshot(1.0, 99.0f));
Check(timeline.Latest!.Time == 1.1, "out-of-order snapshots are ignored");
timeline.Advance(0.04f, out from, out to, out amount);
Check(from.Time == 1.0 && amount > 0.5f && amount < 1.0f, "playback advances between snapshots");
timeline.Advance(0.2f, out from, out to, out amount);
Check(from.Time == 1.1 && to.Time == 1.1, "playback holds the newest snapshot when packets are late");
timeline.Add(Snapshot(5.0, 0.0f));
timeline.Advance(0.016f, out from, out _, out _);
Check(Math.Abs(timeline.PlaybackTime - 4.95) < 1e-6, "a long gap resynchronises instead of crawling");

var remote = new RemoteCarInput();
remote.Receive(input);
remote.Update(0.3f);
Check(remote.Read().Has(CarButtons.Boost), "remote input holds between packets");
remote.Update(0.3f);
Check(remote.Read() == input.Released(), "stale remote input lets go but keeps the press count");

// ---- Rollback prediction ----------------------------------------------------------------------------------------

RollbackStep StepAt(double time) => new(time, default, default, default, default, default);
var history = new RollbackHistory(keepSeconds: 1.0);
var stamp = history.NextStepTime(10.0);
history.Add(StepAt(stamp));
history.Add(StepAt(history.NextStepTime(10.0))); // two steps in one frame share a clock reading
Check(MathF.Abs((float)(history[1].Time - history[0].Time) - RollbackHistory.FixedStep) < 1e-6f,
      "steps run in one frame are still stamped 1/60 s apart");
history.Add(StepAt(history.NextStepTime(10.5)));
Check(Math.Abs(history[2].Time - 10.5) < 1e-9, "step stamps re-anchor to the clock after a hitch");
for (var step = 1; step <= 90; step++) history.Add(StepAt(10.5 + step * RollbackHistory.FixedStep));
Check(history.Count is 60 or 61 && history[0].Time >= 10.5 + 29 * RollbackHistory.FixedStep - 1e-9,
      $"history keeps about its window ({history.Count} steps)");
var nearest = history.IndexNearest(history[20].Time + 0.004);
Check(nearest == 20 && history.IndexNearest(history[20].Time + 0.012) == 21, "the nearest step to a moment is found");
Check(history.IndexNearest(0.0) == -1 && history.IndexNearest(history[^1].Time + 0.5) == -1,
      "moments outside the history find nothing");
history.Replace(5, history[5] with { CarInput = new CarStepInput(1, 0, 0, 0, false, false, true, false, false, default) });
var countBefore = history.Count;
Check(history[5].CarInput.Boosting && history.Count == countBefore, "replayed steps are rewritten in place");

var serverClock = new ServerClock();
Check(!serverClock.HasEstimate, "no clock mapping before an echo");
serverClock.AddSample(clientTime: 105.0, serverTime: 5.0);
Check(serverClock.HasEstimate && Math.Abs(serverClock.ToClient(6.0) - 106.0) < 1e-9, "the first echo sets the mapping");
for (var sample = 0; sample < 60; sample++) serverClock.AddSample(100.0 + 5.0 + 0.02 * ((sample % 3) - 1), 5.0);
Check(Math.Abs(serverClock.Offset - 100.0) < 0.01, $"jitter averages out ({serverClock.Offset - 100.0:0.0000} s)");
serverClock.AddSample(100.0 + 5.0 + 0.5, 5.0);
Check(Math.Abs(serverClock.Offset - 100.0) < 0.01, "one stalled echo barely moves the mapping");

var moving = new BodyFrame(new Vector3(0, 1, 0), Quaternion.Identity, new Vector3(10, 0, 0), new Vector3(0, MathF.PI, 0));
var advanced = BodyExtrapolation.Advance(moving, 0.5f);
Check(Vector3.Distance(advanced.Position, new Vector3(5, 1, 0)) < 1e-5f &&
      MathF.Abs(MathF.Abs(Quaternion.Dot(advanced.Rotation, Quaternion.CreateFromAxisAngle(Vector3.UnitY, MathF.PI / 2))) - 1) < 1e-5f,
      "extrapolation moves and turns a body at its velocities");
Check(Vector3.Distance(BodyExtrapolation.Advance(moving, -0.1f).Position, new Vector3(-1, 1, 0)) < 1e-5f,
      "extrapolation steps back by small negative times (aligning a snapshot with a step)");
Check(!BodyExtrapolation.Diverged(moving, moving with { Position = moving.Position + new Vector3(0.05f, 0, 0) }, 0.08f, 0.8f, 0.05f) &&
      BodyExtrapolation.Diverged(moving, moving with { Position = moving.Position + new Vector3(0.1f, 0, 0) }, 0.08f, 0.8f, 0.05f) &&
      BodyExtrapolation.Diverged(moving, moving with { Velocity = new Vector3(11, 0, 0) }, 0.08f, 0.8f, 0.05f) &&
      BodyExtrapolation.Diverged(moving, moving with { Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitX, 0.1f) }, 0.08f, 0.8f, 0.05f) &&
      !BodyExtrapolation.Diverged(moving, moving with { Rotation = new Quaternion(0, 0, 0, -1) }, 0.08f, 0.8f, 0.05f),
      "divergence respects each tolerance and ignores the quaternion sign");

var ping = PingMessage.Read(Bytes(new PingMessage(12.5, 42.0f).Write));
Check(ping == new PingMessage(12.5, 42.0f) && PingMessage.Read(Bytes(new PingMessage(1.0).Write)).ReportedRoundTripMs < 0,
      "pings carry the sender's measured round trip (negative before the first)");

// ---- Menu parsing -----------------------------------------------------------------------------------------------

Check(MenuInput.TryParseAddress(" 192.168.1.20 ", "7777", out var address, out var port, out _) && address == "192.168.1.20" && port == 7777,
      "address with separate port");
Check(MenuInput.TryParseAddress("pc.local:8000", "7777", out address, out port, out _) && address == "pc.local" && port == 8000,
      "host:port in the address box wins");
Check(!MenuInput.TryParseAddress("", "7777", out _, out _, out _) && !MenuInput.TryParseAddress("x", "70000", out _, out _, out _) &&
      !MenuInput.TryParseAddress("x", "0", out _, out _, out _), "empty address and invalid ports are refused");
Check(MenuInput.TryParseAddress("::1", "7777", out address, out _, out _) && address == "::1", "IPv6 addresses keep their colons");

// ---- MatchClient against a scripted host ---------------------------------------------------------------------------

const ushort TestPort = 47_777;
async Task<bool> Pump(MatchClient client, Func<bool> done, NetworkServer? server = null, double seconds = 5.0)
{
    var deadline = DateTime.UtcNow.AddSeconds(seconds);
    while (DateTime.UtcNow < deadline)
    {
        server?.Poll();
        client.Update(0.016f);
        if (done()) return true;
        await Task.Delay(5);
    }
    return false;
}

var refused = new MatchClient();
refused.Connect("127.0.0.1", TestPort, "ALEX");
Check(await Pump(refused, () => refused.State == ClientState.Failed) && refused.FailureReason!.Contains("No match is hosted"),
      $"connection refused reads clearly ({refused.FailureReason})");
refused.Dispose();

using (var host = new NetworkServer { MaxPayloadSize = NetProtocol.MaxPayloadBytes })
{
    var received = new List<NetworkMessage>();
    var peer = 0;
    host.ClientConnected += id => peer = id;
    host.MessageReceived += message => received.Add(message);
    host.Start(TestPort, bindAddress: "127.0.0.1");

    var client = new MatchClient();
    WorldSnapshot? got = null;
    NetMatchEvent? gotEvent = null;
    var joined = 0;
    client.Joined += () => joined++;
    client.SnapshotReceived += snapshot => got = snapshot;
    client.MatchEventReceived += matchEvent => gotEvent = matchEvent;
    client.Connect("127.0.0.1", TestPort, "<b>Sam</b>");
    Check(await Pump(client, () => received.Any(message => message.Channel == NetChannel.Hello), host), "client says hello");
    var greeting = HelloMessage.Read(received.First(message => message.Channel == NetChannel.Hello).Payload.Span);
    Check(greeting.Name == "BSAMB" && greeting.Version == NetProtocol.Version, "hello carries the sanitised name and version");

    host.Send(peer, NetChannel.Welcome, Bytes(new WelcomeMessage(1, 2, 60).Write));
    host.Send(peer, NetChannel.Roster, Bytes(new RosterMessage(new[] { new RosterEntry(true, "HOST"), new RosterEntry(true, "BSAMB") }).Write));
    Check(await Pump(client, () => client.State == ClientState.Joined && client.Roster.Length == 2, host) && joined == 1 &&
          client.Slot == 1 && client.SnapshotRate == 60, "welcome seats the client");

    client.SendReady();
    client.SendInput(input);
    client.SendInput(input); // unchanged inside the heartbeat: not resent
    Check(await Pump(client, () => received.Count(message => message.Channel == NetChannel.Input) >= 1 &&
                                   received.Any(message => message.Channel == NetChannel.Ready), host), "ready and input reach the host");
    await Pump(client, () => false, host, 0.05);
    Check(received.Count(message => message.Channel == NetChannel.Input) == 1, "unchanged input is not resent within the heartbeat");

    host.Send(peer, NetChannel.Snapshot, payload);
    host.Send(peer, NetChannel.MatchEvent, Bytes(goal.Write));
    Check(await Pump(client, () => got is not null && gotEvent is not null, host) && got!.Cars.Length == 2 && gotEvent == goal,
          "snapshots and events reach the client");
    var inputsBefore = received.Count(message => message.Channel == NetChannel.Input);
    await Pump(client, () => false, host, 0.15); // past the heartbeat, so the unchanged input goes out again
    client.SendInput(input);
    Check(await Pump(client, () => received.Count(message => message.Channel == NetChannel.Input) > inputsBefore, host) &&
          InputMessage.Read(received.Last(message => message.Channel == NetChannel.Input).Payload.Span).AckTick == original.Tick,
          "the heartbeat input acknowledges the newest snapshot");
    var inputs = received.Where(message => message.Channel == NetChannel.Input)
        .Select(message => InputMessage.Read(message.Payload.Span).Sequence).ToArray();
    Check(inputs.Zip(inputs.Skip(1)).All(pair => pair.Second == pair.First + 1) && inputs[0] == 1,
          "input sequence numbers start at 1 and count up");
    Check(client.TryGetInputSendTime(inputs[^1], out var sentAt) && sentAt <= client.Now && client.Now - sentAt < 2.0 &&
          !client.TryGetInputSendTime(0, out _) && !client.TryGetInputSendTime(inputs[^1] + 1, out _),
          "send times are remembered by sequence for prediction");
    client.SendReplaySkip();
    Check(await Pump(client, () => received.Any(message => message.Channel == NetChannel.ReplaySkip), host) &&
          received.First(message => message.Channel == NetChannel.ReplaySkip).Payload.IsEmpty,
          "a replay skip vote reaches the host");

    // Answer pings so the round trip is measured.
    host.MessageReceived += message =>
    {
        if (message.Channel == NetChannel.Ping) host.Send(message.PeerId, NetChannel.Pong, message.Payload.Span);
    };
    Check(await Pump(client, () => client.RoundTripMilliseconds is not null, host, 3.0), $"ping is measured ({client.RoundTripMilliseconds:0.0} ms)");

    host.Send(peer, NetChannel.Reject, Bytes(new RejectMessage("The match is full.").Write));
    Check(await Pump(client, () => client.State == ClientState.Failed, host) && client.FailureReason == "The match is full.",
          "a rejection is shown with the host's reason");
    client.Dispose();

    var dropped = new MatchClient();
    dropped.Connect("127.0.0.1", TestPort, "ALEX");
    await Pump(dropped, () => received.Count(message => message.Channel == NetChannel.Hello) == 2, host);
    var newest = peer;
    host.Send(newest, NetChannel.Welcome, Bytes(new WelcomeMessage(0, 2, 60).Write));
    await Pump(dropped, () => dropped.State == ClientState.Joined, host);
    host.Send(newest, NetChannel.Snapshot, new byte[] { 1, 2, 3 });
    Check(await Pump(dropped, () => dropped.State == ClientState.Failed, host) && dropped.FailureReason!.Contains("bad data"),
          "a malformed snapshot drops the connection, even with nobody listening for snapshots");
    dropped.Dispose();

    var lost = new MatchClient();
    lost.Connect("127.0.0.1", TestPort, "ALEX");
    await Pump(lost, () => received.Count(message => message.Channel == NetChannel.Hello) == 3, host);
    host.Disconnect(peer);
    Check(await Pump(lost, () => lost.State == ClientState.Failed, host), $"a dropped connection fails the client ({lost.FailureReason})");
    lost.Dispose();
}

Console.WriteLine(failures == 0 ? "PASS: RocketLeg net tests" : $"FAILED: {failures} check(s)");
return failures == 0 ? 0 : 1;
