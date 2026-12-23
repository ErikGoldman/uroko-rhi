#!/bin/sh
# Runs a program with the GPUs of the Windows host as its only Vulkan devices.
# usage: run PROGRAM ARGUMENTS...
set -eu
if [ -d "$0.runfiles" ]; then runfiles=$(realpath "$0.runfiles"); else runfiles=$RUNFILES_DIR; fi
# The repository's own folder there has another name when an engine depends on it.
here=$(dirname "$(find "$runfiles" -path '*/wsl_gpu/icd.json' -print -quit)")
LD_LIBRARY_PATH=/usr/lib/wsl/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
while read -r library; do
  LD_LIBRARY_PATH=$(dirname "$(realpath "$runfiles/$library")"):$LD_LIBRARY_PATH
done < "$here/libraries.txt"
VK_ICD_FILENAMES=$here/icd.json
export LD_LIBRARY_PATH VK_ICD_FILENAMES
exec "$@"
