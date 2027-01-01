using System;
using System.Reflection;
using System.Runtime.CompilerServices;

namespace Desktop;

// The title and hangar do not draw a flight. Move the first compilation of
// the shared flight code before either screen can accept a launch gesture.
internal static class FlightStartup
{
    // This game module owns its entry point in both the standalone build and
    // the application host. Do not instantiate a World or issue synthetic draws.
#pragma warning disable CA2255
    [ModuleInitializer]
    internal static void Prepare()
#pragma warning restore CA2255
    {
        if (!RuntimeFeature.IsDynamicCodeCompiled) return;
        Compile(typeof(Flight));
        Compile(typeof(Simulation));
        Compile(typeof(Hud));
    }

    private static void Compile(Type type)
    {
        const BindingFlags flags = BindingFlags.DeclaredOnly | BindingFlags.Instance |
            BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        foreach (var method in type.GetMethods(flags))
        {
            if (!method.IsAbstract && !method.ContainsGenericParameters)
                RuntimeHelpers.PrepareMethod(method.MethodHandle);
        }
    }
}
