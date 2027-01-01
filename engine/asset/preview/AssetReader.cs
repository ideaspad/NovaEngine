using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json;

namespace Nova.Assets;

// Mirror source_json.py. Keep only the active path during a successful parse.
// A failed semantic check can seek the responsible token in a second pass.
internal sealed class SourceJson(string file)
{
    private readonly List<string> trail = [];
    private int count, segments;
    private string[]? seek;
    private long offset;
    internal static string Escape(string key) => key.Replace("~", "~0").Replace("/", "~1");
    private string Path => string.Concat(trail.Select(k => "/" + Escape(k)));

    internal static JsonElement Read(string file, ReadOnlyMemory<byte> raw)
    {
        if (raw.Length > 128 * 1024 * 1024) throw new AssetFault("source_too_large", file);
        new SourceJson(file).Scan(raw.Span);
        return JsonElement.Parse(raw.Span, new JsonDocumentOptions { MaxDepth = 256 });
    }

    internal static AssetFault Locate(AssetFault error, IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files)
    {
        if (error.Offset != 0 || !error.Path.StartsWith('/') || !files.TryGetValue(error.File, out var raw))
            return error;
        var scanner = new SourceJson(error.File) {
            seek = error.Path[1..].Split('/').Select(k => k.Replace("~1", "/").Replace("~0", "~")).ToArray()
        };
        try { scanner.Scan(raw.Span); }
        catch (AssetFault) { return error; }
        var located = new AssetFault(error.Code, error.File, error.Path, scanner.offset);
        foreach (var key in error.Data.Keys) located.Data[key] = error.Data[key];
        return located;
    }

    private void Scan(ReadOnlySpan<byte> raw)
    {
        var reader = new Utf8JsonReader(raw, new JsonReaderOptions { MaxDepth = 257 });
        try
        {
            if (!reader.Read()) throw new AssetFault("invalid_json", file);
            if (reader.TokenType != JsonTokenType.StartObject)
                throw new AssetFault("expected_object", file, "", reader.TokenStartIndex);
            Value(ref reader);
            if (reader.Read()) throw new AssetFault("invalid_json", file, "", reader.TokenStartIndex);
        }
        catch (JsonException ex)
        {
            long start = 0;
            for (long i = 0; i < ex.LineNumber && start < raw.Length; i++)
            {
                int end = raw[(int)start..].IndexOf((byte)'\n');
                if (end < 0) break;
                start += end + 1;
            }
            throw new AssetFault("invalid_json", file, Path, start + (ex.BytePositionInLine ?? 0));
        }
        catch (InvalidOperationException)
        {
            // UTF-8 and escaped surrogate validation is deferred until GetString.
            throw new AssetFault("invalid_json", file, Path, reader.TokenStartIndex);
        }
    }

    private void Value(ref Utf8JsonReader reader)
    {
        segments += trail.Count;
        if (++count > 524288 || segments > 4194304)
            throw new AssetFault("index_limit", file, Path, reader.TokenStartIndex);
        if (seek != null && trail.Count <= seek.Length && trail.SequenceEqual(seek.Take(trail.Count)))
            offset = reader.TokenStartIndex; // nearest existing prefix
        if (reader.TokenType == JsonTokenType.String) _ = reader.GetString();
        bool obj = reader.TokenType == JsonTokenType.StartObject;
        if (!obj && reader.TokenType != JsonTokenType.StartArray) return;
        if (trail.Count >= 256) throw new AssetFault("depth_limit", file, Path, reader.TokenStartIndex);
        var names = obj ? new HashSet<string>(StringComparer.Ordinal) : null;
        int index = 0;
        while (reader.Read() && reader.TokenType is not (JsonTokenType.EndObject or JsonTokenType.EndArray))
        {
            if (obj)
            {
                string key = reader.GetString()!;
                trail.Add(key);
                if (!names!.Add(key)) throw new AssetFault("duplicate_key", file, Path, reader.TokenStartIndex);
                if (!reader.Read()) throw new AssetFault("invalid_json", file, Path, reader.BytesConsumed);
            }
            else trail.Add((index++).ToString(CultureInfo.InvariantCulture));
            Value(ref reader);
            trail.RemoveAt(trail.Count - 1);
        }
    }
}

internal sealed record Reference(string Kind, JsonElement Value, string Path, string? Placement = null);
internal sealed record Component(string Type, string Parent, string Path, IReadOnlyDictionary<string, FieldValue> Fields);
internal sealed record Overlay(string[] Placements, string Node, string Component, string Field, JsonElement Value, string Path);
internal sealed record Edge(string Target, string File, string Path);

/// <summary>Read a UI coordinate or extent with the same rounding used by source validation.</summary>
public static class LayoutMeasure
{
    public static float Read(JsonElement layout, string name, string file, string path)
    {
        if (layout.ValueKind != JsonValueKind.Object)
            throw new AssetFault("expected_object", file, path);
        string at = path + "/" + SourceJson.Escape(name);
        if (name is not ("x" or "y" or "width" or "height"))
            throw new AssetFault("unknown_field", file, at);
        if (!layout.TryGetProperty(name, out var value))
            throw new AssetFault("missing_measure", file, at);
        if (value.ValueKind != JsonValueKind.Number)
            throw new AssetFault("invalid_layout", file, at);
        string token = value.GetRawText();
        var number = FieldCatalog.Number.Parse(token);
        // Extents must be nonnegative before rounding. Layout permits tiny
        // coordinates and positive extents to round to zero, unlike fields.
        if ((name is "width" or "height" && number.Sign < 0) ||
            !number.TrySingle(out float result, allowUnderflow: true))
            throw new AssetFault("invalid_layout", file, at);
        return result == 0 && token[0] == '-' ? -0f : result;
    }
}

internal sealed class AssetReader(string file, FieldCatalog catalog)
{
    internal readonly string File = file;
    internal readonly List<Reference> References = [];
    internal readonly Dictionary<string, Component> Components = [];
    internal readonly HashSet<string> Nodes = [];
    internal readonly Dictionary<string, List<Edge>> Emitters = [];
    internal readonly List<Overlay> Overrides = [];
    internal Component? Data { get; private set; }
    private readonly HashSet<string> locals = [];

    private AssetFault Error(string code, string path) => new(code, File, path);

    internal static void Shape(JsonElement obj, string file, string path, string[] required, params string[] optional)
    {
        if (obj.ValueKind != JsonValueKind.Object) throw new AssetFault("expected_object", file, path);
        foreach (var field in obj.EnumerateObject())
            if (!required.Contains(field.Name) && !optional.Contains(field.Name))
                throw new AssetFault("unknown_field", file, path + "/" + SourceJson.Escape(field.Name));
        foreach (var key in required)
            if (!obj.TryGetProperty(key, out _)) throw new AssetFault("missing_field", file, path + "/" + key);
    }

    private string Text(JsonElement item, string path, bool allowEmpty = false)
    {
        if (item.ValueKind != JsonValueKind.String || !allowEmpty && string.IsNullOrWhiteSpace(item.GetString()))
            throw Error("invalid_text", path);
        return item.GetString()!;
    }

    private string Local(JsonElement item, string path)
    {
        if (item.ValueKind != JsonValueKind.String || item.GetString() is not { Length: > 0 and <= 20 } id
            || id[0] == '0' || id.Any(c => !char.IsAsciiDigit(c))
            || !ulong.TryParse(id, NumberStyles.None, CultureInfo.InvariantCulture, out _))
            throw Error("invalid_local_id", path);
        return id;
    }

    private string Register(JsonElement obj, string path)
    {
        string id = Local(obj.GetProperty("localId"), path + "/localId");
        if (!locals.Add(id)) throw Error("duplicate_local_id", path + "/localId");
        if (obj.TryGetProperty("name", out var name)) Text(name, path + "/name");
        return id;
    }

    private IEnumerable<(JsonElement, string)> Items(JsonElement owner, string path, string key)
    {
        if (!owner.TryGetProperty(key, out var items)) yield break;
        string prefix = path + "/" + key;
        if (items.ValueKind != JsonValueKind.Array) throw Error("expected_array", prefix);
        int index = 0;
        foreach (var value in items.EnumerateArray()) yield return (value, prefix + "/" + index++);
    }

    private Component Typed(JsonElement obj, string path, string parent, string key)
    {
        string type = Text(obj.GetProperty(key), path + "/" + key);
        obj.TryGetProperty("fields", out var fields);
        IReadOnlyDictionary<string, FieldValue> values;
        try { values = catalog.Validate(type, fields, File, path + "/fields"); }
        catch (AssetFault ex) when (ex.Code == "unknown_type") { throw Error(ex.Code, path + "/" + key); }
        foreach (var value in values.Values)
            if (value.Supplied && value.Value.ValueKind == JsonValueKind.Object)
                References.Add(new("Texture", value.Value, path + "/fields/" + SourceJson.Escape(value.SourceName)));
        return new Component(type, parent, path, values);
    }

    private void Overlay(JsonElement obj, string path, string id)
    {
        Shape(obj, File, path, ["placements", "node", "component", "field", "value"]);
        var placements = new List<string> { id };
        foreach (var (item, at) in Items(obj, path, "placements")) placements.Add(Local(item, at));
        var value = obj.GetProperty("value");
        if (value.ValueKind == JsonValueKind.Object) References.Add(new("Texture", value, path + "/value"));
        else if (value.ValueKind != JsonValueKind.Number) throw Error("invalid_field_value", path + "/value");
        Overrides.Add(new(placements.ToArray(), Local(obj.GetProperty("node"), path + "/node"),
            Local(obj.GetProperty("component"), path + "/component"), Text(obj.GetProperty("field"), path + "/field"),
            value, path));
    }

    private void Widget(JsonElement obj, string path)
    {
        foreach (string key in new[] { "type", "action", "text" })
            if (obj.TryGetProperty(key, out var item)) Text(item, path + "/" + key, key == "text");
        if (obj.TryGetProperty("effect", out var effect)) References.Add(new("VFX", effect, path + "/effect"));
        if (!obj.TryGetProperty("layout", out var layout)) return;
        Shape(layout, File, path + "/layout", [], "x", "y", "width", "height");
        foreach (var pair in layout.EnumerateObject())
            LayoutMeasure.Read(layout, pair.Name, File, path + "/layout");
    }

    private void Children(JsonElement owner, string path, bool ui)
    {
        foreach (var (node, at) in Items(owner, path, "children"))
        {
            Shape(node, File, at, ["localId"], ui
                ? ["name","children","components","image","prefab","overrides","type","layout","text","effect","action"]
                : ["name","children","components","image","prefab","overrides"]);
            string id = Register(node, at);
            Nodes.Add(id);
            if (ui) Widget(node, at);
            if (node.TryGetProperty("image", out var image)) References.Add(new("Texture", image, at + "/image"));
            if (node.TryGetProperty("prefab", out var prefab)) References.Add(new("Prefab", prefab, at + "/prefab", id));
            else if (node.TryGetProperty("overrides", out _)) throw Error("missing_placement", at + "/overrides");
            foreach (var (row, site) in Items(node, at, "overrides")) Overlay(row, site, id);
            foreach (var (item, site) in Items(node, at, "components"))
            {
                Shape(item, File, site, ["localId", "type"], "fields");
                Components.Add(Register(item, site), Typed(item, site, id, "type"));
            }
            Children(node, at, ui);
        }
    }

    private void Effects(JsonElement obj)
    {
        foreach (var (item, at) in Items(obj, "", "emitters"))
        {
            Shape(item, File, at, ["localId", "count", "lifetimeMs", "capacity", "seed"],
                "name", "texture", "dependencies");
            string id = Register(item, at);
            foreach (string k in new[] { "count", "lifetimeMs", "capacity", "seed" })
            {
                var value = item.GetProperty(k);
                // EffectPlan.FromGraph uses JsonElement.GetUInt32, which rejects the token -0.
                if (value.ValueKind != JsonValueKind.Number || !value.TryGetUInt32(out uint n)
                    || n == 0 && k is "lifetimeMs" or "capacity")
                    throw Error("invalid_emitter_parameter", at + "/" + k);
            }
            if (item.TryGetProperty("texture", out var image)) References.Add(new("Texture", image, at + "/texture"));
            var edges = new List<Edge>();
            var seen = new HashSet<string>();
            foreach (var (dep, site) in Items(item, at, "dependencies"))
            {
                string target = Local(dep, site);
                if (!seen.Add(target)) throw Error("duplicate_dependency", site);
                edges.Add(new(target, File, site));
            }
            Emitters.Add(id, edges);
        }
        if (Emitters.Count == 0) throw Error("empty_emitters", "/emitters");
        foreach (var edge in Emitters.Values.SelectMany(list => list))
            if (!Emitters.ContainsKey(edge.Target)) throw Error("missing_emitter", edge.Path);
    }

    internal void Read(JsonElement root)
    {
        if (!root.TryGetProperty("schemaVersion", out var schema) || schema.ValueKind != JsonValueKind.Number
            || !schema.TryGetInt32(out int version) || version != 1)
            throw Error("unsupported_schema", "/schemaVersion");
        string? kind = root.TryGetProperty("type", out var t) && t.ValueKind == JsonValueKind.String ? t.GetString() : null;
        string[] body = kind switch {
            "UI" or "Scene" or "Prefab" => ["children"], "VFX" => ["emitters"], "Data" => ["dataType", "fields"],
            _ => throw Error("unknown_asset_type", "/type")
        };
        Shape(root, File, "", ["schemaVersion", "guid", "type", ..body], "key");
        if (kind == "Data") Data = Typed(root, "", "", "dataType");
        else if (kind == "VFX") Effects(root);
        else Children(root, "", kind == "UI");
    }

#if !NOVA_PACK_ONLY
    // The local parser has already validated this definition. Reuse an
    // existing binding only if its ID owners and every outgoing edge (even
    // a texture slice or an emitter dependency) are still identical.
    internal bool SameBindings(AssetReader other)
    {
        if (Data?.Type != other.Data?.Type || !Nodes.SetEquals(other.Nodes) ||
            Components.Count != other.Components.Count || References.Count != other.References.Count ||
            !Emitters.Keys.SequenceEqual(other.Emitters.Keys)) return false;
        foreach (var (id, current) in Components)
            if (!other.Components.TryGetValue(id, out var old) || current.Type != old.Type ||
                current.Parent != old.Parent || current.Path != old.Path) return false;
        foreach (var (id, edges) in Emitters)
            if (!edges.SequenceEqual(other.Emitters[id])) return false;
        for (int i = 0; i < References.Count; i++)
        {
            var a = References[i];
            var b = other.References[i];
            if (a.Kind != b.Kind || a.Path != b.Path || a.Placement != b.Placement ||
                !JsonElement.DeepEquals(a.Value, b.Value)) return false;
        }
        return true;
    }
#endif
}
