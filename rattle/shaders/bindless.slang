// The bindless tables, which every shader finds at the same place. An index is that of the texture's, storage image's or
// sampler's handle.
//
// With RHI_CHECKED, an index past the table is brought back into it. Together with a device that was opened with
// `poison`, a bad index then shows as magenta. An index that isn't the same for a whole draw or dispatch has to be
// wrapped in `NonUniformResourceIndex`.
module bindless;

public static const uint IMAGES = 16384;
public static const uint SAMPLERS = 1024;

[[vk::binding(0, 0)]] Texture2D<float4> flat_images[];
[[vk::binding(0, 0)]] Texture2DArray<float4> array_images[];
[[vk::binding(0, 0)]] TextureCube<float4> cube_images[];
[[vk::binding(0, 0)]] TextureCubeArray<float4> cube_array_images[];
[[vk::binding(0, 0)]] Texture3D<float4> volume_images[];
[[vk::binding(0, 0)]] Texture2DMS<float4> sampled_images[];
[[vk::binding(0, 0)]] Texture2D<uint> integer_images[];
[[vk::binding(1, 0)]] RWTexture2D<float4> writable_images[];
[[vk::binding(1, 0)]] RWTexture2DArray<float4> writable_arrays[];
[[vk::binding(1, 0)]] RWTexture3D<float4> writable_volumes[];
[[vk::binding(1, 0)]] RWTexture2D<uint> writable_integers[];
[[vk::binding(2, 0)]] SamplerState samplers[];
[[vk::binding(2, 0)]] SamplerComparisonState comparing_samplers[];

[ForceInline]
uint checked(uint index, uint count)
{
#ifdef RHI_CHECKED
    return min(index, count - 1);
#else
    return index;
#endif
}

[ForceInline] public Texture2D<float4> image(uint index) { return flat_images[checked(index, IMAGES)]; }
[ForceInline] public Texture2DArray<float4> image_array(uint index) { return array_images[checked(index, IMAGES)]; }
[ForceInline] public TextureCube<float4> cube(uint index) { return cube_images[checked(index, IMAGES)]; }
[ForceInline] public TextureCubeArray<float4> cube_array(uint index) { return cube_array_images[checked(index, IMAGES)]; }
[ForceInline] public Texture3D<float4> volume(uint index) { return volume_images[checked(index, IMAGES)]; }
[ForceInline] public Texture2DMS<float4> image_samples(uint index) { return sampled_images[checked(index, IMAGES)]; }
[ForceInline] public Texture2D<uint> integers(uint index) { return integer_images[checked(index, IMAGES)]; }
[ForceInline] public RWTexture2D<float4> writable(uint index) { return writable_images[checked(index, IMAGES)]; }
[ForceInline] public RWTexture2DArray<float4> writable_array(uint index) { return writable_arrays[checked(index, IMAGES)]; }
[ForceInline] public RWTexture3D<float4> writable_volume(uint index) { return writable_volumes[checked(index, IMAGES)]; }
[ForceInline] public RWTexture2D<uint> writable_integer(uint index) { return writable_integers[checked(index, IMAGES)]; }
[ForceInline] public SamplerState sampler(uint index) { return samplers[checked(index, SAMPLERS)]; }
[ForceInline] public SamplerComparisonState comparing(uint index) { return comparing_samplers[checked(index, SAMPLERS)]; }
