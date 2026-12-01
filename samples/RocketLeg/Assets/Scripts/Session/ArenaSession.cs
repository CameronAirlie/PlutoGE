using System;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Replay;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// The arena scene's composition root. On load it takes the session chosen in the main menu (or by
/// <see cref="LaunchOptions"/>, or plays locally when the arena is opened directly), builds the matching
/// <see cref="IArenaMode"/>, and wires the shared pieces: goal effects and replays, the chase camera's car and match
/// hotkeys.
/// Presentation (HUD, pause menu) reads <see cref="Match"/>, <see cref="Roster"/> and <see cref="Status"/> from here
/// and never needs to know which mode is running.
/// </summary>
public sealed class ArenaSession : ScriptBehaviour
{
    [SerializedField] private GameObject? match;
    [SerializedField] private GameObject? ball;
    [SerializedField] private GameObject? chaseCamera;
    [SerializedField] private GameObject? goalExplosion;
    [SerializedField] private string menuScene = "project://Scenes/MainMenu.plutoscene";
    // Server: snapshots sent per second. Client: how far behind the newest snapshot playback runs.
    [SerializedField] private int snapshotRate = 60;
    [SerializedField] private float interpolationDelay = 0.06f;
    // Client: simulate this player's own car locally and correct it from the server (off: it is a plain replica).
    [SerializedField] private bool clientPrediction = true;
    [SerializedField, InputMappingAsset] private string inputMappingAsset = "project://Input/RocketLeg.plutoinput";

    private InputActionMap? _actions;
    private GoalExplosion? _explosion;
    private RocketChaseCamera? _camera;
    private GoalReplay? _replay;
    private int _followedSlot = -1;
    private bool _leaving;
    private bool _modeEnded;

    public IArenaMode? Mode { get; private set; }
    public IMatchState? Match => Mode?.Match;
    public PlayerRoster? Roster => Mode?.Roster;
    public SessionStatus Status => Mode?.Status ?? new SessionStatus("NO SESSION");
    public bool CanRestartMatch => !_leaving && Mode?.CanRestartMatch == true;
    /// <summary>A goal replay is posing the arena on this machine.</summary>
    public bool IsShowingReplay => _replay?.IsPlaying == true;
    /// <summary>A goal replay is showing and players here may cut it short (the SkipReplay action).</summary>
    public bool CanSkipReplay => !_leaving && Mode?.CanSkipReplay == true && IsShowingReplay;
    public bool IsOnline => Mode?.Mode is SessionMode.Host or SessionMode.Client;

    /// <summary>Feed-worthy session news ("ALEX JOINED").</summary>
    public event Action<string, Team>? Notice;

    /// <summary>Finds the arena's session from any script in the scene.</summary>
    public static ArenaSession? Find() => GameObject.Find("Session")?.GetComponent<ArenaSession>();

    public override void OnCreate()
    {
        if (!LaunchOptions.IsHeadless) SettingsService.ApplyAll();
        if (!string.IsNullOrWhiteSpace(inputMappingAsset))
        {
            try { _actions = InputActionMap.Load(inputMappingAsset); }
            catch (Exception exception)
            {
                Debug.LogError($"Unable to load RocketLeg input map '{inputMappingAsset}': {exception.Message}");
            }
        }

        match ??= GameObject.Find("Match Manager");
        goalExplosion ??= GameObject.Find("Goal Explosion");
        chaseCamera ??= GameObject.Find("Chase Camera");
        var rules = match?.GetComponent<RocketLegMatch>();
        ball ??= GameObject.Find("Ball");
        var world = ArenaWorld.FindInScene(ball);
        if (rules is null || world.Cars.Count == 0 || world.Ball is null)
        {
            Debug.LogError("ArenaSession needs the Match Manager (RocketLegMatch), the Ball and the cars tagged \"car\".");
            return;
        }
        _explosion = goalExplosion?.GetComponent<GoalExplosion>();
        _camera = chaseCamera?.GetComponent<RocketChaseCamera>();

        var (request, seatedClient) = GameSession.Take();
        request ??= LaunchOptions.FromEnvironment() ?? SessionRequest.Local();
        var context = new ArenaContext(world, rules, new PlayerRoster(world.Cars), _actions,
                                       Math.Clamp(snapshotRate, 10, 120), Math.Clamp(interpolationDelay, 0.0f, 0.5f),
                                       clientPrediction);
        Mode = request.Mode switch
        {
            SessionMode.Host => new HostArenaMode(context, request),
            SessionMode.Client => new ClientArenaMode(context, request, seatedClient),
            _ => new LocalArenaMode(context),
        };
        if (request.Mode != SessionMode.Client) seatedClient?.Dispose();

        Mode.Ended += OnEnded;
        Mode.Notice += OnNotice;
        Mode.Match.GoalScored += PlayGoalEffect;
        // Replays are presentation: a headless server only runs the replay phase's timing.
        if (!LaunchOptions.IsHeadless) _replay = new GoalReplay(world, Mode.Match, _camera, _explosion);
        Debug.Log($"[RocketLeg] Arena session: {request.Mode}{(request.Dedicated ? " (dedicated)" : string.Empty)}.");
        Mode.Start();
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Mode is null || _leaving) return;
        Mode.Update(deltaTime);
        if (_leaving) return;
        // After the mode has applied network state, so the replay's poses are the ones shown.
        _replay?.Update(deltaTime);
        FollowLocalCar();
        if (PlayerInputGate.IsBlocked) return;
        if (CanRestartMatch && _actions?.WasPressed("RestartMatch") == true) RestartMatch();
        else if (CanSkipReplay && _actions?.WasPressed("SkipReplay") == true) Mode.SkipReplay();
    }

    public override void OnLateUpdate(float deltaTime)
    {
        if (Mode is null || _leaving) return;
        Mode.LateUpdate(deltaTime);
        _replay?.LateUpdate(deltaTime);
    }

    public override void OnDestroy()
    {
        EndMode();
        GamePause.IsPaused = false;
        GamePause.TimeScale = 1.0f;
    }

    public void RestartMatch()
    {
        if (CanRestartMatch) Mode!.RestartMatch();
    }

    /// <summary>
    /// Ends the session (closing the server or connection) and returns to the main menu, which shows
    /// <paramref name="message"/> if given. A dedicated server quits instead.
    /// </summary>
    public void Leave(string? message = null)
    {
        if (_leaving) return;
        _leaving = true;
        EndMode();
        GamePause.IsPaused = false;
        GamePause.TimeScale = 1.0f;
        GameSession.SetExitMessage(message);
        if (LaunchOptions.IsHeadless || !SceneManager.LoadScene(menuScene)) Application.Quit();
    }

    private void EndMode()
    {
        if (Mode is null || _modeEnded) return;
        _modeEnded = true;
        _replay?.Dispose();
        _replay = null;
        Mode.Ended -= OnEnded;
        Mode.Notice -= OnNotice;
        Mode.Match.GoalScored -= PlayGoalEffect;
        Mode.Dispose();
    }

    private void OnEnded(string reason)
    {
        Debug.LogWarning($"[RocketLeg] Session ended: {reason}");
        Leave(reason);
    }

    private void OnNotice(string text, Team team) => Notice?.Invoke(text, team);

    private void PlayGoalEffect(GoalEvent goal) => _explosion?.Play(goal.Position, goal.Team);

    /// <summary>The camera follows this machine's player once it has a seat (a client learns it on joining).</summary>
    private void FollowLocalCar()
    {
        if (_camera is null || Roster?.LocalSlot is not { } local || local.Index == _followedSlot) return;
        _followedSlot = local.Index;
        _camera.Follow(local.Car.GameObject);
    }
}
