#nullable enable

using System;
using System.Buffers;
using System.Text;

namespace Nova.Language;

/// <summary>
/// A borrowed API table from a successful Native.Bind and a copy of a host-issued scope.
/// The host keeps the table's image loaded. Copying a session never extends a frame,
/// registration or object lifetime. Only PostCompletion may run on a worker.
/// </summary>
public readonly unsafe struct Session
{
    private readonly NovaLangApi* api;
    private const uint Unbound = (uint)NovaLangStatus.Incompatible;
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private static readonly UTF8Encoding StrictUtf8 = new(false, true);

    public NovaLangScope Scope { get; }

    /// <param name="api">Borrowed pointer returned by Native.Bind in this process.</param>
    /// <param name="scope">The current session or frame capability from the host.</param>
    public Session(nint api, NovaLangScope scope)
    {
        this.api = (NovaLangApi*)api;
        Scope = scope;
    }

    /// <summary>
    /// Synchronously validate and copy packed (slot, generation) pairs. Both spans are in
    /// words, requiredBytes is in bytes, writtenCount is in pairs. Failure leaves output intact.
    /// </summary>
    public NovaLangResult Batch(ReadOnlySpan<uint> input, Span<uint> output)
    {
        if (api == null) return new() { status = Unbound };
        if ((uint)input.Length > uint.MaxValue / sizeof(uint) || (uint)output.Length > uint.MaxValue / sizeof(uint))
            return new() { status = (uint)NovaLangStatus.Overflow };
        if ((input.Length & 1) != 0) return new() { status = (uint)NovaLangStatus.Invalid };

        NovaLangScope scope = Scope;
        fixed (uint* source = input)
        fixed (uint* destination = output)
        {
            NovaLangBatch batch = new()
            {
                version = Native.Version,
                bytes = (uint)sizeof(NovaLangBatch),
                id = scope.id,
                generation = scope.generation,
                count = (uint)input.Length / 2,
                stride = 2 * sizeof(uint),
                readableBytes = (uint)input.Length * sizeof(uint),
                capacityBytes = (uint)output.Length * sizeof(uint),
                input = source,
                output = destination
            };
            NovaLangResult result = default;
            result.status = api->batch(&scope, &batch, &result);
            return result;
        }
    }

    /// <summary>
    /// Strict UTF-8 without an implicit terminator. Embedded NULs are preserved.
    /// Invalid UTF-16 or insufficient capacity never writes a prefix into output.
    /// </summary>
    public NovaLangTextResult CopyUtf8(string input, Span<byte> output)
    {
        if (api == null) return new() { status = Unbound };
        if (input is null) return new() { status = (uint)NovaLangStatus.Invalid };
        int length;
        try
        {
            length = StrictUtf8.GetByteCount(input);
        }
        catch (EncoderFallbackException)
        {
            return new() { status = (uint)NovaLangStatus.InvalidUtf8 };
        }
        catch (ArgumentException)
        {
            // Encoding.GetByteCount cannot represent more than Int32.MaxValue bytes.
            return new() { status = (uint)NovaLangStatus.Overflow };
        }

        // Encode into independent storage. The native side must check scope and input
        // even for a capacity query. Only it may publish bytes into the caller's span.
        byte[]? rented = null;
        Span<byte> encoded = length <= 256
            ? stackalloc byte[length]
            : (rented = ArrayPool<byte>.Shared.Rent(length)).AsSpan(0, length);
        try
        {
            StrictUtf8.GetBytes(input.AsSpan(), encoded);
            NovaLangScope scope = Scope;
            fixed (byte* source = encoded)
            fixed (byte* destination = output)
            {
                NovaLangText text = new()
                {
                    version = Native.Version,
                    bytes = (uint)sizeof(NovaLangText),
                    id = scope.id,
                    generation = scope.generation,
                    lengthBytes = (uint)length,
                    readableBytes = (uint)length,
                    capacityBytes = (uint)output.Length,
                    input = source,
                    output = destination
                };
                NovaLangTextResult result = default;
                result.status = api->copyUtf8(&scope, &text, &result);
                return result;
            }
        }
        finally
        {
            if (rented != null) ArrayPool<byte>.Shared.Return(rented, clearArray: true);
        }
    }

// <nova-halo>
    /// <summary>
    /// Pass a default token by ref. A nonempty token returns Conflict. Failure preserves it.
    /// Destroy it before detach and reset it only after successful destruction.
    /// Missing localId differs from an explicit zero.
    /// </summary>
    public NovaLangHaloResult HaloCreate(ulong textureGuid, ulong? localId, float opacity, ref NovaLangHaloToken token)
    {
        if (api == null) return new() { status = Unbound };
        if (token.owner != 0 || token.slot != 0 || token.generation != 0)
            return new() { status = (uint)NovaLangStatus.Conflict };
        NovaLangScope scope = Scope;
        NovaLangHaloDefinition definition = new()
        {
            textureGuid = textureGuid,
            localId = localId.GetValueOrDefault(),
            hasLocalId = localId.HasValue ? 1u : 0u,
            opacity = opacity
        };
        NovaLangHaloToken created = default;
        NovaLangHaloResult result = default;
        result.status = api->haloCreate(&scope, &definition, &created, &result);
        if (result.status == (uint)NovaLangStatus.Ok) token = created;
        return result;
    }

    /// <summary>Stage opacity. HaloRead observes the old value until HaloCommit succeeds.</summary>
    public NovaLangHaloResult HaloSetOpacity(NovaLangHaloToken token, float opacity)
    {
        if (api == null) return new() { status = Unbound };
        NovaLangScope scope = Scope;
        NovaLangHaloResult result = default;
        result.status = api->haloSetOpacity(&scope, &token, opacity, &result);
        return result;
    }

    public NovaLangHaloResult HaloCommit(NovaLangHaloToken token)
    {
        if (api == null) return new() { status = Unbound };
        NovaLangScope scope = Scope;
        NovaLangHaloResult result = default;
        result.status = api->haloCommit(&scope, &token, &result);
        return result;
    }

    public NovaLangHaloResult HaloRead(NovaLangHaloToken token, out NovaLangHaloDefinition value)
    {
        value = default;
        if (api == null) return new() { status = Unbound };
        NovaLangScope scope = Scope;
        NovaLangHaloDefinition current = default;
        NovaLangHaloResult result = default;
        result.status = api->haloRead(&scope, &token, &current, &result);
        if (result.status == (uint)NovaLangStatus.Ok) value = current;
        return result;
    }

    public NovaLangHaloResult HaloDestroy(NovaLangHaloToken token)
    {
        if (api == null) return new() { status = Unbound };
        NovaLangScope scope = Scope;
        NovaLangHaloResult result = default;
        result.status = api->haloDestroy(&scope, &token, &result);
        return result;
    }
// </nova-halo>

    /// <summary>
    /// Pass a default ticket by ref. A nonempty ticket returns Conflict. Failure preserves it.
    /// Wait for settlement before resetting the ticket for reuse.
    /// </summary>
    public uint BeginRequest(ref NovaLangRequest request)
    {
        if (api == null) return Unbound;
        if (request.id != 0 || request.generation != 0 || request.registration != 0 || request.serial != 0)
            return (uint)NovaLangStatus.Conflict;
        NovaLangScope scope = Scope;
        NovaLangRequest created = default;
        uint status = api->beginRequest(&scope, &created);
        if (status == (uint)NovaLangStatus.Ok) request = created;
        return status;
    }

    // Requests outlive individual frames. The native owner still checks the full ticket,
    // including the serial, against the live registration at dispatch and settlement.
    private bool Owns(NovaLangRequest request) =>
        request.id == Scope.id && request.generation == Scope.generation &&
        request.registration == Scope.registration;

    public uint CancelRequest(NovaLangRequest request)
    {
        if (api == null) return Unbound;
        return Owns(request) ? api->cancelRequest(&request) : Stale;
    }

    /// <summary>Posts a value only. Acceptance does not imply delivery to the game.</summary>
    public uint PostCompletion(NovaLangRequest request, ulong value)
    {
        if (api == null) return Unbound;
        return Owns(request) ? api->postCompletion(&request, value) : Stale;
    }

    public uint RequestStop()
    {
        if (api == null) return Unbound;
        NovaLangScope scope = Scope;
        return api->requestStop(&scope);
    }
}
