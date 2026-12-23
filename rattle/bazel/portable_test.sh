#!/bin/sh
# Fails if a crate that has to work with any graphics API depends on Vulkan or on a window system.
set -eu
if grep -E '//(vk_shim|window_shim|rhi_vulkan|window):|vulkan|glfw' "$1"; then
  echo "the crates above the backends depend on these"
  exit 1
fi
