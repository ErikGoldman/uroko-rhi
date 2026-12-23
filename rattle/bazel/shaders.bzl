"""Compiles shaders for the Vulkan backend."""

_BINDLESS = "//shaders:bindless.slang"

def slang_shader(name, src, entry, stage, checked = False):
    """Compiles one entry point of a Slang file to SPIR-V, whose own entry point is `main`.

    The file may `import bindless`, whose indices are checked if `checked` is set."""
    native.genrule(
        name = name,
        srcs = [src, _BINDLESS],
        outs = [name + ".spv"],
        cmd = " ".join([
            "$(execpath @slang//:bin/slangc) $(location %s)" % src,
            "-I $$(dirname $(location %s))" % _BINDLESS,
            # The kinds of image share one table.
            "-warnings-disable 39001",
            "-target spirv -profile spirv_1_5 -entry %s -stage %s" % (entry, stage),
            "-D RHI_CHECKED" if checked else "",
            "-o $@",
        ]),
        tools = ["@slang//:bin/slangc", "@slang//:files"],
        visibility = ["//visibility:public"],
    )
