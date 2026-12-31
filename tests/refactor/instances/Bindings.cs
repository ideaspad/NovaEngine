#nullable enable

using System;
using System.Text.Json;
using Nova.Gameplay;

namespace RoomGame;

internal static class Bindings
{
    // Attach all devices before looking up a peer. A switch can precede its door in the file.
    public static void Configure(SceneNode node)
    {
        if (!node.Element.TryGetProperty("components", out JsonElement components)) return;
        foreach (JsonElement component in components.EnumerateArray())
        {
            string id = component.GetProperty("localId").GetString()!;
            switch (component.GetProperty("type").GetString())
            {
                case "Door":
                    Door door = node.GameObject.AddComponent<Door>();
                    door.Channel = (uint)node.Resolve(id, "channel").Runtime;
                    door.Speed = (float)node.Resolve(id, "speed").Runtime;
                    break;
                case "Switch":
                    Switch button = node.GameObject.AddComponent<Switch>();
                    button.TargetChannel = (uint)node.Resolve(id, "targetChannel").Runtime;
                    break;
                default:
                    throw new InvalidOperationException($"Unknown device {id} at {node.File}{node.Path}");
            }
        }
    }

    public static void Bind(SceneNode node)
    {
        if (node.GameObject.GetComponent<Switch>() is not Switch button) return;
        ObjectSource here = node.Source;
        Door? match = null;
        foreach (GameObject candidate in node.Candidates)
        {
            // A channel is local to this occurrence. Local IDs retain their full decimal text.
            if (candidate.Source is not ObjectSource source || source.RootGuid != here.RootGuid ||
                source.AssetGuid != here.AssetGuid || source.Placements != here.Placements ||
                candidate.GetComponent<Door>() is not Door door || door.Channel != button.TargetChannel)
                continue;
            if (match != null) throw Error("ambiguous_door");
            if (node.Require(source.LocalId) != candidate) throw Error("wrong_occurrence");
            match = door;
        }
        button.Connect(match ?? throw Error("missing_door"));

        InvalidOperationException Error(string code) => new(
            $"{code} at {node.File}{node.Path} placement={here.Placements} channel={button.TargetChannel}");
    }
}
