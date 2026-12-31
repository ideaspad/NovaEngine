using System;
using System.IO;
using System.Reflection;
using System.Security.Cryptography;
using System.Text.Json;

// Exercise the deployed assembly, with no project sources compiled into this verifier.
byte[] bytes = File.ReadAllBytes(args[0]);
string sha256 = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
if (sha256 != args[1]) throw new InvalidDataException("Wrong game assembly");
Type type = Assembly.Load(bytes).GetType("Desktop.Puzzle", throwOnError: true)!;
object puzzle = Activator.CreateInstance(type)!;
object? Call(string name, params object[] args) => type.GetMethod(name)!.Invoke(puzzle, args);
int Read(string name) => (int)type.GetProperty(name)!.GetValue(puzzle)!;

void Check(string phase, int x, int steps)
{
    var actual = new { phase, sha256, level = Read("Level"), playerX = Read("PlayerX"),
                       playerY = Read("PlayerY"), steps = Read("Steps"), box = (int)Call("BoxId", 4, 3)! };
    Console.WriteLine(JsonSerializer.Serialize(actual));
    if (actual.level != 1 || actual.playerX != x || actual.playerY != 3 || actual.steps != steps || actual.box != 1)
        throw new InvalidDataException(phase);
}

Check("start", 2, 0);
if (Call("Move", 1, 1) is not false) throw new InvalidDataException("Accepted diagonal move");
Check("rejected-diagonal", 2, 0);
if (Call("Move", 1, 0) is not true) throw new InvalidDataException("Rejected first move");
Check("right", 3, 1);
Call("Reset");
Check("reset", 2, 0);
