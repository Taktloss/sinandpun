#!/usr/bin/env python3
"""Puts the package folder together; build.sh runs it in the build container.

  assemble.py --runtime-parts <build folder>      names what ninja has to build that is not made from the disc
  assemble.py <work folder> <translator folder> <start window> <target folder>

The package gets only what the compiler and the linker really read (from their dependency lists), and nothing that was made
from the disc. setup.py makes the rest on the player's computer, following the plan.json written here.
"""
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
RELEASES = {"us": "R2VE01", "eu": "R2VP01"}
# Object folders and libraries that hold translated game code or data
GAME = ("mkw_base_shared", "mkw_base_registration", "mkw_stage_modules", "mkw_game_data")
GCC = "usr/lib/gcc/x86_64-linux-gnu/13"


def ninja(build, *arguments):
    return subprocess.run(["ninja", "-C", str(build), "-t", *arguments], check=True, capture_output=True, text=True).stdout


def commands(build):
    return json.loads(ninja(build, "compdb"))


def link_words(build):
    """The words of the command that links the game, without the shell around it."""
    for command in commands(build):
        if command["output"].split()[0] == "sinandpun" and "clang++" in command["command"]:
            line = next(part for part in command["command"].split("&&") if "clang++" in part)
            words = shlex.split(line)
            break
    else:
        raise SystemExit("The link command is missing.")
    result = []
    for word in words[1:]:
        # Long lists come in a response file, which ninja deletes afterwards.
        if word.startswith("@"):
            raise SystemExit(f"Unexpected response file: {word}")
        result.append(word)
    return result


def is_input(word):
    return not word.startswith("-") and word.endswith((".o", ".a", ".so"))


def is_game(word):
    return any(name in word for name in GAME)


def runtime_parts(build):
    made = {output for command in commands(build) for output in command["output"].split()}
    parts = [word for word in link_words(build) if is_input(word) and not is_game(word) and word in made]
    return list(dict.fromkeys([*parts, "libsin_fsr3.so"]))


def copy(source, target):
    target = Path(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target, follow_symlinks=True)
    target.chmod(0o755 if os.access(source, os.X_OK) else 0o644)


def headers(build):
    """Every file the compiler read for the parts made from the disc."""
    needed, wanted = set(), False
    for line in ninja(build, "deps").splitlines():
        if line and line[0] != " ":
            wanted = is_game(line.split(":")[0])
        elif wanted and line.strip():
            needed.add(os.path.normpath(os.path.join(build, line.strip())))
    return needed


def tools(build, target):
    """Compiler, headers and system libraries. Returns the options every call needs."""
    system = target / "system"
    for name in sorted(headers(build)):
        if name.startswith("/llvm/"):
            copy(name, target / name[1:])
        elif name.startswith("/usr/"):
            copy(name, system / name[1:])
        elif not name.startswith((f"{ROOT}/runtime/", f"{ROOT}/generated/", str(build))):
            raise SystemExit(f"Unexpected file read by the game parts: {name}")
    # Keep the paths, the linker scripts name them. /lib is a link to /usr/lib in the container; bring both names.
    read = Path(build, "CMakeFiles/WiiCompiled.dir/link.d").read_text().replace("\\\n", " ").split()
    for name in sorted({item.rstrip(":") for item in read if item.startswith(("/usr/", "/lib"))}):
        copy(os.path.realpath(name), system / name[1:])
    copy(f"/{GCC}/crtbegin.o", system / GCC / "crtbegin.o")  # Clang recognises the folder by it
    for name in ("clang-23", "lld"):
        copy(f"/llvm/bin/{name}", target / "llvm/bin" / name)
    for link, name in (("clang", "clang-23"), ("clang++", "clang-23"), ("ld.lld", "lld")):
        (target / "llvm/bin" / link).symlink_to(name)
    for name in ("libLLVM.so.23.1", "libclang-cpp.so.23.1"):
        copy(f"/llvm/lib/{name}", target / "llvm/lib" / name)
    copy("/llvm/LICENSE.TXT", target / "licenses/llvm.txt")
    return ["--target=x86_64-unknown-linux-gnu", "--sysroot={S}", "--gcc-install-dir={S}/" + GCC]


def fsr4(work, target):
    """Sources to make libsin_fsr4.so from the player's own copy of AMD's DLL. Nothing of the DLL is in the package."""
    sources = ROOT / "third_party/amd/fsr4/fsr4up-vk"
    module = ROOT / "aurora-main/extern/fsr_vulkan"
    if not sources.is_dir():
        raise SystemExit("Run tools/fetch_fsr4_linux.sh first.")
    out = target / "fsr4"
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md", "data/model.json", "src/assets.S", "src/fsr4up.cpp"):
        copy(sources / name, out / name)
    for folder in ("tools", "third_party/amd-fidelityfx-api"):
        for path in (sources / folder).rglob("*"):
            if path.suffix in (".py", ".h", ".txt", ".md"):
                copy(path, out / path.relative_to(sources))
    for name in ("fsr4_module.cpp", "upscaler_module.h"):
        copy(module / name, out / "module" / name)
    listed = subprocess.run(["/llvm/bin/clang++", f"--gcc-install-dir=/{GCC}", "-std=gnu++20", "-M", "-MG", f"-I{work}/us/vulkan",
                             f"-I{out}/third_party/amd-fidelityfx-api", str(out / "src/fsr4up.cpp"), str(out / "module/fsr4_module.cpp")],
                            check=True, capture_output=True, text=True).stdout
    for name in sorted({os.path.normpath(word) for word in listed.replace("\\\n", " ").split() if word.startswith("/")}):
        if name.startswith("/usr/"):
            copy(name, target / "system" / name[1:])
        elif name.startswith(f"{work}/us/vulkan/"):
            copy(name, target / "system/usr/include" / os.path.relpath(name, work / "us/vulkan"))
        elif name.startswith("/llvm/"):
            copy(name, target / name[1:])


def soname(path):
    text = subprocess.run(["readelf", "-d", path], check=True, capture_output=True, text=True).stdout
    return re.search(r"SONAME.*\[(.+)\]", text)[1]


def python(target):
    """A small Python: the interpreter and the standard library without tests, windows and installers."""
    skip = {"test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip", "distutils", "lib2to3", "pydoc_data", "__pycache__",
            "unittest", "dist-packages", "config-3.10-x86_64-linux-gnu"}
    copy("/usr/bin/python3.10", target / "python/bin/python3.10")
    base = Path("/usr/lib/python3.10")
    for path in base.rglob("*"):
        if path.is_file() and not skip & set(path.relative_to(base).parts):
            copy(path, target / "python/lib/python3.10" / path.relative_to(base))
    copy("/usr/share/doc/python3.10/copyright", target / "licenses/python.txt")


def main(work, translator, starter, target):
    if target.exists():
        shutil.rmtree(target)
    base = tools(work / "us/build", target)
    fsr4(work, target)
    libraries = {}

    def library(path):
        """Stores a library once, also if both releases use the same."""
        content = Path(path).read_bytes()
        digest = hashlib.sha256(content).hexdigest()
        if digest not in libraries:
            name = f"lib/{len(libraries):03d}_{Path(path).name}"
            copy(path, target / name)
            libraries[digest] = name
        return "{P}/" + libraries[digest]

    plan = {}
    for release, game_id in RELEASES.items():
        build = work / release / "build"
        source = ROOT if release == "us" else ROOT / "build/eu"

        binding, skip = list(base), False
        for word in link_words(build):
            if skip:
                skip = False
            elif word in ("-o", "-Xlinker"):
                skip = True
            elif word.startswith(("-Wl,--dependency-file", "-Wl,-rpath", "-ffile-prefix-map", "-I")):
                continue
            elif is_input(word) and is_game(word):
                group = next(name for name in GAME if name in word)
                if "{G:%s}" % group not in binding:
                    binding.append("{G:%s}" % group)
            elif is_input(word) and word.endswith(".so"):
                path = os.path.normpath(os.path.join(build, word))
                copy(os.path.realpath(path), target / "shared" / soname(path))
                binding.append("{P}/shared/" + soname(path))
            elif is_input(word):
                binding.append(library(os.path.normpath(os.path.join(build, word))))
            else:
                binding.append(word)
        binding.append("-Wl,-rpath,$ORIGIN")

        def flags(marker, ending):
            """The options of one compile command, without the folders of this computer."""
            command = next(c for c in commands(build) if marker in c["output"] and c["output"].endswith(ending))
            kept, words = [], iter(shlex.split(command["command"])[1:])
            for word in words:
                if word == "-mllvm":
                    kept += [word, next(words)]
                elif word.startswith(("-D", "-O", "-f", "-std", "-m", "-w", "-pipe")) and not word.startswith(
                        ("-DAURORA", "-DIMGUI", "-DWEBGPU", "-ffile-prefix-map")):
                    kept.append(word)
            return [*base, *kept, "-Iruntime/include", "-Iruntime/src", "-I."]

        parts = flags("mkw_base_shared.dir", ".cpp.o")
        if parts != flags("mkw_stage_modules.dir", ".cpp.o"):
            raise SystemExit("The stage modules need options of their own.")
        plan[game_id] = {
            "Header": [*parts, "-fpch-instantiate-templates", "-x", "c++-header", "runtime/include/guest_abi/guest_abi_pch.h"],
            "Parts": [*parts, "-include-pch", "parts/header.pch"],
            "Data": flags("mkw_game_data.dir", "data_sections_init.cpp.o"),
            "Blobs": flags("mkw_game_data.dir", ".S.o"),
            "Link": binding,
        }

        # What the translator and its scripts read
        out = target / "sources" / game_id
        listed = subprocess.run(["git", "-c", f"safe.directory={ROOT}", "-C", str(ROOT), "ls-files", "runtime/src", "runtime/include", "runtime/game"],
                                check=True, capture_output=True, text=True).stdout.splitlines()
        project = f"projects/{game_id.lower()}"
        for name in [*listed, *(f"tools/{t}.py" for t in ("rso_link", "module_seeds", "module_shards")),
                     *(f"{project}/{f.name}" for f in (source / project).iterdir())]:
            if Path(name).suffix not in (".png", ".ttf"):
                copy(source / name, out / name)
        copy(build / "sin_disc_extract", target / "import" / game_id)
        copy(source / "recomplauncher.json", target / "beside" / game_id / "recomplauncher.json")
        copy(build / "aurora-build/extern/fsr_vulkan/libsin_fsr3.so", target / "beside" / game_id / "libsin_fsr3.so")

    # Files beside the game that are the same for both
    build = work / "us/build"
    for name in ("dsp_coef.bin", "initial_pipeline_cache.db"):
        copy(build / name, target / "beside/both" / name)
    for name in ("wii_bootstrap", "recomp_achievements_licenses"):
        shutil.copytree(build / name, target / "beside/both" / name)

    python(target)
    # Each release has its own translator; what both have in common is there only once.
    shutil.copytree(translator, target / "translator")
    first, second = (target / "translator" / game_id for game_id in ("R2VE01", "R2VP01"))
    for file in second.rglob("*"):
        twin = first / file.relative_to(second)
        if file.is_file() and twin.is_file() and file.read_bytes() == twin.read_bytes():
            file.unlink()
            os.link(twin, file)
    if (first / "Translator.Core.dll").samefile(second / "Translator.Core.dll"):
        raise SystemExit("Both releases have the same translator, so one of them lacks its inserts.")
    # The translator needs OpenSSL and the C++ library; the versions of old and new distributions differ.
    libs = Path("/usr/lib/x86_64-linux-gnu")
    for name in ("libssl.so.3", "libcrypto.so.3", "libstdc++.so.6", "libgcc_s.so.1", "libexpat.so.1", "libz.so.1"):
        copy(os.path.realpath(libs / name), target / "helpers" / name)
    copy(ROOT / "tools/linux_package/setup.py", target / "setup.py")
    copy(starter, target / "start")

    digest = hashlib.sha256(json.dumps(plan, sort_keys=True).encode())
    for path in sorted(p for p in target.rglob("*") if p.is_file() and not p.is_symlink()):
        # A new start window or guide does not make the player compile again.
        if path.relative_to(target).parts[0] in ("lib", "shared", "sources", "beside", "translator", "llvm", "system"):
            digest.update(str(path.relative_to(target)).encode() + hashlib.sha256(path.read_bytes()).digest())
    (target / "plan.json").write_text(json.dumps({"Version": digest.hexdigest()[:16], **plan}, indent=1) + "\n")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--runtime-parts":
        print(*runtime_parts(Path(sys.argv[2])), sep="\n")
    elif len(sys.argv) == 5:
        main(*(Path(argument).resolve() for argument in sys.argv[1:]))
    else:
        raise SystemExit(__doc__)
