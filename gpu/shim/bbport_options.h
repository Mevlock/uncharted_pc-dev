// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the options table of the in-game menu and their store, bbport.ini (BB_CONFIG).
//
// One row per option (bbport_options_table.inc, generated from scripts/port_options.py by
// tools/make_options_table.py): its key in bbport.ini, the kind of row, whether a change applies at once (live) or
// after a restart of the game, its page and section, label and description, values and default, and the environment
// variables run.py makes from it. The launcher reads and writes the same file.
//
// A live option goes to the renderer's settings (bbport_settings.h) the moment it changes. A restart option only
// changes the store: run.py reads the store again when the game restarts (Restart). An option whose environment
// variable was set from outside when the game started (BB_OPTIONS_FIXED, from run.py) is fixed: the menu greys it out.
//
// The store is used from the overlay's thread (under its mutex) after Load().
//
// The idea of one table with a live / restart flag per setting follows the TOTK PC recomp's CfgMeta table
// (runtime/cfg.c, MIT, Copyright (c) 2026 Valiantsin Dzerakh); the code here is this port's own.

#pragma once

#include <string>

namespace BbOptions {

enum Type : int { Toggle, Choice, Slider, Text };

struct Option {
    const char* key;       ///< bbport.ini key
    Type type;
    bool live;             ///< applies at once; false: after a restart of the game
    int page;              ///< index into the pages
    int games;             ///< bit 0 Uncharted 1, bit 1 Uncharted 2, bit 2 Uncharted 3
    const char* section;   ///< heading above its rows (English, translated when shown)
    const char* label;
    const char* desc;
    const char* def;       ///< default value
    const char* const* values; ///< Choice: what the store holds
    const char* const* names;  ///< Choice: what the row shows (English)
    int count;
    float lo, hi, step;    ///< Slider
    const char* format;    ///< Slider: printf format of the shown value
    const char* env;       ///< the environment variables made from it, comma separated ("" none)
};

int Count();
const Option& At(int index);
const Option* Find(const char* key);
int PageCount();
const char* PageName(int page);

/// Once at start, after BbSettings::Load(): the store's values over the defaults, what is fixed from outside.
void Load();
/// The option's value in the store (what the row shows).
const std::string& Value(const Option& option);
/// Sets it: the store, and for a live option the renderer's setting. False when nothing changed (fixed, same value).
bool Set(const Option& option, const std::string& value);
/// The store follows a value the renderer's settings were given elsewhere (the HDR section's Reset).
void Follow(const char* key, const std::string& value);
/// Set from outside by an environment variable: its "NAME=value", else null.
const char* FixedBy(const Option& option);
/// The value differs from what the running game uses: it applies after a restart.
bool Pending(const Option& option);
int PendingCount();
/// Any value differs from its default (the menu's Reset row).
bool IsDefault(const Option& option);

/// A setting outside the table changed (the HDR section, the developer options): the file is written as after a
/// row's change.
void Touch();
/// bbport.ini is written a moment after the last change (a held slider would rewrite it every frame) and when the
/// menu closes: Tick on every frame the menu lays out, force = now if anything waits. False when the write failed.
bool SaveTick(bool force);
/// Saves and restarts the game through run.py, which reads the store again.
[[noreturn]] void Restart();

/// A number as the store writes it ("0.2", "1", "203").
std::string Number(double value);

} // namespace BbOptions

/// Whether changing the anti-aliasing from one upscaler to another (BbSettings::Upscaler) takes effect in the running
/// game. STUB: the order the upscaler runs in (before or after the game's post-processing) is fixed at start, so some
/// switches (DLSS <-> FSR at a scaled render resolution) need a restart; fix/upscaler-live-switch brings the real
/// answer. Until it is merged every switch counts as live, as before this menu.
namespace BbUpscalerSwitch {
bool Live(int from, int to);
}
