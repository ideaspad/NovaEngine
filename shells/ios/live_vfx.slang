// One NEF1 burst or one fixed-anchor trail. All offsets are relative to the tile center.
// The runtime owns timing. Replaying the same tick must generate identical geometry.
struct Params {
    uint count;
    uint ageSteps;
    uint lifetime;
    uint hz;
    float2 velocity;
    float2 size;
    float radiansPerSecond;
    float speedLimit;
    float inverseSide;
    uint firstStep;
    uint capacity;
    uint pointLife;
    float spacing;
    float width;
    uint keepTail;
    uint pad0;
    uint pad1;
    uint pad2;
};

struct Instance {
    float4 centerAndExtent;
    float4 axes;
};

#if defined(NOVA_BURST_KERNEL)
[[vk::binding(0, 0)]] RWStructuredBuffer<Instance> instances;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> indirect;
[[vk::binding(2, 0)]] ConstantBuffer<Params> inputData;
groupshared float2 points[256];
groupshared uint births[256];
groupshared uint2 ringRange;

void publishArgs(uint count) {
    indirect[0] = 6;
    indirect[1] = count;
    indirect[2] = 0;
    indirect[3] = 0;
    indirect[4] = 0;
}

// Rebuild the same bounded point ring on retries, rollback and device rebind.
// The producer and device both cap this at 4096 steps and 256 points.
void history(uint lane, float2 velocity) {
    uint cap = inputData.capacity;
    if (lane == 0) {
        uint head = 0;
        uint used = 0;
        for (uint step = inputData.firstStep; step <= inputData.ageSteps; ++step) {
            while (used > 0) {
                if (step - births[head] < inputData.pointLife) break;
                head = (head + 1) % cap;
                --used;
            }
            if (step - inputData.firstStep >= inputData.lifetime) {
                if (!inputData.keepTail) used = 0;
                continue;
            }
            float2 p = velocity * (float(step - inputData.firstStep) / float(inputData.hz));
            if (used > 0) {
                uint prev = (head + used - 1) % cap;
                if (length(p - points[prev]) + 1e-6 < inputData.spacing) continue;
            }
            if (used == cap) {
                head = (head + 1) % cap;
                --used;
            }
            uint slot = (head + used) % cap;
            points[slot] = p;
            births[slot] = step;
            ++used;
        }
        ringRange = uint2(head, used);
        publishArgs(used == 0 ? 0 : used - 1);
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint i = lane; i < inputData.count; i += 64) {
        Instance segment;
        segment.centerAndExtent = float4(0.0);
        segment.axes = float4(0.0);
        if (i + 1 < ringRange.y) {
            float2 p = points[(ringRange.x + i) % cap];
            float2 q = points[(ringRange.x + i + 1) % cap];
            float2 d = q - p;
            float dist = length(d);
            if (dist > 0.0) {
                segment.centerAndExtent = float4(p + q, dist, inputData.width) * inputData.inverseSide;
                segment.axes = float4(d.x, -d.y, d.y, d.x) / dist;
            }
        }
        instances[i] = segment;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void burstComputeV2(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    float2 v = inputData.velocity;
    float speed = length(v);
    if (inputData.speedLimit > 0.0 && speed > inputData.speedLimit) {
        v *= inputData.speedLimit / speed;
    }
    if (inputData.capacity != 0) {
        history(idx, v);
        return;
    }
    if (idx >= inputData.count) return;
    bool due = inputData.ageSteps >= inputData.firstStep;
    uint age = due ? inputData.ageSteps - inputData.firstStep : 0;
    bool live = due && age < inputData.lifetime;
    // The last valid lane owns the argument block, including a partial final group.
    if (idx == inputData.count - 1) publishArgs(live ? inputData.count : 0);
    float t = float(age) / float(inputData.hz);
    float r = t * inputData.radiansPerSecond;
    float s = sin(r);
    float c = cos(r);
    Instance output;
    output.centerAndExtent = float4(2.0 * t * v, live ? inputData.size : float2(0.0)) * inputData.inverseSide;
    output.axes = float4(c, -s, s, c);
    instances[idx] = output;
}
#else
[[vk::binding(0, 0)]] StructuredBuffer<Instance> positions;
[shader("vertex")]
float4 burstVertex(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID) : SV_Position {
    Instance data = positions[instance];
    float2 corner = float2(float(vertex & 1), float((vertex >> 1) & 1)) * 2.0 - 1.0;
    float2 p = data.centerAndExtent.zw * corner;
    float2 xy = data.centerAndExtent.xy + float2(dot(data.axes.xy, p), dot(data.axes.zw, p));
    return float4(xy.x, -xy.y, 0.0, 1.0);
}

[shader("fragment")]
float4 burstFragment() : SV_Target0 {
    return float4(1.0);
}
#endif
