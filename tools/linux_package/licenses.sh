#!/usr/bin/env bash
# Collects the license texts of everything in the package. Runs in the build container: licenses.sh <work> <package>
set -euo pipefail
out=$2/licenses deps=$1/us/deps
mkdir -p "$out"
take() { cp -L -- "$1" "$out/$2.txt"; }
take LICENSE sinandpun
take aurora-main/LICENSE aurora
take runtime/third_party/libco/LICENSE libco
take runtime/third_party/toml11/LICENSE toml11
for part in abseil-cpp fmt png xxhash zstd tracy sin_achievements; do take "$deps/$part-src/LICENSE" "$part"; done
take "$deps/freetype-src/LICENSE.TXT" freetype
take "$deps/freetype-src/docs/FTL.TXT" freetype-FTL
take "$deps/imgui-src/LICENSE.txt" imgui
take "$deps/sdl-src/LICENSE.txt" SDL3
take "$deps/sdl-src/src/hidapi/LICENSE.txt" SDL-hidapi
take third_party/GamepadMotionHelpers/LICENSE GamepadMotionHelpers
take third_party/amd/fsr3/FidelityFX-SDK/LICENSE.txt fsr3
take third_party/amd/fsr4/fsr4up-vk/LICENSE fsr4up-vk
for file in "$1"/licenses/*.txt tools/linux_package/licenses/*.txt; do take "$file" "$(basename "$file" .txt)"; done
for part in libc6-dev:glibc libstdc++-12-dev:libstdcpp-libgcc linux-libc-dev:linux-headers libssl3:openssl liblzma5:xz libbz2-1.0:bzip2 zlib1g:zlib libexpat1:expat; do
    [[ -f /usr/share/doc/${part%%:*}/copyright ]] || { echo "No license text of ${part%%:*}" >&2; exit 1; }
    take "/usr/share/doc/${part%%:*}/copyright" "${part##*:}"
done
for name in GPL-2 GPL-3 LGPL-2 LGPL-2.1 LGPL-3 Apache-2.0; do take "/usr/share/common-licenses/$name" "$name"; done
echo "$(ls "$out" | wc -l) license files"
