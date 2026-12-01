using System.Collections.Generic;

namespace RocketLeg.Scripts;

/// <summary>
/// The vote to skip a goal replay. Each voter (a player's roster slot) counts once, and the replay is skipped once
/// every player has voted. The session says how many players there are; the rules own the tally, so it reaches
/// network clients in the match snapshot.
/// </summary>
public sealed class ReplaySkipVote
{
    private readonly HashSet<int> _voters = new();

    /// <summary>Players taking part (each one's vote is needed); 0 means nobody can skip.</summary>
    public int VotersNeeded { get; set; }

    public int Votes => _voters.Count;

    /// <summary>Every player has voted.</summary>
    public bool Passed => VotersNeeded > 0 && _voters.Count >= VotersNeeded;

    /// <summary>Records <paramref name="voter"/>'s vote; false if they had already voted.</summary>
    public bool Vote(int voter) => _voters.Add(voter);

    public bool HasVoted(int voter) => _voters.Contains(voter);

    public void Clear() => _voters.Clear();
}
