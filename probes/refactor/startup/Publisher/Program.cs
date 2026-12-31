using System.Security.Cryptography;
using System.Runtime.InteropServices;

// Offline test issuer. The signing key only lives in this child process.
using var issuer = ECDsa.Create(ECCurve.NamedCurves.nistP256);
Console.WriteLine(Convert.ToBase64String(issuer.ExportSubjectPublicKeyInfo()));
Console.WriteLine($"{RuntimeInformation.RuntimeIdentifier} {Environment.Version}");
while (Console.ReadLine() is { } line)
{
    byte[] data = Convert.FromBase64String(line);
    Console.WriteLine(Convert.ToBase64String(issuer.SignData(data, HashAlgorithmName.SHA256)));
}
