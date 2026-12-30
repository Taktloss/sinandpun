#!/usr/bin/env bash
# Full native Linux build: disc import, translation, stage modules, compile.
#
#   tools/build_linux.sh [disc image] [key file]        US release (R2VE01)
#   tools/build_linux.sh --eu [disc image] [key file]   European release (R2VP01)
#
# The disc image is only needed once; afterwards orig/<game id> is reused.
# Result: build/linux/sinandpun plus its data files, for Europe build/eu/build/linux/sinandpun.
#
#   MEMORY=low    a quarter of the memory that is free now and idle priority, to use the computer meanwhile
#   MEMORY=normal half of it (default)
#   MEMORY=full   four fifths of it, the fastest build
#   JOBS=n        parallel compile jobs (default: what fits into that memory)
#   FSR3=0        build without AMD FSR 3.1 (its sources are downloaded once, about 170 MB)
#   FSR4=1        add AMD FSR 4 (downloads AMD's DLL once, 36 MB; its shaders are taken out of it)
#   BUILD_DIR=d   build directory (default: build/linux)
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
root=$PWD
[[ $(uname -s) == Linux ]] || { echo 'This script builds on Linux only.' >&2; exit 1; }

if [[ ${1:-} == --eu ]]; then
    shift
    # Same sources with the addresses of the European release, in a workspace of their own.
    python3 tools/port_region.py build/eu
    mkdir -p build/eu/orig
    ln -sfn "$root/orig/R2VP01" build/eu/orig/R2VP01
    export FSR3_DIR="$root/third_party/amd/fsr3" FSR4_DIR="$root/third_party/amd/fsr4"
    image=${1:+$(realpath -- "$1")}
    key=${2:+$(realpath -- "$2")}
    export GAME_ID=R2VP01
    exec build/eu/tools/build_linux.sh "$image" "$key"
fi

image=${1:-}
key=${2:-}
build=${BUILD_DIR:-build/linux}
id=${GAME_ID:-R2VE01}
game=orig/$id
project=projects/${id,,}
stages=(stg00 stg01 stg02 stg03 stg04 stg05 stg06 stg07)

missing=()
for tool in cmake ninja dotnet python3 "${CC:-clang}" "${CXX:-clang++}"; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
if ((${#missing[@]})); then
    echo "Missing tools: ${missing[*]}" >&2
    echo 'Fedora: sudo dnf install clang cmake ninja-build dotnet-sdk-8.0 python3 openssl-devel bzip2-devel xz-devel libzstd-devel zlib-devel glslang' >&2
    echo 'Debian: sudo apt install clang cmake ninja-build dotnet-sdk-8.0 python3 libssl-dev libbz2-dev liblzma-dev libzstd-dev zlib1g-dev glslang-tools' >&2
    exit 1
fi

# Stay within a share of the memory that is free now. systemd enforces it where available.
if [[ -z ${BUILD_MEMORY_GB:-} ]]; then
    free_gb=$(awk '/MemAvailable/ {print int($2 / 1048576)}' /proc/meminfo)
    case ${MEMORY:-normal} in
        low) BUILD_MEMORY_GB=$((free_gb / 4)) ;;
        normal) BUILD_MEMORY_GB=$((free_gb / 2)) ;;
        full) BUILD_MEMORY_GB=$((free_gb * 4 / 5)) ;;
        *) echo "MEMORY is low, normal or full, not $MEMORY" >&2; exit 1 ;;
    esac
    ((BUILD_MEMORY_GB < 3)) && BUILD_MEMORY_GB=3
    export BUILD_MEMORY_GB
    run=()
    [[ ${MEMORY:-normal} == low ]] && run=(nice -n 19)
    if systemd-run --user --scope -q true 2>/dev/null; then
        run+=(systemd-run --user --scope -q -p "MemoryMax=${BUILD_MEMORY_GB}G" -p MemorySwapMax=512M)
    fi
    ((${#run[@]})) && exec "${run[@]}" tools/build_linux.sh "$@"
fi
if [[ -z ${JOBS:-} ]]; then
    # A translated shard needs up to about 1.2 GB while it compiles.
    JOBS=$((BUILD_MEMORY_GB * 4 / 5))
    ((JOBS > $(nproc))) && JOBS=$(nproc)
    ((JOBS < 1)) && JOBS=1
fi
echo "Building with $JOBS jobs in $BUILD_MEMORY_GB GB of memory (MEMORY=${MEMORY:-normal})"
step() { printf '\n== %s\n' "$*"; }

export FSR3_DIR=${FSR3_DIR:-$root/third_party/amd/fsr3}
fsr3=
if [[ ${FSR3:-1} == 0 ]]; then
    :
elif ! command -v glslangValidator >/dev/null; then
    echo 'Building without FSR 3.1: glslangValidator is missing (Fedora: glslang, Debian: glslang-tools).' >&2
else
    step 'FSR 3.1 sources'
    if tools/fetch_fsr_linux.sh; then fsr3=$FSR3_DIR; else echo 'Building without FSR 3.1.' >&2; fi
fi

export FSR4_DIR=${FSR4_DIR:-$root/third_party/amd/fsr4}
fsr4=
if [[ ${FSR4:-0} == 1 ]]; then
    step 'FSR 4 sources'
    tools/fetch_fsr4_linux.sh
    fsr4=$FSR4_DIR
fi

step 'Configure host tools'
cmake -S runtime -B build/linux-tools -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="${CC:-clang}" -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
    -DMKW_BUILD_PRODUCTS=OFF -DMKW_PLATFORM_TESTS_ONLY=ON >/dev/null
cmake --build build/linux-tools --target sin_disc_extract

if [[ ! -f $game/sys/main.dol ]]; then
    [[ -n $image ]] || { echo "No extracted game in $game. Pass your $id disc image: $0 <image> [key file]" >&2; exit 1; }
    step 'Import disc'
    # The import replaces the folder, so give it the real one and not the link of the European workspace.
    build/linux-tools/sin_disc_extract "$image" "$(realpath -m -- "$game")" ${key:+"$key"}
fi

step 'Build translator'
dotnet build translator/Translator.sln -c Release --nologo -v quiet
# The server collector keeps a heap per core and runs out of memory within a small limit.
((BUILD_MEMORY_GB < 8)) && export DOTNET_gcServer=0
translator() { dotnet translator/src/Translator.Cli/bin/Release/net8.0/Translator.Cli.dll "$@"; }

step 'Translate main.dol'
translator emit-native-index --project $project/recomp.yml --out runtime/native-index.json
translator translate-recursive 0x80006310 --project $project/recomp.yml --threads "$JOBS" \
    --output-metadata generated/base_translation_output.json
translator generate-data-init --project $project/recomp.yml
translator emit-build-shards --project $project/recomp.yml

step 'Translate stage modules'
mkdir -p build/modules
for stage in "${stages[@]}"; do
    python3 tools/rso_link.py "$game/files/$stage.rso" "$game/sys/main.dol" "$game/files/gs2.sel" 0x97DC0000 "build/modules/$stage"
    rm -f "build/modules/$stage.map.orig"
    python3 tools/module_seeds.py "$stage" --write --prune-jt
    translator translate-recursive 0x80006310 --project "$project/$stage.yml" --threads "$JOBS" \
        --output-metadata "build/generated-$stage/base_translation_output.json"
done
python3 tools/module_shards.py

step "Compile ($JOBS jobs)"
cmake -S runtime -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="${CC:-clang}" -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
    -DMKW_X86_CPU_PROFILE="${CPU_PROFILE:-v3}" -DSIN_FSR3_DIR="$fsr3" -DSIN_FSR4_DIR="$fsr4"
cmake --build "$build" --target WiiCompiled --parallel "$JOBS"
echo
echo "Done: $root/$build/sinandpun"
