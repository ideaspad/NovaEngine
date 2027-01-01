using System;
using System.Reflection;
using System.Runtime.CompilerServices;
using Desktop;
using Nova.Gameplay;

namespace Project;

// Prepare the hangar-to-mission handoff and its first drawing primitives.
// Both pack and preview own these types. The standalone title has no Mission.
internal static class MissionStartup
{
#pragma warning disable CA2255
    [ModuleInitializer]
    internal static void Prepare()
#pragma warning restore CA2255
    {
        if (!RuntimeFeature.IsDynamicCodeCompiled) return;
        // Keep the scene provider and its revision check on the actual request.
        // Do not construct a World, retain assets or run a synthetic game frame.
        Type[] types = [typeof(Game), typeof(Mission), typeof(Viewport),
                        typeof(Body), typeof(GameObject2D), typeof(VfxPool)];
        const BindingFlags declared = BindingFlags.DeclaredOnly | BindingFlags.Instance |
                                      BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        foreach (var type in types)
        foreach (var method in type.GetMethods(declared))
        {
            if (!method.IsAbstract && !method.ContainsGenericParameters)
                RuntimeHelpers.PrepareMethod(method.MethodHandle);
        }
    }
}
