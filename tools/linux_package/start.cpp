// Start window of the Linux package. First start: choose the own disc and let setup.py make the game. Later: play.
// Works with mouse, keyboard and gamepad; looks like the dark options menu of the game.
//
//   start [FILE]     a disc image, an extracted disc, or AMD's DLL for FSR 4; files can also be dropped on the window
//   start --play     start the game at once if there is one, without the window
//   start --folder   print where game, settings and saves are
//
//   SIN_HOME=FOLDER      another place for all of that
//   SIN_LANGUAGE=de|en   language of this window

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "game_ui_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;

namespace {

// Style::Dark of runtime/src/game_ui.cpp
constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255), kText = IM_COL32(195, 204, 212, 255), kDim = IM_COL32(150, 163, 175, 255);
constexpr ImU32 kAccent = IM_COL32(53, 192, 245, 255), kOnAccent = IM_COL32(6, 18, 27, 255), kTrack = IM_COL32(44, 56, 68, 255);
constexpr ImU32 kFocusLeft = IM_COL32(53, 192, 245, 62), kFocusRight = IM_COL32(53, 192, 245, 14), kRule = IM_COL32(255, 255, 255, 16);
constexpr ImU32 kWarn = IM_COL32(255, 176, 92, 255);

bool g_german = false;
const char* T(const char* english, const char* german) { return g_german ? german : english; }

struct Release {
    const char* id;
    const char* title;
    const char* english;
    const char* german;
};
constexpr std::array kReleases{Release{"R2VE01", "Sin & Punishment: Star Successor", "USA", "USA"},
                               Release{"R2VP01", "Sin and Punishment: Successor of the Skies", "Europe", "Europa"}};

fs::path DataFolder() {
    const auto set = [](const char* name) { const char* value = std::getenv(name); return value != nullptr && *value != 0 ? value : nullptr; };
    if (const char* chosen = set("SIN_HOME")) return fs::absolute(chosen);
    const char* data = set("XDG_DATA_HOME");
    if (data != nullptr && *data == '/') return fs::path(data) / "SinAndPunishmentRecomp";
    if (const char* home = set("HOME")) return fs::path(home) / ".local/share/SinAndPunishmentRecomp";
    return fs::current_path() / "SinAndPunishmentRecomp";
}

std::string Ending(const fs::path& path) {
    std::string end = path.extension().string();
    std::transform(end.begin(), end.end(), end.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return end;
}
bool IsDll(const fs::path& path) { return Ending(path) == ".dll"; }
bool IsDisc(const fs::path& path) {
    static constexpr std::array kKnown{".iso", ".wbfs", ".rvz", ".wia", ".gcz", ".ciso", ".chd", ".wdf", ".cue", ".gcm"};
    const std::string end = Ending(path);
    return std::find(kKnown.begin(), kKnown.end(), end) != kKnown.end();
}
bool IsUnpackedDisc(const fs::path& path) {
    std::error_code error;
    for (const fs::path& at : {path, path / "DATA"})
        if (fs::is_regular_file(at / "sys/main.dol", error) && fs::is_directory(at / "files", error)) return true;
    return false;
}

// ---- choosing a file. An own list, because the system's dialog cannot be used with a gamepad

struct Item {
    std::string name;
    fs::path path;
    bool folder;
};

std::vector<Item> Places() {
    std::vector<Item> places;
    const auto add = [&](std::string name, const fs::path& path) {
        std::error_code error;
        if (!path.empty() && fs::is_directory(path, error) && !fs::is_empty(path, error)) places.push_back({std::move(name), path, true});
    };
    const auto known = [](SDL_Folder folder) {
        const char* path = SDL_GetUserFolder(folder);
        return path != nullptr ? (fs::path(path) / ".").lexically_normal().parent_path() : fs::path();
    };
    const fs::path home = known(SDL_FOLDER_HOME), downloads = known(SDL_FOLDER_DOWNLOADS);
    add("Downloads", downloads.empty() ? home / "Downloads" : downloads);
    add(T("Desktop", "Schreibtisch"), known(SDL_FOLDER_DESKTOP));
    add(T("Home folder", "Persönlicher Ordner"), home);
    const char* user = std::getenv("USER");
    for (const char* root : {"/run/media", "/media", "/mnt"}) {   // SD cards and USB drives
        std::error_code error;
        for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
            std::error_code inner;
            if (user == nullptr || it->path().filename() != user) {
                add(T("Drive ", "Laufwerk ") + it->path().filename().string(), it->path());
                continue;
            }
            for (fs::directory_iterator sub(it->path(), inner), last; !inner && sub != last; sub.increment(inner))
                add(T("Drive ", "Laufwerk ") + sub->path().filename().string(), sub->path());
        }
    }
    add(T("Whole computer", "Ganzer Rechner"), "/");
    return places;
}

struct Browser {
    fs::path folder;   // empty: the places
    std::vector<Item> items;
    int marked = 0;
    float scroll = 0;
    std::string note;
    bool dll = false;   // looking for AMD's DLL instead of a disc

    void Open(const fs::path& to, const fs::path& mark = {}) {
        std::vector<Item> found;
        note.clear();
        if (to.empty()) {
            found = Places();
        } else {
            std::error_code error;
            if (!dll && IsUnpackedDisc(to)) found.push_back({to.filename().string(), to, false});
            for (fs::directory_iterator it(to, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
                std::error_code inner;
                const std::string name = it->path().filename().string();
                if (name.empty() || name[0] == '.') continue;
                if (it->is_directory(inner)) found.push_back({name, it->path(), dll || !IsUnpackedDisc(it->path())});
                else if (dll ? IsDll(it->path()) : IsDisc(it->path())) found.push_back({name, it->path(), false});
            }
            if (error) {
                note = T("This folder cannot be opened.", "Dieser Ordner lässt sich nicht öffnen.");
                return;
            }
            std::sort(found.begin(), found.end(), [](const Item& a, const Item& b) {
                return a.folder != b.folder ? !a.folder : SDL_strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
            });
        }
        folder = to;
        items = std::move(found);
        scroll = 0;
        const auto it = std::find_if(items.begin(), items.end(), [&](const Item& item) { return item.path == mark; });
        marked = it != items.end() ? static_cast<int>(it - items.begin()) : 0;
    }

    void Up() {
        for (const Item& place : Places())
            if (place.path == folder) return Open({}, folder);
        const fs::path parent = folder.parent_path();
        Open(parent == folder ? fs::path() : parent, folder);
    }
};

// ---- setup.py in the background

struct Job {
    SDL_Process* process = nullptr;
    SDL_IOStream* output = nullptr;
    std::string line, text, error, done;
    std::vector<std::string> other;
    int percent = 0;

    bool Start(const std::vector<std::string>& arguments, const fs::path& libraries) {
        std::vector<const char*> raw;
        for (const std::string& argument : arguments) raw.push_back(argument.c_str());
        raw.push_back(nullptr);
        *this = {};
        const SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, raw.data());
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP);
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
        // The package's Python needs libraries that a small system may not have.
        SDL_Environment* environment = SDL_CreateEnvironment(true);
        SDL_SetEnvironmentVariable(environment, "LD_LIBRARY_PATH", libraries.c_str(), true);
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, environment);
        process = SDL_CreateProcessWithProperties(props);
        SDL_DestroyEnvironment(environment);
        SDL_DestroyProperties(props);
        if (process == nullptr) error = std::string(T("The setup cannot be started: ", "Die Einrichtung lässt sich nicht starten: ")) + SDL_GetError();
        else output = SDL_GetProcessOutput(process);
        return process != nullptr;
    }

    void Read() {
        char buffer[512];
        size_t count;
        while (output != nullptr && (count = SDL_ReadIO(output, buffer, sizeof(buffer))) > 0)
            for (size_t i = 0; i < count; ++i) {
                if (buffer[i] != '\n') {
                    line += buffer[i];
                    continue;
                }
                const size_t bar = line.find('|');
                const std::string kind = line.substr(0, bar), rest = bar == std::string::npos ? "" : line.substr(bar + 1);
                if (bar == std::string::npos) other.push_back(line);
                else if (kind == "ERROR") error = rest;
                else if (kind == "DONE") done = rest;
                else percent = std::atoi(kind.c_str()), text = rest;
                line.clear();
            }
    }

    bool Finished() {
        int code = 0;
        Read();
        if (!SDL_WaitProcess(process, false, &code)) return false;
        Read();
        SDL_DestroyProcess(process);
        process = nullptr;
        if (code != 0 && error.empty()) error = T("The setup ended unexpectedly.", "Die Einrichtung wurde unerwartet beendet.");
        return true;
    }

    void Stop() {
        if (process == nullptr) return;
        // With --accompanied the setup and its compilers stop when their input ends, also if this window crashes.
        SDL_CloseIO(SDL_GetProcessInput(process));
        for (int i = 0; i < 500 && !SDL_WaitProcess(process, false, nullptr); ++i) SDL_Delay(10);
        SDL_KillProcess(process, true);
        SDL_WaitProcess(process, true, nullptr);
        SDL_DestroyProcess(process);
        process = nullptr;
    }
};

// ---- window

enum class Page { Home, Browse, Work, Error };
enum class Device { Keyboard, Mouse, Pad };

struct Entry {
    std::string title, detail;
    std::function<void()> action;
};

struct App {
    fs::path package, data;
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    std::vector<SDL_Gamepad*> pads;
    std::vector<ImFont*> fonts;
    Page page = Page::Home, before = Page::Home;
    Device device = Device::Keyboard;
    Browser browser;
    Job job;
    std::array<std::string, kReleases.size()> state;   // "", "ready", "rebuild" or "unfinished"
    std::vector<Entry> entries;
    int marked = 0, play = -1;
    Uint64 opened = 0;      // when the window appeared
    Uint64 countdown = 0;   // the only game starts by itself at this time
    Uint64 started = 0;
    bool quit = false, moved = false, clicked = false, pressed = false, asking = false, makingFsr4 = false;
    ImVec2 mouse{-1, -1}, size{1280, 720};
    int stick = 0;
    Uint64 repeat = 0;
    int held = 0;
    float unit = 1;

    std::vector<std::string> Setup(std::vector<std::string> more) const {
        std::vector<std::string> all{(package / "python/bin/python3.10").string(), "-B", "-I", (package / "setup.py").string(), "--target", data.string(),
                                     "--language", g_german ? "de" : "en"};
        all.insert(all.end(), more.begin(), more.end());
        return all;
    }

    bool HasFsr4() const {
        std::error_code error;
        return fs::is_regular_file(data / "fsr4/libsin_fsr4.so", error);
    }

    void Check() {
        state = {};
        Job check;
        if (check.Start(Setup({"--check"}), package / "helpers"))
            while (!check.Finished()) SDL_Delay(5);
        for (const std::string& line : check.other)
            for (size_t i = 0; i < kReleases.size(); ++i)
                if (line.rfind(kReleases[i].id, 0) == 0) state[i] = line.substr(line.find(' ') + 1);
    }

    int Installed() const { return static_cast<int>(std::count_if(state.begin(), state.end(), [](const std::string& s) { return !s.empty(); })); }

    void Home(int mark = 0) {
        page = Page::Home;
        entries.clear();
        for (size_t i = 0; i < kReleases.size(); ++i) {
            if (state[i].empty()) continue;
            const bool ready = state[i] == "ready", unfinished = state[i] == "unfinished";
            const std::string id = kReleases[i].id;
            entries.push_back({std::string(ready ? T("Play", "Spielen") : unfinished ? T("Continue the setup", "Einrichtung fortsetzen") : T("Update", "Aktualisieren")) + " – " + (g_german ? kReleases[i].german : kReleases[i].english),
                               ready ? kReleases[i].title : unfinished ? T("The setup was stopped and goes on from there. The disc is already read.",
                                                                                   "Die Einrichtung wurde abgebrochen und geht an der Stelle weiter. Die Disc ist schon eingelesen.") : T("The package is newer than the game. Making it again takes a few minutes; saves and settings stay.",
                                                              "Das Paket ist neuer als das Spiel. Das neue Bauen dauert ein paar Minuten, Spielstände und Einstellungen bleiben."),
                               [this, i, ready, id] { if (ready) play = static_cast<int>(i), quit = true; else Begin({"--release", id}); }});
        }
        if (Installed() < static_cast<int>(kReleases.size()))
            entries.push_back({Installed() == 0 ? T("Choose the disc", "Disc auswählen") : T("Add the other release", "Andere Fassung hinzufügen"),
                               Installed() == 0 ? T("Your own copy of Sin & Punishment for Wii, USA or Europe: ISO, WBFS, RVZ and others, or an extracted disc.",
                                                    "Deine eigene Disc von Sin & Punishment für Wii, USA oder Europa: ISO, WBFS, RVZ und andere oder eine entpackte Disc.")
                                                : T("A disc from the other region. Both stay installed, each with its own saves.",
                                                    "Eine Disc aus der anderen Region. Beide bleiben nebeneinander, jede mit eigenen Spielständen."),
                               [this] { Browse(false); }});
        if (Installed() > 0 && !HasFsr4())
            entries.push_back({T("Add AMD FSR 4", "AMD FSR 4 hinzufügen"),
                               T("Needs amd_fidelityfx_upscaler_vk.dll from AMD's FidelityFX SDK v2.4.0. The guide says where to get it.",
                                 "Braucht amd_fidelityfx_upscaler_vk.dll aus AMDs FidelityFX SDK v2.4.0. Wo es sie gibt, steht in der Anleitung."),
                               [this] { Browse(true); }});
        entries.push_back({T("Quit", "Beenden"), "", [this] { quit = true; }});
        marked = std::min(mark, static_cast<int>(entries.size()) - 1);
    }

    void Browse(bool dll) {
        if (page != Page::Browse) before = page;
        page = Page::Browse;
        browser.dll = dll;
        browser.Open({});
    }

    void Begin(std::vector<std::string> what) {
        what.insert(what.end(), {"--accompanied"});
        started = SDL_GetTicks();
        asking = false;
        makingFsr4 = what.front() == "--fsr4";
        page = job.Start(Setup(what), package / "helpers") ? Page::Work : Page::Error;
    }

    void Take(const fs::path& file) {
        // FSR 4 may come first: the setup puts it beside every game it makes later.
        Begin({IsDll(file) ? "--fsr4" : "--disc", file.string()});
    }

    // ---- input

    int Count() const { return page == Page::Home ? static_cast<int>(entries.size()) : page == Page::Browse ? static_cast<int>(browser.items.size()) : 0; }

    void Move(int by) {
        int& at = page == Page::Browse ? browser.marked : marked;
        if (const int count = Count(); count > 0) at = page == Page::Browse && std::abs(by) > 1 ? std::clamp(at + by, 0, count - 1) : (at + by + count) % count;
    }

    void Accept() {
        if (page == Page::Home) {
            const auto action = entries[static_cast<size_t>(marked)].action;
            action();
        } else if (page == Page::Browse && browser.marked < Count()) {
            const Item item = browser.items[static_cast<size_t>(browser.marked)];
            if (item.folder) browser.Open(item.path);
            else Take(item.path);
        } else if (page == Page::Work && asking) {
            job.Stop();
            Check();
            Home();
        } else if (page == Page::Error) {
            Home();
        }
    }

    void Back() {
        if (page == Page::Home) quit = true;
        else if (page == Page::Browse) {
            if (browser.folder.empty()) Home(marked);
            else browser.Up();
        } else if (page == Page::Work) asking = !asking;
        else Home();
    }

    void Hold(int direction, bool down) {
        if (down && held != direction) held = direction, repeat = SDL_GetTicks() + 380, Move(direction);
        else if (!down && held == direction) held = 0;
    }

    void Handle(const SDL_Event& event) {
        const auto touched = [this](Device now) { device = now; const bool counting = countdown != 0; countdown = 0; return counting; };
        switch (event.type) {
        case SDL_EVENT_QUIT: quit = true; break;
        case SDL_EVENT_GAMEPAD_ADDED: if (SDL_Gamepad* pad = SDL_OpenGamepad(event.gdevice.which)) pads.push_back(pad); break;
        case SDL_EVENT_GAMEPAD_REMOVED: std::erase_if(pads, [&](SDL_Gamepad* pad) { return SDL_GetGamepadID(pad) == event.gdevice.which && (SDL_CloseGamepad(pad), true); }); held = 0; break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const bool down = event.key.down;
            if (event.key.repeat) break;
            if (down && touched(Device::Keyboard) && event.key.key != SDLK_RETURN && event.key.key != SDLK_ESCAPE) break;
            switch (event.key.key) {
            case SDLK_UP: case SDLK_W: Hold(-1, down); break;
            case SDLK_DOWN: case SDLK_S: Hold(1, down); break;
            case SDLK_PAGEUP: if (down) Move(-8); break;
            case SDLK_PAGEDOWN: if (down) Move(8); break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (down) Accept(); break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE: if (down) Back(); break;
            case SDLK_F11: if (down) SDL_SetWindowFullscreen(window, (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) == 0); break;
            default: break;
            }
            break;
        }
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            const bool down = event.gbutton.down;
            if (down && touched(Device::Pad) && event.gbutton.button != SDL_GAMEPAD_BUTTON_SOUTH && event.gbutton.button != SDL_GAMEPAD_BUTTON_EAST) break;
            switch (event.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: Hold(-1, down); break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: Hold(1, down); break;
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: if (down) Move(-8); break;
            case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: if (down) Move(8); break;
            case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_START: if (down) Accept(); break;
            case SDL_GAMEPAD_BUTTON_EAST: if (down) Back(); break;
            default: break;
            }
            break;
        }
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
                const int now = event.gaxis.value > 18000 ? 1 : event.gaxis.value < -18000 ? -1 : std::abs(event.gaxis.value) < 12000 ? 0 : stick;
                if (now != stick) {
                    if (stick != 0) Hold(stick, false);
                    stick = now;
                    if (now != 0 && !touched(Device::Pad)) Hold(now, true);
                }
            }
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            const float density = SDL_GetWindowPixelDensity(window);
            const ImVec2 at(event.motion.x * density, event.motion.y * density);
            // A resting mouse must not take the mark back; windows also report positions when they open (gamescope two of them).
            if (SDL_GetTicks() < opened + 1000) { mouse = at; break; }
            if (mouse.x >= 0 && (std::abs(at.x - mouse.x) > 2 || std::abs(at.y - mouse.y) > 2)) touched(Device::Mouse), moved = true;
            if (mouse.x < 0 || moved) mouse = at;
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            touched(Device::Mouse);
            const float density = SDL_GetWindowPixelDensity(window);
            mouse = {event.button.x * density, event.button.y * density};
            if (event.button.button == SDL_BUTTON_LEFT) clicked = moved = true;
            if (event.button.button == SDL_BUTTON_RIGHT || event.button.button == SDL_BUTTON_X1) Back();
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: touched(Device::Mouse); if (page == Page::Browse) browser.scroll -= event.wheel.y * 120 * unit; break;
        case SDL_EVENT_DROP_FILE:
            countdown = 0;
            if ((page == Page::Home || page == Page::Browse) && event.drop.data != nullptr) Take(event.drop.data);
            break;
        default: break;
        }
    }

    // ---- drawing. Lengths in 1/1080 of the height

    ImFont* Font(float height) const {
        ImFont* best = fonts.back();
        for (ImFont* font : fonts) if (font->FontSize >= height) { best = font; break; }
        return best;
    }
    ImVec2 Measure(const std::string& text, float height, float wrap = 0) const { return Font(height * unit)->CalcTextSizeA(height * unit, FLT_MAX, wrap * unit, text.c_str()); }
    void Write(float x, float y, float height, ImU32 color, const std::string& text, float wrap = 0) const {
        ImGui::GetBackgroundDrawList()->AddText(Font(height * unit), height * unit, ImVec2(std::round(origin.x + x * unit), std::round(origin.y + y * unit)), color, text.c_str(), nullptr, wrap * unit);
    }
    ImVec2 At(float x, float y) const { return {origin.x + x * unit, origin.y + y * unit}; }
    bool Over(float x, float y, float w, float h) const {
        const ImVec2 a = At(x, y), b = At(x + w, y + h);
        return mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y;
    }

    std::string Shorten(std::string text, float height, float width) const {
        if (Measure(text, height).x <= width * unit) return text;
        while (!text.empty() && Measure(text + "…", height).x > width * unit) {
            do text.pop_back(); while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0xC0);
            while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
        }
        return text + "…";
    }

    void Row(float x, float y, float w, float h, bool on) const {
        ImDrawList* list = ImGui::GetBackgroundDrawList();
        if (on) {
            list->AddRectFilledMultiColor(At(x, y), At(x + w, y + h), kFocusLeft, kFocusRight, kFocusRight, kFocusLeft);
            list->AddRectFilled(At(x, y), At(x + 5, y + h), kAccent);
        } else {
            list->AddRectFilled(At(x + 24, y + h - 1), At(x + w, y + h), kRule);
        }
    }

    void Hints(std::vector<std::pair<const char*, const char*>> hints) const {   // right to left; first: "A|Enter" style keys
        ImDrawList* list = ImGui::GetBackgroundDrawList();
        float x = 1920 - 120;
        for (auto it = hints.rbegin(); it != hints.rend(); ++it) {
            const std::string keys = it->first, text = it->second;
            const std::string key = device == Device::Pad ? keys.substr(0, keys.find('|')) : keys.substr(keys.find('|') + 1);
            x -= Measure(text, 30).x / unit;
            Write(x, 992, 30, kText, text);
            const float width = std::max(46.0f, Measure(key, 26).x / unit + 28);
            x -= width + 14;
            list->AddRectFilled(At(x, 985), At(x + width, 985 + 46), kTrack, (device == Device::Pad ? 23 : 8) * unit);
            Write(x + (width - Measure(key, 26).x / unit) / 2, 995, 26, kWhite, key);
            x -= 44;
        }
    }

    ImVec2 origin{0, 0};

    void Draw() {
        ImDrawList* list = ImGui::GetBackgroundDrawList();
        list->AddRectFilledMultiColor({0, 0}, size, IM_COL32(16, 32, 46, 255), IM_COL32(8, 14, 20, 255), IM_COL32(4, 7, 11, 255), IM_COL32(8, 14, 20, 255));
        unit = std::min(size.y / 1080, size.x / 1920);
        origin = {(size.x - 1920 * unit) / 2, (size.y - 1080 * unit) / 2};
        const float x = 120, w = 1680;
        Write(x, 84, 64, kWhite, "SIN & PUNISHMENT");
        list->AddRectFilled(At(x, 172), At(x + 96, 176), kAccent);

        if (page == Page::Home) {
            for (int i = 0; i < Count(); ++i) if (moved && Over(x, 262 + 96.0f * i, w, 96)) marked = i;
            for (int i = 0; i < Count(); ++i) {
                Row(x, 262 + 96.0f * i, w, 96, i == marked);
                Write(x + 40, 262 + 96.0f * i + 28, 40, i == marked ? kWhite : kText, entries[static_cast<size_t>(i)].title);
            }
            const Entry& entry = entries[static_cast<size_t>(marked)];
            Write(x + 40, 262 + 96.0f * Count() + 36, 32, kDim, entry.detail, w - 80);
            if (countdown != 0) {
                const int left = static_cast<int>((countdown - std::min(countdown, SDL_GetTicks())) / 1000) + 1;
                Write(x, 992, 30, kAccent, std::string(T("Starts in ", "Startet in ")) + std::to_string(left) + T(". Press any other key for this menu.", ". Andere Taste: hier bleiben."));
            }
            Hints({{"A|Enter", T("Select", "Auswählen")}, {"B|Esc", T("Quit", "Beenden")}});
            if (clicked && Over(x, 262, w, 96.0f * Count())) Accept();
        } else if (page == Page::Browse) {
            const std::string where = browser.folder.empty() ? (browser.dll ? T("Where is amd_fidelityfx_upscaler_vk.dll?", "Wo liegt amd_fidelityfx_upscaler_vk.dll?")
                                                                            : T("Where is the disc file?", "Wo liegt die Disc-Datei?")) : browser.folder.string();
            Write(x, 204, 34, kText, Shorten(where, 34, w));
            const float top = 272, row = 74, height = 9 * row;
            float& scroll = browser.scroll;
            if (!moved) scroll = std::clamp(scroll, row * unit * (static_cast<float>(browser.marked) - 7), row * unit * std::max(0.0f, static_cast<float>(browser.marked) - 1));
            scroll = std::clamp(scroll, 0.0f, std::max(0.0f, (row * static_cast<float>(Count()) - height) * unit));
            const float offset = scroll / unit;
            const bool inside = Over(x, top, w, height);
            list->PushClipRect(At(x, top), At(x + w, top + height));
            for (int i = 0; i < Count(); ++i) if (moved && inside && Over(x, top + row * i - offset, w, row)) browser.marked = i;
            for (int i = 0; i < Count(); ++i) {
                const float y = top + row * static_cast<float>(i) - offset;
                if (y < top - row || y > top + height) continue;
                const Item& item = browser.items[static_cast<size_t>(i)];
                const bool on = i == browser.marked;
                Row(x, y, w, row, on);
                if (item.folder) {   // a folder
                    list->AddRectFilled(At(x + 36, y + 24), At(x + 54, y + 32), kDim, 2 * unit);
                    list->AddRectFilled(At(x + 36, y + 29), At(x + 74, y + 52), kDim, 3 * unit);
                } else {   // a disc
                    list->AddCircleFilled(At(x + 55, y + row / 2), 19 * unit, kAccent);
                    list->AddCircleFilled(At(x + 55, y + row / 2), 6 * unit, kOnAccent);
                }
                Write(x + 98, y + 20, 34, on || !item.folder ? kWhite : kText, Shorten(item.name, 34, w - 140));
            }
            list->PopClipRect();
            if (const float all = row * static_cast<float>(Count()); all > height) {
                const float y = top + height * offset / all;
                list->AddRectFilled(At(x + w + 12, top), At(x + w + 18, top + height), kRule, 3 * unit);
                list->AddRectFilled(At(x + w + 12, y), At(x + w + 18, y + height * height / all), kDim, 3 * unit);
            }
            if (Count() == 0) Write(x + 40, top + 20, 34, kDim, browser.dll ? T("No DLL here.", "Hier liegt keine DLL.") : T("No disc file here.", "Hier liegt keine Disc-Datei."));
            if (!browser.note.empty()) Write(x, 945, 30, kWarn, browser.note);
            const bool folder = browser.marked < Count() && browser.items[static_cast<size_t>(browser.marked)].folder;
            Hints({{"A|Enter", folder ? T("Open", "Öffnen") : T("Take this file", "Diese Datei nehmen")}, {"B|Esc", T("Back", "Zurück")}});
            if (clicked && inside && Over(x, top - offset, w, row * static_cast<float>(Count()))) Accept();
        } else if (page == Page::Work) {
            Write(x, 330, 48, kWhite, job.text.empty() ? T("Starting", "Es geht los") : job.text);
            list->AddRectFilled(At(x, 430), At(x + w, 442), kTrack, 6 * unit);
            if (job.percent > 0) list->AddRectFilled(At(x, 430), At(x + std::max(12.0f, w * static_cast<float>(job.percent) / 100), 442), kAccent, 6 * unit);
            const int seconds = static_cast<int>((SDL_GetTicks() - started) / 1000);
            char time[64];
            std::snprintf(time, sizeof(time), "%d %%   ·   %d:%02d min", job.percent, seconds / 60, seconds % 60);
            Write(x, 466, 32, kText, time);
            if (makingFsr4)
                Write(x, 560, 32, kDim, T("Only the shaders and the network are taken out of AMD's file. This takes a few seconds.",
                                          "Aus AMDs Datei werden nur die Shader und das Netz geholt. Das dauert ein paar Sekunden."), w);
            else
                Write(x, 560, 32, kDim, T("The game is being made from your disc on this computer. This happens once and takes about 5 to 30 minutes, depending on the processor. "
                                          "You can keep using the computer. If you stop, it continues from here next time.",
                                          "Aus deiner Disc entsteht jetzt auf diesem Rechner das Spiel. Das passiert nur einmal und dauert je nach Prozessor etwa 5 bis 30 Minuten. "
                                          "Der Rechner bleibt benutzbar. Brichst du ab, geht es beim nächsten Mal hier weiter."), w);
            if (asking) {
                Write(x, 740, 40, kWarn, T("Really stop?", "Wirklich abbrechen?"));
                Hints({{"A|Enter", T("Stop", "Abbrechen")}, {"B|Esc", T("Continue", "Weitermachen")}});
            } else {
                Hints({{"B|Esc", T("Stop", "Abbrechen")}});
            }
        } else {
            Write(x, 330, 48, kWarn, T("That did not work", "Das hat nicht geklappt"));
            std::string text = job.error;
            if (text.size() > 700) text = "… " + text.substr(text.size() - 700);
            Write(x, 420, 34, kText, text, w);
            Write(x, 900, 28, kDim, Shorten(std::string(T("Log: ", "Protokoll: ")) + (data / "setup.log").string(), 28, w));
            Hints({{"A|Enter", T("Back", "Zurück")}});
        }
        clicked = moved = false;
    }

    void Update() {
        if (held != 0 && SDL_GetTicks() >= repeat) repeat = SDL_GetTicks() + 90, Move(held);
        if (countdown != 0 && SDL_GetTicks() >= countdown) countdown = 0, Accept();
        if (page == Page::Work && job.Finished()) {
            Check();
            if (!job.error.empty()) {
                page = Page::Error;
            } else {
                int mark = 0;
                for (size_t i = 0, row = 0; i < kReleases.size(); ++i) {
                    if (job.done == kReleases[i].id) mark = static_cast<int>(row);
                    row += !state[i].empty();
                }
                Home(mark);
                SDL_FlashWindow(window, SDL_FLASH_UNTIL_FOCUSED);
            }
        }
    }
};

[[noreturn]] void Play(const fs::path& data, const Release& release) {
    const fs::path base = data / release.id, program = base / "game/sinandpun";
    const std::string user = "--data=" + (base / "user").string(), disc = "--game=" + (base / "user/Game").string();
    execl(program.c_str(), program.c_str(), user.c_str(), disc.c_str(), static_cast<char*>(nullptr));
    std::perror(program.c_str());
    std::exit(1);
}

} // namespace

int main(int argc, char** argv) {
    App app;
    app.package = fs::read_symlink("/proc/self/exe").parent_path();
    app.data = DataFolder();
    const std::string argument = argc > 1 ? argv[1] : "";
    if (argument == "--folder") {
        std::puts(app.data.c_str());
        return 0;
    }
    std::string language = std::getenv("SIN_LANGUAGE") != nullptr ? std::getenv("SIN_LANGUAGE") : "";
    int count = 0;
    if (SDL_Locale** locales = SDL_GetPreferredLocales(&count)) {
        if (language.empty() && count > 0) language = locales[0]->language;
        SDL_free(locales);
    }
    g_german = language == "de";
    app.Check();
    if (argument == "--play")
        for (size_t i = 0; i < kReleases.size(); ++i)
            if (app.state[i] == "ready") Play(app.data, kReleases[i]);

    SDL_SetAppMetadata("Sin & Punishment", nullptr, "sinandpun");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) ||
        !SDL_CreateWindowAndRenderer("Sin & Punishment", 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &app.window, &app.renderer)) {
        std::fprintf(stderr, "%s\n", SDL_GetError());
        return 1;
    }
    SDL_SetWindowMinimumSize(app.window, 640, 360);
    SDL_SetRenderVSync(app.renderer, 1);
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    static constexpr ImWchar kGlyphs[] = {0x20, 0x24F, 0x2010, 0x2026, 0};
    for (const float height : {16.0f, 20.0f, 24.0f, 30.0f, 38.0f, 48.0f, 64.0f, 96.0f}) {
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false;
        config.OversampleH = 1;
        app.fonts.push_back(io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(game_ui::kUiFontTtf), static_cast<int>(game_ui::kUiFontTtfSize), height, &config, kGlyphs));
    }
    ImGui_ImplSDL3_InitForSDLRenderer(app.window, app.renderer);
    ImGui_ImplSDLRenderer3_Init(app.renderer);

    app.opened = SDL_GetTicks();
    app.Home();
    std::error_code error;
    const fs::path dll = app.data / "amd_fidelityfx_upscaler_vk.dll";
    if (!argument.empty() && argument != "--play") app.Take(fs::absolute(argument));
    else if (app.Installed() > 0 && !app.HasFsr4() && fs::is_regular_file(dll, error)) app.Take(dll);
    else if (app.Installed() == 1 && std::count(app.state.begin(), app.state.end(), "ready") == 1) app.countdown = SDL_GetTicks() + 3000;

    while (!app.quit) {
        // Nothing moves on most pages, so wait for input instead of drawing all the time.
        SDL_Event event;
        SDL_WaitEventTimeout(nullptr, app.held != 0 ? 15 : 60);
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);
            app.Handle(event);
        }
        app.Update();
        int width = 0, height = 0;
        SDL_GetRenderOutputSize(app.renderer, &width, &height);
        app.size = {static_cast<float>(width), static_cast<float>(height)};
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        io.DisplaySize = app.size;   // draw in pixels, not in points
        io.DisplayFramebufferScale = {1, 1};
        ImGui::NewFrame();
        app.Draw();
        ImGui::Render();
        SDL_SetRenderDrawColor(app.renderer, 8, 14, 20, 255);
        SDL_RenderClear(app.renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), app.renderer);
        SDL_RenderPresent(app.renderer);
    }
    app.job.Stop();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(app.renderer);
    SDL_DestroyWindow(app.window);
    SDL_Quit();
    if (app.play >= 0) Play(app.data, kReleases[static_cast<size_t>(app.play)]);
    return 0;
}
