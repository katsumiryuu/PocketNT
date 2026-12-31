#!/usr/bin/env bash
# Native Linux integration test. Uses a Vulkan ICD (e.g. lavapipe), no Android device.
set -euo pipefail
cd "$(dirname "$0")/.."
out="$PWD/build/vk-test"
mkdir -p "$out/include"
inc=()
if [[ -n "${ANDROID_NDK_HOME:-}" ]]; then
    ./scripts/vk_test_headers.sh "$ANDROID_NDK_HOME"
    inc=(-I"$out/include")
fi
cxx=( "${CXX:-g++}" -std=c++20 -O1 -g -pthread "${inc[@]}" )
"${cxx[@]}" -D_WIN64 -Itests/vulkan/shim -c tests/vulkan/transport.cpp -o "$out/transport.o"
objects=("$out/transport.o")
for unit in tests/vulkan/daemon.cpp driver/vulkan/{daemon_loop,server_dispatch,icd_client,triangle}.cpp; do
    obj="$out/$(basename "$unit" .cpp).o"
    "${cxx[@]}" -c "$unit" -o "$obj"
    objects+=("$obj")
done
for test in vk_objects vk_modern vk_rendering vk_resources; do
    flags=()
    if [[ "$test" == vk_objects ]]; then flags=(-Itests/vulkan/shim); fi
    "${cxx[@]}" "${flags[@]}" "${objects[@]}" "tests/guest/src/$test.cpp" -l:libvulkan.so.1 -o "$out/$test"
    runs=1
    if [[ "$test" == vk_objects || "$test" == vk_modern ]]; then runs=${VK_STRESS_RUNS:-1}; fi
    for ((i=0; i<runs; ++i)); do
        timeout 45 "$out/$test" >"$out/$test.log" 2>&1 || { cat "$out/$test.log"; exit 1; }
        echo '[exit 0]' >>"$out/$test.log"
        diff -u "tests/guest/$test.expected" "$out/$test.log"
    done
    cat "$out/$test.log"
done
