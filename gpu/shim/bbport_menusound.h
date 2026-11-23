// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the games' own menu sounds in the in-game menu, read from the player's game files the first time the menu
// asks for one (never shipped with the port; silent when the files are not there).
//
// Each game keeps its menu sounds in a sound bank of Sony's Scream engine, a loose file next to the other banks:
// build/main/sound1/banks/ps4/menu.bnk in Uncharted 2 and 3, common.bnk in Uncharted 1 (the same sound names among
// all its common sounds). A bank (block "SBlk"): its sounds, each a few "grains" (one kind plays a waveform at a
// volume and a rate), a table of the sounds' names, and after the block the waveforms, ATRAC9 wave files (48 kHz
// mono). The menu's sounds are looked up by name, their first waveform grain is taken (some sounds layer a second
// one: not played), decoded once on a thread of its own (LibAtrac9, src/runtime_at9wave.c) and kept as PCM.
//
// They play on audio streams of their own on the default playback device (SDL mixes them with the game's, whose
// streams are not touched): a few voices, so a sound can start while another still rings.
#pragma once

namespace BbMenuSound {

/// What happened in the menu, in the order one is preferred when several happen in one frame.
enum Kind : int {
    Move,   ///< the cursor went to another row or button
    Back,   ///< a list or a question was closed without a choice
    Select, ///< a row or a button was activated
    Change, ///< a value was stepped left or right
    Page,   ///< another page
    Close,  ///< the menu closed
    Open,   ///< the menu opened
    KindCount
};

/// Asks for a sound for this frame (the overlay's thread). Nothing is read or played while the Menu sounds option
/// is at 0 %.
void Play(Kind kind);
/// Plays the frame's preferred sound, if one was asked for: once per frame of the open menu, and right after Play
/// where no frame follows (the menu closing).
void EndFrame();

} // namespace BbMenuSound
