// Turning boxes on a floor, under a sun that casts shadows. The layouts are those of src/world.rt.
import bindless;

struct Vertex
{
    float4 position;
    float4 normal;
    float4 uv;
};

struct Instance
{
    // Its middle, and half of its side.
    float4 place;
    // The cosine and the sine of its turn.
    float2 turn;
    uint texture;
    uint padding;
};

struct Frame
{
    // The rows of the matrices.
    float4 view[4];
    float4 light[4];
    // Toward the sun.
    float4 sun;
    Vertex* vertices;
    Instance* instances;
    uint* textures;
    float seconds;
    uint count;
    uint shadow_map;
    uint shadow_sampler;
    uint sampler;
    uint bright;
};

struct Constants
{
    Frame* frame;
};

[[vk::push_constant]] Constants constants;

float4 project(float4 rows[4], float3 at)
{
    let point = float4(at, 1);
    return float4(dot(rows[0], point), dot(rows[1], point), dot(rows[2], point), dot(rows[3], point));
}

float3 turned(Instance instance, float3 v)
{
    return float3(v.x * instance.turn.x - v.z * instance.turn.y, v.y, v.x * instance.turn.y + v.z * instance.turn.x);
}

float3 placed(Instance instance, Vertex vertex)
{
    return instance.place.xyz + turned(instance, vertex.position.xyz) * instance.place.w;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void turn(uint3 at: SV_DispatchThreadID)
{
    let frame = constants.frame;
    if (at.x >= frame.count)
        return;
    let angle = frame.seconds * (0.3 + 0.05 * float(at.x % 13)) + float(at.x);
    frame.instances[at.x].turn = float2(cos(angle), sin(angle));
}

[shader("vertex")]
float4 cast_shadow(uint vertex: SV_VulkanVertexID, uint instance: SV_VulkanInstanceID) : SV_Position
{
    let frame = constants.frame;
    return project(frame.light, placed(frame.instances[instance], frame.vertices[vertex]));
}

struct Varying
{
    float4 position : SV_Position;
    float3 at : AT;
    float3 normal : NORMAL;
    float2 uv : UV;
    nointerpolation uint texture : TEXTURE;
};

[shader("vertex")]
Varying place(uint vertex: SV_VulkanVertexID, uint instance: SV_VulkanInstanceID)
{
    let frame = constants.frame;
    let corner = frame.vertices[vertex];
    let one = frame.instances[instance];
    let at = placed(one, corner);
    return { project(frame.view, at), at, turned(one, corner.normal.xyz), corner.uv.xy, frame.textures[one.texture] };
}

float lit(Frame* frame, float3 at)
{
    let there = project(frame.light, at);
    let uv = there.xy * 0.5 + 0.5;
    if (any(uv < 0) || any(uv > 1))
        return 1;
    return image(frame.shadow_map).SampleCmpLevelZero(comparing(frame.shadow_sampler), uv, there.z);
}

[shader("fragment")]
float4 shade(Varying input) : SV_Target
{
    let frame = constants.frame;
    let texture = image(NonUniformResourceIndex(input.texture));
    let color = texture.Sample(sampler(frame.sampler), input.uv).rgb;
    let direct = saturate(dot(normalize(input.normal), frame.sun.xyz)) * lit(frame, input.at);
    return float4(color * (float3(0.12, 0.15, 0.22) + direct * float3(2.4, 2.2, 1.9)), 1);
}

struct Covered
{
    float4 position : SV_Position;
};

[shader("vertex")]
Covered cover(uint corner: SV_VulkanVertexID)
{
    return { float4(float(corner & 1) * 4 - 1, float(corner >> 1) * 4 - 1, 0, 1) };
}

[shader("fragment")]
float4 expose(Covered input) : SV_Target
{
    let frame = constants.frame;
    let bright = image(frame.bright).Load(int3(int2(input.position.xy), 0)).rgb;
    let color = bright / (1 + bright);
    return float4(pow(color, 1 / 2.2), 1);
}
