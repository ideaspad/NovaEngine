using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.Linq;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Nova.Assets;

// Replay the V05 allocation ledger before resolving any source edge.
// Retain strings and sets only. The caller may release its parsed documents.
public sealed class SourceIdentity
{
    private const string History = "assets.ids.json";
    private readonly string projectNamespace;
    private readonly Dictionary<string, Entry> entries = new();
    private readonly Dictionary<string, string> keys = new();
    private readonly Dictionary<string, string> namespaces = new();
    private readonly HashSet<string> reserved = new();
    public IReadOnlyDictionary<string, string> Paths { get; }

    private sealed class Entry(string path, string? key)
    {
        public readonly string Allocation = path;
        public string? Key = key;
        public string Kind = "";
        public bool Retired;
        public readonly HashSet<string> Current = new();
        public readonly HashSet<string> Used = new();
    }

    private static JsonElement Get(JsonElement value, string name) =>
        value.ValueKind == JsonValueKind.Object && value.TryGetProperty(name, out var field) ? field : default;

    private static string? Text(JsonElement value) => value.ValueKind == JsonValueKind.String ? value.GetString() : null;

    private static bool Only(JsonElement obj, params ReadOnlySpan<string> names)
    {
        if (obj.ValueKind != JsonValueKind.Object) return false;
        foreach (var member in obj.EnumerateObject())
            if (!names.Contains(member.Name)) return false;
        return true;
    }

    private static string GuidOf(JsonElement value, string file, string path)
    {
        string? guid = Text(value);
        if (guid == null || guid == "0000000000000000" || !Regex.IsMatch(guid, @"\A[a-f0-9]{16}\z"))
            throw new AssetFault("invalid_guid", file, path);
        return guid;
    }

    private static string Local(JsonElement value, string file, string path)
    {
        string? id = Text(value);
        if (id is not { Length: >= 1 and <= 20 } || id[0] == '0' || !id.All(char.IsAsciiDigit) ||
            !ulong.TryParse(id, NumberStyles.None, CultureInfo.InvariantCulture, out _))
            throw new AssetFault("invalid_local_id", file, path);
        return id;
    }

    private static string Key(string? name, string? ns, string file, string path)
    {
        if (name != null && ns != null && !name.Contains(':')) name = ns + ":" + name;
        if (name == null || !Regex.IsMatch(name, @"\A[a-z0-9_-]+:[a-z0-9_-]+(?:/[a-z0-9_-]+)*\z"))
            throw new AssetFault("invalid_key", file, path);
        return name;
    }

    public SourceIdentity(IReadOnlyDictionary<string, JsonElement> documents, string ns)
    {
        if (string.IsNullOrEmpty(ns) || !Regex.IsMatch(ns, @"\A[a-z0-9_-]+\z"))
            throw new AssetFault("invalid_namespace", "nova.project.json", "/namespace");
        projectNamespace = ns;
        if (!documents.TryGetValue(History, out var ledger) || !Only(ledger, "events") ||
            Get(ledger, "events").ValueKind != JsonValueKind.Array)
            throw new AssetFault("invalid_history", History);
        int next = 0;
        foreach (var row in ledger.GetProperty("events").EnumerateArray()) Replay(row, $"/events/{next++}");
        var paths = new Dictionary<string, string>();
        var files = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { History, "nova.project.json" };
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var definitions = new List<(string File, string Guid, string? Key, JsonElement Root)>();
        foreach (var (file, root) in documents.OrderBy(p => p.Key, StringComparer.Ordinal))
        {
            if (file == History) continue;
            SourceStore.CheckName(file);
            if (!file.EndsWith(".json", StringComparison.Ordinal) && !file.EndsWith(".png.meta", StringComparison.Ordinal))
                throw new AssetFault("invalid_path", file);
            if (!files.Add(file)) throw new AssetFault("duplicate_path", file);
            string guid = GuidOf(Get(root, "guid"), file, "/guid");
            if (!paths.TryAdd(guid, file)) throw new AssetFault("duplicate_guid", file, "/guid");
            string? key = null;
            if (root.TryGetProperty("key", out var value))
            {
                key = Text(value) ?? throw new AssetFault("invalid_key", file, "/key");
                if (!key.Contains(':')) key = ns + ":" + key;
                if (!names.Add(key)) throw new AssetFault("duplicate_key", file, "/key");
            }
            definitions.Add((file, guid, key, root));
        }
        foreach (var (file, guid, key, root) in definitions)
        {
            if (key != null) Key(key, null, file, "/key");
            if (!entries.TryGetValue(guid, out var entry)) throw new AssetFault("unregistered_asset", file, "/guid");
            if (entry.Retired) throw new AssetFault("retired_asset", file, "/guid");
            if (key != entry.Key) throw new AssetFault("identity_mismatch", file, "/key");
            namespaces.Add(file, key?.Split(':', 2)[0] ?? ns);
            entry.Kind = Text(Get(root, "type")) ?? throw new AssetFault("invalid_declaration", file, "/type");
            if (file.EndsWith(".meta", StringComparison.Ordinal) != (entry.Kind == "Texture"))
                throw new AssetFault("wrong_type", file, "/type");
            if (!entry.Current.SetEquals(DeclaredIds(root, file, entry.Kind))) throw new AssetFault("identity_mismatch", file);
        }
        foreach (var (guid, entry) in entries)
            if (!entry.Retired && !paths.ContainsKey(guid))
                throw new AssetFault("missing_asset", History, entry.Allocation + "/allocate");
        Paths = new ReadOnlyDictionary<string, string>(paths);
    }

    // Only declarations own an ID. A slice reference, placement path or
    // override may contain the same number without allocating another one.
    private static HashSet<string> DeclaredIds(JsonElement root, string file, string kind)
    {
        var ids = new HashSet<string>();
        void Walk(JsonElement parent, string member, string path)
        {
            var rows = Get(parent, member);
            if (rows.ValueKind == JsonValueKind.Undefined) return;
            if (rows.ValueKind != JsonValueKind.Array) throw new AssetFault("invalid_locals", file, path + "/" + member);
            int i = 0;
            foreach (var row in rows.EnumerateArray())
            {
                string site = $"{path}/{member}/{i++}";
                string id = Local(Get(row, "localId"), file, site + "/localId");
                if (!ids.Add(id)) throw new AssetFault("duplicate_local", file, site + "/localId");
                if (member == "slices")
                {
                    if (!Only(row, "localId", "name", "rect")) throw new AssetFault("unsupported_import", file, site);
                    if (row.TryGetProperty("name", out var name) && name.ValueKind != JsonValueKind.String)
                        throw new AssetFault("invalid_import", file, site + "/name");
                    if (!SourceStore.ValidRect(Get(row, "rect"), 4096, 4096))
                        throw new AssetFault("invalid_import", file, site + "/rect");
                }
                else if (member == "children")
                {
                    Walk(row, "components", site);
                    Walk(row, "children", site);
                }
            }
        }
        if (kind == "Texture")
        {
            if (!Only(root, "key", "guid", "type", "import")) throw new AssetFault("unsupported_import", file);
            if (root.TryGetProperty("import", out var import))
            {
                if (!Only(import, "slices")) throw new AssetFault("unsupported_import", file, "/import");
                Walk(import, "slices", "/import");
            }
        }
        else if (kind == "VFX") Walk(root, "emitters", "");
        else if (kind is "UI" or "Scene" or "Prefab") Walk(root, "children", "");
        return ids;
    }

    private void Reserve(string name, string guid, string path)
    {
        if (!reserved.Add(name)) throw new AssetFault("reused_key", History, path);
        keys.Add(name, guid);
    }

    private void Replay(JsonElement row, string path)
    {
        string? op = null;
        if (row.ValueKind == JsonValueKind.Object)
            foreach (var prop in row.EnumerateObject())
                if (prop.Name is "allocate" or "rename" or "retire" or "addLocal" or "retireLocal")
                {
                    if (op != null) throw new AssetFault("invalid_event", History, path);
                    op = prop.Name;
                }
        if (op == null) throw new AssetFault("invalid_event", History, path);
        string guid = GuidOf(row.GetProperty(op), History, path + "/" + op);
        if (op == "allocate")
        {
            if (!Only(row, op, "key", "locals")) throw new AssetFault("invalid_event", History, path);
            if (entries.ContainsKey(guid)) throw new AssetFault("reused_guid", History, path + "/allocate");
            string? key = null;
            if (row.TryGetProperty("key", out var name))
            {
                key = Key(Text(name), null, History, path + "/key");
                Reserve(key, guid, path + "/key");
            }
            var allocation = new Entry(path, key);
            entries.Add(guid, allocation);
            if (row.TryGetProperty("locals", out var locals))
            {
                if (locals.ValueKind != JsonValueKind.Array) throw new AssetFault("invalid_locals", History, path + "/locals");
                int i = 0;
                foreach (var local in locals.EnumerateArray())
                {
                    string site = $"{path}/locals/{i++}";
                    string id = Local(local, History, site);
                    if (!allocation.Current.Add(id)) throw new AssetFault("duplicate_local", History, site);
                    allocation.Used.Add(id);
                }
            }
            return;
        }
        if (!entries.TryGetValue(guid, out var entry) || entry.Retired)
            throw new AssetFault("inactive_guid", History, path + "/" + op);
        if (op == "rename")
        {
            if (!Only(row, op, "old", "new", "redirect") ||
                Get(row, "redirect").ValueKind is not (JsonValueKind.True or JsonValueKind.False) ||
                Key(Text(Get(row, "old")), null, History, path + "/old") != entry.Key)
                throw new AssetFault("invalid_rename", History, path);
            string next = Key(Text(Get(row, "new")), null, History, path + "/new");
            Reserve(next, guid, path + "/new");
            if (!row.GetProperty("redirect").GetBoolean()) keys.Remove(entry.Key!);
            entry.Key = next;
        }
        else if (op == "retire")
        {
            if (!Only(row, op)) throw new AssetFault("invalid_event", History, path);
            entry.Retired = true;
        }
        else
        {
            if (!Only(row, op, "localId") || !row.TryGetProperty("localId", out var value))
                throw new AssetFault("invalid_event", History, path);
            string id = Local(value, History, path + "/localId");
            if (op == "addLocal")
            {
                if (!entry.Used.Add(id)) throw new AssetFault("reused_local", History, path + "/localId");
                entry.Current.Add(id);
            }
            else if (!entry.Current.Remove(id)) throw new AssetFault("inactive_local", History, path + "/localId");
        }
    }

    public string ResolveKey(string key, string file, string path)
    {
        string name = Key(key, namespaces.GetValueOrDefault(file, projectNamespace), file, path);
        if (!keys.TryGetValue(name, out string? guid)) throw new AssetFault("missing_target", file, path);
        if (entries[guid].Retired) throw new AssetFault("retired_asset", file, path);
        return guid;
    }

    public string Resolve(JsonElement reference, string kind, string file, string path)
    {
        bool key = Get(reference, "key").ValueKind != JsonValueKind.Undefined;
        bool direct = Get(reference, "guid").ValueKind != JsonValueKind.Undefined;
        var local = Get(reference, "localId");
        if (key == direct || !Only(reference, "guid", "key", "localId") ||
            local.ValueKind != JsonValueKind.Undefined && kind != "Texture")
            throw new AssetFault("invalid_reference", file, path);
        string guid = key ? ResolveKey(Text(Get(reference, "key"))!, file, path)
                          : GuidOf(Get(reference, "guid"), file, path);
        if (!entries.TryGetValue(guid, out var entry)) throw new AssetFault("missing_target", file, path);
        if (entry.Retired) throw new AssetFault("retired_asset", file, path);
        if (entry.Kind != kind) throw new AssetFault("wrong_type", file, path);
        if (local.ValueKind != JsonValueKind.Undefined)
        {
            string id = Local(local, file, path + "/localId");
            if (!entry.Current.Contains(id))
                throw new AssetFault(entry.Used.Contains(id) ? "retired_slice" : "missing_slice", file, path + "/localId");
        }
        return guid;
    }
}
