using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Nova.Declarations;

// Only bind source symbols. Never load a project assembly, run constructors,
// invoke a property getter, or infer an export from a member's spelling.
internal static class ExportDeclarations
{
    static IEnumerable<INamedTypeSymbol> Types(INamespaceOrTypeSymbol scope)
    {
        foreach (var member in scope.GetMembers().OfType<INamespaceOrTypeSymbol>())
        {
            if (member is INamedTypeSymbol type)
                yield return type;
            foreach (var child in Types(member))
                yield return child;
        }
    }

    static AttributeData? Annotation(ISymbol symbol, INamedTypeSymbol annotation) =>
        symbol.GetAttributes().SingleOrDefault(a => SymbolEqualityComparer.Default.Equals(a.AttributeClass, annotation));

    static InvalidDataException Invalid(ISymbol symbol, string reason) =>
        new($"{symbol.Locations[0].GetLineSpan()}: {symbol}: {reason}");

    static TypedConstant Named(AttributeData data, string name) =>
        data.NamedArguments.FirstOrDefault(pair => pair.Key == name).Value;

    static string[] Values(TypedConstant value)
    {
        if (value.Kind == TypedConstantKind.Error)
            return [];
        if (value.IsNull || value.Values.Any(v => v.IsNull))
            throw new InvalidDataException("null declaration list or element");
        return value.Values.Select(v => Convert.ToString(v.Value, CultureInfo.InvariantCulture)!).ToArray();
    }

    static object Field(ISymbol symbol, AttributeData data)
    {
        if (symbol.IsStatic || symbol.DeclaredAccessibility != Accessibility.Public)
            throw Invalid(symbol, "expected a public instance field or property");
        var type = symbol switch {
            IFieldSymbol { IsReadOnly: false } f => f.Type,
            IPropertySymbol { IsIndexer: false, GetMethod.DeclaredAccessibility: Accessibility.Public,
                SetMethod: { DeclaredAccessibility: Accessibility.Public, IsInitOnly: false } } p => p.Type,
            _ => throw Invalid(symbol, "member must be readable and writable")
        };
        var kind = type.SpecialType switch {
            SpecialType.System_Int32 => "int32",
            SpecialType.System_UInt32 => "uint32",
            SpecialType.System_Single => "float32",
            _ => throw Invalid(symbol, $"unsupported field type {type}")
        };
        var args = data.ConstructorArguments;
        return new {
            stableId = ((ulong)args[0].Value!).ToString(CultureInfo.InvariantCulture),
            name = args[1].Value, unit = args[2].Value, permissions = Values(args[3]),
            member = symbol.Name, type = kind, aliases = Values(Named(data, "Aliases")),
            defaultText = Named(data, "Default").Value, minimumText = Named(data, "Minimum").Value,
            maximumText = Named(data, "Maximum").Value
        };
    }

    static object Extract(string[] args)
    {
        var paths = args.Where(p => !p.StartsWith("-r:", StringComparison.Ordinal)).ToArray();
        if (paths.Length == 0)
            throw new InvalidDataException("usage: ExportDeclarations [-r:reference.dll] source.cs ...");
        var sources = paths.Select(path => CSharpSyntaxTree.ParseText(
            File.ReadAllText(path, new UTF8Encoding(false, true)), path: path));
        var library = MetadataReference.CreateFromFile(typeof(DeclaredTypeAttribute).Assembly.Location);
        var framework = Path.GetDirectoryName(typeof(object).Assembly.Location);
        var references = ((string)AppContext.GetData("TRUSTED_PLATFORM_ASSEMBLIES")!).Split(Path.PathSeparator)
            .Where(path => Path.GetDirectoryName(path) == framework)
            .Concat(args.Where(p => p.StartsWith("-r:", StringComparison.Ordinal)).Select(p => p[3..]))
            .Distinct().Select(path => MetadataReference.CreateFromFile(path)).Append(library);
        var compilation = CSharpCompilation.Create("ProjectTypes", sources, references,
            new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary));
        var errors = compilation.GetDiagnostics().Where(d => d.Severity == DiagnosticSeverity.Error).ToArray();
        if (errors.Length > 0)
            throw new InvalidDataException(string.Join(Environment.NewLine, errors.Select(e => e.ToString())));
        var contract = (IAssemblySymbol)compilation.GetAssemblyOrModuleSymbol(library)!;
        var typeAttribute = contract.GetTypeByMetadataName(typeof(DeclaredTypeAttribute).FullName!)!;
        var fieldAttribute = contract.GetTypeByMetadataName(typeof(DeclaredFieldAttribute).FullName!)!;
        var types = new List<object>();
        foreach (var type in Types(compilation.Assembly.GlobalNamespace))
        {
            var data = Annotation(type, typeAttribute);
            var fields = new List<object>();
            foreach (var member in type.GetMembers())
            {
                if (Annotation(member, fieldAttribute) is not { } field)
                    continue;
                if (data is null)
                    throw Invalid(member, "missing DeclaredType");
                fields.Add(Field(member, field));
            }
            if (data is null)
                continue;
            if (type.IsGenericType || type.IsStatic || type.ContainingType != null ||
                type.DeclaredAccessibility != Accessibility.Public || type.IsRefLikeType)
                throw Invalid(type, "expected a public, non-generic top-level class or struct");
            var values = data.ConstructorArguments;
            types.Add(new {
                guid = values[0].Value, name = values[1].Value, provider = values[2].Value,
                managedType = type.ToDisplayString(), isValueType = type.IsValueType,
                retiredIds = Values(Named(data, "Retired")), fields
            });
        }
        if (types.Count == 0)
            throw new InvalidDataException("no DeclaredType in supplied code");
        return new { schemaVersion = 1, types };
    }

    static int Main(string[] args)
    {
        try
        {
            Console.WriteLine(JsonSerializer.Serialize(Extract(args)));
            return 0;
        }
        catch (Exception error) when (error is IOException or InvalidDataException or ArgumentException)
        {
            Console.Error.WriteLine(error.Message);
            return 2;
        }
    }
}
