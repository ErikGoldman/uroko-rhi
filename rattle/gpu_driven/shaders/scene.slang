// Draws one quad for each set bit of `mask`, in a row, without the CPU knowing how many.

struct DrawArgs
{
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
};

struct Constants
{
    DrawArgs* draws;
    uint* count;
    uint mask;
    uint columns;
};

[[vk::push_constant]] Constants constants;

[shader("compute")]
[numthreads(1, 1, 1)]
void cull()
{
    uint count = 0;
    for (uint column = 0; column < constants.columns; column++)
    {
        if ((constants.mask >> column & 1) == 0)
            continue;
        constants.draws[count] = { 6, 1, 0, 0, column };
        count++;
    }
    constants.count[0] = count;
}

struct Varying
{
    float4 position : SV_Position;
    nointerpolation uint column : COLUMN;
};

[shader("vertex")]
Varying place(uint corner: SV_VulkanVertexID, uint column: SV_VulkanInstanceID)
{
    float x = (column + (corner & 1)) / float(constants.columns);
    float y = float(corner >> 1);
    return { float4(x * 2 - 1, y * 2 - 1, 0, 1), column };
}

[shader("fragment")]
float4 shade(Varying input) : SV_Target
{
    return float4(1, input.column / 255.0, 0, 1);
}
