#!/usr/bin/env bash
# Expose Vulkan headers alone, without mixing Android libc with MinGW headers.
set -euo pipefail
cd "$(dirname "$0")/.."
out=build/vk-test/include
mkdir -p "$out"
for headers in "${1:?Set ANDROID_NDK_HOME}"/toolchains/llvm/prebuilt/*/sysroot/usr/include; do
    [[ -f "$headers/vulkan/vulkan_core.h" ]] || continue
    for d in vulkan vk_video; do ln -sfn "$(cd "$headers/$d" && pwd)" "$out/$d"; done
    exit 0
done
echo "NDK Vulkan headers unavailable" >&2
exit 1
