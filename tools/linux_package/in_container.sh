#!/usr/bin/env bash
# Part of build.sh, runs in the build container: compiles one release of the game against the container's older glibc.
#   in_container.sh <sources> <build folder> <work folder> <jobs>
set -euo pipefail
src=$1 build=$2 work=$3 jobs=$4
export PATH=/llvm/bin:$work/bin:$PATH
export CPLUS_INCLUDE_PATH=$work/vulkan:$work/codecs/include   # some sources include these by name only
map="-ffile-prefix-map=$src=sinandpun -ffile-prefix-map=$work=package"   # no folder names of this computer in the programs
clang -O2 -c "$ROOT/tools/linux_package/glibc_bridge.c" -o "$build.bridge.o"
fsr3=$ROOT/third_party/amd/fsr3
[[ -f $fsr3/ready ]] || fsr3=
cmake -S "$src/runtime" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=/llvm/bin/clang -DCMAKE_CXX_COMPILER=/llvm/bin/clang++ -DCMAKE_LINKER_TYPE=LLD \
    -DCMAKE_AR=/llvm/bin/llvm-ar -DCMAKE_RANLIB=/llvm/bin/llvm-ranlib \
    -DCMAKE_C_FLAGS="$map" -DCMAKE_CXX_FLAGS="$map" -DCMAKE_ASM_FLAGS="$map" \
    -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc $build.bridge.o" \
    -DCMAKE_SHARED_LINKER_FLAGS="-static-libstdc++ -static-libgcc $build.bridge.o" \
    -DFETCHCONTENT_BASE_DIR="$work/deps" -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DCMAKE_SKIP_RPATH=ON -DAURORA_DAWN_PROVIDER=package -DAURORA_SDL3_PROVIDER=vendor -DBUILD_SHARED_LIBS=OFF \
    -DBZIP2_INCLUDE_DIR="$work/codecs/include" -DBZIP2_LIBRARY_RELEASE="$work/codecs/lib/libbz2.so" \
    -DLIBLZMA_INCLUDE_DIR="$work/codecs/include" -DLIBLZMA_LIBRARY="$work/codecs/lib/liblzma.so" \
    -DOPENSSL_INCLUDE_DIR="$work/codecs/include" -DOPENSSL_CRYPTO_LIBRARY="$work/codecs/lib/libcrypto.so" \
    -DSIN_ZSTD_LIBRARY="$work/codecs/lib/libzstd.so" \
    -DVulkan_INCLUDE_DIR="$work/vulkan" -DVulkan_LIBRARY="$work/vulkan/libvulkan.so" \
    -DSIN_FSR3_DIR="$fsr3" -DMKW_X86_CPU_PROFILE=v3 -DMKW_TRANSLATED_COMPILE_JOBS="$jobs"
# One release is built in full: its linker and dependency lists tell assemble.py what the package has to bring. The other
# needs only what is not made from the disc.
targets=(WiiCompiled)
if [[ $src != "$ROOT" ]]; then
    list=$(python3 "$ROOT/tools/linux_package/assemble.py" --runtime-parts "$build")
    mapfile -t targets <<< "$list"
fi
ninja -C "$build" -j "$jobs" -d keepdepfile sin_disc_extract "${targets[@]}"
