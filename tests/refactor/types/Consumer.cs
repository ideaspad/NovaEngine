using System;
using System.Globalization;
using Demo;
using Nova.Declarations;

CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
var health = new Health { MaxHp = 1, RecoverySpeed = 0, CurrentHp = 41 };
Catalog.ApplyDefaults(health);
if (health.MaxHp != 100 || health.RecoverySpeed != 5f || health.CurrentHp != 41)
    throw new InvalidOperationException("defaults did not reach the declared members or changed gameplay state");

Console.WriteLine($"{Catalog.Version}|{Catalog.Digest}");
foreach (var field in Catalog.Fields)
{
    Console.WriteLine($"{field.Guid:x16}|{field.Id}|{field.TypeName}|{field.Name}|{field.Member}|{field.Type}|" +
        $"{field.Unit}|{field.DefaultText ?? "-"}|{field.MinimumText ?? "-"}|{field.MaximumText ?? "-"}|" +
        $"{(field.Required ? 1 : 0)}|{(field.Development ? 1 : 0)}|{(uint)field.Permissions}");
}
