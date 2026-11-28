// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the games' own menu sounds in the in-game menu (bbport_menusound.h).

#include "bbport_menusound.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "bbport_settings.h"

extern "C" int runtime_uncharted_game; // runtime_ultrawide.c: 1, 2, 3 once the game is known, else 0
// src/runtime_at9wave.h (bb-probe): a whole ATRAC9 wave file to 16-bit mono.
extern "C" int16_t* runtime_at9_wave_decode(const unsigned char* wave, size_t size, size_t* samples, int* rate);
extern "C" void runtime_at9_wave_free(int16_t* pcm);
// src/runtime_audio.c: SDL audio is the game's audio's (its WASAPI -> DirectSound switch restarts it). The menu's
// device and streams are used only between these two; begin gives the count of those restarts so far (-1: no SDL
// audio). A restart destroys them: they are opened again.
extern "C" int runtime_audio_side_begin(void);
extern "C" void runtime_audio_side_end(void);

namespace BbMenuSound {

namespace {

/// The games' names for the menu's sounds, the first one the bank has. Their own menus: "cycle" as the cursor
/// moves, "change" for a value, "select" and "back", "open" and "close" for the menu itself; "l2-button" is their
/// shoulder-button sound (the pages change with L1 / R1).
constexpr const char* Names[KindCount][2] = {
    {"cycle", nullptr},      // Move
    {"back", nullptr},       // Back
    {"select", nullptr},     // Select
    {"change", nullptr},     // Change
    {"l2-button", "change"}, // Page
    {"close", "back"},       // Close
    {"open", "select"},      // Open
};

struct Sound {
    int16_t* pcm = nullptr; ///< mono, at `rate`
    size_t samples = 0;
    int rate = 48000;
    float ratio = 1.0f;     ///< the grain's playing rate over the waveform's own
    float gain = 1.0f;      ///< the sound's volume times the grain's
};

enum State : int { Unread, Reading, Ready, Unavailable };
std::atomic<int> state{Unread};
// Written by the reading thread before `state` turns Ready, read by the overlay's thread after it saw Ready.
Sound sounds[KindCount];
constexpr int Voices = 4;
SDL_AudioStream* voices[Voices]{};
int voices_restarts = -1; // runtime_audio_side_begin's count when the voices were opened
// The sound bank was read but no device could be opened (none at the time: Bluetooth headphones still connecting):
// Play tries the voices again, at most every 2 s (review 2026-11-27b audio M4). Written before `state` turns
// Unavailable.
bool bank_read = false;
std::atomic<uint64_t> voices_failed_ms{0};

// ---- the bank ------------------------------------------------------------------------------------------------------
uint32_t U32(const std::vector<uint8_t>& d, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= d.size()) {
        std::memcpy(&v, d.data() + at, 4);
    }
    return v;
}

bool ReadAt(std::FILE* f, uint64_t at, size_t size, std::vector<uint8_t>& out) {
    out.resize(size);
#ifdef _WIN32
    if (_fseeki64(f, static_cast<long long>(at), SEEK_SET) != 0) {
#else
    if (fseeko(f, static_cast<off_t>(at), SEEK_SET) != 0) {
#endif
        return false;
    }
    return std::fread(out.data(), 1, size, f) == size;
}

/// A sound's first waveform grain: where its wave file starts in the bank file, its rate and its volume.
struct Wave {
    uint64_t file_offset = 0;
    float rate = 48000.0f, gain = 1.0f;
};

/// The bank's block and what is needed of the file's header.
struct Bank {
    std::vector<uint8_t> block; ///< from "SBlk"
    uint64_t waves = 0;         ///< the file offset the grains' wave offsets count from

    bool Open(std::FILE* f) {
        std::vector<uint8_t> head;
        if (!ReadAt(f, 0, 0x18, head)) {
            return false;
        }
        const uint32_t block_at = U32(head, 8), block_size = U32(head, 12), data_at = U32(head, 16);
        // (Uncharted 1's common.bnk: a block of 1.3 MB)
        if (block_size < 0x40 || block_size > (16u << 20) || !ReadAt(f, block_at, block_size, block) ||
            std::memcmp(block.data(), "SBlk", 4) != 0) {
            return false;
        }
        // The waveforms' part: a header (its size at +8, after 16 bytes of its own), then the wave files.
        if (!ReadAt(f, data_at, 0x10, head)) {
            return false;
        }
        waves = uint64_t(data_at) + 0x10 + U32(head, 8);
        return true;
    }

    bool Find(const char* name, Wave& wave) const {
        const uint32_t sounds_at = U32(block, 0x18), grains_at = U32(block, 0x1c), names_at = U32(block, 0x28),
                       grain_data_at = U32(block, 0x2c);
        uint16_t count = 0;
        if (block.size() >= 0x3a) {
            std::memcpy(&count, block.data() + 0x38, 2);
        }
        // The names: a table of 16 bytes per sound (the name's offset among the strings, a hash, two links of the
        // hash chain, the sound's index), then the strings.
        const size_t entries = size_t(names_at) + U32(block, size_t(names_at) + 8),
                     strings = size_t(names_at) + U32(block, size_t(names_at) + 12);
        const size_t length = std::strlen(name);
        for (uint32_t i = 0; i < count; ++i) {
            const size_t entry = entries + size_t(i) * 16, text = strings + U32(block, entry);
            if (entry + 16 > block.size() || text + length + 1 > block.size() ||
                std::memcmp(block.data() + text, name, length + 1) != 0) {
                continue;
            }
            // The sound (36 bytes): its volume (the low byte of +4, up to 127), its grain count (+8) and its first
            // grain's offset in the grain table (+12). A grain (8 bytes): its kind in the top byte (1 a waveform),
            // the offset of its data in the low three. A waveform grain's data: its volume (+5), the wave file's
            // offset (+0x44) and the rate it plays at (+0x4c, a float).
            const size_t sound = size_t(sounds_at) + size_t(U32(block, entry + 12)) * 0x24;
            if (sound + 0x24 > block.size()) {
                return false;
            }
            const uint32_t grains = block[sound + 8];
            const int32_t first = static_cast<int32_t>(U32(block, sound + 12));
            for (uint32_t k = 0; k < grains && first >= 0; ++k) {
                const size_t grain = size_t(grains_at) + size_t(first) + size_t(k) * 8;
                if (grain + 8 > block.size()) {
                    return false;
                }
                const uint32_t op = U32(block, grain);
                if (op >> 24 != 1) {
                    continue;
                }
                const size_t data = size_t(grain_data_at) + (op & 0xffffffu);
                if (data + 0x50 > block.size()) {
                    return false;
                }
                wave.file_offset = waves + U32(block, data + 0x44);
                std::memcpy(&wave.rate, block.data() + data + 0x4c, 4);
                wave.gain = float(U32(block, sound + 4) & 0xffu) / 127.0f * float(block[data + 5]) / 127.0f;
                return wave.rate >= 4000.0f && wave.rate <= 192000.0f;
            }
            return false; // (a sound without a waveform of its own)
        }
        return false;
    }
};

/// The bank's sounds for the menu, decoded. False when the file is no bank or holds none of them.
bool ReadBank(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    Bank bank;
    int found = 0;
    if (bank.Open(f)) {
        for (int kind = 0; kind < KindCount; ++kind) {
            Wave wave;
            bool has = false;
            for (const char* name : Names[kind]) {
                if (name && bank.Find(name, wave)) {
                    has = true;
                    break;
                }
            }
            // The wave file: "RIFF", its size, the rest.
            std::vector<uint8_t> head, file;
            if (!has || !ReadAt(f, wave.file_offset, 8, head) || std::memcmp(head.data(), "RIFF", 4) != 0) {
                continue;
            }
            const uint32_t size = U32(head, 4) + 8;
            if (size > (4u << 20) || !ReadAt(f, wave.file_offset, size, file)) {
                continue;
            }
            Sound& sound = sounds[kind];
            sound.pcm = runtime_at9_wave_decode(file.data(), file.size(), &sound.samples, &sound.rate);
            if (!sound.pcm) {
                continue;
            }
            sound.ratio = wave.rate / float(sound.rate);
            sound.gain = wave.gain > 1.0f ? 1.0f : wave.gain;
            ++found;
        }
    }
    std::fclose(f);
    if (found) {
        std::printf("Overlay: menu sounds from %s (%d of %d)\n", path.c_str(), found, int(KindCount));
    }
    return found != 0;
}

/// A reading thread: a playback device of the menu's own (SDL mixes it with the game's), a few streams on it. SDL audio
/// itself is runtime_audio.c's (no SDL_InitSubSystem here).
bool OpenVoices() {
    const int restarts = runtime_audio_side_begin();
    bool ok = restarts >= 0;
    const SDL_AudioDeviceID device = ok ? SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr) : 0;
    ok = device != 0;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 48000};
    for (int v = 0; v < Voices && ok; ++v) {
        voices[v] = SDL_CreateAudioStream(&spec, nullptr);
        ok = voices[v] && SDL_BindAudioStream(device, voices[v]);
    }
    if (!ok) {
        std::printf("Overlay: no menu sounds (audio: %s)\n", restarts >= 0 ? SDL_GetError() : "off");
        // (what was made goes again: the next try opens its own)
        for (auto& voice : voices) {
            if (voice) {
                SDL_DestroyAudioStream(voice);
                voice = nullptr;
            }
        }
        if (device) {
            SDL_CloseAudioDevice(device);
        }
        voices_failed_ms.store(restarts >= 0 ? SDL_GetTicks() : 0, std::memory_order_relaxed);
    }
    voices_restarts = restarts;
    runtime_audio_side_end();
    return ok;
}

/// After SDL audio restarted on another driver: the voices again, on it.
void Reopen() {
    const bool ok = OpenVoices();
    if (ok) {
        std::printf("Overlay: menu sounds on the restarted audio driver\n");
    }
    std::fflush(stdout);
    state.store(ok ? Ready : Unavailable, std::memory_order_release);
}

/// The reading thread: the running game's bank (a game not known: any), then the voices.
void Read() {
    const char* audio = std::getenv("BB_AUDIO");
    bool ok = !(audio && std::strcmp(audio, "none") == 0); // (a silent run stays silent)
    if (ok) {
        ok = false;
        const int game = runtime_uncharted_game;
        // The game's own folder when it was dumped on its own, else the Collection's (run.py's BB_GAME_DIR_U<n> and
        // BB_GAME_DIR), as the menu's font is found (bbport_gamefont.cpp).
        const std::vector<int> games = game >= 1 && game <= 3 ? std::vector<int>{game} : std::vector<int>{2, 3, 1};
        for (size_t g = 0; g < games.size() && !ok; ++g) {
            const int n = games[g];
            const std::string own = "BB_GAME_DIR_U" + std::to_string(n);
            const char* file = n == 1 ? "common.bnk" : "menu.bnk";
            for (const char* variable : {own.c_str(), "BB_GAME_DIR"}) {
                const char* base = std::getenv(variable);
                if (!base || !base[0] || ok) {
                    continue;
                }
                const std::string banks = std::string("/build/main/sound1/banks/ps4/") + file;
                ok = ReadBank(std::string(base) + "/u" + std::to_string(n) + "data" + banks) ||
                     ReadBank(std::string(base) + banks);
            }
        }
        if (!ok) {
            std::printf("Overlay: no menu sounds (the games' sound banks were not found): the menu stays silent\n");
        }
    }
    if (ok) {
        bank_read = true;
        ok = OpenVoices();
    }
    std::fflush(stdout);
    state.store(ok ? Ready : Unavailable, std::memory_order_release);
}

unsigned asked = 0;     // the kinds asked for in this frame (bit n: Kind n); the overlay's thread
uint64_t played_ms = 0; // when the last sound started
int next_voice = 0;

void Start(Kind kind, float volume) {
    const Sound& sound = sounds[kind];
    if (!sound.pcm) {
        return;
    }
    // (between begin and end the game's audio cannot restart SDL audio, which would destroy the voices)
    const int restarts = runtime_audio_side_begin();
    if (restarts != voices_restarts) {
        // SDL audio restarted on another driver since the voices were opened (or is gone): they went with it.
        std::fill(std::begin(voices), std::end(voices), nullptr);
        runtime_audio_side_end();
        state.store(Reading, std::memory_order_relaxed);
        std::thread(Reopen).detach(); // (this sound is missed: a device opens in tens of milliseconds)
        return;
    }
    // A voice that has played out, else the next in turn (its rest is cut).
    SDL_AudioStream* voice = nullptr;
    for (int v = 0; v < Voices && !voice; ++v) {
        if (SDL_GetAudioStreamQueued(voices[v]) <= 0) {
            voice = voices[v];
        }
    }
    if (!voice) {
        voice = voices[next_voice];
        next_voice = (next_voice + 1) % Voices;
        SDL_ClearAudioStream(voice);
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, sound.rate};
    SDL_SetAudioStreamFormat(voice, &spec, nullptr);
    SDL_SetAudioStreamFrequencyRatio(voice, sound.ratio);
    SDL_SetAudioStreamGain(voice, sound.gain * volume);
    SDL_PutAudioStreamData(voice, sound.pcm, int(sound.samples * sizeof(int16_t)));
    SDL_FlushAudioStream(voice);
    runtime_audio_side_end();
    played_ms = SDL_GetTicks();
}

} // namespace

void Play(Kind kind) {
    if (BbSettings::Get().menu_sounds.load(std::memory_order_relaxed) <= 0.0f) {
        return;
    }
    int expected = Unread;
    if (state.compare_exchange_strong(expected, Reading)) {
        std::thread(Read).detach(); // (the first sounds are missed while it reads: a few tens of milliseconds)
    } else if (expected == Unavailable && bank_read) {
        const uint64_t failed = voices_failed_ms.load(std::memory_order_relaxed);
        if (failed && SDL_GetTicks() - failed >= 2000 && state.compare_exchange_strong(expected, Reading)) {
            std::thread(Reopen).detach(); // a device may be there now
        }
    }
    asked |= 1u << kind;
}

void EndFrame() {
    const unsigned kinds = asked;
    asked = 0;
    const float volume = BbSettings::Get().menu_sounds.load(std::memory_order_relaxed);
    if (!kinds || volume <= 0.0f || state.load(std::memory_order_acquire) != Ready) {
        return;
    }
    int kind = KindCount - 1;
    while (!(kinds >> kind & 1u)) {
        --kind;
    }
    // The cursor's tick right after another sound belongs to that one (a new page's first row taking the cursor,
    // the row under a list that closed): not played.
    if (kind == Move && SDL_GetTicks() - played_ms < 150) {
        return;
    }
    Start(static_cast<Kind>(kind), volume);
}

} // namespace BbMenuSound
