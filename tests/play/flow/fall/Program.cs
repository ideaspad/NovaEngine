using System.Text.Json;
using Nova.Application;
using Check;

var info = JsonSerializer.Deserialize<StartInfo>(File.ReadAllBytes("start.json"), Driver.Json)!;
var plans = JsonElement.Parse(File.ReadAllBytes("routes.json"));
using var log = File.CreateText("observations.jsonl");
var handoff = Lifecycle.Handoff(info with { SaveRoot = Path.Combine(info.SaveRoot, "transitions") }, log);
#if !NOVA_PACK_ONLY
var editing = Lifecycle.Reload(info with { SaveRoot = Path.Combine(info.SaveRoot, "editing") }, log);
File.WriteAllText("editing.json", JsonSerializer.Serialize(editing, Driver.Json));
#endif
var cases = plans.EnumerateArray().Select(plan => Routes.Run(info, plan, log)).ToArray();
File.WriteAllText("checks.json", JsonSerializer.Serialize(new { handoff, cases }, Driver.Json));
