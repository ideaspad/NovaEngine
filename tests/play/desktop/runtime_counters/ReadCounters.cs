// External test reader, compiled outside the SDK and the player installation.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.Tracing;
using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Diagnostics.NETCore.Client;
using Microsoft.Diagnostics.Tracing;

internal static class ReadCounters
{
    static void Write(object value) => Console.WriteLine(JsonSerializer.Serialize(value));

    static void Main(string[] args)
    {
        CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
        int pid = int.Parse(args[0]);
        using Process child = Process.GetProcessById(pid);
        string exe = Path.GetFullPath(args[1]);
        if (!exe.Equals(child.MainModule.FileName, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Player executable mismatch");
        string id = Guid.NewGuid().ToString();
        var provider = new EventPipeProvider("System.Diagnostics.Metrics", EventLevel.Informational, 2,
            new Dictionary<string, string> {
                { "Metrics", "System.Runtime" }, { "SessionId", id }, { "RefreshInterval", "0.25" }
            });
        var client = new DiagnosticsClient(pid);
        Write(new { pid, exe, id, startUtc = child.StartTime.ToUniversalTime(),
                    frequency = Stopwatch.Frequency, opened = Stopwatch.GetTimestamp() });
        using var session = client.StartEventPipeSession(provider, requestRundown: false);
        using var source = new EventPipeEventSource(session.EventStream);
        long begin = 0, last = 0;
        var values = new Dictionary<string, double>();
        source.Dynamic.All += row =>
        {
            if (row.ProviderName != provider.Name) return;
            string Field(string name) => (string)row.PayloadByName(name);
            if (Field("sessionId") != id) throw new InvalidDataException("Unexpected session");
            if (row.EventName == "Collection/Start")
            {
                if (begin != 0) throw new InvalidDataException("Missing collection end");
                begin = row.TimeStampQPC;
                values.Clear();
            }
            else if (row.EventName == "Collection/Stop")
            {
                Write(new { begin, end = row.TimeStampQPC, values });
                Volatile.Write(ref last, begin);
                begin = 0;
            }
            else if (row.EventName.EndsWith("ValuePublished", StringComparison.Ordinal))
            {
                if (Field("meterName") != "System.Runtime") return;
                string counter = Field("instrumentName");
                if (!counter.StartsWith("dotnet.gc.", StringComparison.Ordinal)) return;
                string tags = Field("tags");
                values.Add(counter + (tags.Length == 0 ? "" : "/" + tags),
                           double.Parse(Field("value"), CultureInfo.InvariantCulture));
            }
            else if (row.EventName.Contains("Error", StringComparison.Ordinal) ||
                     row.EventName.Contains("Limit", StringComparison.Ordinal))
                throw new InvalidDataException(row.EventName);
        };
        var reader = Task.Run(() => source.Process());
        if (Console.ReadLine() != "end") throw new InvalidDataException("Probe interrupted");
        long boundary = Stopwatch.GetTimestamp();
        while (Volatile.Read(ref last) < boundary && !reader.IsCompleted &&
               Stopwatch.GetElapsedTime(boundary).TotalSeconds < 6)
            Thread.Sleep(10);
        session.Stop();
        reader.GetAwaiter().GetResult();
        if (child.HasExited || source.EventsLost != 0 || last < boundary)
            throw new InvalidDataException("Incomplete CLR stream");
        Write(new { closed = Stopwatch.GetTimestamp(), boundary, lost = source.EventsLost });
    }
}
