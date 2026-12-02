using System;
using System.Linq;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Replay;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// The arena scene's composition root. On load it takes the session chosen in the main menu (or by
/// <see cref="LaunchOptions"/>, or plays locally when the arena is opened directly), builds the matching
/// <see cref="IArenaMode"/>, and wires the shared pieces: goal effects, goal replays (<see cref="ReplayDirector"/>),
/// the chase camera's car and match hotkeys.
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
    private ReplayDirector? _replay;
    private int _followedSlot = -1;
    private bool _leaving;
    private bool _modeEnded;

    public IArenaMode? Mode { get; private set; }
    public IMatchState? Match => Mode?.Match;
    /// <summary>The arena camera (for the HUD's camera tag); null if the scene has none.</summary>
    public RocketChaseCamera? Camera => _camera;
    public PlayerRoster? Roster => Mode?.Roster;
    public SessionStatus Status => Mode?.Status ?? new SessionStatus("NO SESSION");
    public bool CanRestartMatch => !_leaving && Mode?.CanRestartMatch == true;
    public bool IsOnline => Mode?.Mode is SessionMode.Host or SessionMode.Client;
    /// <summary>The goal replay on this machine, for the HUD; null before the session starts.</summary>
    public IReplayView? Replay => _replay;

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
        Mode.Match.PhaseChanged += OnPhaseChanged;
        _replay = new ReplayDirector(Mode.Match, world, Mode.ReplayFeed,
                                     chaseCamera is null ? null : new ReplayCamera(chaseCamera, _camera),
                                     new ReplaySkipInput(_actions, Mode.LocalPlayerNumbers.ToArray()),
                                     Mode.RequestReplaySkip,
                                     (position, team) => _explosion?.Play(position, team));
        Debug.Log($"[RocketLeg] Arena session: {request.Mode}{(request.Dedicated ? " (dedicated)" : string.Empty)}.");
        Mode.Start();
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Mode is null || _leaving) return;
        Mode.Update(deltaTime);
        if (_leaving) return;
        _replay?.Update(deltaTime);
        FollowLocalCar();
        if (CanRestartMatch && !PlayerInputGate.IsBlocked && _actions?.WasPressed("RestartMatch") == true) RestartMatch();
    }

    public override void OnLateUpdate(float deltaTime)
    {
        if (Mode is null || _leaving) return;
        Mode.LateUpdate(deltaTime);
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
        Mode.Ended -= OnEnded;
        Mode.Notice -= OnNotice;
        Mode.Match.GoalScored -= PlayGoalEffect;
        Mode.Match.PhaseChanged -= OnPhaseChanged;
        _replay?.Dispose();
        _replay = null;
        Mode.Dispose();
    }

    private void OnEnded(string reason)
    {
        Debug.LogWarning($"[RocketLeg] Session ended: {reason}");
        Leave(reason);
    }

    private void OnNotice(string text, Team team) => Notice?.Invoke(text, team);

    private void PlayGoalEffect(GoalEvent goal) => _explosion?.Play(goal.Position, goal.Team);

    // Each kickoff starts from the player's kickoff camera (ball cam on or off, per the settings).
    private void OnPhaseChanged(MatchPhase phase)
    {
        if (phase == MatchPhase.Countdown) _camera?.OnKickoff();
    }

    /// <summary>The camera follows this machine's player once it has a seat (a client learns it on joining).</summary>
    private void FollowLocalCar()
    {
        // A replay has the camera; the chase camera picks the car up once it is handed back.
        if (_camera is null || _replay?.IsShowing == true || Roster?.LocalSlot is not { } local || local.Index == _followedSlot) return;
        _followedSlot = local.Index;
        _camera.Follow(local.Car.GameObject);
    }
}
