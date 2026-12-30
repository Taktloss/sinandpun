#!/usr/bin/env bash
# Stage AMD FSR 4 for the Linux build (both pinned, about 40 MB):
#   fsr4up-vk (MIT), which runs the upscaler natively
#   AMD's amd_fidelityfx_upscaler_vk.dll from the FidelityFX SDK v2.4.0; its shaders and network are read, it never runs
# Set FSR4_DLL to use a copy of the DLL that you already have.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
dir=$(realpath -m -- "${FSR4_DIR:-third_party/amd/fsr4}")
port=$dir/fsr4up-vk
dll=$dir/dll/amd_fidelityfx_upscaler_vk.dll
port_commit=bef010431d775de1d07e1145d387798ecf84c47b
dll_sha256=4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7
[[ -f $dir/ready ]] && exit 0
mkdir -p "$dir/dll"

if [[ ! -d $port/.git ]]; then
    git clone --quiet https://github.com/auz466/fsr4up-vk.git "$port"
    git -C "$port" -c advice.detachedHead=false checkout --quiet "$port_commit"
fi
[[ $(git -C "$port" rev-parse HEAD) == "$port_commit" ]] || { echo "Expected $port at $port_commit" >&2; exit 1; }

if [[ ! -f $dll ]]; then
    if [[ -n ${FSR4_DLL:-} ]]; then
        cp -- "$FSR4_DLL" "$dll.part"
    else
        curl -fsSL --retry 3 -o "$dll.part" \
            https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll
    fi
    mv -- "$dll.part" "$dll"
fi
echo "$dll_sha256  $dll" | sha256sum --check --quiet || { echo "$dll is not the DLL of FidelityFX SDK v2.4.0" >&2; exit 1; }
touch "$dir/ready"
echo "FSR 4 sources are in $dir"
