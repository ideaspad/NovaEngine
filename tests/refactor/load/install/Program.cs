using System;
using System.IO;
using System.Text.Json;
using Demo;
using Nova.Assets;

#if NOVA_PACK_ONLY
var package = PackReader.Open(args[0], args[1], args[2]);
var startup = PreviewLoader.Decode(package.Startup());
package.CheckGraph(startup);
var graph = PreviewLoader.Decode(package.Complete());
package.CheckGraph(graph);
if (startup.Assets.Count >= graph.Assets.Count) throw new InvalidDataException("Missing on-demand data");
package.Verify();
#else
var loader = new PreviewLoader(args[0]);
var first = loader.Prepare();
var reload = loader.Prepare(first, first.Graph.Identities.ResolveKey("game:shop/main", "", ""));
loader.Verify(reload);
if (first.Digest != reload.Digest) throw new InvalidDataException("Unexpected reload difference");
var graph = reload.Graph;
#endif

if (typeof(Sprite).Assembly == typeof(AssetGraph).Assembly ||
    typeof(Program).Assembly == typeof(AssetGraph).Assembly)
    throw new InvalidDataException("Expected separate type, reader and game assemblies");

string Key(string key) => graph.Identities.ResolveKey("game:" + key, "", "");
Sprite Right(string root) => new() { Opacity = (float)graph.Resolve(
    Key(root), ["17", "4"], "9", "11", "opacity").Runtime };
var hero = new Health { MaxHp = (int)graph.ResolveData(Key("hero/health"), "maxHp").Runtime };
var stars = graph.Assets[Key("fx/stars")].GetProperty("emitters")[0].GetProperty("count").GetInt32();
Console.WriteLine(JsonSerializer.Serialize(new {
    assets = graph.Assets.Count, panel = Right("shop/panel").Opacity, scene = Right("shop/main").Opacity,
    maxHp = hero.MaxHp, stars
}));
