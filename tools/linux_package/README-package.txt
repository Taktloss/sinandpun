Sin & Punishment for Linux and Steam Deck
=========================================

You need your own Wii disc of the game as a file or extracted folder:
  Sin & Punishment: Star Successor (USA, R2VE01) or Sin and Punishment: Successor of the Skies (Europe, R2VP01)
  ISO, WBFS, RVZ, WIA, NKit, CISO, GCZ, WDF, CHD, or a folder with "sys" and "files"
This package holds nothing of the game. It brings everything needed to make it, compiler included. Nothing is downloaded.

Start
  1. Make SinAndPunishment-x86_64.AppImage executable (right click, Properties, Permissions) and open it.
     Steam Deck: do this in desktop mode, then in Steam "Add a Non-Steam Game".
  2. Choose the disc file, or drop it onto the window. Keyboard, mouse and gamepad work.
  3. The first start makes the game from your disc: 5 to 30 minutes and up to 6 GB of space while it runs.
     If you stop it, it continues next time. After that the game starts at once, and the disc file is no longer needed.
  Both releases can be installed side by side, each with its own saves.
  An encrypted disc needs the key of your Wii beside the disc file (for example keys.bin), or convert the disc to RVZ with Dolphin.

AMD FSR 3.1 and FSR 4
  FSR 3.1 is included: in the game Options > Enhancements > Upscaler > "AMD FSR 3.1 / 4 (temporal)".
  FSR 4 looks better, above all in motion, but AMD's file for it must come from you:
  1. File:   amd_fidelityfx_upscaler_vk.dll from the FidelityFX SDK v2.4.0 (36 MB)
     From:   https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK , tag v2.4.0, folder Kits/FidelityFX/signedbin
     Direct: https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll
     SHA-256 4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7
     Only this version works. The DLLs of games, of the driver, of OptiScaler and the "dx12" ones do not.
  2. Open the start window, choose "Add AMD FSR 4" and pick the file. Dropping it onto the window works too, and so does putting it into
     ~/.local/share/SinAndPunishmentRecomp . It takes a few seconds and counts for both releases.
  3. In the game choose the same upscaler as above. "FSR version" shows and changes the version.
  FSR 4 is tested on an RX 9070 XT. Where the graphics card cannot run it, FSR 3.1 is used.
  The DLL never runs; only its shaders and its network are read.

Needs
  A 64-bit processor with AVX2 (Intel from 2013, AMD from 2015), Vulkan 1.2, 8 GB of memory, glibc 2.35 or newer
  (Ubuntu 22.04, Fedora 36, SteamOS 3.5).

Where is what
  ~/.local/share/SinAndPunishmentRecomp   another place: SIN_HOME=/path ./SinAndPunishment-x86_64.AppImage
    R2VE01, R2VP01   one folder for each release: "user" holds settings, saves and the imported disc, "game" the program
    setup.log        in case something goes wrong
  To remove everything, delete that folder. Keep "user" if you want to keep your saves.
  Options: --play starts the game without the window, --folder prints the folder.

The finished game contains parts of your disc. Do not pass it on.
Source code: https://github.com/Taktloss/sinandpun (GPL-3.0), based on https://github.com/meathax/sinandpun
Licenses: ./SinAndPunishment-x86_64.AppImage --appimage-extract , then squashfs-root/licenses
Not a product of Nintendo or Treasure.
