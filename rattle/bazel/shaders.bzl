"""Compiles shaders for the Vulkan backend."""

# As labels, these stay this repository's when another one uses the macro.
_BINDLESS = Label("//shaders:bindless.slang")
_SLANGC = Label("@slang//:bin/slangc")
_SLANG_FILES = Label("@slang//:files")

def slang_shader(name, src, entry, stage, checked = False):
    """Compiles one entry point of a Slang file to SPIR-V, whose own entry point is `main`.

    The file may `import bindless`, whose indices are checked if `checked` is set."""
    native.genrule(
        name = name,
        srcs = [src, _BINDLESS],
        outs = [name + ".spv"],
        cmd = " ".join([
            "$(execpath %s) $(location %s)" % (_SLANGC, src),
            "-I $$(dirname $(location %s))" % _BINDLESS,
            # The kinds of image share one table, and sampling takes more than the bare profile.
            "-warnings-disable 39001,41012",
            "-target spirv -profile spirv_1_5 -entry %s -stage %s" % (entry, stage),
            "-D RHI_CHECKED" if checked else "",
            "-o $@",
        ]),
        tools = [_SLANGC, _SLANG_FILES],
        visibility = ["//visibility:public"],
    )
