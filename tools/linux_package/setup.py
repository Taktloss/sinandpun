#!/usr/bin/env python3
"""Makes the game from the player's own disc: import, translate, compile, link. Needs only the package, nothing of the system.

  LD_LIBRARY_PATH=<package>/helpers python/bin/python3.10 -B -I setup.py (the start window does this)
  setup.py --target FOLDER [--disc FILE] [--jobs N] [--language de|en] [--accompanied] [--check]

  FOLDER/<game id>/user   settings, saves and the imported disc (user/Game)
  FOLDER/<game id>/game   the finished program
  FOLDER/<game id>/work   only while it is being made; an interrupted setup continues from here

  --fsr4 DLL      only this: makes AMD FSR 4 from amd_fidelityfx_upscaler_vk.dll of the FidelityFX SDK v2.4.0
  --check         prints what is there, one line per release: "R2VE01 ready", "rebuild" (after an update)
                  or "unfinished"
  --release ID    without --disc: which release to make again
  --accompanied   stop together with the compilers when standard input ends (for the start window)
  --keep          leave the work folder (for tests)

Messages on standard output: "PERCENT|text", an error as "ERROR|text", the finished release as "DONE|<game id>".
"""
import argparse
import fcntl
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
from concurrent.futures import FIRST_EXCEPTION, ThreadPoolExecutor, wait
from pathlib import Path

PACKAGE = Path(__file__).resolve().parent
RELEASES = {"R2VE01": "USA", "R2VP01": "Europe"}
STAGES = [f"stg0{index}" for index in range(8)]
GIB = 1 << 30
FSR4_DLL = "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7"
language = "en"
running, stopping, guard = set(), False, threading.Lock()
log = None


class Problem(Exception):
    pass


def T(english, german):
    return german if language == "de" else english


def say(percent, text):
    print(f"{percent}|{text}", flush=True)
    note(f"=== {percent} % {text}")


def note(text):
    if log:
        with guard:
            log.write(text + "\n")
            log.flush()


def run(arguments, folder, failure, environment=None):
    """Runs a program at low priority and puts its output into the log."""
    with guard:
        if stopping:
            raise Problem(T("Cancelled.", "Abgebrochen."))
        process = subprocess.Popen([str(a) for a in arguments], cwd=folder, env={**os.environ, **(environment or {})}, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True, preexec_fn=lambda: os.nice(10))
        running.add(process)
    text = process.communicate()[0].decode("utf-8", "replace")
    with guard:
        running.discard(process)
    note("> " + " ".join(str(a) for a in arguments)[:2000] + ("\n" + text if text.strip() else ""))
    if process.returncode:
        if stopping:
            raise Problem(T("Cancelled.", "Abgebrochen."))
        killed = process.returncode in (-9, 137)
        tail = T("Not enough memory. Close other programs and try again.", "Zu wenig Arbeitsspeicher. Bitte andere Programme schließen und noch einmal versuchen.") \
            if killed else " ".join(re.sub(r"^\s*\d+%\s*", "", line.split("\r")[-1]).strip() for line in text.replace("\r\n", "\n").split("\n")[-3:])
        raise Problem(f"{failure} {tail}".strip())
    return text


def stop_with_input():
    def watch():
        global stopping
        while os.read(0, 256):
            pass
        with guard:
            stopping = True
            for process in running:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
        os._exit(5)
    threading.Thread(target=watch, daemon=True).start()


# ---- disc

def extracted(path):
    """The folder with sys and files, or None. Dolphin puts them into DATA."""
    for folder in (path, path / "DATA"):
        if (folder / "sys/main.dol").is_file() and (folder / "files").is_dir():
            return folder
    return None


def identify(path):
    """The game id written in the image, or None if the format hides it."""
    if path.is_dir():
        folder = extracted(path)
        if folder is None:
            raise Problem(T("This folder holds no extracted disc.", "In diesem Ordner liegt keine entpackte Disc."))
        boot = folder / "sys/boot.bin"
        return boot.read_bytes()[:6].decode("ascii", "replace") if boot.is_file() else None
    with open(path, "rb") as file:
        head = file.read(0x8010)
    kind = head[:4]
    at = {b"RVZ\x01": 0x58, b"WIA\x01": 0x58, b"WBFS": 0x200, b"CISO": 0x8000}.get(kind, 0)
    found = head[at:at + 6]
    return found.decode() if re.fullmatch(rb"[A-Z][A-Z0-9]{5}", found) else None


def import_disc(disc, target):
    """Returns the game id."""
    if not disc.exists():
        raise Problem(T("The disc file is gone: ", "Die Disc-Datei ist nicht mehr da: ") + str(disc))
    found = identify(disc)
    if found and found not in RELEASES:
        raise Problem(T(f"This is another game or release ({found}). Needed is Sin & Punishment: Star Successor from the USA (R2VE01) or "
                        "Sin and Punishment: Successor of the Skies from Europe (R2VP01).",
                        f"Das ist ein anderes Spiel oder eine andere Fassung ({found}). Nötig ist Sin & Punishment: Star Successor aus den USA "
                        "(R2VE01) oder Sin and Punishment: Successor of the Skies aus Europa (R2VP01)."))
    failure = None
    for release in ([found] if found else RELEASES):
        user = target / release / "user"
        user.mkdir(parents=True, exist_ok=True)
        if disc.is_dir():
            folder, fresh = extracted(disc), user / "Game.new"
            if (user / "Game").is_dir() and folder.samefile(user / "Game"):
                return release
            shutil.rmtree(fresh, ignore_errors=True)
            for name in ("sys", "files"):
                shutil.copytree(folder / name, fresh / name)
            shutil.rmtree(user / "Game", ignore_errors=True)
            fresh.rename(user / "Game")
            return release
        try:
            run([PACKAGE / "import" / release, disc, user / "Game"], target, "", {"LD_LIBRARY_PATH": f"{PACKAGE}/shared:{PACKAGE}/helpers"})
            return release
        except Problem as error:
            failure = failure or Problem(T("The disc cannot be used: ", "Diese Disc lässt sich nicht verwenden: ") + str(error))
            if user.is_dir() and not any(user.iterdir()):
                shutil.rmtree(target / release)
    raise failure


# ---- making the game

def digest(path):
    value = hashlib.sha256()
    with open(path, "rb") as file:
        while block := file.read(1 << 20):
            value.update(block)
    return value.hexdigest()


def memory():
    for line in open("/proc/meminfo"):
        if line.startswith("MemAvailable:"):
            return int(line.split()[1]) * 1024
    return 4 * GIB


def translate(release, work, disc, jobs):
    project = f"projects/{release.lower()}"
    failure = T("Translating the game failed.", "Das Übersetzen des Spiels ist fehlgeschlagen.")
    # The collector for servers is faster but keeps a heap per core.
    environment = {"LD_LIBRARY_PATH": str(PACKAGE / "helpers"), "DOTNET_gcServer": "1" if memory() > 10 * GIB else "0", "DOTNET_EnableDiagnostics": "0"}
    translator = PACKAGE / "translator" / release / "Translator.Cli"
    for name in ("generated", "build", "projects", "runtime", "tools", "orig", "parts"):
        shutil.rmtree(work / name, ignore_errors=True)
    # The translator writes beside its sources, and the package cannot be written to.
    for file in (PACKAGE / "sources" / release).rglob("*"):
        if file.is_file():
            copy = work / file.relative_to(PACKAGE / "sources" / release)
            copy.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(file, copy)
    (work / "orig").mkdir()
    (work / "orig" / release).symlink_to(disc)

    def step(*arguments, env=environment):
        run([translator, *arguments], work, failure, env)
    step("emit-native-index", "--project", f"{project}/recomp.yml", "--out", "runtime/native-index.json")
    step("translate-recursive", "0x80006310", "--project", f"{project}/recomp.yml", "--threads", jobs,
         "--output-metadata", "generated/base_translation_output.json")
    say(14, T("Translating the game", "Spiel übersetzen"))
    step("generate-data-init", "--project", f"{project}/recomp.yml")
    step("emit-build-shards", "--project", f"{project}/recomp.yml")
    (work / "build/modules").mkdir(parents=True)
    together = max(1, min(4, jobs // 3, int(memory() / (2.5 * GIB))))
    done = 0

    def stage(name):
        nonlocal done
        python = [sys.executable, "-B", "-I"]
        run([*python, "tools/rso_link.py", f"orig/{release}/files/{name}.rso", f"orig/{release}/sys/main.dol", f"orig/{release}/files/gs2.sel",
             "0x97DC0000", f"build/modules/{name}"], work, failure)
        run([*python, "tools/module_seeds.py", name, "--write", "--prune-jt"], work, failure)
        step("translate-recursive", "0x80006310", "--project", f"{project}/{name}.yml", "--threads", max(1, jobs // together),
             "--output-metadata", f"build/generated-{name}/base_translation_output.json", env={**environment, "DOTNET_gcServer": "0"})
        done += 1
        say(16 + done, T(f"Translating the stages ({done} of 8)", f"Level übersetzen ({done} von 8)"))
    parallel(stage, STAGES, together)
    run([sys.executable, "-B", "-I", "tools/module_shards.py"], work, failure)


def parallel(action, items, workers):
    """Runs all, or stops handing out work at the first error and raises it."""
    with ThreadPoolExecutor(workers) as pool:
        tasks = [pool.submit(action, item) for item in items]
        finished, waiting = wait(tasks, return_when=FIRST_EXCEPTION)
        for task in waiting:
            task.cancel()
    for task in finished:
        task.result()


def make(plan, version, release, base, jobs, keep):
    work, game, user = base / "work", base / "game", base / "user"
    disc = user / "Game"
    if "avx2" not in Path("/proc/cpuinfo").read_text():
        raise Problem(T("This processor is too old: the game needs AVX2 (Intel from 2013, AMD from 2015).",
                        "Dieser Prozessor ist zu alt: Das Spiel braucht AVX2 (Intel ab 2013, AMD ab 2015)."))
    work.mkdir(parents=True, exist_ok=True)
    cores = os.cpu_count() or 4
    jobs = jobs or max(1, cores - 1 if cores > 4 else cores)
    (game / "version.txt").unlink(missing_ok=True)

    state = " ".join([version, digest(disc / "sys/main.dol"), *(digest(disc / f"files/{stage}.rso") for stage in STAGES)])
    marker = work / "translated.txt"
    if not (marker.is_file() and marker.read_text() == state):
        marker.unlink(missing_ok=True)
        say(9, T("Translating the game", "Spiel übersetzen"))
        translate(release, work, disc, jobs)
        marker.write_text(state)
    note(f"{memory() / GIB:.1f} GiB of memory free, {cores} cores")

    say(25, T("Compiling the game", "Spiel bauen"))
    fill = {"{P}": str(PACKAGE), "{S}": str(PACKAGE / "system")}

    def options(name):
        result = []
        for word in plan[name]:
            for mark, value in fill.items():
                word = word.replace(mark, value)
            result.append(word)
        return result
    compiler, failure = PACKAGE / "llvm/bin/clang++", T("Compiling failed.", "Das Bauen ist fehlgeschlagen.")
    parts = work / "parts"
    parts.mkdir(exist_ok=True)
    # Made anew each time: it remembers the folder of the package, and an AppImage has another one at every start.
    run([compiler, *options("Header"), "-o", "parts/header.pch"], work, failure)

    generated = work / "generated"
    groups = {
        "mkw_base_shared": sorted((generated / "build_shards/base_common").glob("*.cpp")),
        "mkw_base_registration": [*sorted((generated / "build_shards/base_registration").glob("*.cpp")),
                                  *sorted((generated / "build_shards/base_dispatch").glob("*.cpp"))],
        "mkw_stage_modules": sorted((generated / "module_shards").rglob("*.cpp")),
        "mkw_game_data": [generated / "data_sections_init.cpp", generated / "guest_symbol_table.cpp", generated / "data_sections_init_blobs.S",
                          *sorted((work / "runtime/game").glob("*.cpp"))],
    }
    jobs_of = {group: [(file, parts / f"{group}-{index:03d}.o") for index, file in enumerate(files)] for group, files in groups.items()}
    everything = [(group, *job) for group, files in jobs_of.items() for job in files]
    missing = sorted((job for job in everything if not job[2].is_file()), key=lambda job: -job[1].stat().st_size)
    done = len(everything) - len(missing)
    # About 1.2 GB per compiler; 1.5 GB stay free.
    workers = max(1, min(jobs, int((memory() / 1e9 - 1.5) / 1.2)))
    note(f"{len(everything)} parts, {done} of them finished, {workers} at a time")

    def compile_part(job):
        nonlocal done
        group, source, output = job
        kind = "Blobs" if source.suffix == ".S" else "Data" if group == "mkw_game_data" else "Parts"
        fresh = output.with_suffix(".new")
        run([compiler, *options(kind), *(["-x", "assembler-with-cpp"] if kind == "Blobs" else []), "-c", source.relative_to(work), "-o", fresh.relative_to(work)],
            work, failure)
        with open(fresh, "rb") as file:
            os.fsync(file.fileno())   # a finished name means a whole file, also after a power cut
        fresh.rename(output)
        with guard:
            done += 1
        say(26 + 70 * done // len(everything), T(f"Compiling the game ({done} of {len(everything)})", f"Spiel bauen ({done} von {len(everything)})"))
    parallel(compile_part, missing, workers)

    say(97, T("Putting the game together", "Spiel zusammensetzen"))
    fresh = base / "game.new"
    shutil.rmtree(fresh, ignore_errors=True)
    fresh.mkdir()
    words = []
    for word in options("Link"):
        if word.startswith("{G:"):
            words += [str(output.relative_to(work)) for _, output in jobs_of[word[3:-1]]]
        else:
            words.append(word)
    (parts / "link.rsp").write_text("".join('"' + w.replace("\\", "\\\\").replace('"', '\\"') + '"\n' for w in words))
    run([compiler, "--rsp-quoting=posix", "@parts/link.rsp", "-o", "../game.new/sinandpun"], work, T("Linking failed.", "Das Zusammensetzen ist fehlgeschlagen."))
    for folder in (PACKAGE / "beside/both", PACKAGE / "beside" / release, PACKAGE / "shared"):
        for file in folder.rglob("*"):
            if file.is_file():
                copy = fresh / file.relative_to(folder)
                copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(file, copy)
    add_fsr4(base.parent, fresh)
    shutil.rmtree(game, ignore_errors=True)
    fresh.rename(game)
    if not all((disc / "modules" / f"{stage}.bin").is_file() for stage in STAGES):
        run([game / "sinandpun", "--prepare", f"--data={user}", f"--game={disc}"], base, T("Preparing the disc failed.", "Das Vorbereiten der Disc ist fehlgeschlagen."))
    (game / "version.txt").write_text(version)
    if not keep:
        shutil.rmtree(work)


def make_fsr4(dll, target):
    """AMD's shaders and network come out of the player's DLL; the DLL itself never runs."""
    say(2, T("Checking AMD's DLL", "DLL von AMD prüfen"))
    if not dll.is_file() or digest(dll) != FSR4_DLL:
        raise Problem(T("This is not the DLL needed for FSR 4. Needed is amd_fidelityfx_upscaler_vk.dll from the FidelityFX SDK v2.4.0.",
                        "Das ist nicht die DLL für FSR 4. Nötig ist amd_fidelityfx_upscaler_vk.dll aus dem FidelityFX SDK v2.4.0."))
    failure = T("Making FSR 4 failed.", "Das Bauen von FSR 4 ist fehlgeschlagen.")
    sources, work, system = PACKAGE / "fsr4", target / "fsr4.work", PACKAGE / "system"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir()
    say(10, T("Taking the shaders out of the DLL", "Shader aus der DLL holen"))
    # -I keeps foreign modules out, so the folder with the helpers of this script is named here.
    script = "import runpy, sys; sys.path.insert(0, sys.argv[1]); sys.argv = sys.argv[2:]; runpy.run_path(sys.argv[0], run_name='__main__')"
    run([sys.executable, "-B", "-I", "-c", script, sources / "tools", sources / "tools/setup.py", "--dll", dll, "--out", work], work, failure)
    say(50, T("Compiling FSR 4", "FSR 4 bauen"))
    base = [PACKAGE / "llvm/bin/clang++", "--target=x86_64-unknown-linux-gnu", f"--sysroot={system}",
            f"--gcc-install-dir={system}/usr/lib/gcc/x86_64-linux-gnu/13", "-O3", "-DNDEBUG", "-fPIC"]
    code = ["-std=gnu++20", "-fvisibility=hidden", "-ffp-contract=off", "-isystem", sources / "third_party/amd-fidelityfx-api", "-isystem", work]
    parts = [([*base, *code, "-c", sources / "src/fsr4up.cpp"], "fsr4up.o"), ([*base, *code, "-c", sources / "module/fsr4_module.cpp"], "module.o"),
             ([*base, f"-Wa,-I{work}", "-c", sources / "src/assets.S"], "assets.o")]
    parallel(lambda part: run([*part[0], "-o", part[1]], work, failure), parts, 2)
    say(90, T("Putting FSR 4 together", "FSR 4 zusammensetzen"))
    run([*base, "-shared", "-fuse-ld=lld", "-static-libstdc++", "-static-libgcc", "-Wl,--exclude-libs,ALL", "-Wl,-Bsymbolic", "-Wl,--no-undefined",
         "-Wl,-soname,libsin_fsr4.so", "-o", "libsin_fsr4.so", *(name for _, name in parts), "-ldl"], work, failure)
    keep = target / "fsr4"
    keep.mkdir(exist_ok=True)
    shutil.copyfile(sources / "THIRD_PARTY_NOTICES.md", keep / "THIRD_PARTY_NOTICES.md")
    (work / "libsin_fsr4.so").replace(keep / "libsin_fsr4.so")
    shutil.rmtree(work)
    for release in RELEASES:
        add_fsr4(target, target / release / "game")


def add_fsr4(target, game):
    if (target / "fsr4/libsin_fsr4.so").is_file() and game.is_dir():
        shutil.copyfile(target / "fsr4/libsin_fsr4.so", game / "libsin_fsr4.new")
        (game / "libsin_fsr4.new").replace(game / "libsin_fsr4.so")


def main():
    global language, log
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--target", required=True, type=Path)
    parser.add_argument("--disc", type=Path)
    parser.add_argument("--fsr4", type=Path)
    parser.add_argument("--release", choices=RELEASES)
    parser.add_argument("--jobs", type=int, default=0)
    parser.add_argument("--language", default="en")
    for flag in ("accompanied", "check", "keep"):
        parser.add_argument("--" + flag, action="store_true")
    options = parser.parse_args()
    language, target = options.language, options.target.absolute()
    plans = json.loads((PACKAGE / "plan.json").read_text())
    version = plans["Version"]
    if options.check:
        for release in RELEASES:
            base = target / release
            if (base / "user/Game/sys/main.dol").is_file():
                stamp = base / "game/version.txt"
                ready = stamp.is_file() and stamp.read_text() == version and (base / "game/sinandpun").is_file()
                print(release, "ready" if ready else "rebuild" if (base / "game/sinandpun").is_file() else "unfinished")
        return 0
    if options.accompanied:
        stop_with_input()
    try:
        target.mkdir(parents=True, exist_ok=True)
        lock = open(target / "setup.lock", "w")
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise Problem(T("The setup is already running.", "Die Einrichtung läuft schon.")) from None
        log = open(target / "setup.log", "w", encoding="utf-8")
        if options.fsr4:
            make_fsr4(options.fsr4.absolute(), target)
            say(100, T("Finished", "Fertig"))
            print("DONE|FSR4", flush=True)
            return 0
        needed = 6 if options.disc else 4
        if shutil.disk_usage(target).free < needed * GIB:
            raise Problem(T(f"Not enough space in {target}: {needed} GB are needed.", f"Zu wenig Platz in {target}: Nötig sind {needed} GB."))
        if options.disc:
            say(1, T("Reading and checking the disc", "Disc lesen und prüfen"))
            release = import_disc(options.disc.absolute(), target)
        elif options.release:
            release = options.release
        else:
            raise Problem(T("The disc is missing.", "Es fehlt die Disc."))
        make(plans[release], version, release, target / release, options.jobs, options.keep)
        say(100, T("Finished", "Fertig"))
        print(f"DONE|{release}", flush=True)
        return 0
    except (Problem, OSError) as error:
        text = str(error) if isinstance(error, Problem) else T("A file cannot be read or written. Please check permissions and free space. ",
                                                               "Eine Datei lässt sich nicht lesen oder schreiben. Bitte Rechte und freien Platz prüfen. ") + str(error)
        note(text)
        print("ERROR|" + " ".join(text.split()), flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
