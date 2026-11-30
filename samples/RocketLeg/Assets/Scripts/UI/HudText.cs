using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.UI;

/// <summary>Shared wording for HUD views.</summary>
internal static class HudText
{
    /// <summary>Who to credit for a goal: the scorer, or the team when nobody touched the ball.</summary>
    public static string Credit(in GoalEvent goal, IPlayerNames names) =>
        goal.Scorer is null ? goal.Team.DisplayName() : names.NameOf(goal.Scorer);
}
