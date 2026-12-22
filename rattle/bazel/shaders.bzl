"""Compiles shaders for the Vulkan backend."""

def slang_shader(name, src, entry, stage):
    """Compiles one entry point of a Slang file to SPIR-V, whose own entry point is `main`."""
    native.genrule(
        name = name,
        srcs = [src],
        outs = [name + ".spv"],
        cmd = "$(execpath @slang//:bin/slangc) $(location %s) -target spirv -profile spirv_1_5 -entry %s -stage %s -o $@" % (src, entry, stage),
        tools = ["@slang//:bin/slangc", "@slang//:files"],
    )
