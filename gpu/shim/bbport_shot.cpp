// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: screenshots of the presented picture (bbport_shot.h).
#include "bbport_shot.h"
#include "bbport_hdr.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>
#include <miniz.h>

namespace BbShot {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::atomic<bool> hotkey{false};

const std::string& Dir() {
    static const std::string dir = [] {
        const char* env = std::getenv("BB_SHOT_DIR");
        return env && *env ? std::string{env} : std::string{};
    }();
    return dir;
}

std::string HotkeyDir() {
    if (!Dir().empty()) {
        return Dir();
    }
    const char* user = std::getenv("BB_GPU_USER_DIR");
    return (user && *user ? std::string{user} : std::string{"user"}) + "/screenshots";
}

float Scale() {
    static const float scale = [] {
        const char* env = std::getenv("BB_SHOT_SCALE");
        const float value = env && *env ? float(std::atof(env)) : 1.0f;
        return value >= 0.1f && value <= 1.0f ? value : 1.0f;
    }();
    return scale;
}

// A file name of the request: no folders, no characters Windows refuses.
std::string CleanName(std::string name) {
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' ' || name.back() == '\t')) {
        name.pop_back();
    }
    size_t start = 0;
    while (start < name.size() && (name[start] == ' ' || name[start] == '\t')) {
        ++start;
    }
    name = name.substr(start);
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".png") == 0) {
        name.resize(name.size() - 4);
    }
    for (char& c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
            c == '|' || static_cast<unsigned char>(c) < 32) {
            c = '_';
        }
    }
    return name;
}

float HalfToFloat(uint16_t h) {
    const uint32_t sign = uint32_t(h >> 15) << 31;
    const uint32_t exp = (h >> 10) & 0x1f;
    uint32_t mant = h & 0x3ff;
    uint32_t bits;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else { // subnormal
            int e = -1;
            do {
                ++e;
                mant <<= 1;
            } while (!(mant & 0x400));
            bits = sign | uint32_t(127 - 15 - e) << 23 | (mant & 0x3ff) << 13;
        }
    } else if (exp == 31) {
        bits = sign | 0x7f800000u | mant << 13;
    } else {
        bits = sign | (exp + 127 - 15) << 23 | mant << 13;
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

// PQ (ST 2084) signal 0-1 -> nits.
float PqToNits(float e) {
    constexpr float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    e = std::clamp(e, 0.0f, 1.0f);
    const float p = std::pow(e, 1.0f / m2);
    return 10000.0f * std::pow(std::max(p - c1, 0.0f) / (c2 - c3 * p), 1.0f / m1);
}

// Linear 0-1 (and above: highlights) -> sRGB byte. Above 0.8 the values roll off towards 1 (an HDR highlight is not a
// flat white patch).
uint8_t ToSrgb(float x) {
    x = std::max(x, 0.0f);
    if (x > 0.8f) {
        x = 0.8f + 0.2f * (1.0f - std::exp(-(x - 0.8f) / 0.2f));
    }
    const float s = x <= 0.0031308f ? 12.92f * x : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
    return uint8_t(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f));
}

// One HDR10 pixel (PQ Rec. 2020, each 0-1) -> sRGB.
void Hdr10ToSrgb(float r, float g, float b, float white, uint8_t* out) {
    const float lr = PqToNits(r) / white, lg = PqToNits(g) / white, lb = PqToNits(b) / white;
    // Rec. 2020 -> Rec. 709 primaries (linear)
    const float r7 = 1.6605f * lr - 0.5876f * lg - 0.0728f * lb;
    const float g7 = -0.1246f * lr + 1.1329f * lg - 0.0083f * lb;
    const float b7 = -0.0182f * lr - 0.1006f * lg + 1.1187f * lb;
    out[0] = ToSrgb(r7);
    out[1] = ToSrgb(g7);
    out[2] = ToSrgb(b7);
}

std::vector<uint8_t> ToRgb(const uint8_t* src, uint32_t w, uint32_t h, uint32_t pitch, Format format, bool hdr10) {
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    const float white = std::max(BbHdr::PaperWhite(), 1.0f);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = src + size_t(y) * pitch;
        uint8_t* out = rgb.data() + size_t(y) * w * 3;
        for (uint32_t x = 0; x < w; ++x, out += 3) {
            switch (format) {
            case Format::Bgra8:
                out[0] = row[x * 4 + 2];
                out[1] = row[x * 4 + 1];
                out[2] = row[x * 4 + 0];
                break;
            case Format::Rgba8:
                out[0] = row[x * 4 + 0];
                out[1] = row[x * 4 + 1];
                out[2] = row[x * 4 + 2];
                break;
            case Format::A2b10g10r10:
            case Format::A2r10g10b10: {
                uint32_t v;
                std::memcpy(&v, row + x * 4, 4);
                float lo = float(v & 0x3ff) / 1023.0f, mid = float((v >> 10) & 0x3ff) / 1023.0f,
                      hi = float((v >> 20) & 0x3ff) / 1023.0f;
                const float r = format == Format::A2b10g10r10 ? lo : hi;
                const float b = format == Format::A2b10g10r10 ? hi : lo;
                if (hdr10) {
                    Hdr10ToSrgb(r, mid, b, white, out);
                } else {
                    out[0] = uint8_t(std::lround(r * 255.0f));
                    out[1] = uint8_t(std::lround(mid * 255.0f));
                    out[2] = uint8_t(std::lround(b * 255.0f));
                }
                break;
            }
            case Format::Rgba16f: {
                uint16_t c[3];
                std::memcpy(c, row + x * 8, 6);
                const float r = HalfToFloat(c[0]), g = HalfToFloat(c[1]), b = HalfToFloat(c[2]);
                if (hdr10) {
                    Hdr10ToSrgb(r, g, b, white, out);
                } else { // scRGB: linear, 1.0 = 80 nits white
                    out[0] = ToSrgb(r);
                    out[1] = ToSrgb(g);
                    out[2] = ToSrgb(b);
                }
                break;
            }
            }
        }
    }
    return rgb;
}

// Box filter down by `scale`.
std::vector<uint8_t> Shrink(const std::vector<uint8_t>& rgb, uint32_t w, uint32_t h, float scale, uint32_t& ow,
                            uint32_t& oh) {
    ow = std::max<uint32_t>(1, uint32_t(std::lround(w * scale)));
    oh = std::max<uint32_t>(1, uint32_t(std::lround(h * scale)));
    std::vector<uint8_t> out(size_t(ow) * oh * 3);
    for (uint32_t y = 0; y < oh; ++y) {
        const uint32_t y0 = uint32_t(uint64_t(y) * h / oh), y1 = std::max(y0 + 1, uint32_t(uint64_t(y + 1) * h / oh));
        for (uint32_t x = 0; x < ow; ++x) {
            const uint32_t x0 = uint32_t(uint64_t(x) * w / ow),
                           x1 = std::max(x0 + 1, uint32_t(uint64_t(x + 1) * w / ow));
            uint32_t sum[3] = {};
            for (uint32_t sy = y0; sy < y1; ++sy) {
                const uint8_t* p = rgb.data() + (size_t(sy) * w + x0) * 3;
                for (uint32_t sx = x0; sx < x1; ++sx, p += 3) {
                    sum[0] += p[0];
                    sum[1] += p[1];
                    sum[2] += p[2];
                }
            }
            const uint32_t n = (y1 - y0) * (x1 - x0);
            uint8_t* o = out.data() + (size_t(y) * ow + x) * 3;
            for (int c = 0; c < 3; ++c) {
                o[c] = uint8_t((sum[c] + n / 2) / n);
            }
        }
    }
    return out;
}

bool WritePng(const std::string& path, const std::vector<uint8_t>& rgb, uint32_t w, uint32_t h) {
    size_t size = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), int(w), int(h), 3, &size, 3, MZ_FALSE);
    if (!png) {
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string temp = path + ".new"; // complete before it appears under its name
    FILE* f = std::fopen(temp.c_str(), "wb");
    bool ok = f && std::fwrite(png, 1, size, f) == size;
    if (f) {
        ok = std::fclose(f) == 0 && ok;
    }
    mz_free(png);
    if (ok) {
        fs::rename(temp, path, ec);
        ok = !ec;
    }
    if (!ok) {
        std::remove(temp.c_str());
    }
    return ok;
}

} // namespace

void Hotkey() {
    hotkey.store(true, std::memory_order_relaxed);
}

bool Take(std::string& path) {
    if (hotkey.exchange(false, std::memory_order_relaxed)) {
        char stamp[32];
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H%M%S", &tm);
        static int count = 0;
        path = HotkeyDir() + "/shot_" + stamp + "_" + std::to_string(++count) + ".png";
        return true;
    }
    if (Dir().empty()) {
        return false;
    }
    static Clock::time_point next{};
    const Clock::time_point now = Clock::now();
    if (now < next) {
        return false;
    }
    next = now + std::chrono::milliseconds(100);
    static const std::string request = Dir() + "/request.txt";
    std::error_code ec;
    if (!fs::exists(request, ec)) {
        return false;
    }
    std::string name;
    {
        std::ifstream in(request, std::ios::binary);
        std::getline(in, name);
    }
    fs::remove(request, ec); // taken: the next request is a new file
    name = CleanName(name);
    if (name.empty()) {
        name = "shot";
    }
    path = Dir() + "/" + name + ".png";
    return true;
}

void Store(const void* data, uint32_t width, uint32_t height, uint32_t pitch, Format format, bool hdr10,
           std::string path) {
    const size_t bytes = size_t(pitch) * height;
    std::vector<uint8_t> copy(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes);
    std::thread([copy = std::move(copy), width, height, pitch, format, hdr10, path = std::move(path)] {
        std::vector<uint8_t> rgb = ToRgb(copy.data(), width, height, pitch, format, hdr10);
        uint32_t w = width, h = height;
        if (Scale() < 1.0f) {
            rgb = Shrink(rgb, width, height, Scale(), w, h);
        }
        const bool ok = WritePng(path, rgb, w, h);
        std::printf("GPU: screenshot %s (%s, %ux%u%s)\n", ok ? "written" : "NOT written", path.c_str(), w, h,
                    hdr10 ? ", HDR10 tone-mapped to sRGB" : "");
        std::fflush(stdout);
    }).detach();
}

} // namespace BbShot
