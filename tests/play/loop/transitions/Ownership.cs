#nullable enable

using System;
using System.Threading.Tasks;
using Nova.Gameplay;

internal static partial class Transitions
{
    private static void Ownership()
    {
        using var world = new World();
        using var other = new World();
        var scenes = world.Scenes;
        var source = new ObjectSource("room", "4", "unit", "2");
        GameObject parent = null!, child = null!, resident = null!, leaf = null!;
        Hook script = null!, permanent = null!;
        var original = scenes.LoadScene(new SceneDefinition("room", batch =>
        {
            parent = batch.Create("parent", active: false);
            parent.Transform.LocalMatrix = new(-2, 1, 23, 1, 3, 42);
            child = batch.Create("child", parent, source);
            child.Transform.LocalPosition = new(7, 9);
            script = child.AddComponent<Hook>();
            leaf = batch.Create("leaf", child);
            resident = batch.Create("resident", child);
            permanent = resident.AddComponent<Hook>();
            Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(child, null));
            Reject<InvalidOperationException>(() => scenes.RequestLoadScene(Ready));
        }, () => { }));
        var side = scenes.LoadScene(Room(), LoadSceneMode.Additive);
        var foreign = other.Scenes.LoadScene(Room());
        var pose = child.Transform.WorldMatrix;
        Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(child, foreign));
        Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(other.Create("foreign"), side));
        Check(Task.Run(() =>
        {
            Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(child, side));
            Reject<InvalidOperationException>(() => scenes.RequestLoadScene(Ready));
        }).Wait(Limit), "Non-owner access did not return");
        Check(child.Scene == original && original.Objects.Count == 4, "Invalid move changed ownership");

        scenes.MoveGameObjectToScene(child, side);
        scenes.MoveGameObjectToScene(resident, null);
        Check(child.Scene == side && child.Source == source && child.Transform.Parent == parent.Transform &&
              child.Transform.WorldMatrix.Equals(pose) && !child.ActiveInHierarchy && script.Awakes == 0 &&
              leaf.Scene == original && resident.Scene == null && !resident.ActiveInHierarchy &&
              original.Roots.Count == 2 && side.Roots.Count == 1, "Move changed placement, siblings or activation");
        scenes.UnloadScene(original);
        Check(!parent.IsAlive && !leaf.IsAlive && child.IsAlive && child.ActiveInHierarchy && script.Awakes == 1 &&
              child.Transform.Parent == null && child.Transform.LocalMatrix.Equals(pose) &&
              resident.Transform.Parent == child.Transform && permanent.Awakes == 1 && world.Count == 2,
              "Cross-owner subtree was destroyed or detached at the wrong edge");
        Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(child, original));
        Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(leaf, side));
        script.OnStep = () => Reject<InvalidOperationException>(() => scenes.MoveGameObjectToScene(child, null));
        world.Advance(0.01f);
        scenes.UnloadScene(side);
        world.EndFrame();
        Check(script.Destroys == 1 && !child.IsAlive && resident.IsAlive && resident.Transform.Parent == null &&
              resident.Transform.WorldMatrix.Equals(pose) && resident.Scene == null && permanent.Destroys == 0 &&
              world.Count == 1, "Permanent object followed its old parent");
        var target = scenes.LoadScene(Room());
        var temporary = world.Create("temporary");
        scenes.MoveGameObjectToScene(temporary, target);
        scenes.UnloadScene(target);
        Check(!temporary.IsAlive && resident.IsAlive, "Adopted object did not retire with its new owner");
        world.Dispose();
        Check(permanent.Destroys == 1 && !resident.IsAlive && world.Count == 0, "Dispose leaked a resident");
        Console.WriteLine("ownership moved=1 retainedPose=true invalidMoves=rejected adopted=retired resident=disposed");
    }
}
