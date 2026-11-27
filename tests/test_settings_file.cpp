// SPDX-License-Identifier: GPL-2.0-or-later
// bbport.ini as the game reads and writes it (gpu/shim/bbport_settings.h): keys and values trimmed and '#' lines
// comments as the launcher reads them (Options.cs ReadIni), lines of any length kept whole, and a value an
// environment variable set at start (a test's, a script's) never written over the file's.
// ninja -C out/gpu settings-file-test && out/gpu/settings-file-test
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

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
    std::remove(path);
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("settings-file-test: ok\n");
    return 0;
}
