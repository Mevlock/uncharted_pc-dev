// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the games' own menu font in the in-game menu (bbport_gamefont.h).
#include "bbport_gamefont.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "bbport_psarc.h"
#include "imgui.h"
#include "imgui_internal.h" // ImFontLoader, ImFontAtlasPackAddRect, ImFontAtlasBakedSetFontGlyphBitmap

namespace BbGameFont {

namespace {

struct Glyph {
    int x, y, w, h;   // its rectangle in the atlas
    int xo, yo;       // where it goes: from the pen, from the line's top
    int advance;
    int channel;      // the atlas byte that holds it (BGRA: 0 blue .. 3 alpha)
};

/// One bitmap font: the .fnt's numbers and the atlas.
struct Face {
    std::string name;       // "main.fnt (Adelon-Serial DB)"
    int line = 0, base = 0; // the line's height and the baseline from its top, in the bitmap's pixels
    int atlas_w = 0, atlas_h = 0;
    std::vector<uint8_t> atlas; // BGRA, top row first
    std::unordered_map<unsigned, Glyph> glyphs;
};

/// The value of ` key=` in a .fnt line (false when the line has none).
bool Field(const std::string& line, const char* key, int& value) {
    const std::string needle = std::string(" ") + key + "=";
    const size_t at = line.find(needle);
    if (at == std::string::npos) {
        return false;
    }
    value = std::atoi(line.c_str() + at + needle.size());
    return true;
}

/// The .fnt text and the TGA as a face; false when either is not what the games ship.
bool Parse(const std::vector<uint8_t>& fnt, const std::vector<uint8_t>& tga, Face& face) {
    // The atlas: an uncompressed 32-bit true-colour TGA.
    if (tga.size() < 18 || tga[2] != 2 || tga[16] != 32) {
        return false;
    }
    face.atlas_w = tga[12] | (tga[13] << 8);
    face.atlas_h = tga[14] | (tga[15] << 8);
    const size_t row = size_t(face.atlas_w) * 4, pixels = row * size_t(face.atlas_h), start = 18 + size_t(tga[0]);
    if (face.atlas_w <= 0 || face.atlas_h <= 0 || tga.size() < start + pixels) {
        return false;
    }
    face.atlas.resize(pixels);
    const bool top_first = (tga[17] & 0x20) != 0;
    for (int y = 0; y < face.atlas_h; ++y) {
        std::memcpy(&face.atlas[size_t(y) * row], &tga[start + size_t(top_first ? y : face.atlas_h - 1 - y) * row], row);
    }
    // The .fnt: BMFont's text form, one record per line.
    const std::string text(fnt.begin(), fnt.end());
    int pages = 1;
    for (size_t pos = 0; pos < text.size();) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (line.rfind("common ", 0) == 0) {
            Field(line, "lineHeight", face.line);
            Field(line, "base", face.base);
            Field(line, "pages", pages);
        } else if (line.rfind("char ", 0) == 0) {
            int id = -1, page = 0, chnl = 0;
            Glyph g{};
            if (Field(line, "id", id) && Field(line, "x", g.x) && Field(line, "y", g.y) && Field(line, "width", g.w) &&
                Field(line, "height", g.h) && Field(line, "xoffset", g.xo) && Field(line, "yoffset", g.yo) &&
                Field(line, "xadvance", g.advance) && Field(line, "page", page) && Field(line, "chnl", chnl) && id >= 0 &&
                page == 0 && g.x >= 0 && g.y >= 0 && g.w >= 0 && g.h >= 0 && g.x <= face.atlas_w &&
                g.w <= face.atlas_w - g.x && g.y <= face.atlas_h && g.h <= face.atlas_h - g.y) { // (no int overflow)
                // chnl: 1 blue, 2 green, 4 red, 8 alpha (15: all of them, any will do)
                g.channel = chnl == 1 ? 0 : chnl == 2 ? 1 : chnl == 4 ? 2 : chnl == 8 ? 3 : 1;
                face.glyphs[unsigned(id)] = g;
            }
        }
    }
    return pages == 1 && face.line > 0 && face.base > 0 && face.base <= face.line && face.glyphs.count('E') &&
           face.glyphs.count('a');
}

// ---- Dear ImGui's font loader for a face (the font source's FontData is the Face) ---------------------------------

const Face& FaceOf(const ImFontConfig* src) {
    return *static_cast<const Face*>(src->FontLoaderData);
}

bool SrcInit(ImFontAtlas*, ImFontConfig* src) {
    src->FontLoaderData = src->FontData;
    return src->FontLoaderData != nullptr;
}

void SrcDestroy(ImFontAtlas*, ImFontConfig* src) {
    src->FontLoaderData = nullptr; // (the face is ours, kept for the session)
}

bool SrcContainsGlyph(ImFontAtlas*, ImFontConfig* src, ImWchar codepoint) {
    return FaceOf(src).glyphs.count(unsigned(codepoint)) != 0;
}

bool BakedInit(ImFontAtlas*, ImFontConfig* src, ImFontBaked* baked, void*) {
    if (!src->MergeMode) {
        const Face& face = FaceOf(src);
        const float scale = baked->Size / float(face.line);
        baked->Ascent = std::ceil(float(face.base) * scale);
        baked->Descent = std::floor(-float(face.line - face.base) * scale);
    }
    return true;
}

/// The glyph's coverage scaled to w x h: each output pixel is the average of the bitmap under it (smaller), or the
/// bitmap interpolated at its centre (larger).
void Resample(const Face& face, const Glyph& g, int w, int h, unsigned char* out) {
    const float step_x = float(g.w) / float(w), step_y = float(g.h) / float(h);
    const auto texel = [&](int x, int y) -> float {
        x = std::clamp(x, 0, g.w - 1);
        y = std::clamp(y, 0, g.h - 1);
        return float(face.atlas[(size_t(g.y + y) * size_t(face.atlas_w) + size_t(g.x + x)) * 4 + size_t(g.channel)]);
    };
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) {
            float value = 0.0f;
            if (step_x > 1.0f || step_y > 1.0f) {
                // the area [x0, x1) x [y0, y1) of the bitmap, edge pixels by the part of them inside
                const float x0 = float(i) * step_x, x1 = x0 + step_x, y0 = float(j) * step_y, y1 = y0 + step_y;
                float total = 0.0f;
                for (int y = int(y0); y < int(std::ceil(y1)); ++y) {
                    const float wy = std::min(y1, float(y + 1)) - std::max(y0, float(y));
                    for (int x = int(x0); x < int(std::ceil(x1)); ++x) {
                        const float wx = std::min(x1, float(x + 1)) - std::max(x0, float(x));
                        value += texel(x, y) * wx * wy;
                        total += wx * wy;
                    }
                }
                value = total > 0.0f ? value / total : 0.0f;
            } else {
                const float x = (float(i) + 0.5f) * step_x - 0.5f, y = (float(j) + 0.5f) * step_y - 0.5f;
                const int ix = int(std::floor(x)), iy = int(std::floor(y));
                const float tx = x - float(ix), ty = y - float(iy);
                value = (texel(ix, iy) * (1.0f - tx) + texel(ix + 1, iy) * tx) * (1.0f - ty) +
                        (texel(ix, iy + 1) * (1.0f - tx) + texel(ix + 1, iy + 1) * tx) * ty;
            }
            out[size_t(j) * size_t(w) + size_t(i)] = static_cast<unsigned char>(std::clamp(value + 0.5f, 0.0f, 255.0f));
        }
    }
}

bool BakedLoadGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, ImWchar codepoint,
                    ImFontGlyph* out_glyph, float* out_advance_x) {
    const Face& face = FaceOf(src);
    const auto it = face.glyphs.find(unsigned(codepoint));
    if (it == face.glyphs.end()) {
        return false; // the next source of the font has it (the merged fallback)
    }
    const Glyph& g = it->second;
    const float scale = baked->Size / float(face.line);            // the bitmap's pixels to layout units
    const float density = src->RasterizerDensity * baked->RasterizerDensity; // layout units to texture pixels
    const float advance = float(g.advance) * scale;
    if (out_advance_x) { // the metrics only
        *out_advance_x = advance;
        return true;
    }
    out_glyph->Codepoint = codepoint;
    out_glyph->AdvanceX = advance;
    if (g.w <= 0 || g.h <= 0) {
        return true; // a space
    }
    const int w = std::max(1, int(std::ceil(float(g.w) * scale * density)));
    const int h = std::max(1, int(std::ceil(float(g.h) * scale * density)));
    const ImFontAtlasRectId pack_id = ImFontAtlasPackAddRect(atlas, w, h);
    if (pack_id == ImFontAtlasRectId_Invalid) {
        return false;
    }
    ImTextureRect* rect = ImFontAtlasPackGetRect(atlas, pack_id);
    ImFontAtlasBuilder* builder = atlas->Builder;
    builder->TempBuffer.resize(w * h);
    unsigned char* pixels = reinterpret_cast<unsigned char*>(builder->TempBuffer.Data);
    Resample(face, g, w, h, pixels);
    // From the pen on whole pixels; down from the line's top so that the baseline is the font's (Ascent, which the
    // merged fonts share).
    out_glyph->X0 = std::floor(float(g.xo) * scale + 0.5f);
    out_glyph->Y0 = std::floor(float(g.yo) * scale + (baked->Ascent - float(face.base) * scale) + 0.5f);
    out_glyph->X1 = out_glyph->X0 + float(w) / density;
    out_glyph->Y1 = out_glyph->Y0 + float(h) / density;
    out_glyph->Visible = true;
    out_glyph->PackId = pack_id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out_glyph, rect, pixels, ImTextureFormat_Alpha8, w);
    return true;
}

const ImFontLoader* Loader() {
    static const ImFontLoader loader = [] {
        ImFontLoader l;
        l.Name = "bbport game font";
        l.FontSrcInit = SrcInit;
        l.FontSrcDestroy = SrcDestroy;
        l.FontSrcContainsGlyph = SrcContainsGlyph;
        l.FontBakedInit = BakedInit;
        l.FontBakedLoadGlyph = BakedLoadGlyph;
        return l;
    }();
    return &loader;
}

/// The face out of the player's game folder: `files` are the font names to try in order ("main", "game3").
bool Load(int game, const std::vector<const char*>& files, Face& face) {
    // The game's own folder when it was dumped on its own, else the Collection's (run.py's BB_GAME_DIR_U<n> and
    // BB_GAME_DIR); a game not known: any of the three.
    std::vector<int> games = game >= 1 && game <= 3 ? std::vector<int>{game} : std::vector<int>{2, 3, 1};
    for (const int n : games) {
        const std::string own = "BB_GAME_DIR_U" + std::to_string(n);
        for (const char* variable : {own.c_str(), "BB_GAME_DIR"}) {
            const char* base = std::getenv(variable);
            if (!base || !base[0]) {
                continue;
            }
            for (const std::string& archive : {std::string(base) + "/u" + std::to_string(n) + "data/data.psarc",
                                               std::string(base) + "/data.psarc"}) {
                for (const char* file : files) {
                    std::vector<std::vector<uint8_t>> data;
                    const std::string fnt = std::string("/ps4/") + file + ".fnt", tga = std::string("/ps4/") + file + "_00.tga";
                    if (!BbPsarc::ReadFiles(archive, {fnt, tga}, data)) {
                        continue;
                    }
                    Face read;
                    if (Parse(data[0], data[1], read)) {
                        read.name = std::string(file) + ".fnt in " + archive;
                        face = std::move(read);
                        return true;
                    }
                    std::printf("Overlay: %s.fnt in %s is not in the form expected\n", file, archive.c_str());
                }
            }
        }
    }
    return false;
}

} // namespace

ImFont* Add(ImFontAtlas* atlas, int game, const char* language, float size_pixels) {
    // Japanese: the bundled fonts (the games' japanese.fnt holds only the kanji their own texts use).
    if (language && std::strcmp(language, "ja") == 0) {
        std::printf("Overlay: the menu keeps the bundled font (Japanese)\n");
        return nullptr;
    }
    // Russian: the games' Russian face (Latin and Cyrillic in one), else the menu font (main.fnt; Uncharted 1 has
    // it as game3.fnt, which the other two also carry).
    std::vector<const char*> files = {"main", "game3"};
    if (language && std::strcmp(language, "ru") == 0) {
        files.insert(files.begin(), "russian");
    }
    auto face = std::make_unique<Face>();
    if (!Load(game, files, *face)) {
        std::printf("Overlay: the game's menu font was not found in the game files (data.psarc): the menu keeps the "
                    "bundled font\n");
        return nullptr;
    }
    ImFontConfig config;
    config.FontLoader = Loader();
    config.FontData = face.get(); // (not a font file: the loader's face; the atlas neither reads nor frees it)
    config.FontDataSize = int(sizeof(Face));
    config.FontDataOwnedByAtlas = false;
    config.SizePixels = size_pixels;
    std::snprintf(config.Name, sizeof(config.Name), "game font");
    ImFont* font = atlas->AddFont(&config);
    if (!font) {
        std::printf("Overlay: the game's menu font could not be added: the menu keeps the bundled font\n");
        return nullptr;
    }
    std::printf("Overlay: the menu uses the game's font (%s, %zu characters, %d pixels)\n", face->name.c_str(),
                face->glyphs.size(), face->line);
    face.release(); // kept for the session: the atlas makes glyphs from it as sizes and characters come up
    return font;
}

} // namespace BbGameFont
