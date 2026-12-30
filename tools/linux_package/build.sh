#!/usr/bin/env bash
# Builds the Linux package: one AppImage for both releases (R2VE01, R2VP01) that brings its own compiler.
# It holds no game data and no translated game code. On the first start it makes the game from the player's own disc
# (setup.py). Result: build/paket/SinAndPunishment-x86_64.AppImage
#
#   tools/linux_package/build.sh [jobs]     default 8; about 1.2 GB of memory per job
#
# Run tools/build_linux.sh for both releases and tools/fetch_fsr4_linux.sh first. Downloads nothing. Needs, besides that:
#   CONTAINER  podman image with Ubuntu 22.04, CMake 3.25+, Ninja, Python and the SDL3 development packages
#   LLVM       llvm-mingw for Linux (github.com/mstorsjo/llvm-mingw, ucrt-ubuntu-22.04-x86_64); it also compiles for Linux
#   GCC13      usr/include/c++/13, usr/include/x86_64-linux-gnu/c++/13 and usr/lib/gcc/x86_64-linux-gnu/13 from the
#              Ubuntu PPA ubuntu-toolchain-r
#   SDL        SDL 3.4 sources
#   RUNTIME    runtime-x86_64 from github.com/AppImage/type2-runtime
#   on this computer: dotnet 8 SDK, glslang, mksquashfs and the headers of bzip2, xz, openssl and vulkan
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
export ROOT=$PWD
jobs=${1:-8} work=$PWD/build/paket here=tools/linux_package
CONTAINER=${CONTAINER:-localhost/rentahero-appimage-build:22.04}
LLVM=${LLVM:-$HOME/.local/opt/llvm-mingw-20261006-ucrt-ubuntu-22.04-x86_64}
GCC13=${GCC13:-$work/gcc13}
SDL=${SDL:-$work/sdl-src}
RUNTIME=${RUNTIME:-$work/runtime-x86_64}
gcc=usr/lib/gcc/x86_64-linux-gnu/13
for file in "$LLVM/bin/clang++" "$GCC13/$gcc/libstdc++.a" "$SDL/CMakeLists.txt" "$RUNTIME" \
    generated/build_shards/shards.cmake build/eu/generated/build_shards/shards.cmake; do
    [[ -e $file ]] || { echo "Missing: $file (see the top of this script)" >&2; exit 1; }
done
echo "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d  $RUNTIME" | sha256sum -c --quiet
renice -n 10 $$ >/dev/null 2>&1 || true
container() {
    podman run --rm --network none --security-opt label=disable -e ROOT -v "$ROOT:$ROOT" -v "$LLVM:/llvm:ro" \
        -v "$GCC13/usr/include/c++/13:/usr/include/c++/13:ro" \
        -v "$GCC13/usr/include/x86_64-linux-gnu/c++/13:/usr/include/x86_64-linux-gnu/c++/13:ro" \
        -v "$GCC13/$gcc:/$gcc:ro" -w "$ROOT" "$CONTAINER" "$@"
}
builds=()
step() { printf '\n== %s\n' "$*"; }

step 'Prepare'
# Only copy what is newer (-u): FSR's shader compiler gives another order each time, and a changed package makes players compile again.
mkdir -p "$work/codecs/include" "$work/codecs/lib" "$work/vulkan" "$work/bin"
cp -ru /usr/include/{bzlib.h,lzma.h,lzma,openssl} "$work/codecs/include/"
cp -u build/_deps/zstd-src/lib/{zstd,zstd_errors,zdict}.h "$work/codecs/include/"
cp -ru /usr/include/{vulkan,vk_video} "$work/vulkan/"
[[ -e $work/vulkan/libvulkan.so ]] || : > "$work/vulkan/libvulkan.so"   # the game opens the driver at run time; only CMake asks for this file
container bash -c "cd /usr/lib/x86_64-linux-gnu && cp -uL libbz2.so.1.0 $work/codecs/lib/libbz2.so && \
    cp -uL liblzma.so.5 $work/codecs/lib/liblzma.so && cp -uL libcrypto.so.3 $work/codecs/lib/libcrypto.so && \
    cp -uL libzstd.so.1 $work/codecs/lib/libzstd.so"
# glslang of this computer with its own libraries; it only turns FSR's shaders into SPIR-V while building
mkdir -p "$work/bin/lib"
glslang=$(readlink -f "$(command -v glslangValidator)")
cp -u "$glslang" "$work/bin/lib/glslang"
ldd "$glslang" | grep -oE '/[^ ]+\.so[^ ]*' | xargs -I{} cp -uL {} "$work/bin/lib/"
printf '#!/bin/sh\nexec "%s/ld-linux-x86-64.so.2" --library-path "%s" "%s/glslang" "$@"\n' "$work/bin/lib"{,,} > "$work/bin/new"
cmp -s "$work/bin/new" "$work/bin/glslangValidator" || cp "$work/bin/new" "$work/bin/glslangValidator"
chmod +x "$work/bin/glslangValidator"
for release in us eu; do
    mkdir -p "$work/$release/deps"
    for source in build/_deps/*-src; do
        [[ -d $work/$release/deps/${source##*/} ]] || cp -r --reflink=auto "$source" "$work/$release/deps/"
    done
    [[ -d $work/$release/deps/sdl-src ]] || cp -r --reflink=auto "$SDL" "$work/$release/deps/sdl-src"
    for shared in codecs vulkan bin; do ln -sfn "../$shared" "$work/$release/$shared"; done
done

for release in us eu; do
    step "Compile the runtime, release $release ($jobs jobs)"
    src=$ROOT; [[ $release == eu ]] && src=$ROOT/build/eu
    container bash $here/in_container.sh "$src" "$work/$release/build" "$work/$release" "$jobs" > "$work/$release.log" 2>&1 ||
        { grep -E ' error|FAILED|Error' "$work/$release.log" | head; echo "Log: $work/$release.log" >&2; exit 1; }
done

step 'Start window'
P="-ffile-prefix-map=$ROOT=sinandpun"
container bash -c "set -e; export PATH=/llvm/bin:\$PATH; mkdir -p $work/start; cd $work/start; I=$work/us/deps/imgui-src S=$work/us/deps/sdl-src/include
    G=--gcc-install-dir=/$gcc
    for f in \$I/imgui{,_draw,_tables,_widgets}.cpp \$I/backends/imgui_impl_sdl{3,renderer3}.cpp $ROOT/runtime/src/ui_font_data.cpp $ROOT/$here/start.cpp; do
        clang++ \$G $P -std=c++20 -O2 -I\$I -I\$I/backends -I\$S -I$ROOT/runtime/include -c \$f -o \$(basename \$f .cpp).o &
    done; wait
    clang -O2 -c $ROOT/$here/glibc_bridge.c -o bridge.o
    clang++ \$G *.o $work/us/deps/sdl-build/libSDL3.a -static-libstdc++ -static-libgcc -fuse-ld=lld -pthread -lm -ldl -lrt -s -o start"

# One per release: the inserts for co-op, cheats and the jingle are in the translator and name addresses of the release.
step 'Translator'
rm -rf "$work/translator"
for release in R2VE01 R2VP01; do
    src=$ROOT; [[ $release == R2VP01 ]] && src=$ROOT/build/eu
    copy=$work/translator-src/$release
    mkdir -p "$copy"
    rsync -a --delete --exclude bin --exclude obj "$src/translator/" "$copy/"
    dotnet publish "$copy/src/Translator.Cli/Translator.Cli.csproj" -c Release -r linux-x64 --self-contained \
        -p:InvariantGlobalization=true -p:DebugType=none -p:IncludeSourceRevisionInInformationalVersion=false "-p:PathMap=$copy=translator" -o "$work/translator/$release" --nologo -v quiet &
    builds+=($!)
done
for build in "${builds[@]}"; do wait "$build"; done
mkdir -p "$work/licenses"
net=$(ls -d ~/.nuget/packages/microsoft.netcore.app.runtime.linux-x64/8.* | sort -V | tail -1)
cp "$net/LICENSE.TXT" "$work/licenses/dotnet.txt"
cp "$net/THIRD-PARTY-NOTICES.TXT" "$work/licenses/dotnet-parts.txt"

step 'Put the package together'
package=$work/linux out=$work/SinAndPunishment-x86_64.AppImage
container python3 -B $here/assemble.py "$work" "$work/translator" "$work/start/start" "$package"
container bash $here/licenses.sh "$work" "$package"
cp $here/README-package.txt "$package/README.txt"
cp $here/icon.svg "$package/sinandpun.svg"
ln -sf sinandpun.svg "$package/.DirIcon"
printf '#!/bin/sh\nexec "$(dirname "$(readlink -f "$0")")/start" "$@"\n' > "$package/AppRun"
chmod +x "$package/AppRun"
printf '%s\n' '[Desktop Entry]' Type=Application 'Name=Sin & Punishment' 'Comment=Made from your own disc' Exec=start Icon=sinandpun \
    'Categories=Game;' Terminal=false > "$package/sinandpun.desktop"

step 'Check that nothing of the game is inside'
python3 -B $here/check_package.py "$package"

step 'AppImage'
rm -f "$work/linux.squashfs"
mksquashfs "$package" "$work/linux.squashfs" -root-owned -noappend -comp zstd -Xcompression-level 19 -b 512K -processors "$jobs" -quiet -no-progress
cat "$RUNTIME" "$work/linux.squashfs" > "$out.new"
rm "$work/linux.squashfs"
chmod +x "$out.new"
mv "$out.new" "$out"
ls -la "$out"
sha256sum "$out"
