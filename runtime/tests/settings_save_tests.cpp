// Saving settings to Config.toml. Runs with --data=<scratch folder>, so no user file is touched.
#include "aim_settings.h"
#include "system_settings.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {
int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

std::string ReadConfig() {
    std::ifstream file(RuntimeConfigFile::ResolveConfigPath(), std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

RuntimeUserConfig Reload() {
    std::ifstream file(RuntimeConfigFile::ResolveConfigPath(), std::ios::binary);
    return RuntimeConfigFile::ParseConfig(file, "Config.toml");
}

template <class F> double Milliseconds(F&& run) {
    const auto start = std::chrono::steady_clock::now();
    run();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// The post filter chosen in the menu must still be there after a restart.
void TestPostFilterIsSaved() {
    for (const uint32_t mode : {1u, 2u, 3u, 0u}) {
        CHECK(RuntimeConfigFile::SetPostFxMode(mode));
        CHECK(Reload().postFxMode == mode);
    }
}

// Saving happens on the game thread. It must cost a few file updates, not one per setting.
void TestSaveDoesNotStall() {
    CHECK(AimSettings::Save());  // writes every key once, so both timings see the same file
    const std::string text = ReadConfig();
    double one = 1e9, all = 1e9;
    for (int i = 0; i < 5; ++i) {
        one = std::min(one, Milliseconds([&] { (void)RuntimeConfigFile::UpdateSettingText(text, "video", "show_fps", "true"); }));
        all = std::min(all, Milliseconds([] { CHECK(AimSettings::Save()); }));
    }
    std::printf("one setting %.2f ms, all control settings %.2f ms\n", one, all);
    CHECK(all < one * 10);
}

// Changes made inside a batch reach the file together, and one bad value does not discard the rest.
void TestBatch() {
    const std::string before = ReadConfig();
    {
        const RuntimeConfigFile::SettingsBatch outer;
        {
            const RuntimeConfigFile::SettingsBatch inner;
            RuntimeConfigFile::WriteSetting("video", "vrr_margin_fps", "7");
        }
        CHECK(ReadConfig() == before);
        RuntimeConfigFile::WriteSetting("video", "broken", "not toml");
        RuntimeConfigFile::WriteSetting("video", "vrr_margin_fps", "9");
        RuntimeConfigFile::WriteSetting("video", "show_fps", "true");
    }
    const RuntimeUserConfig config = Reload();
    CHECK(config.vrrMarginFps == 9u);
    CHECK(config.showFps == true);
    CHECK(ReadConfig().find("broken") == std::string::npos);
    CHECK(RuntimeConfigFile::WriteSetting("video", "vrr_margin_fps", "3"));
    CHECK(Reload().vrrMarginFps == 3u);
}
} // namespace

int main() {
    std::error_code ec;
    std::filesystem::remove(RuntimeConfigFile::ResolveConfigPath(), ec);
    RuntimeConfigFile::EnsureConfigFile();
    TestPostFilterIsSaved();
    TestSaveDoesNotStall();
    TestBatch();
    std::filesystem::remove(RuntimeConfigFile::ResolveConfigPath(), ec);
    if (g_failures == 0) std::puts("settings_save_tests: all passed");
    return g_failures == 0 ? 0 : 1;
}
