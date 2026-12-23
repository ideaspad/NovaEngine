cbuffer Burst : register(b0) {
    float2 velocity;
    float speedLimit;
    float angularVelocity;
    float2 size;
    float age;
    float side;
    uint count;
    uint firstStep;
    uint sourceLife;
    uint targetStep;
    uint hz;
    uint capacity;
    uint pointLife;
    uint resetPage;
    float spacing;
    float width;
    uint keepTail;
};
RWByteAddressBuffer particles : register(u0);
RWByteAddressBuffer candidate : register(u1);
ByteAddressBuffer visible : register(t0);

float2 limitedVelocity() {
    const float speed = length(velocity);
    return velocity * ((speedLimit > 0 && speed > speedLimit) ? speedLimit / speed : 1);
}

[numthreads(64, 1, 1)]
void simulate(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= count) return;
    const float2 center = limitedVelocity() * age;
    float s, c;
    sincos(angularVelocity * age, s, c);
    // World pixels (+Y down) -> D3D normalized device coordinates.
    float2 scale = targetStep < firstStep ? float2(0, 0) : float2(2, -2) / side;
    uint address = tid.x * 32;
    particles.Store4(address, asuint(float4(center * scale, float2(c, s) * scale * size.x)));
    particles.Store4(address + 16, asuint(float4(float2(-s, c) * scale * size.y, 0, 0)));
}

// One workgroup per emitter. Preserve the previous page until the draw succeeds.
// The header and each point occupy 16 bytes. All device reads use explicit
// uint offsets, including the integer birth step used for exact expiry.
uint pointOffset(uint index) { return 16 + index * 16; }

[numthreads(64, 1, 1)]
void simulateHistory(uint3 tid : SV_DispatchThreadID) {
    for (uint i = tid.x; i < capacity; i += 64) {
        uint4 prior = 0;
        if (!resetPage) prior = visible.Load4(pointOffset(i));
        candidate.Store4(pointOffset(i), prior);
    }
    DeviceMemoryBarrierWithGroupSync();
    if (tid.x == 0) {
        uint4 header = 0;
        if (!resetPage) header = visible.Load4(0);
        uint head = header.x;
        uint used = header.y;
        uint begin = resetPage ? 0 : header.z + 1;
        float2 vel = limitedVelocity();
        for (uint s = begin; s <= targetStep; ++s) {
            while (used > 0) {
                if (s - candidate.Load(pointOffset(head) + 12) < pointLife) break;
                head = (head + 1) % capacity;
                --used;
            }
            if (s < firstStep) continue;
            if (s - firstStep >= sourceLife) {
                if (!keepTail) used = 0;
                continue;
            }
            float2 p = vel * (float(s - firstStep) / float(hz));
            if (used > 0) {
                uint prior = (head + used - 1) % capacity;
                if (length(p - asfloat(candidate.Load2(pointOffset(prior)))) + 1e-6 < spacing) continue;
            }
            if (used == capacity) {
                head = (head + 1) % capacity;
                --used;
            }
            candidate.Store4(pointOffset((head + used) % capacity), uint4(asuint(float3(p, width)), s));
            ++used;
        }
        candidate.Store4(0, uint4(head, used, targetStep, 0));
    }
    DeviceMemoryBarrierWithGroupSync();
    const uint2 range = candidate.Load2(0);
    float2 scale = float2(2, -2) / side;
    for (uint j = tid.x; j + 1 < capacity; j += 64) {
        float4 a = 0;
        float4 b = 0;
        if (j + 1 < range.y) {
            float2 p = asfloat(candidate.Load2(pointOffset((range.x + j) % capacity)));
            float2 q = asfloat(candidate.Load2(pointOffset((range.x + j + 1) % capacity)));
            float2 delta = q - p;
            float dist = length(delta);
            if (dist > 0) {
                a = float4((p + q) * 0.5 * scale, delta * scale);
                b.xy = float2(-delta.y, delta.x) * (width / dist) * scale;
            }
        }
        particles.Store4(j * 32, asuint(a));
        particles.Store4(j * 32 + 16, asuint(b));
    }
}

float4 position(float2 uv : TEXCOORD0, uint instance : SV_InstanceID) : SV_Position {
    const float4 a = asfloat(visible.Load4(instance * 32));
    const float2 b = asfloat(visible.Load2(instance * 32 + 16));
    return float4(a.xy + a.zw * (uv.x - 0.5) + b * (uv.y - 0.5), 0, 1);
}

float4 shade() : SV_Target0 {
    return float4(1, 1, 1, 1);
}
