// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: options that change while the game runs, taken over between frames only.
//
// The in-game menu (its thread) asks for a new value at any moment: BbOptions::Set -> BbSettings::Apply -> Request.
// Nothing that draws reads the requested values. Each consumer reads a view: one consistent set of all the values,
// replaced as a whole at that consumer's frame boundary and unchanged in between, so a frame is never set up with
// one value and finished with another (the DLSS -> TAA switch in the middle of a frame that crashed the NVIDIA
// driver was that; TemporalUpscaler::TakeUpscalerChoice is the same rule for the upscaler's own choice).
//
//   Render()   what the renderer draws the game's frame with (depth of field, bloom, the DLSS model, the final
//              scaling and sharpening, texture filtering) and what the game's own code is given for it (the field
//              of view's constants). Replaced by TakeRender(), called once per game frame where the presenter
//              takes the finished frame (Rasterizer::TakeSceneFrame): everything recorded for the next frame sees
//              the new set.
//   Present()  what the present thread shows frames with (the frame rate limit). Replaced by TakePresent(), at
//              the top of each of that thread's ticks.
//
// A view is an immutable snapshot behind one atomic pointer: reading it costs one load, from any thread (the draw
// workers too), and a reader that took the reference keeps a consistent set. A new snapshot is made only when a
// value changed (the menu, a few times a session) and is never freed (a few dozen bytes each).
//
// The start goes the same way: the values begin as the BB_* variables run.py made from bbport.ini (or a test
// set), converted to the store's form and parsed by Request's own code; BbOptions::Load then applies the store's
// values through BbSettings::Apply as a change in the menu does. One parser, one set of fields, one reader each.
//
// Game code (constants and switches the game's threads read) is changed from the Render boundary by the option's
// own hook, as single aligned stores (runtime_ultrawide.c runtime_fov_take).
#pragma once

#include <string_view>

namespace BbLive {

enum DepthOfField : int { DofGame = 0, DofOff = 1, DofOffAiming = 2 };

struct Values {
    int fov_percent = 100;         ///< fov: the game's field of view in percent (60-150)
    int depth_of_field = DofGame;  ///< depth_of_field: 1 (the game's), 0 (off), aim (off while aiming)
    bool bloom = true;             ///< bloom
    unsigned dlss_model = 0;       ///< dlss_model: the NGX render preset (K 11, L 12, M 13), 0 the automatic choice
    bool fsr1 = false;             ///< scaler: fsr1 (FSR 1 and the sharpening run) / bilinear
    bool rcas = true;              ///< sharpening: off, else on with
    int rcas_attenuation = 250;    ///< ... this RCAS attenuation in thousandths (0 the sharpest)

    bool operator==(const Values&) const = default;
};

/// The option is one of these (BbSettings::Apply sends it here).
bool Handles(std::string_view key);
/// The menu's (or the start's) value for an option, in the store's form (scripts/port_options.py). True: in use
/// from the next frame boundary (or already: the same value). False: this session cannot take it over (the row
/// then waits for a restart); nothing changes.
bool Request(std::string_view key, std::string_view value);

/// The renderer's view and its frame boundary (the GPU thread).
const Values& Render();
void TakeRender();
/// The present thread's view and its boundary.
const Values& Present();
void TakePresent();

} // namespace BbLive
