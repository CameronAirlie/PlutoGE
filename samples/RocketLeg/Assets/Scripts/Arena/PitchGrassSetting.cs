using RocketLeg.Scripts.Settings;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Shows or hides the pitch's detail grass (the child entities holding DetailGrassComponents, one per half) with the
/// PITCH GRASS graphics setting, at load and whenever the setting changes. The turf texture underneath stays either
/// way, so turning it off only drops the generated blades and their GPU cost.
/// </summary>
public sealed class PitchGrassSetting : ScriptBehaviour
{
    public override void OnCreate()
    {
        SettingsService.Changed += Apply;
        Apply(SettingsService.Current);
    }

    public override void OnDestroy() => SettingsService.Changed -= Apply;

    private void Apply(GameSettings settings)
    {
        if (!GameObject.IsAlive) return;
        foreach (var child in GameObject.Children)
            if (child.Active != settings.PitchGrass)
                child.Active = settings.PitchGrass;
    }
}
