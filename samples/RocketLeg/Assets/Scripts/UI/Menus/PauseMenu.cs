using System;
using System.Globalization;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.UI.Menus;

/// <summary>
/// The in-match menu, opened with Pause (Esc or Start): resume, settings, restart (where this machine runs the
/// match), leave and quit. A local match freezes while it is open; an online match cannot pause for everyone, so it
/// keeps running and only this player's controls are held.
/// </summary>
public sealed class PauseMenu : ScriptBehaviour
{
    [SerializedField] private GameObject? session;
    [SerializedField, InputMappingAsset] private string inputMappingAsset = "project://Input/RocketLeg.plutoinput";

    private readonly MenuStack _stack = new();
    private ArenaSession? _session;
    private InputActionMap? _actions;
    private HudNode? _backdrop;
    private PausePage? _pause;
    private ConfirmPage? _confirmLeave;
    private SettingsPage? _settings;
    private bool _pausedTime;

    public bool IsOpen => _stack.IsOpen;

    public override void OnCreate()
    {
        if (!string.IsNullOrWhiteSpace(inputMappingAsset))
        {
            try { _actions = InputActionMap.Load(inputMappingAsset); }
            catch (Exception exception)
            {
                Debug.LogError($"Unable to load RocketLeg input map '{inputMappingAsset}': {exception.Message}");
            }
        }

        var root = HudScreen.Create(GameObject, sortingOrder: 20).Root;
        _backdrop = root.Add("Backdrop").Fill().Shape("Menu-Backdrop");
        _backdrop.Visible = false;
        _pause = new PausePage(root, Close, () => _stack.Push(_settings!), RestartMatch, () => _stack.Push(_confirmLeave!), Application.Quit);
        _confirmLeave = new ConfirmPage(root, "LEAVE THE MATCH?", "LEAVE", () => _session?.Leave());
        _settings = new SettingsPage(root);
    }

    public override void OnDestroy() => Close();

    public override void OnUpdate(float deltaTime)
    {
        session ??= GameObject.Find("Session");
        _session ??= session?.GetComponent<ArenaSession>();
        if (_stack.IsOpen)
        {
            _pause!.Refresh(_session);
            _stack.Update(deltaTime);
        }

        if (PlutoGE.ScriptCore.UI.IsKeyboardCaptured) return;
        if (_actions?.WasPressed("Pause") == true)
        {
            if (!_stack.IsOpen) Open();
            else Back();
        }
        else if (_stack.IsOpen && _actions?.WasPressed("MenuBack") == true)
        {
            Back();
        }
    }

    public void Open()
    {
        if (_stack.IsOpen || _session is null) return;
        PlayerInputGate.Block(this);
        // Only a local match can stop the clock; online, the host and the other players keep going.
        if (_session.Mode?.Mode == SessionMode.Local)
        {
            _pausedTime = true;
            GamePause.IsPaused = true;
            GamePause.TimeScale = 0.0f;
        }
        _confirmLeave!.Detail = _session.Mode?.Mode switch
        {
            SessionMode.Host => "The match ends for everyone who joined.",
            SessionMode.Client => "You can rejoin from the main menu.",
            _ => "The score will be lost.",
        };
        _backdrop!.Visible = true;
        _stack.Push(_pause!);
    }

    public void Close()
    {
        _stack.Clear();
        if (_backdrop is not null) _backdrop.Visible = false;
        PlayerInputGate.Release(this);
        if (!_pausedTime) return;
        _pausedTime = false;
        GamePause.IsPaused = false;
        GamePause.TimeScale = 1.0f;
    }

    private void Back()
    {
        if (_stack.Depth <= 1) Close();
        else _stack.Back();
    }

    private void RestartMatch()
    {
        _session?.RestartMatch();
        Close();
    }
}

/// <summary>The pause menu's main page, with the session's state at the top.</summary>
public sealed class PausePage : MenuPage
{
    private readonly HudNode _heading;
    private readonly HudNode _status;
    private readonly MenuButton _resume;
    private readonly MenuButton _restart;
    private readonly MenuButton _leave;
    private readonly MenuButton _quit;
    private readonly MenuButton _settings;
    private bool _laidOut;

    public PausePage(HudNode parent, Action resume, Action settings, Action restart, Action leave, Action quit)
        : base(parent, "Pause", new Vector2(520, 560))
    {
        _heading = Heading("PAUSED");
        _status = Root.Band("Status", 76, 44, 40).Label(string.Empty, "Card-Body", UITextAlignment.TopLeft).Wrapping();
        _resume = Add("Resume", "RESUME", resume, "Menu-Button-Primary");
        _settings = Add("Settings", "SETTINGS", settings);
        _restart = Add("Restart", "RESTART MATCH", restart);
        _leave = Add("Leave", "LEAVE MATCH", leave, "Menu-Button-Danger");
        _quit = Add("Quit", "QUIT GAME", quit, "Menu-Button-Danger");
    }

    public override void OnShow() => _resume.Focus();

    /// <summary>Updates the heading, session line and which buttons apply, while the page is open.</summary>
    public void Refresh(ArenaSession? session)
    {
        var online = session?.IsOnline == true;
        _heading.Text = online ? "MENU  ·  MATCH STILL LIVE" : "PAUSED";
        var status = session?.Status ?? default;
        var line = status.Headline ?? string.Empty;
        if (status.PingMilliseconds is { } ping) line += $"  ·  {ping.ToString("0", CultureInfo.InvariantCulture)} MS";
        if (status.Detail is { } detail) line += $"<br>{detail}";
        _status.Text = line;

        // Restart only where this machine runs the match; the remaining buttons close the gap.
        var canRestart = session?.CanRestartMatch == true;
        if (_laidOut && _restart.Visible == canRestart) return;
        _laidOut = true;
        _restart.Visible = canRestart;
        var top = 136.0f;
        foreach (var button in new[] { _resume, _settings, _restart, _leave, _quit })
        {
            if (!button.Visible) continue;
            button.Node.Rect.Place(new Vector2(0, 1), new Vector2(1, 1), new Vector2(0.5f, 1), new Vector2(0, -top), new Vector2(-80, 60));
            top += 72.0f;
        }
    }

    private MenuButton Add(string name, string label, Action action, string style = "Menu-Button")
    {
        var button = MenuKit.Button(Root, name, label, style);
        button.Clicked += action;
        return button;
    }
}

/// <summary>A yes/no question; No (or Back) returns to the previous page.</summary>
public sealed class ConfirmPage : MenuPage
{
    private readonly HudNode _detail;
    private readonly MenuButton _cancel;

    public ConfirmPage(HudNode parent, string question, string confirmLabel, Action confirm)
        : base(parent, "Confirm", new Vector2(560, 300))
    {
        Heading(question);
        _detail = Root.Band("Detail", 90, 60, 40).Label(string.Empty, "Card-Body", UITextAlignment.TopLeft).Wrapping();
        var yes = MenuKit.Button(Root, "Confirm", confirmLabel, "Menu-Button-Danger");
        yes.Node.Pin(Anchors.BottomRight, new Vector2(40, 36), new Vector2(220, 60));
        yes.Clicked += confirm;
        _cancel = MenuKit.Button(Root, "Cancel", "STAY", "Menu-Button-Primary");
        _cancel.Node.Pin(Anchors.BottomLeft, new Vector2(40, 36), new Vector2(220, 60));
        _cancel.Clicked += () => Stack?.Back();
    }

    public string Detail
    {
        set => _detail.Text = value;
    }

    // Default to the safe choice.
    public override void OnShow() => _cancel.Focus();
}
