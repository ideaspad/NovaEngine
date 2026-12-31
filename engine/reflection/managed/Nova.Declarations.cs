#nullable enable
using System;

namespace Nova.Declarations;

/// <summary>Opt in to the public component catalog. Names survive CLR member renames.</summary>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct, Inherited = false)]
public sealed class DeclaredTypeAttribute(string guid, string name, string provider) : Attribute
{
    public string Guid { get; } = guid;
    public string Name { get; } = name;
    public string Provider { get; } = provider;
    public ulong[] Retired { get; set; } = [];
}

/// <summary>
/// Describe an instance value. Numeric text is a JSON number before conversion
/// to the member's runtime precision. A missing default makes the input required.
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = false)]
public sealed class DeclaredFieldAttribute(ulong id, string name, string unit, params string[] permissions) : Attribute
{
    public ulong Id { get; } = id;
    public string Name { get; } = name;
    public string Unit { get; } = unit;
    public string[] Permissions { get; } = permissions;
    public string? Default { get; set; }
    public string? Minimum { get; set; }
    public string? Maximum { get; set; }
    public string[] Aliases { get; set; } = [];
}
