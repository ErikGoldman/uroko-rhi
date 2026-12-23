// One small use of each feature, whose results `probe` gathers in a buffer.
import bindless;

struct Paint
{
    uint target;
    uint size;
};

[[vk::push_constant]] ConstantBuffer<Paint> painting;

// Red grows across, and green down.
[shader("compute")]
[numthreads(4, 4, 1)]
void paint(uint3 at: SV_DispatchThreadID)
{
    writable(painting.target)[at.xy] = float4(at.x / float(painting.size - 1), at.y / float(painting.size - 1), 0, 1);
}

struct Quad
{
    float4 color;
    // Left, top, right and bottom, from 0 to 1.
    float4 box;
    float depth;
};

[[vk::push_constant]] ConstantBuffer<Quad> quad;

[shader("vertex")]
float4 corner(uint index: SV_VulkanVertexID) : SV_Position
{
    float2 at = float2(index & 1, index >> 1);
    return float4(lerp(quad.box.xy, quad.box.zw, at) * 2 - 1, quad.depth, 1);
}

[shader("fragment")]
float4 fill() : SV_Target
{
    return quad.color;
}

struct Probe
{
    float4* results;
    uint flat, blocks, cube, volume, painted, drawn, depth, missing;
    uint nearest, shadow;
};

[[vk::push_constant]] ConstantBuffer<Probe> probing;

[shader("compute")]
[numthreads(1, 1, 1)]
void probe()
{
    SamplerState nearest = sampler(probing.nearest);
    SamplerComparisonState shadow = comparing(probing.shadow);
    float4* results = probing.results;
    results[0] = image(probing.flat).SampleLevel(nearest, float2(0.75, 0.25), 0);
    results[1] = image(probing.flat).SampleLevel(nearest, float2(0.5, 0.5), 1);
    results[2] = image(probing.blocks).SampleLevel(nearest, float2(0.5, 0.5), 0);
    results[3] = cube(probing.cube).SampleLevel(nearest, float3(-1, 0, 0), 0);
    results[4] = cube(probing.cube).SampleLevel(nearest, float3(0, 0, 1), 0);
    results[5] = volume(probing.volume).SampleLevel(nearest, float3(0.25, 0.25, 0.75), 0);
    results[6] = image(probing.painted).Load(int3(3, 0, 0));
    // Only the far quad, both quads, and neither.
    results[7] = image(probing.drawn).Load(int3(1, 1, 0));
    results[8] = image(probing.drawn).Load(int3(5, 5, 0));
    results[9] = image(probing.drawn).Load(int3(15, 15, 0));
    // The far quad's edge goes through the middle of this texel.
    results[10] = image(probing.drawn).Load(int3(10, 1, 0));
    // The near quad is at 0.25 and the far one at 0.5.
    float2 near = float2(5.5, 5.5) / 16;
    results[11] = float4(image(probing.depth).Load(int3(5, 5, 0)).r,
                         image(probing.depth).SampleCmpLevelZero(shadow, near, 0.2),
                         image(probing.depth).SampleCmpLevelZero(shadow, near, 0.3), 1);
    results[12] = image(probing.missing).SampleLevel(nearest, float2(0.5, 0.5), 0);
}
