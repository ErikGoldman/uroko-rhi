// Copies a buffer as a copy command would, but in a shader and through addresses.

struct Constants
{
    uint* from;
    uint* to;
};

[[vk::push_constant]] Constants constants;

[shader("compute")]
[numthreads(64, 1, 1)]
void copy(uint3 at: SV_DispatchThreadID)
{
    constants.to[at.x] = constants.from[at.x];
}
