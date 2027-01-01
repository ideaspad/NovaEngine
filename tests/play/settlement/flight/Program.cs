using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using Nova.Play.Settlement;
using static Flight;

internal static class Program
{
    private const string Five = "LRLRLLRL", Six = "LRLRLRRL", Seven = "LRLRLRLL", Eight = "LRLRLRLR";
    private static JsonElement plans;
    private static readonly List<object> cases = [];

    private sealed record Profile(string Name, string Player, string Activity)
    {
        internal StarfallClaims Open(Action<string>? checkpoint = null) =>
            new(Path.GetFullPath(Path.Combine("accounts", Name)), "Starfall", Player, Activity, checkpoint);
    }

    private static Profile Fresh(string name, string? player = null, string activity = "trial")
    {
        var profile = new Profile(name, player ?? name, activity);
        var client = profile.Open();
        client.Initialize();
        Check(client.Read().State == "unclaimed" && client.Audit().Balance == 0, "new profile");
        return profile;
    }

    private static void Attempt(Profile profile, string route, int minimum, int expectedDelta, string id = "r-001",
                                bool synthetic = false, bool enabled = true)
    {
        var battle = Play(plans.GetProperty(route));
        var before = profile.Open().Audit();
        var client = profile.Open();
        // Defeats never reach the claim path. Score and expectedDelta are not inputs.
        var response = battle.Won ? client.Claim(id, battle.Won, battle.Gems, minimum) : client.Read();
        var after = profile.Open().Audit();
        int delta = after.Balance - before.Balance;
        bool sent = battle.Won && !before.Claimed;
        Check(delta == expectedDelta && after.Balance is 0 or 1 && after.Claimed == (after.Balance == 1) &&
              response.Claimed == after.Claimed && response.Sent == sent && response.Stars == (delta == 1) &&
              after.Requests == before.Requests + (sent ? 1 : 0) && after.Settled == after.Requests,
              $"incorrect credit {profile.Name}/{route}");
        Check(response.State == (after.Claimed ? "claimed" : sent ? "rejected" : "unclaimed"),
              "receipt state");
        var feedback = battle.Won ? Feedback(response.Stars, enabled, delta) : null;
        // Deliberately bypass the presentation input only, never the request or balance.
        var fault = synthetic ? Feedback(true, true, delta, synthetic: true) : null;
        var replay = sent ? profile.Open().Replay(id) : null;
        Check(replay is null || (!replay.Stars && !replay.Sent && replay.Claimed == after.Claimed),
              "duplicate response changed client");
        Check(profile.Open().Audit() == after && profile.Open().Read().Claimed == after.Claimed,
              "feedback or duplicate response issued another credit");
        cases.Add(new
        {
            name = $"{profile.Name}/{id}", profile = profile.Name, profile.Player, profile.Activity,
            route, minimum, battle, request = sent ? id : null, before, response, after, replay, feedback, fault
        });
    }

    private sealed class ReplyLost : Exception { }

    private static object LostReceipt()
    {
        var p = Fresh("lost-receipt");
        var battle = Play(plans.GetProperty(Eight));
        var client = p.Open(point => { if (point == "after-settle") throw new ReplyLost(); });
        const string id = "r-001";
        try
        {
            client.Claim(id, battle.Won, battle.Gems, 8);
            throw new InvalidDataException("did not lose receipt");
        }
        catch (ReplyLost) { }
        var offline = p.Open().Recover(false);
        var settled = p.Open().Audit();
        Check(offline.State == "pending" && offline.RequestId == id && !offline.Sent && !offline.Stars &&
              settled.Balance == 1 && settled.Settled == 1, "offline unknown");
        var recovered = p.Open().Recover(true);
        var duplicate = p.Open().Replay(id);
        Check(recovered.Claimed && recovered.Stars && !recovered.Sent && duplicate.Claimed &&
              !duplicate.Stars && !duplicate.Sent && p.Open().Audit() == settled, "receipt recovery");
        Attempt(p, Six, 6, 0, "r-002");
        return new { battle, offline, settled, recovered, duplicate };
    }

    private static void Main(string[] args)
    {
        plans = JsonElement.Parse(File.ReadAllBytes(args[0]));
        foreach (int minimum in new[] { 6, 8 })
        {
            foreach (string route in new[] { Five, Six, Seven, Eight, "RLRLRLRL", "midpoint" })
            {
                int expected = route switch
                {
                    Eight => 1,
                    Six or Seven or "midpoint" when minimum == 6 => 1,
                    _ => 0
                };
                Attempt(Fresh($"m{minimum}-{route}"), route, minimum, expected,
                        synthetic: minimum == 8 && route == Six);
            }
        }

        var credited = Fresh("carried", "pilot-01", "trial-01");
        Attempt(credited, Six, 6, 1);
        Attempt(credited, Eight, 8, 0, "r-002");
        Attempt(Fresh("other-player", "pilot-02", "trial-01"), Six, 6, 1);
        Attempt(Fresh("other-activity", "pilot-01", "trial-02"), Six, 6, 1);
        var strict = Fresh("strict");
        Attempt(strict, Six, 8, 0);
        Attempt(strict, Seven, 8, 0, "r-002");
        Attempt(strict, Eight, 8, 1, "r-003", enabled: false);
        var stale = strict.Open().Replay("r-001");
        Check(stale.Claimed && !stale.Stars && !stale.Sent && strict.Open().Audit().Balance == 1,
              "late refusal displaced a credit");
        Attempt(strict, Six, 6, 0, "r-004");
        var lost = LostReceipt();
        var report = new { ok = true, mode = "local-fixture", presented = false, cases, stale, lost };
        File.WriteAllText("report.json", JsonSerializer.Serialize(report,
            new JsonSerializerOptions(JsonSerializerDefaults.Web) { WriteIndented = true }) + "\n");
    }
}
