# Linux

Native 64-bit build with Vulkan. No Wine, no emulator. The US disc (`R2VE01`) and the European disc (`R2VP01`) each get
their own build; a build accepts only its own disc.

## Build

You need your own disc image and these packages:

```sh
# Fedora
sudo dnf install clang cmake ninja-build dotnet-sdk-8.0 python3 openssl-devel bzip2-devel xz-devel libzstd-devel zlib-devel glslang
# Debian, Ubuntu
sudo apt install clang cmake ninja-build dotnet-sdk-8.0 python3 libssl-dev libbz2-dev liblzma-dev libzstd-dev zlib1g-dev glslang-tools
```

One script does everything: disc import, translation, stage modules, compile.

```sh
tools/build_linux.sh /path/to/game.rvz         # US, result in build/linux
tools/build_linux.sh --eu /path/to/game.rvz    # Europe, result in build/eu/build/linux
```

- RVZ and WIA images made by Dolphin need no key. Encrypted ISO and WBFS images need your Wii key as second argument.
- `MEMORY` chooses how much of the free memory the build may use: `low` (a quarter, with low priority, to use the
  computer meanwhile), `normal` (half, the default) or `full` (four fifths). The number of parallel jobs follows from it;
  `JOBS=4` sets it by hand. A single job can need more than 1 GB.
- `CPU_PROFILE` selects the processor level (default `v3`, that is AVX2).
- The game data, the translated code and the result stay in directories that git ignores. Do not publish them.

## Run

```sh
build/linux/sinandpun --game=/path/to/game.rvz
```

Without `--game` a setup window asks for the disc image; an encrypted ISO or WBFS also needs the key file there. Settings, saves and logs are stored in
`$XDG_DATA_HOME/SinAndPunishmentRecomp`, or `~/.local/share/SinAndPunishmentRecomp` if XDG_DATA_HOME is empty, absent or relative.
`--data=/absolute/path` selects another folder.

`SIN_PERF_LOG=1` logs frame rate, frame times, CPU use and memory once per second.

## AMD FSR 3.1

Settings > Enhancements > Upscaler > "AMD FSR 3.1 (temporal)", or `upscaler = "fsr3"` in `Config.toml`. It works on any GPU
with Vulkan 1.2, shared memory and sync file support. Otherwise, or without `libsin_fsr3.so` beside the game, FSR 1 runs.

- `tools/fetch_fsr_linux.sh` stages the sources in `third_party/amd/fsr3` (git ignores them): AMD's FidelityFX SDK v1.1.4,
  the last one with a Vulkan backend, and [xplane-fsr3](https://github.com/JonathanOrr/xplane-fsr3), which ports its
  upscaler to Linux and adds the 3.1.5 fixes. Both are MIT licensed. The build script calls it; `FSR3=0` leaves FSR 3.1 out.
- `aurora-main/lib/webgpu/fsr_vulkan.cpp` takes the place of `dlss.cpp` and works the same way: jitter, depth and motion
  vectors come from the renderer, and the upscaler runs on a second Vulkan device on the same GPU. The two devices share the
  images (opaque file descriptors) and wait for each other on the GPU (sync file descriptors).
- `aurora-main/extern/fsr_vulkan` builds the library. The interface is `upscaler_module.h`.
- `AURORA_FSR_TIMING=1` logs the GPU time of the upscaler.

## European release

The sources name addresses of the US release only. `tools/port_region.py` writes a copy with the European addresses to
`build/eu`; the measured table is `projects/r2vp01/addresses.json`. After a source change that uses a new US address the
script stops and names it. `tools/port_region.py build/eu --measure` then extends the table, which needs both discs and
the linked stage modules of both releases.

The game text follows the system language (English, German, French, Spanish or Italian).

## Tests

```sh
bash tools/check_linux.sh    # platform tests, need no game data
```

## Checked

Fedora-based system (Nobara 44), AMD Radeon RX 9070 XT with RADV, December 2026, both releases:

- title, menus, name entry, save file created and loaded again after a restart
- all eight stages load and render; cutscenes, subtitles and gameplay
- mouse and keyboard: moving, aiming, shooting, destroying enemies
- invincibility cheat; enhanced co-op with a second simulated gamepad
- audio samples reach SDL and are not silent
- European release: German and French text
- a person played the European release for 14 minutes with an 8BitDo gamepad: stage 0 completed, 59.75 fps on average, no crash
- menu settings, including the screen style, are still set after a restart
- clean exit on SIGINT and SIGTERM
- FSR 3.1 in both releases: stage 3 in 1080p, also 4K and native anti-aliasing (US), switching in the menu, FSR 1 without the library

## Not checked yet

- a complete playthrough
- sound by ear, other controllers, a real Wii Remote, gyro aiming
- Nvidia and Intel graphics, fullscreen and resizing on a real X11 or Wayland desktop

DLSS needs Direct3D 12, so it does not run in this build. FSR 1 runs instead.

The HD texture packs are not part of this repository. Without them the original textures are shown.
