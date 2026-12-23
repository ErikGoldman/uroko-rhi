#!/bin/sh
# Runs a program under Khronos's validation layer, which the program has to ask for and to fail on.
set -eu
VK_LAYER_PATH=$(realpath "$(dirname "$1")")
LD_LIBRARY_PATH=$(realpath "$(dirname "$2")")${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export VK_LAYER_PATH LD_LIBRARY_PATH RHI_VALIDATION=1
# The layer would otherwise fall silent after ten errors of a kind.
export VK_LAYER_ENABLE_MESSAGE_LIMIT=0 VK_LAYER_DUPLICATE_MESSAGE_LIMIT=0
shift 2
exec "$@"
