#!/bin/bash
# Draws the same frames with the RHI and straight on Vulkan, in turns, and prints what each costs the CPU.
# usage: compare ENGINE PLAIN SHADERS... [BOXES [TEXTURES [FRAMES [ROUNDS]]]]
set -euo pipefail
engine=$1 plain=$2 shaders=("${@:3:6}")
scene=("${9:-1024}" "${10:-256}" "${11:-2000}")
rounds=${12:-5}
results=$(mktemp -d)
trap 'rm -r "$results"' EXIT

for ((round = 0; round < rounds; round++)); do
  "$engine" "${shaders[@]}" bench "${scene[@]}" "$results/rhi.ppm"
  "$plain" "${shaders[@]}" "${scene[@]}" "$results/plain.ppm"
  # Otherwise they didn't do the same work.
  cmp "$results/rhi.ppm" "$results/plain.ppm"
done > "$results/times"

echo "${scene[0]} boxes, ${scene[1]} textures: the median of $rounds runs, in microseconds a frame"
printf '%-6s %10s %10s %10s\n' '' render 'go on' whole
median() { grep "^$1 " "$results/times" | cut -d' ' -f"$2" | sort -n | sed -n "$((rounds / 2 + 1))p"; }
for program in rhi plain; do
  printf '%-6s %10s %10s %10s\n' $program "$(median $program 2)" "$(median $program 3)" "$(median $program 4)"
done
