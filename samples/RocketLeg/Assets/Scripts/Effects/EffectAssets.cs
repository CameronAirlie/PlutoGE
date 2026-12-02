using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// The particle effects the scripts load, each as a complete asset path. They are spelled out rather than assembled
/// from a name at run time so project validation can check them and export packs them: both read the asset paths
/// written in the scripts' text (comments included, so never write a partial path in one).
/// </summary>
public static class EffectAssets
{
    /// <summary>The asset for the effect named <paramref name="name"/> (its file name in <c>Effects/</c>).</summary>
    public static string Path(string name) => name switch
    {
        "BallHitBlue" => "project://Effects/BallHitBlue.plutoparticles",
        "BallHitOrange" => "project://Effects/BallHitOrange.plutoparticles",
        "BoostCore" => "project://Effects/BoostCore.plutoparticles",
        "BoostFlameBlue" => "project://Effects/BoostFlameBlue.plutoparticles",
        "BoostFlameOrange" => "project://Effects/BoostFlameOrange.plutoparticles",
        "BoostSmoke" => "project://Effects/BoostSmoke.plutoparticles",
        "GoalEmbersBlue" => "project://Effects/GoalEmbersBlue.plutoparticles",
        "GoalEmbersOrange" => "project://Effects/GoalEmbersOrange.plutoparticles",
        "GoalFireballBlue" => "project://Effects/GoalFireballBlue.plutoparticles",
        "GoalFireballOrange" => "project://Effects/GoalFireballOrange.plutoparticles",
        "GoalFlash" => "project://Effects/GoalFlash.plutoparticles",
        "GoalSmoke" => "project://Effects/GoalSmoke.plutoparticles",
        "GoalSparksBlue" => "project://Effects/GoalSparksBlue.plutoparticles",
        "GoalSparksOrange" => "project://Effects/GoalSparksOrange.plutoparticles",
        "ImpactDust" => "project://Effects/ImpactDust.plutoparticles",
        "ImpactFlash" => "project://Effects/ImpactFlash.plutoparticles",
        "ImpactSparks" => "project://Effects/ImpactSparks.plutoparticles",
        _ => Unknown(name),
    };

    /// <summary>The team's variant of <paramref name="name"/> (<c>GoalSparks</c> becomes <c>GoalSparksBlue</c>).</summary>
    public static string ForTeam(string name, Team team) => Path(name + (team == Team.Blue ? "Blue" : "Orange"));

    private static string Unknown(string name)
    {
        Debug.LogError($"RocketLeg: no effect asset is listed for '{name}' (add it to EffectAssets).");
        return string.Empty;
    }
}
