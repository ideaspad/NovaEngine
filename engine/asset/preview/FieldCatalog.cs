#nullable enable
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.Numerics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Nova.Declarations;

namespace Nova.Assets;

public sealed record FieldValue(string TypeGuid, string StableId, string Name, string SourceName,
                                bool Supplied, JsonElement Value, object Runtime);

/// <summary>Validate one source layer against the declarations compiled into this host.</summary>
public sealed class FieldCatalog
{
    private sealed class Component
    {
        public readonly Dictionary<string, Field> ByName = new(StringComparer.Ordinal);
        public readonly List<Field> Fields = new();
    }

    private readonly Dictionary<string, Component> components = new(StringComparer.Ordinal);
    public string Digest => Catalog.Digest;
    public uint Version => Catalog.Version;

    public FieldCatalog(ReadOnlyMemory<byte> raw, JsonElement declarations)
    {
        const string manifest = "nova.project.json";
        if (declarations.ValueKind != JsonValueKind.Object ||
            !declarations.TryGetProperty("path", out var path) || path.ValueKind != JsonValueKind.String ||
            string.IsNullOrWhiteSpace(path.GetString()))
            throw new AssetFault("invalid_declarations", manifest, "/declarations/path");
        string file = path.GetString()!;
        if (!declarations.TryGetProperty("version", out var version) || version.ValueKind != JsonValueKind.Number ||
            !version.TryGetUInt32(out var number) || number != Version)
            throw new AssetFault("catalog_version_mismatch", manifest, "/declarations/version");
        if (!declarations.TryGetProperty("sha256", out var digest) || digest.ValueKind != JsonValueKind.String ||
            digest.GetString() != Digest)
            throw new AssetFault("catalog_digest_mismatch", manifest, "/declarations/sha256");

        byte[] snapshot = raw.ToArray();
        if (Convert.ToHexStringLower(SHA256.HashData(snapshot)) != Digest)
            throw new AssetFault("catalog_digest_mismatch", file);
        try
        {
            using var doc = JsonDocument.Parse(snapshot, new JsonDocumentOptions { AllowDuplicateProperties = false });
            var root = doc.RootElement;
            if (root.GetProperty("schemaVersion").GetUInt32() != 1 ||
                root.GetProperty("version").GetUInt32() != Version)
                throw new AssetFault("catalog_version_mismatch", file);
            if (root.GetProperty("development").GetBoolean())
                throw new AssetFault("catalog_profile_mismatch", file, "/development");
            Index(root.GetProperty("types"), file);
        }
        catch (Exception e) when (e is JsonException or InvalidOperationException or FormatException or KeyNotFoundException)
        {
            throw new AssetFault("invalid_catalog", file);
        }
    }

    // Generated rows contain the permissions, defaults and bounds. Only the
    // historical names need to be joined from the matching JSON snapshot.
    private void Index(JsonElement types, string file)
    {
        int next = 0;
        var rows = Catalog.Fields;
        foreach (var item in types.EnumerateArray())
        {
            string name = item.GetProperty("name").GetString()!;
            string guid = item.GetProperty("guid").GetString()!;
            var component = new Component();
            if (!components.TryAdd(name, component))
                throw new AssetFault("invalid_catalog", file);
            foreach (var member in item.GetProperty("fields").EnumerateArray())
            {
                if (next >= rows.Length)
                    throw new AssetFault("invalid_catalog", file);
                Field field = rows[next++];
                if (field.TypeName != name || field.Guid.ToString("x16") != guid ||
                    field.Name != member.GetProperty("name").GetString() ||
                    Id(field) != member.GetProperty("stableId").GetString() ||
                    !component.ByName.TryAdd(field.Name, field))
                    throw new AssetFault("invalid_catalog", file);
                foreach (var alias in member.GetProperty("aliases").EnumerateArray())
                    if (!component.ByName.TryAdd(alias.GetString()!, field))
                        throw new AssetFault("invalid_catalog", file);
                component.Fields.Add(field);
            }
        }
        if (next == 0 || next != rows.Length)
            throw new AssetFault("invalid_catalog", file);
    }

    private static string Id(Field field) => field.Id.ToString(CultureInfo.InvariantCulture);

    private static string Child(string path, string name) =>
        path + "/" + name.Replace("~", "~0").Replace("/", "~1");

    private Component Require(string type, string file, string path) =>
        components.TryGetValue(type, out var component) ? component : throw new AssetFault("unknown_type", file, path);

    private static Field Lookup(Component component, string name, string file, string path)
    {
        if (!component.ByName.TryGetValue(name, out Field field))
            throw new AssetFault("unknown_field", file, path);
        if ((field.Permissions & Access.Prefab) == 0)
            throw new AssetFault("permission_denied", file, path);
        return field;
    }

    public string StableId(string type, string field, string file, string path) =>
        Id(Lookup(Require(type, file, path), field, file, path));

    public FieldValue Override(string type, string field, JsonElement value, string file, string path) =>
        Read(Lookup(Require(type, file, path), field, file, path), field, value, true, file, path);

    public IReadOnlyDictionary<string, FieldValue> Validate(string type, JsonElement fields, string file,
                                                            string path, bool partial = false)
    {
        Component component = Require(type, file, path);
        var result = new Dictionary<string, FieldValue>(StringComparer.Ordinal);
        if (fields.ValueKind != JsonValueKind.Undefined)
        {
            if (fields.ValueKind != JsonValueKind.Object)
                throw new AssetFault("expected_object", file, path);
            // Strict JSON rejects duplicate keys before interpreting any
            // values. Distinct names may still alias the same field below.
            var keys = new HashSet<string>(StringComparer.Ordinal);
            foreach (var member in fields.EnumerateObject())
                if (!keys.Add(member.Name))
                    throw new AssetFault("duplicate_key", file, Child(path, member.Name));
            foreach (var member in fields.EnumerateObject())
            {
                string at = Child(path, member.Name);
                Field field = Lookup(component, member.Name, file, at);
                string id = Id(field);
                if (result.ContainsKey(id))
                    throw new AssetFault("duplicate_field", file, at);
                result.Add(id, Read(field, member.Name, member.Value, true, file, at));
            }
        }
        if (!partial)
        {
            foreach (Field field in component.Fields)
            {
                string id = Id(field);
                if (result.ContainsKey(id) || (field.Permissions & Access.Prefab) == 0)
                    continue;
                string at = Child(path, field.Name);
                if (field.Required || field.DefaultText is null)
                    throw new AssetFault("missing_field", file, at);
                result.Add(id, Read(field, field.Name, JsonElement.Parse(field.DefaultText), false, file, at));
            }
        }
        return new ReadOnlyDictionary<string, FieldValue>(result);
    }

    private static FieldValue Read(Field field, string name, JsonElement value, bool supplied,
                                   string file, string path)
    {
        object runtime;
        if (field.Type == "Texture")
        {
            if (!Reference(value))
                throw new AssetFault("invalid_reference", file, path);
            value = value.Clone();
            runtime = value;
        }
        else
        {
            if (value.ValueKind != JsonValueKind.Number)
                throw new AssetFault("invalid_field_value", file, path);
            string raw = value.GetRawText();
            if (field.Type != "float32" && raw.AsSpan().IndexOfAny('.', 'e', 'E') >= 0)
                throw new AssetFault("invalid_field_value", file, path);
            var source = Number.Parse(raw);
            if ((field.MinimumText is string low && source.Compare(Number.Parse(low)) < 0) ||
                (field.MaximumText is string high && source.Compare(Number.Parse(high)) > 0))
                throw new AssetFault("field_out_of_range", file, path);
            switch (field.Type)
            {
                case "float32":
                    if (!source.TrySingle(out float single))
                        throw new AssetFault("field_out_of_range", file, path);
                    runtime = single;
                    break;
                case "int32" when value.TryGetInt32(out int signed):
                    runtime = signed;
                    break;
                case "uint32" when value.TryGetInt64(out long unsigned) && unsigned is >= 0 and <= uint.MaxValue:
                    runtime = (uint)unsigned;
                    break;
                default:
                    throw new AssetFault("field_out_of_range", file, path);
            }
        }
        return new FieldValue(field.Guid.ToString("x16"), Id(field), field.Name, name, supplied, value.Clone(), runtime);
    }

    // JSON has already checked the grammar. Normalize to a sign, decimal
    // position and significant digits so comparisons happen before rounding
    // to binary32, even when the input exceeds System.Decimal precision.
    internal readonly record struct Number(int Sign, long Position, string Digits)
    {
        public static Number Parse(string text)
        {
            int start = text[0] == '-' ? 1 : 0;
            int exponent = text.AsSpan().IndexOfAny('e', 'E');
            long power = 0;
            if (exponent >= 0)
            {
                var tail = text.AsSpan(exponent + 1);
                if (!int.TryParse(tail, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out int parsed))
                    parsed = tail[0] == '-' ? int.MinValue : int.MaxValue;
                power = parsed;
            }
            else exponent = text.Length;
            string digits = text[start..exponent];
            int point = digits.IndexOf('.');
            if (point >= 0)
            {
                power -= digits.Length - point - 1;
                digits = digits.Remove(point, 1);
            }
            digits = digits.TrimStart('0');
            return digits.Length == 0 ? new Number(0, 0, "") :
                new Number(start == 0 ? 1 : -1, power + digits.Length, digits.TrimEnd('0'));
        }

        public int Compare(Number other)
        {
            if (Sign != other.Sign)
                return Sign.CompareTo(other.Sign);
            int order = Position.CompareTo(other.Position);
            return Sign * (order != 0 ? order : string.CompareOrdinal(Digits, other.Digits));
        }

        private static readonly BigInteger FiveTo150 = BigInteger.Pow(5, 150);

        public bool TrySingle(out float result, bool allowUnderflow = false)
        {
            result = 0;
            if (Sign == 0) return true;
            if (Position < -45) return allowUnderflow;
            if (Position > 39) return false;

            // Every binary32 midpoint is an integer multiple of 2^-150.
            // Keep at most 39 integer and 150 fractional decimal digits.
            // Any further nonzero digit breaks an exact tie upwards in magnitude.
            int count = (int)Position + 150;
            int take = Math.Min(count, Digits.Length);
            BigInteger scaled = BigInteger.Parse(Digits.AsSpan(0, take), CultureInfo.InvariantCulture)
                                * BigInteger.Pow(10, count - take);
            BigInteger units = BigInteger.DivRem(scaled, FiveTo150, out var fraction);

            // Retain 24 significand bits and one rounding bit, clamping the
            // spacing at the subnormal limit. A carry advances the exponent.
            int shift = Math.Max(0, (int)units.GetBitLength() - 25);
            uint top = (uint)(units >> shift);
            uint significand = top >> 1;
            bool remainder = Digits.Length > take || !fraction.IsZero || (new BigInteger(top) << shift) != units;
            if ((top & 1) != 0 && (remainder || (significand & 1) != 0))
                ++significand;
            uint bits = ((uint)shift << 23) + significand;
            if (bits == 0) return allowUnderflow;
            if (bits >= 0x7f800000) return false;
            result = BitConverter.UInt32BitsToSingle(Sign < 0 ? bits | 0x80000000u : bits);
            return true;
        }
    }

    // The source graph resolves namespace, resource kind and slice identity.
    // This layer checks the same reference shape as the standalone catalog.
    private static bool Reference(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object)
            return false;
        bool target = false, local = false;
        foreach (var item in value.EnumerateObject())
        {
            if (item.Value.ValueKind != JsonValueKind.String)
                return false;
            string text = item.Value.GetString()!;
            switch (item.Name)
            {
                case "guid" when !target:
                    if (text.Length != 16 || text.AsSpan().IndexOfAnyExcept("0123456789abcdef") >= 0 ||
                        text == "0000000000000000")
                        return false;
                    target = true;
                    break;
                case "key" when !target:
                    if (string.IsNullOrWhiteSpace(text))
                        return false;
                    foreach (Rune rune in text.EnumerateRunes())
                        if (rune.Value != ' ' && Rune.GetUnicodeCategory(rune) is
                            UnicodeCategory.Control or UnicodeCategory.Format or UnicodeCategory.PrivateUse or
                            UnicodeCategory.OtherNotAssigned or UnicodeCategory.LineSeparator or
                            UnicodeCategory.ParagraphSeparator or UnicodeCategory.SpaceSeparator)
                            return false;
                    target = true;
                    break;
                case "localId" when !local:
                    if (text.Length is 0 or > 20 || text[0] == '0' ||
                        text.AsSpan().IndexOfAnyExceptInRange('0', '9') >= 0 ||
                        !ulong.TryParse(text, NumberStyles.None, CultureInfo.InvariantCulture, out _))
                        return false;
                    local = true;
                    break;
                default:
                    return false;
            }
        }
        return target;
    }
}
