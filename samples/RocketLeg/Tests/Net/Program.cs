// RocketLeg online play: protocol codecs, malformed-input rejection, snapshot playback, menu address parsing and the
// MatchClient handshake against a scripted host over real TCP. Run:
//   dotnet run --project samples/RocketLeg/Tests/Net/RocketLeg.NetTests.csproj -c Release
using System.IO;
using System.Numerics;
using PlutoGE.ScriptCore.Networking;
using RocketLeg.Scripts;
using RocketLeg.Scripts.Net;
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

Check(NetProtocol.SanitizeName("<b>al ex</b>") == "BAL EXB" && NetProtocol.SanitizeName("a#b=c/d") == "ABCD",
      "names lose markup characters");
Check(NetProtocol.SanitizeName("  ") == "PLAYER" && NetProtocol.SanitizeName(new string('a', 40)).Length == NetProtocol.MaxNameLength,
      "names fall back when empty and are capped");

// ---- Snapshots --------------------------------------------------------------------------------------------------

WorldSnapshot Snapshot(double time, float x, MatchPhase phase = MatchPhase.Playing) => new()
{
    Tick = (uint)(time * 60),
    Time = time,
    Match = new MatchSnapshot(phase, 2, 1, 123.5f, false, true, 0.0f, null),
    Stats = new[] { new PlayerStatsData(2, 1, 9), new PlayerStatsData(1, 0, 4) },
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

// ---- Prediction ---------------------------------------------------------------------------------------------------

// A car driving along +X at 10 m/s, simulated "locally" at 120 fps with a prediction error; the "server" knows the
// true path and every 1/60 s reports the state as it was `latency` seconds earlier, as snapshots do.
(float FinalError, float WorstOvershoot, float FirstReconcile) RunPrediction(Vector3 initialError, float yawError, double latency,
                                                                              double seconds = 1.5)
{
    var corrector = new PredictionCorrector();
    var velocity = new Vector3(10, 0, 0);
    Vector3 Truth(double t) => velocity * (float)t;
    var position = Truth(0) + initialError;
    var rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, yawError);
    var localVelocity = velocity;
    const float dt = 1.0f / 120.0f;
    var worstOvershoot = 0.0f;
    var firstReconcile = float.NaN;
    var nextSnapshot = 1.0 / 60.0;
    var direction = initialError.LengthSquared() > 0 ? Vector3.Normalize(initialError) : Vector3.UnitX;
    for (var now = 0.0; now < seconds; now += dt)
    {
        var step = corrector.Step(dt);
        position += step.Position;
        rotation = Quaternion.Normalize(step.Rotation * rotation);
        localVelocity += step.Velocity;
        corrector.Shift(step);
        position += localVelocity * dt;
        corrector.Record(now + dt, new PredictedState(position, rotation, localVelocity, Vector3.Zero, 50));
        if (now + dt >= nextSnapshot)
        {
            nextSnapshot += 1.0 / 60.0;
            var described = now + dt - latency;
            if (described > 0 && corrector.Reconcile(described, new PredictedState(Truth(described), Quaternion.Identity, velocity,
                                                                                   Vector3.Zero, 50), out var immediate, out var error))
            {
                if (float.IsNaN(firstReconcile)) firstReconcile = error;
                position += immediate.Position;
                rotation = Quaternion.Normalize(immediate.Rotation * rotation);
                localVelocity += immediate.Velocity;
                corrector.Shift(immediate);
            }
        }
        // Past the true path in the direction the error pointed means the correction was counted more than once.
        worstOvershoot = MathF.Max(worstOvershoot, -Vector3.Dot(position - Truth(now + dt), direction));
    }
    var finalError = (position - Truth(seconds)).Length() + 2.0f * MathF.Acos(Math.Clamp(MathF.Abs(rotation.W), 0, 1));
    return (finalError, worstOvershoot, firstReconcile);
}

var drift = RunPrediction(new Vector3(0.5f, 0, 0.3f), 0.0f, latency: 0.08);
Check(MathF.Abs(drift.FirstReconcile - new Vector3(0.5f, 0, 0.3f).Length()) < 0.01f,
      $"latency is cancelled: the first measured error is the real one ({drift.FirstReconcile:0.000} m)");
Check(drift.FinalError < 0.005f, $"a small error blends out ({drift.FinalError:0.0000} m left)");
Check(drift.WorstOvershoot < 0.01f, $"corrections are not counted twice (overshoot {drift.WorstOvershoot:0.0000} m)");
var laggy = RunPrediction(new Vector3(0, 0, 1.5f), 0.0f, latency: 0.25);
Check(laggy.FinalError < 0.005f && laggy.WorstOvershoot < 0.01f,
      $"a 250 ms connection converges without overshoot ({laggy.FinalError:0.0000} m, {laggy.WorstOvershoot:0.0000} m)");
var turned = RunPrediction(Vector3.Zero, 0.4f, latency: 0.08);
Check(turned.FinalError < 0.005f, $"a heading error blends out ({turned.FinalError:0.0000} rad left)");

var snapper = new PredictionCorrector();
snapper.Record(1.0, new PredictedState(new Vector3(0, 0, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero, 20));
snapper.Record(1.1, new PredictedState(new Vector3(1, 0, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero, 20));
Check(snapper.Reconcile(1.05, new PredictedState(new Vector3(10.5f, 0, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero, 20),
                        out var snap, out var snapError) &&
      MathF.Abs(snap.Position.X - 10.0f) < 1e-4f && MathF.Abs(snapError - 10.0f) < 1e-4f && snapper.Pending.IsNegligible,
      "a large error (a contact resolved differently) snaps at once, measured against interpolated history");
Check(snapper.Reconcile(1.05, new PredictedState(new Vector3(0.5f, 0, 0), Quaternion.Identity, Vector3.Zero, Vector3.Zero, 100),
                        out var boosted, out _) && MathF.Abs(boosted.Boost - 80.0f) < 1e-4f && boosted.Position == Vector3.Zero &&
      snapper.Pending.Boost == 0.0f, "boost pickups correct at once while motion blends");
Check(!snapper.Reconcile(0.5, default, out _, out _), "a moment before the recorded history is skipped");
var flipped = new PredictionCorrector();
flipped.Record(1.0, new PredictedState(Vector3.Zero, Quaternion.Identity, Vector3.Zero, Vector3.Zero, 0));
flipped.Reconcile(1.0, new PredictedState(Vector3.Zero, new Quaternion(0, 0, 0, -1), Vector3.Zero, Vector3.Zero, 0), out var same, out _);
Check(same.IsNegligible && flipped.Pending.IsNegligible, "the same rotation with the opposite quaternion sign is no error");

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
