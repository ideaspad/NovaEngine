using Startup;

namespace Business;

public sealed class Reward : IRule
{
    public bool CanClaim(int points) => points >= 10;
}
