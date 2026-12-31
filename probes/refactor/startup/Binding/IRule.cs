namespace Startup;

public interface IRule
{
    bool CanClaim(int points);
}
