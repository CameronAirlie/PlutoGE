using System;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Session;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts.UI;

/// <summary>
/// The match HUD, built in the native UI on this entity's canvas: scoreboard
/// and clock, the boost meters of this machine's players, centre banners, the event feed, the
/// session line, the controls panel, the goal replay overlay and the
/// end-of-match card. It presents the
/// <see cref="ArenaSession"/>'s <see cref="IMatchState"/> and roster, whether
/// this machine runs the match or mirrors a host's, and never changes them.
/// </summary>
public sealed class RocketLegHud : ScriptBehaviour
{
    [SerializedField] private GameObject? session;
    // An unprompted controls panel closes itself after this much live play.
    [SerializedField] private float helpAutoCloseSeconds = 10.0f;
    [SerializedField, InputMappingAsset] private string inputMappingAsset = "project://Input/RocketLeg.plutoinput";

    private ArenaSession? _session;
    private IMatchState? _match;
    private IPlayerNames? _names;
    private PlayerRoster? _roster;
    private InputActionMap? _inputActions;
    private HudNode? _root;
    private ScoreboardView? _scoreboard;
    private BoostMeterView? _blueBoost;
    private BoostMeterView? _orangeBoost;
    private BannerView? _banner;
    private EventFeedView? _feed;
    private SessionLineView? _sessionLine;
    private HelpPanelView? _help;
    private MatchResultView? _result;
    private ReplayHudView? _replay;
    private CameraTagView? _cameraTag;
    private float _helpTimer = -1.0f;

    public override void OnCreate()
    {
        if (!string.IsNullOrWhiteSpace(inputMappingAsset))
        {
            try { _inputActions = InputActionMap.Load(inputMappingAsset); }
            catch (Exception exception)
            {
                Debug.LogError($"Unable to load RocketLeg input map '{inputMappingAsset}': {exception.Message}");
            }
        }
        _root = HudScreen.Create(GameObject).Root;
    }

    public override void OnDestroy() => Unbind();

    public override void OnUpdate(float deltaTime)
    {
        // The session builds its mode in its own OnCreate; bind on the first update that finds it.
        if (_match is null && !TryBind()) return;
        var match = _match!;
        _sessionLine?.Update(_session!.Status, _session.IsOnline);
        if (!match.HasStarted) return;

        var snapshot = match.Snapshot;
        UpdateHelp(snapshot, deltaTime);
        if (snapshot.Phase == MatchPhase.Countdown) _banner?.ShowCountdown(snapshot.CountdownSeconds, snapshot.Overtime);
        _scoreboard?.Update(snapshot, deltaTime);
        _replay?.Update(snapshot, _session!.Replay, deltaTime);
        // A replay's cars are recordings: their live gauges would be misleading.
        var replaying = _replay?.IsVisible == true;
        _blueBoost?.Update(replaying ? null : GaugeCar(Team.Blue), _names!);
        _orangeBoost?.Update(replaying ? null : GaugeCar(Team.Orange), _names!);
        _banner?.Update(deltaTime);
        _feed?.Update(deltaTime);
        // A replay has the camera, and the end-of-match screen has no use for the tag.
        var camera = _session!.Camera;
        _cameraTag?.Update(replaying || snapshot.Phase == MatchPhase.MatchOver || camera is null || !camera.Enabled
                               ? null : camera.ModeLabel, deltaTime);
    }

    /// <summary>
    /// The team's car when a player on this machine drives it: online, each player sees only their own boost; two
    /// players sharing a screen see both.
    /// </summary>
    private ArcadeCarController? GaugeCar(Team team) =>
        _match!.Car(team) is { } car && _roster!.IsLocal(car) ? car : null;

    private bool TryBind()
    {
        session ??= GameObject.Find("Session");
        _session ??= session?.GetComponent<ArenaSession>();
        if (_session?.Match is not { } match || _session.Roster is not { } roster || _root is null) return false;

        _match = match;
        _names = roster;
        _roster = roster;
        var local = _session.Mode?.Mode == SessionMode.Local;
        _scoreboard = new ScoreboardView(_root);
        _blueBoost = new BoostMeterView(_root, Team.Blue, Anchors.BottomLeft);
        _orangeBoost = new BoostMeterView(_root, Team.Orange, Anchors.BottomRight);
        _feed = new EventFeedView(_root);
        _banner = new BannerView(_root);
        _sessionLine = new SessionLineView(_root);
        var showHelp = SettingsService.Current.ShowControlsOnStart;
        _help = new HelpPanelView(_root, local, _session.CanRestartMatch) { IsOpen = showHelp };
        if (showHelp) _helpTimer = MathF.Max(helpAutoCloseSeconds, 0.0f);
        _result = new MatchResultView(_root);
        _replay = new ReplayHudView(_root);
        _cameraTag = new CameraTagView(_root);

        _match.PhaseChanged += OnPhaseChanged;
        _match.GoalScored += OnGoalScored;
        _match.Demolition += OnDemolition;
        _match.BallPlay += OnBallPlay;
        _session.Notice += OnNotice;
        return true;
    }

    private void Unbind()
    {
        if (_match is not null)
        {
            _match.PhaseChanged -= OnPhaseChanged;
            _match.GoalScored -= OnGoalScored;
            _match.Demolition -= OnDemolition;
            _match.BallPlay -= OnBallPlay;
        }
        if (_session is not null) _session.Notice -= OnNotice;
    }

    private void UpdateHelp(in MatchSnapshot snapshot, float deltaTime)
    {
        if (_help is null) return;
        if (!PlayerInputGate.IsBlocked && _inputActions?.WasPressed("ToggleHelp") == true)
        {
            _help.IsOpen = !_help.IsOpen;
            _helpTimer = -1.0f;
        }
        if (_helpTimer < 0.0f || snapshot.Phase != MatchPhase.Playing) return;
        _helpTimer -= deltaTime;
        if (_helpTimer < 0.0f) _help.IsOpen = false;
    }

    private void OnPhaseChanged(MatchPhase phase)
    {
        if (_match is null) return;
        switch (phase)
        {
            case MatchPhase.Countdown:
                _result?.Hide();
                if (_match.Snapshot is { BlueScore: 0, OrangeScore: 0, Overtime: false }) _feed?.Clear();
                break;
            case MatchPhase.Playing:
                _banner?.ShowGo();
                break;
            case MatchPhase.Replay:
                _banner?.Hide();
                break;
            case MatchPhase.MatchOver:
                _banner?.Hide();
                _result?.Show(_match.Snapshot, _match, _names!,
                              _session?.CanRestartMatch == true ? "PRESS R OR OPEN THE MENU FOR A REMATCH" : "WAITING FOR THE HOST TO START A REMATCH");
                break;
        }
    }

    private void OnGoalScored(GoalEvent goal)
    {
        _banner?.ShowGoal(goal, _names!);
        _scoreboard?.Pop(goal.Team);
        var who = HudText.Credit(goal, _names!);
        _feed?.Push(goal.OwnGoal ? $"{who}  OWN GOAL" : $"{who}  SCORED", goal.Team);
    }

    private void OnDemolition(DemolitionEvent demolition) =>
        _feed?.Push($"{_names!.NameOf(demolition.Attacker)}  DEMOLISHED  {_names.NameOf(demolition.Victim)}",
                    demolition.Attacker.Team);

    private void OnBallPlay(BallPlayEvent play) =>
        _feed?.Push($"{_names!.NameOf(play.Player)}  {(play.Kind == BallPlayKind.Save ? "SAVE!" : "SHOT ON GOAL")}",
                    play.Player.Team);

    private void OnNotice(string text, Team team) => _feed?.Push(text, team);
}
