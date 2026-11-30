using System;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Session;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts.UI.Menus;

/// <summary>
/// The main menu scene's controller: builds the menu on this entity's canvas, turns the player's choice into a
/// <see cref="SessionRequest"/> for <see cref="GameSession"/>, and loads the arena. Joining connects here first so
/// connection errors show in the menu; the seated connection then carries over to the arena.
/// </summary>
public sealed class MainMenu : ScriptBehaviour
{
    [SerializedField] private string arenaScene = "project://Scenes/Main.plutoscene";
    [SerializedField, InputMappingAsset] private string inputMappingAsset = "project://Input/RocketLeg.plutoinput";

    // Launch options start a session once per run, not again each time a match returns to the menu.
    [ResetOnPlay] private static bool _launchOptionsHandled;

    private readonly MenuStack _stack = new();
    private InputActionMap? _actions;
    private HomePage? _home;
    private HostPage? _host;
    private JoinPage? _join;
    private SettingsPage? _settings;
    private bool _starting;

    public override void OnCreate()
    {
        SettingsService.ApplyAll();
        GamePause.IsPaused = false;
        GamePause.TimeScale = 1.0f;
        if (!string.IsNullOrWhiteSpace(inputMappingAsset))
        {
            try { _actions = InputActionMap.Load(inputMappingAsset); }
            catch (Exception exception)
            {
                Debug.LogError($"Unable to load RocketLeg input map '{inputMappingAsset}': {exception.Message}");
            }
        }

        var root = HudScreen.Create(GameObject, sortingOrder: 10).Root;
        root.Add("Backdrop").Fill().Shape("Menu-Backdrop");
        root.Add("Title").Centre(Anchors.Top, new Vector2(0, -150), new Vector2(1400, 130))
            .Label("ROCKET<color=#FF8A2A>LEG</color>", "Menu-Title");
        root.Add("Subtitle").Centre(Anchors.Top, new Vector2(0, -232), new Vector2(1000, 28))
            .Label("ARENA CAR FOOTBALL", "Menu-Subtitle");
        root.Add("Hint").Pin(Anchors.Bottom, new Vector2(0, 24), new Vector2(900, 20))
            .Label("ARROWS / D-PAD MOVE  ·  ENTER / A SELECT  ·  ESC / B BACK", "Hint");

        _home = new HomePage(root, PlayLocal, () => _stack.Push(_host!), () => _stack.Push(_join!), () => _stack.Push(_settings!),
                             Application.Quit);
        _host = new HostPage(root, StartSession);
        _join = new JoinPage(root, (request, client) => StartSession(request, client));
        _settings = new SettingsPage(root);
        _stack.Push(_home);
        _home.ShowMessage(GameSession.TakeExitMessage());
    }

    public override void OnUpdate(float deltaTime)
    {
        // Not from OnCreate: a scene load requested while this scene is still activating is refused.
        HandleLaunchOptions();
        _stack.Update(deltaTime);
        if (_starting || PlutoGE.ScriptCore.UI.IsKeyboardCaptured) return;
        if (_actions?.WasPressed("Pause") == true || _actions?.WasPressed("MenuBack") == true) _stack.Back();
    }

    private void PlayLocal() => StartSession(SessionRequest.Local());

    private void StartSession(SessionRequest request) => StartSession(request, null);

    private void StartSession(SessionRequest request, MatchClient? seatedClient)
    {
        if (_starting) return;
        if (request.Mode != SessionMode.Local)
        {
            SettingsService.Change(settings =>
            {
                settings.PlayerName = request.PlayerName;
                settings.Port = request.Port;
                if (request.Mode == SessionMode.Client) settings.LastAddress = request.Address;
            });
            SettingsService.Save();
        }

        GameSession.Begin(request, seatedClient);
        if (!SceneManager.LoadScene(arenaScene))
        {
            GameSession.Take().Client?.Dispose();
            _home?.ShowMessage($"Could not load the arena ({arenaScene}).");
            return;
        }
        _starting = true;
    }

    private void HandleLaunchOptions()
    {
        if (_launchOptionsHandled) return;
        _launchOptionsHandled = true;
        if (LaunchOptions.FromEnvironment() is not { } request) return;
        if (request.Mode == SessionMode.Client)
        {
            _stack.Push(_join!);
            _join!.ConnectTo(request.PlayerName, request.Address, request.Port);
        }
        else
        {
            StartSession(request);
        }
    }
}
