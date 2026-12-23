"""Tests that take a Vulkan driver."""

load("@rules_shell//shell:sh_test.bzl", "sh_test")

_MANIFEST = "@vulkan_validation//:usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json"
_LAYER = "@vulkan_validation//:usr/lib/x86_64-linux-gnu/libVkLayer_khronos_validation.so"

def vulkan_test(name, args, data, **kwargs):
    """Runs the first argument with the others, under validation.

    It isn't part of `//...`, since a machine may have no driver. `//:vulkan_tests` has all of these."""
    sh_test(
        name = name,
        srcs = ["//bazel:vulkan_test.sh"],
        args = ["$(rootpath %s)" % _MANIFEST, "$(rootpath %s)" % _LAYER] + args,
        data = data + [_MANIFEST, _LAYER],
        tags = ["local", "manual"],
        **kwargs
    )
