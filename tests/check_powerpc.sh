#!/usr/bin/env bash
# Ubuntu 24.04 packages: g++-powerpc-linux-gnu and qemu-user.
set -euo pipefail
cd "$(dirname "$0")/.."
runtime=third_party/ps2-native-recomp/runtime
scratch=$(mktemp -d)
trap 'rm -f "$scratch/guest_order" "$scratch/dma_vif" "$scratch/rgb24_copy"; rmdir "$scratch"' EXIT

check_fixture() {
    local name=$1
    shift
    powerpc-linux-gnu-g++ -std=c++20 -O1 -static -UNDEBUG -DPS2WII_WII=1 \
        -ffunction-sections -fdata-sections -Wl,--gc-sections \
        -I "$runtime/include" -I "$runtime/src" "$@" -latomic -o "$scratch/$name"
    qemu-ppc "$scratch/$name"
}

check_fixture guest_order tests/fixtures/guest_order.cpp -UPS2WII_WII  # (the byte order follows the compiler, not the build)
echo "Passed big-endian guest memory and register lane checks"
check_fixture dma_vif tests/fixtures/dma_vif.cpp "$runtime/src/vif.cpp"
echo "Passed big-endian DMA tag, VIF UNPACK, split stream, MPG and DIRECT checks"
check_fixture rgb24_copy tests/rgb24_copy.cpp "$runtime/src/gs/raster.cpp"
echo "Passed big-endian sprite, depth, blending and RGB24 memory comparisons"
