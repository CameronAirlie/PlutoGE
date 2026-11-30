using System;
using System.Text.Json;
using System.Text.Json.Serialization;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.Settings;

/// <summary>
/// Owns the current <see cref="GameSettings"/>: loads them once per play session, applies changes live, and saves
/// on request (menus save when the settings screen closes, so dragging a slider does not write the file each frame).
/// </summary>
public static class SettingsService
{
    private const string FileName = "settings.json";

    private static readonly JsonSerializerOptions Json = new()
    {
        WriteIndented = true,
        Converters = { new JsonStringEnumConverter() },
    };

    [ResetOnPlay] private static GameSettings? _current;
    [ResetOnPlay] private static bool _dirty;

    /// <summary>The live settings. Change them through <see cref="Change"/> so they are applied and announced.</summary>
    public static GameSettings Current => _current ??= Load();

    /// <summary>Raised after a change is applied, for scripts that read a preference (the camera's field of view).</summary>
    public static event Action<GameSettings>? Changed;

    public static void Change(Action<GameSettings> change)
    {
        change(Current);
        SettingsApplier.Apply(Current);
        _dirty = true;
        Changed?.Invoke(Current);
    }

    /// <summary>Restores default preferences, keeping who the player is and where they last connected.</summary>
    public static void ResetToDefaults()
    {
        var previous = Current;
        _current = new GameSettings { PlayerName = previous.PlayerName, LastAddress = previous.LastAddress, Port = previous.Port };
        Change(_ => { });
    }

    /// <summary>Applies everything; scenes call this on load since some graphics settings are per scene.</summary>
    public static void ApplyAll() => SettingsApplier.Apply(Current);

    public static void Save()
    {
        if (!_dirty || _current is null) return;
        try
        {
            ProjectStorage.WriteUserDataJson(FileName, _current, Json);
            _dirty = false;
        }
        catch (Exception exception)
        {
            Debug.LogWarning($"[RocketLeg] Could not save settings: {exception.Message}");
        }
    }

    private static GameSettings Load()
    {
        try
        {
            if (ProjectStorage.UserDataFileExists(FileName))
                return ProjectStorage.ReadUserDataJson<GameSettings>(FileName, Json) ?? new GameSettings();
        }
        catch (Exception exception)
        {
            Debug.LogWarning($"[RocketLeg] Settings file unreadable, using defaults: {exception.Message}");
        }
        return new GameSettings();
    }
}
