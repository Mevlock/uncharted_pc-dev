// SPDX-License-Identifier: GPL-2.0-or-later
// bbport.ini as the game reads and writes it (gpu/shim/bbport_settings.h): keys and values trimmed and '#' lines
// comments as the launcher reads them (Options.cs ReadIni), lines of any length kept whole, and a value an
// environment variable set at start (a test's, a script's) never written over the file's.
// ninja -C out/gpu settings-file-test && out/gpu/settings-file-test
#include <chrono>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

#include "bbport_settings.h"

// (bbport_live.cpp's links into the game)
extern "C" int runtime_fov_live(void) {
    return 0;
}
extern "C" int runtime_cheat_set(const char*, int) {
    return 0;
}
bool BbWindowCanSwitchFullscreen(bool) {
    return false;
}

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                         \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static std::string Slurp(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

int main() {
    const char* path = "settings_file_test.ini";
    SetEnv("BB_CONFIG", path);
    SetEnv("BB_HDR_EXPOSURE", "1.75");
    const std::string long_value(700, 'x'); // (the reader's line buffer was 512 bytes)
    {
        std::ofstream out(path, std::ios::binary);
        out << "# comment\r\n  # indented = comment\r\nupscaler = dlss\r\nlong_key=" << long_value
            << "\r\nhdr_exposure=0.50\r\n";
    }
    using namespace BbSettings;
    Load();
    bool upscaler = false, long_key = false, comment = false;
    for (const auto& [key, value] : ReadFile()) {
        upscaler |= key == "upscaler" && value == "dlss";
        long_key |= key == "long_key" && value == long_value;
        comment |= key.find('#') != std::string::npos;
    }
    CHECK(upscaler && long_key && !comment);
    CHECK(Get().upscaler == UpscalerDlss);
    CHECK(Get().hdr_exposure.load() > 1.7f); // (the variable's, in use)

    CHECK(WriteFile(Snapshot()));
    const std::string text = Slurp(path);
    CHECK(text.find("long_key=" + long_value) != std::string::npos);
    CHECK(text.find(long_value + "x") == std::string::npos && text.find("\nxxxx") == std::string::npos); // one line
    CHECK(text.find("hdr_exposure=0.50") != std::string::npos); // the file's value, not the variable's
    CHECK(text.find("1.75") == std::string::npos);
    CHECK(text.find("  # indented = comment") != std::string::npos);

    // The launcher changes options while the game runs (shared_files review M1): a later save of the game keeps the
    // launcher's value of every key the game itself did not change, and writes the ones it did.
    {
        std::string edited = Slurp(path);
        // a 0/1 key's line flipped, as the launcher would; its new value
        const auto flip = [&](const std::string& key) {
            const auto at = edited.find("\n" + key + "=");
            CHECK(at != std::string::npos);
            if (at == std::string::npos) {
                return std::string();
            }
            char& c = edited[at + key.size() + 2];
            c = c == '1' ? '0' : '1';
            return key + "=" + c;
        };
        const std::string launcher_fps = flip("show_fps"), launcher_jitter = flip("jitter");
        std::ofstream(path, std::ios::binary) << edited << "launcher_only=kept\n";
        auto pairs = Snapshot();   // (the game's own values: unchanged since it wrote them)
        std::string game_view;
        for (auto& [key, value] : pairs) {
            if (key == "debug_view") {
                value = value == "3" ? "2" : "3";   // the game's own change
                game_view = key + "=" + value;
            }
        }
        CHECK(WriteFile(pairs));
        const std::string merged = Slurp(path);
        CHECK(merged.find(launcher_fps) != std::string::npos);
        CHECK(merged.find(launcher_jitter) != std::string::npos);
        CHECK(!game_view.empty() && merged.find(game_view) != std::string::npos);
        CHECK(merged.find("launcher_only=kept") != std::string::npos);
        CHECK(merged.find("long_key=" + long_value) != std::string::npos);
    }
#ifdef _WIN32
    // A file that exists but cannot be read (held with no sharing): never written over with only the game's keys.
    {
        const std::string before = Slurp(path);
        HANDLE held = CreateFileA(path, GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        CHECK(!WriteFile(Snapshot()));
        CloseHandle(held);
        CHECK(Slurp(path) == before);
    }
    // A reader without delete sharing for a moment: the write waits for it.
    {
        HANDLE held = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        std::thread release([held] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CloseHandle(held);
        });
        CHECK(WriteWhole(path, "whole=1\n"));
        release.join();
        CHECK(Slurp(path) == "whole=1\n");
    }
#endif
    std::remove(path);
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("settings-file-test: ok\n");
    return 0;
}
