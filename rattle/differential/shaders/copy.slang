// Copies as a copy command would, but in shaders, through addresses, descriptors and attachments.
import bindless;

struct Constants
{
    // For `paint`, null if it reads the image instead.
    uint* from;
    uint* to;
    uint image;
    uint side;
};

[[vk::push_constant]] Constants constants;

[shader("compute")]
[numthreads(64, 1, 1)]
void copy(uint3 at: SV_DispatchThreadID)
{
    constants.to[at.x] = constants.from[at.x];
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
float4 paint(Covered input) : SV_Target
{
    let at = uint2(input.position.xy);
    if (constants.from == nullptr)
        return image(constants.image).Load(int3(int2(at), 0));
    return unpackUnorm4x8ToFloat(constants.from[at.y * constants.side + at.x]);
}
