#!/usr/bin/env bash
# Run inside Ubuntu/Debian WSL2. No automatic kernel replacement or privilege escalation.
set -euo pipefail
cd "$(dirname "$0")/.."
if ! grep -qi microsoft /proc/sys/kernel/osrelease; then
  echo 'This helper targets WSL2; regular Linux can use the same CMake commands.' >&2
fi
if ! command -v cmake >/dev/null || ! command -v g++ >/dev/null || ! pkg-config --exists fuse3; then
  echo 'Install prerequisites: sudo apt update && sudo apt install build-essential cmake pkg-config libfuse3-dev fuse3 python3' >&2
  exit 1
fi
cmake -S . -B build -DROOTS_BUILD_FUSE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
if [[ ! -c /dev/fuse ]]; then
  echo 'No /dev/fuse: socket inference remains usable; FUSE requires kernel support.' >&2
fi
if [[ -e /lib/modules/$(uname -r)/build/Makefile ]]; then
  echo 'Matching kernel headers found; optional: make -C /lib/modules/$(uname -r)/build M=$PWD/kernel modules'
else
  echo 'Matching WSL kernel headers absent; use the socket transport. No custom kernel required.'
fi
