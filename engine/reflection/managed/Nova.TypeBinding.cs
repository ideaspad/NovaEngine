#nullable enable
using System;
using System.Collections.Generic;
using System.Reflection;

namespace Nova.Declarations;

public readonly record struct TypeRequirement(ulong Guid, string Name, string Provider,
                                               string ManagedType, string Signature);

/// <summary>
/// Bind only explicit generated factory entries, once at assembly setup.
/// The host supplies its trusted, already loaded modules. No project constructor
/// runs until the entire requested managed type set has been checked.
/// </summary>
public sealed class TypeBinding
{
    private readonly Dictionary<ulong, Func<object>> factories;

    private TypeBinding(Dictionary<ulong, Func<object>> factories) => this.factories = factories;

    public static bool TryBind(ReadOnlySpan<TypeRequirement> requirements,
                               IReadOnlyDictionary<string, Assembly> modules,
                               out TypeBinding? result, out string? diagnostic)
    {
        result = null;
        var candidate = new Dictionary<ulong, Func<object>>();
        foreach (var request in requirements)
        {
            string location = $"{request.Provider}/{request.Name}/{request.Guid:x16}";
            if (request.Guid == 0 || candidate.ContainsKey(request.Guid))
            {
                diagnostic = $"invalid_identity {location}";
                return false;
            }
            if (!modules.TryGetValue(request.Provider, out var assembly) || assembly is null)
            {
                diagnostic = $"missing_provider {location}";
                return false;
            }
            var type = assembly.GetType(request.ManagedType, throwOnError: false);
            if (type is null || type.Assembly != assembly)
            {
                diagnostic = $"missing_type {location}";
                return false;
            }
            var factory = assembly.GetType($"Nova.Generated.Factory_{request.Guid:x16}", throwOnError: false);
            const BindingFlags flags = BindingFlags.Public | BindingFlags.Static | BindingFlags.DeclaredOnly;
            var signature = factory?.GetField("Signature", flags);
            if (factory?.Assembly != assembly || signature is not { IsLiteral: true } ||
                signature.GetRawConstantValue() is not string actual || actual != request.Signature)
            {
                diagnostic = $"signature_mismatch {location}";
                return false;
            }
            var create = factory.GetMethod("Create", flags, Type.EmptyTypes);
            if (create is null || create.ContainsGenericParameters || create.ReturnType != type)
            {
                diagnostic = $"missing_factory {location}";
                return false;
            }
            // A typed method has a concrete class or value-type return. Its
            // generated adapter handles boxing only after the setup check.
            var box = factory.GetMethod("CreateObject", flags, Type.EmptyTypes);
            if (box is null || box.ContainsGenericParameters || box.ReturnType != typeof(object))
            {
                diagnostic = $"missing_factory {location}";
                return false;
            }
            candidate.Add(request.Guid, box.CreateDelegate<Func<object>>());
        }
        diagnostic = null;
        result = new TypeBinding(candidate);
        return true;
    }

    public object Create(ulong guid) => factories.TryGetValue(guid, out var create)
        ? create() : throw new ArgumentException("unbound component", nameof(guid));
}
