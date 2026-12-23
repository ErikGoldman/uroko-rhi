"""Tests that take a Vulkan driver."""

load("@rules_shell//shell:sh_test.bzl", "sh_test")

# As labels, these stay this repository's when another one uses the macro.
_SCRIPT = Label("//bazel:vulkan_test.sh")
_MANIFEST = Label("@vulkan_validation//:usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json")
_LAYER = Label("@vulkan_validation//:usr/lib/x86_64-linux-gnu/libVkLayer_khronos_validation.so")
_WSL_GPU = Label("//wsl_gpu:run")

def vulkan_test(name, args, data, **kwargs):
    """Runs the first argument with the others, under validation.

    It isn't part of `//...`, since a machine may have no driver. `//:vulkan_tests` has all of these."""
    sh_test(
        name = name,
        srcs = [_SCRIPT],
        args = ["$(rootpath %s)" % _MANIFEST, "$(rootpath %s)" % _LAYER] + args,
        data = data + [_MANIFEST, _LAYER],
        tags = ["local", "manual"],
        **kwargs
    )

def wsl_gpu_test(name, adapter, args, data, **kwargs):
    """The same, on a GPU of the Windows host. `adapter` is its place there."""
    vulkan_test(
        name = name,
        args = ["$(rootpath %s)" % _WSL_GPU] + args,
        data = data + [_WSL_GPU],
        env = {"RHI_ADAPTER": str(adapter)},
        **kwargs
    )
