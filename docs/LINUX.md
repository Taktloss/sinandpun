# Linux

Native 64-bit build with Vulkan. No Wine, no emulator. The US disc (`R2VE01`) and the European disc (`R2VP01`) each get
their own build; a build accepts only its own disc.

## Package for players

`SinAndPunishment-x86_64.AppImage` (release page) needs nothing else installed. It holds no game data and no translated game code; it
brings the compiler, the headers and the finished parts of the runtime. On the first start its window asks for the disc, then
translates and compiles the game on the player's computer (5.5 minutes on a Ryzen 7 7800X3D). Both releases can be installed side by
side. The guide is [README-package.txt](../tools/linux_package/README-package.txt); it also explains how to add FSR 4.

`tools/linux_package/build.sh` makes the AppImage; the top of the script lists what it needs. `check_package.py` runs as part of
it and compares every file with both discs and the translated code. `compare_code.py` checks that a setup from the package translates
the same code as the normal build; run it for both releases before publishing.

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

## AMD FSR 3.1 and 4

Settings > Enhancements > Upscaler > "AMD FSR 3.1 / 4 (temporal)", or `upscaler = "fsr3"` in `Config.toml`. It works on any GPU
with Vulkan 1.2, shared memory and sync file support. Otherwise, or without `libsin_fsr3.so` beside the game, FSR 1 runs.

- `tools/fetch_fsr_linux.sh` stages the sources in `third_party/amd/fsr3` (git ignores them): AMD's FidelityFX SDK v1.1.4,
  the last one with a Vulkan backend, and [xplane-fsr3](https://github.com/JonathanOrr/xplane-fsr3), which ports its
  upscaler to Linux and adds the 3.1.5 fixes. Both are MIT licensed. The build script calls it; `FSR3=0` leaves FSR 3.1 out.
- FSR 4 is optional: build with `FSR4=1`. `tools/fetch_fsr4_linux.sh` then stages
  [fsr4up-vk](https://github.com/auz466/fsr4up-vk) (MIT) and AMD's `amd_fidelityfx_upscaler_vk.dll` (36 MB) in
  `third_party/amd/fsr4`. The build takes the shaders and the network out of the DLL; the DLL itself never runs. The result,
  `libsin_fsr4.so`, contains AMD's data and is not in the package. Its player makes it from an own copy of the
  [DLL](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll)
  ("Add AMD FSR 4" in the start window). Pass the library itself on only with `THIRD_PARTY_NOTICES.md` of fsr4up-vk.
- With `libsin_fsr4.so` beside the game, FSR 4 runs where the GPU supports it, otherwise FSR 3.1. "FSR version" in the menu or
  `fsr_version = 3` keeps FSR 3.1.
- `aurora-main/lib/webgpu/fsr_vulkan.cpp` takes the place of `dlss.cpp` and works the same way: jitter, depth and motion
  vectors come from the renderer, and the upscaler runs on a second Vulkan device on the same GPU. The two devices share the
  images (opaque file descriptors) and wait for each other on the GPU (sync file descriptors). Motion is the velocity of the
  game's geometry; estimating it from the images, as the Direct3D 12 path does for FSR, cost a quarter of the speed in 4K.
- `aurora-main/extern/fsr_vulkan` builds the libraries. The interface is `upscaler_module.h`.
- `AURORA_FSR_TIMING=1` logs the GPU time of the upscaler. Measured on an RX 9070 XT, quality mode: FSR 3.1 0.4 ms in 1080p
  and 0.8 to 1.6 ms in 4K, FSR 4 0.8 ms and 2.7 ms.

To use a DLL that you already have, build with `FSR4=1 FSR4_DLL=/path/to/amd_fidelityfx_upscaler_vk.dll`. It must be the one from the
FidelityFX SDK v2.4.0; the scripts compare its checksum.

## Menu looks

Options > System > "Menu theme" switches between Dark (default), Soft glass, Light and Classic, the blue glass of the game.
`menu_theme = "dark"`, `"glass"`, `"light"` or `"classic"` in the `[system]` part of `Config.toml` does the same.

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
- FSR 4 in both releases: stage 3 in 1080p; in the US release also 4K, native anti-aliasing, ultra performance, 4K at 120 fps
  with interpolated frames, switching in the menu, FSR 3.1 when FSR 4 cannot start
- score, health bar and subtitles are drawn after FSR 3.1 and FSR 4 at the output resolution: menus and the first scenes of
  all eight stages, in both releases
- the package: complete setup of both releases without network, the US one in a plain Ubuntu 22.04 container; stopping and
  going on; wrong and damaged discs; adding FSR 4 before and after the game; both games start from it and run at 60 fps
- fixed after 1.0: at window sizes with a fractional scale the picture had a thin line in the sky and a dark or blue edge;
  title checked at 12 sizes (US) and 5 sizes (EU), each with and without FSR, and stages 3 and 5 (US) in a small window
- some cutscenes run at exactly 30 fps: the game itself asks for two retraces per frame there. Forcing 60 plays them at
  double speed

## Not checked yet

- a complete playthrough
- the package on a real Steam Deck or another distribution's desktop; its setup ran in a plain Ubuntu 22.04 container
- sound by ear, other controllers, a real Wii Remote, gyro aiming
- FSR 4 on older AMD cards: its network for them was only forced on the RX 9070 XT (1.7 ms in 1080p)
- Nvidia and Intel graphics, fullscreen and resizing on a real X11 or Wayland desktop

DLSS needs Direct3D 12, so it does not run in this build. FSR 1 runs instead.

The HD texture packs are not part of this repository. Without them the original textures are shown.
