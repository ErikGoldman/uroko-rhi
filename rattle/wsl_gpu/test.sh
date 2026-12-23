#!/bin/sh
# Runs a program on a GPU of the Windows host, under validation.
# usage: test.sh DRIVER ADAPTER MANIFEST LAYER PROGRAM ARGUMENTS...
set -eu
driver=$(realpath "$1")
RHI_ADAPTER=$2
VK_LAYER_PATH=$(realpath "$(dirname "$3")")
LD_LIBRARY_PATH=/usr/lib/wsl/lib:$(realpath "$(dirname "$4")")
shift 4
for library in $LIBRARIES; do
  LD_LIBRARY_PATH=$(dirname "$(realpath "$library")"):$LD_LIBRARY_PATH
done
VK_ICD_FILENAMES=$TEST_TMPDIR/icd.json
printf '{"file_format_version": "1.0.1", "ICD": {"api_version": "1.3.0", "library_path": "%s"}}' "$driver" > "$VK_ICD_FILENAMES"
export RHI_ADAPTER VK_LAYER_PATH LD_LIBRARY_PATH VK_ICD_FILENAMES RHI_VALIDATION=1
export VK_LAYER_ENABLE_MESSAGE_LIMIT=0 VK_LAYER_DUPLICATE_MESSAGE_LIMIT=0
exec "$@"
