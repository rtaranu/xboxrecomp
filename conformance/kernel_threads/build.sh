#!/usr/bin/env bash
# Build the kernel_threads title with nxdk (README.md). Run on Linux or WSL:
#   NXDK_DIR=~/nxdk conformance/kernel_threads/build.sh [make arguments]
# From Windows:
#   wsl.exe -d Ubuntu-24.04 -- bash /mnt/c/workspace/xboxrecomp/conformance/kernel_threads/build.sh
# Output: bin/default.xbe and kernel-threads.iso beside this script.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
export NXDK_DIR="${NXDK_DIR:-$HOME/nxdk}"
eval "$("$NXDK_DIR/bin/activate" -s)"
cd "$here"
make -j"$(nproc)" "$@"
