#!/usr/bin/env bash
# Stage the sources of AMD FSR 3.1 for the Linux build (both MIT, pinned):
#   AMD FidelityFX SDK v1.1.4, the last release with a Vulkan backend (about 170 MB on disk)
#   xplane-fsr3, which makes its upscaler build on Linux
# Without them the game builds as before and uses FSR 1.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
dir=$(realpath -m -- "${FSR3_DIR:-third_party/amd/fsr3}")
sdk=$dir/FidelityFX-SDK
port=$dir/xplane-fsr3
sdk_commit=c6efa6bf7f2027b3ec94f28578bb5965eabb9e55
port_commit=fa51577c9bc2c3477e64dfdd358796aebb9ca45b
[[ -f $dir/ready ]] && exit 0
mkdir -p "$dir"

at() { [[ $(git -C "$1" rev-parse HEAD) == "$2" ]] || { echo "Expected $1 at $2" >&2; exit 1; }; }
if [[ ! -d $port/.git ]]; then
    git clone --quiet https://github.com/JonathanOrr/xplane-fsr3.git "$port"
    git -C "$port" -c advice.detachedHead=false checkout --quiet "$port_commit"
fi
at "$port" "$port_commit"
if [[ ! -d $sdk/.git ]]; then
    git -c advice.detachedHead=false clone --quiet --depth 1 --branch v1.1.4 --filter=blob:none --sparse \
        https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK.git "$sdk"
fi
at "$sdk" "$sdk_commit"
git -C "$sdk" sparse-checkout set sdk/include sdk/src sdk/tools/ffx_shader_compiler docs
for patch in fidelityfx-sdk-v1.1.4-linux fsr-3.1.5-backport; do
    file=$port/fsr3-linux/patches/$patch.patch
    git -C "$sdk" apply --reverse --check "$file" 2>/dev/null || git -C "$sdk" apply "$file"
done
ln -sfn xplane-fsr3/fsr3-linux "$dir/fsr3-linux"
touch "$dir/ready"
echo "FSR 3.1 sources are in $dir"
