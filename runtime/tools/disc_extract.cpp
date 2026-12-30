// Command-line front end of the disc importer, for building from source:
//   sin_disc_extract <disc image> <output folder> [key file]
// Writes <output folder>/{sys,files,modules}. Exit codes: 0 ok, 1 failed, 2 usage, 3 key required.

#include "disc_import.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 3 || argc > 4) {
        std::fprintf(stderr, "usage: %s <disc image> <output folder> [key file]\n", argv[0]);
        return 2;
    }
    DiscImport::Progress progress;
    DiscImport::Summary summary;
    std::string error;
    std::atomic<bool> finished{false};
    std::thread reporter([&] {
        int shown = -1;
        while (!finished) {
            const int percent = static_cast<int>(progress.done.load() * 100 / std::max<uint64_t>(1, progress.total.load()));
            if (percent / 10 != shown) {
                shown = percent / 10;
                std::fprintf(stderr, "%3d%%\n", shown * 10);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
    const auto result = DiscImport::ImportDisc(argv[1], argv[2], progress, summary, error, argc > 3 ? argv[3] : "");
    finished = true;
    reporter.join();
    if (result != DiscImport::Result::Ok) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return result == DiscImport::Result::KeyRequired ? 3 : 1;
    }
    std::printf("%s: %u files, %u stage modules, %.0f s (Wii key: %s)\n", summary.gameId.c_str(), summary.files,
                summary.modules, summary.seconds, summary.keySource.c_str());
    return 0;
}
