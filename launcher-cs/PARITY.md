# New launcher: parity with the Python launcher

Every option, button and behaviour of `launcher/uncharted_launcher.py` (0.3.6.68 + in-game menu line, test/menu-068
aa638afa), one line each. `[x]` = done in launcher-cs, `[~]` = partly, `[ ]` = open. New-launcher extras from the
brief are at the end (section N). Order and ids follow the native launcher's checklist (A..E) so the two can be
compared.

## A. Files, settings, command line
- [x] A1 Launcher settings: `%APPDATA%/uncharted-launcher/settings.json` (APPDATA unset: `~`), JSON indent 2, read utf-8 with BOM, atomic write (tmp + flush + rename, 5 tries 50 ms on a locked file). Unknown keys kept.
- [x] A2 Portable: `launcher_settings.json` next to the launcher = settings live there (the file being there is the switch); Game page toggle moves it both ways, on failure reverted + message.
- [x] A3 DATA_DIR = `BB_DATA_DIR` or the port folder (the folder of the launcher exe).
- [x] A4 load: `{APP_DEFAULTS, saved, store values}`; `portable` recomputed from where the file is.
- [x] A5 Old settings without `mouse_camera_vertical`: sensitivity x2.8 (0.1..10), aim x0.6 (0.25..4), camera vertical '2.0' (`%.2f`).
- [x] A6 import_game_controls: input.ini written by the in-game menu (header line) -> key./pad. bindings (default value = removed), mouse/pad switches and values taken into the settings; saved and input.ini rewritten (start-up, before play, after the game exits).
- [x] A7 write_input_ini (`BB_INPUT_CONFIG` or DATA_DIR/input.ini): header, mouse_look, sensitivities clamped `%.2f`, invert, pad_invert_y, pad_vibration, strength 0..100, walk_speed 50..100, `key.<action>` (late actions rotate_ccw/rotate_cw/walk/menu: a default key already taken stays unbound), `pad.<action>`.
- [x] A8 Store bbport.ini (`BB_CONFIG` or DATA_DIR/bbport.ini, scripts/port_options.py): migrate once (settings_version 2), load (store over defaults, invalid -> default), write only the options changed in the launcher (store_seen), read back what the in-game menu changed after the game exits. Schema generated from port_options.py (tools/export_options.py -> launcher-cs/ui/options.json, `--check`).
- [~] A9 Roles: `--play [u1|u2|u3, also /u2 -u2 --u2]` (no window, log to last_run.log; ask for the game folder when it is missing). `--run`, `--script`, `--install-update`, `--switch-version` stay with the frozen Uncharted.exe for now (the new launcher starts the game through `Uncharted.exe --run`, i.e. run.py, until the game reads its own settings).
- [x] A10 Start-up cleanup: leftover `%TEMP%/uncharted-update` removed (not when running from it); `user/cache.cleared-*` deleted on a thread.
- [x] A11 Reset all settings: two-step confirm; keeps RESET_KEEP (folders, start, languages, player name, art, trophy_game, notes_hide_after_update).
- [x] A12 Saved on every play, close, language change, art change, Steam add; close never blocked by a save error.

## B. The game's environment (game_environment + run.py) - must be identical
- [x] B1 BB_INPUT_CONFIG, BB_GAME_DIR (game_dir or the started game's folder), BB_GAME_DIR_U1/2/3 for own folders, BB_EXE, BB_SKIP_COLLECTION_MENU=1 for u1 (dropped for Collection menu), BB_USER_DIR, BB_GPU_VRAM_MIB when known.
- [x] B2 Options -> BB_* : not set by the launcher; run.py turns bbport.ini into them (port_options.environment). Same as Python.
- [x] B3 Shader lists: BB_VARIANT_SHIP, BB_KEY_LIST, BB_SHADER_LOCATIONS (title id + game code = SHA-1 of the loaded segments), BB_TILING_LIST, BB_COMPUTE_LIST; none for an unsupported version unless prep_unknown_versions with a known code.
- [x] B4 extra_env `NAME=value` split on whitespace (over everything), then PYTHONUNBUFFERED/PYTHONIOENCODING/PYTHONUTF8.
- [x] B5 Prepare-only run: BB_PREPARE_ONLY=1, BB_VARIANT_SHIP default.
- [x] B6 Equivalence test: tests/test_launcher_cs_env.py runs Python's load_settings()+game_environment() and `UnchartedLauncher --print-env` on the same folders, compares env, input.ini, settings.json, log header (as test_native_launcher_env.py did).

## C. Starting the game
- [x] C1 Checks: no shader list / unsupported version for Prepare; game folder exists; game available (own folder with eboot.bin, not a collection folder) -> message + Game page.
- [x] C2 Command: `Uncharted.exe --run` (cwd PORT_DIR, stdin null, stdout+stderr one pipe, no console window); source tree: `python run.py`.
- [x] C3 Windows job object: Stop ends run.py, the game and what it starts (next game of the collection, restart).
- [x] C4 Output: Log page (max 6000 lines) + `<saves>/last_run.log` (rotated to .1-.4) with the 3-line header; PREP lines not logged.
- [x] C5 Status parsing: 'Entering original x86-64 code' = running; STOP/ERROR/GPU crash/Fault/failed = last problem; Preparation behind/saved/marker lines; 'Shader cache at exit'; 'Switching to'.
- [x] C6 Exit: '— the game exited (code N) —', buttons back, refresh, store read back, in-game controls imported, controller detect; crash -> status + Log page + Open log folder.
- [x] C7 close_on_play: game output straight into last_run.log, launcher closes after 5 s.
- [x] C8 Window closed while the game runs: the process keeps reading the pipe until the game exits.
- [x] C9 Play / Stop with status; double-click a cover = play; Collection menu button.

## D. Pages and rows (key: values; default)
- [~] D0 Sidebar: emblem, pages, version + what's new link, update offer box, side note. (New: icon rail + labels toggle, see N.)
- [~] D1 Play: covers u1/u2/u3 (custom art + crop; selected ring; hover; dimmed when missing; Change image), banner (click = change), ready line (title, id, version, missing games, prep off / scan notes), Fullscreen toggle, Add to Steam, Desktop shortcut, Collection menu.
- [x] D2 Game: game_dir, user_dir (Browse / Open), portable; separate folders game_dir_u1/u2/u3; Console: language (23), player_name, skip_intro, unlock_chapters, unlock_rewards, skip_friends_notice. (rows from options.json where they are options)
- [~] D3 Display: fullscreen, pause_in_background, present_mode, frame_rate (+ display Hz hint), fps_limit, frame_pacing, job_threads; Resolution: window_size, render_resolution (+ small-card VRAM note), ultrawide, fov, anisotropy, full_res_textures, hires_shadows, bloom, depth_of_field, scaler, sharpening; HDR: hdr, hdr_tone, peak nits, paper white; Anti-aliasing: anti_aliasing (FSR 4 only when downloaded, FSR 4.1.1 with assets, XeSS with libxess.dll), FSR 4 files status + Download, dlss_model, aa_sharpness, character_motion; Frame generation: frame_generation, multiplier, low_latency, show_fps (perf_display); Audio: speakers.
- [~] D4 Controls: mouse_look, 4 log sliders with entry (sensitivity 0.1-10, aim 0.25-4, vertical 0.25-4, camera vertical 0.25-8), mouse_invert_y; button_prompts, xbox_style; key table 28 actions x 2 slots (capture key / mouse button / wheel / Mouse 4-5; reserved Left Alt; numpad names; x clears; one action per key), Default keys; walk_speed 50-100; 16 pad dropdowns, pad_invert_y, pad_background, Default controller buttons; Vibration: controller name/status (bb-probe --controller-info / --controller-test N), pad_vibration, strength 0-100, Detect / Test.
- [x] D5 Cheats: per game infinite health/ammo, No Reload, One-Hit Kills, Infinite Grenades, devmode, devmode_text (indented). (Shared game switcher, see N.)
- [x] D6 Trophies: game tabs, Locked/Earned/All, summary (count, %, grades), list with icons (dimmed locked, hidden masked, date), poll 1.5 s; trophy pack prepared by scripts/trophies.py.
- [~] D7 Advanced: ui_language (Automatic + 8), close_on_play, extra_env; Shader preparation: when, speed, prep_unknown_versions, status line, Prepare shaders now, Prepare again (delete marker), progress bar (PREP lines: steps, GB scan, time left); Shader cache: Clear (rename + delete on a thread), Open the saves folder; Updates: check_updates, Check for updates, Releases page, What's new; Version switcher (see E11); Reset.
- [x] D8 Log: text view, Copy, Open log folder.

## E. Other
- [x] E1 Update check (GitHub releases/latest, 15 s): newer -> offer box (Update + What's new); manual check reports errors / 'latest'; install: download zip to %TEMP%/uncharted-update, extract, new Uncharted.exe --install-update PORT PID, close.
- [x] E2 Release notes window: notes/ or docs/releases, 5 newest v*.md without DRAFT; Markdown; first start of a new version shows its notes once (notes_seen) unless notes_hide_after_update; toggle; Releases page; Close.
- [x] E3 Languages: Automatic = Windows UI language, 8 languages (launcher/uncharted_i18n*.py tables); change applies at once.
- [x] E4 Window (new: borderless 1280x800, see N).
- [x] E5 Navigation: mouse, wheel, keyboard focus (new: controller, see N).
- [x] E6 Add to Steam: steam folder (registry), userdata/*/config/shortcuts.vdf binary add/update (`Uncharted.exe --play`), close Steam first (confirm, -shutdown, wait 30 s), grid artwork from the box art, restart steam://open/games.
- [x] E7 Desktop shortcut Uncharted.lnk.
- [x] E8 Art editor: choose image (png/jpg/webp), zoom 1-3, x/y 0-1, Restore, Cancel, Save -> art_banner/art_u?/art_crops.
- [x] E9 VRAM detection (bb-gpu-capabilities --live-resolution), display refresh rate in hints.
- [x] E10 Errors as messages (page dialogs instead of message boxes).
- [x] E11 VERSION SWITCHER 1:1: release list (GitHub, newest 100, oldest 0.3.6.57, test builds switch), installed release (release.txt), Change version (confirm text, older than 0.3.6.65 note), backup in versions/<name> (one kept), Back to <kept>, Remove backups (<size>), refuse a player folder inside what moves, stage on the installation's drive, rename-only switch, move back on failure, SwitchIncomplete message, prune, restart. Port tests/test_launcher_versions.py.
- [x] E12 FSR 4 opt-in download (launcher/fsr4_opt.py) incl. the cross-drive fix (fix/fsr4-cross-drive 9889e62f).

## N. New launcher extras (brief)
- [x] N1 Borderless 1280x800, own – / ✕, opens directly at its final size (window shown only once the page has drawn).
- [x] N2 Home: big square covers, What's new card + changelog modal (external links open in the browser), quick facts, compass emblem, worn-brass buttons, dust motes.
- [x] N3 Sidebar: icons; expand shows text labels only, pushes the page (layout once, transform slide + clip reveal); choice saved in the launcher's settings file (`rail_wide`).
- [x] N4 Smoothness: only transform/opacity animate; text pre-rendered.
- [x] N5 Covers/music from the player's own game files (menu.pak BC1/BC4 untile + Drake mask; XVAG ATRAC9 via LibAtrac9; cache; fade-in; fallback our art; user art wins).
- [x] N6 Window size greyed while Fullscreen is on; render -> output -> screen chain shown.
- [x] N7 Help page: FAQ, report-a-problem zip, links as text, benchmark button.
- [-] N8 First-start setup. DEFERRED (user 11-27: skip for now).
- [x] N9 Error banners on the home page.
- [~] N10 Controller / keyboard navigation of the launcher; launcher size / text size.
- [x] N11 Prepare all three games (per-game progress, skip prepared, cancel).
- [x] N12 Shared game switcher for per-game pages (Saves, Checkpoints, Cheats, Trophies); Saves and Checkpoints pages.
- [x] N13 Offer to roll back after a failed start.
- [x] N14 Cross-launcher rollback test matrix (scripted, fake packages + throwaway copies).

## Status notes (2026-11-27, end of day 1)
- Verified by test: B1-B6 + A4-A8 (tests/test_launcher_cs_env.py: env, input.ini, settings.json, bbport.ini and log
  header identical to the Python launcher's: 356 + 170 random/edge cases, and 86 including all six real releases in
  D:\Uncharted, read only); E11 logic (launcher-cs/Tests: the cases of tests/test_launcher_versions.py that do not need
  Tk, ported, + the new launcher's own files leaving with their release); E6 shortcuts.vdf writer (round trip).
- Implemented, NOT exercised (no game start allowed today, no packaged build installed): C2-C9 (Play / Prepare / Stop /
  close-on-play / a closed window keeps reading), E1 update install, E11 a switch on a real package, N13 the roll-back
  offer, N11 Prepare all three.
- Open / partial: A9 --run/--script/--install-update stay with Uncharted.exe (the C# launcher starts run.py through it);
  D1 no banner picture and no crop/zoom editor (E8), the Fullscreen / Steam / shortcut buttons live on Display and
  Advanced instead of the home row; D3 FSR 4 download button (status only; E12 needs fsr4_opt.build_opt's SPIR-V rewrite:
  run it through Uncharted.exe --script or port it, with the cross-drive fix), the display Hz hint; D4 no typed entry
  beside the sliders; D6 Trophies; D7/E3 launcher language (the 8 translations are not ported yet: all text English);
  E6 no Steam artwork (Pillow in Python today); N5 covers/music from the game files; N7 Help page (FAQ, report zip,
  benchmark); N8 first-start setup; N10 text size applies after a restart, controller navigation is basic; N12 Saves and
  Checkpoints pages; N14 the cross-launcher roll-back matrix.

## Status notes (2026-11-27, day 2)
- Done: D6 Trophies (scripts/trophies.py ported; trophies.txt byte-identical for U1-U3, US 1.02), N12 Saves and
  Checkpoints (+ the shared game switcher; all 30 U3 test saves decode to their checkpoints), N7 Help (FAQ, report zip,
  links as text, speed check via BB_FPS_LOG), N5 covers + menu music from the player's own files (menu.pak, XVAG/ATRAC9
  via vendored LibAtrac9, cached), E12 FSR 4 download (through fsr4_opt.py --launcher, cross-drive fix included; live
  download + build verified), package step (UnchartedLauncher.exe in the zip, .NET 10 in build.yml).
- Verified with stand-in programs (launcher-cs/Tests, Stub = fake Uncharted.exe, published launcher, temp folders):
  C2-C8 Play / one pipe / exit code / Stop ends children / close-on-play log / --play, E11 version switch both ways,
  E1 the installer start. Still not run against the real game (not allowed): the UI's status lines during a real run.
- Deferred by the user: N8 first-start setup. Open: E3 translations, N14 cross-launcher rollback matrix, D3 display Hz
  hint, D4 typed slider entry, E6 Steam artwork, E8 crop editor.

## Status notes (2026-11-27, day 2 afternoon)
- E3 translations: the 8 languages (launcher-cs/ui/i18n.json from the Python launcher's and the in-game menu's tables +
  launcher-cs/i18n_launcher_cs.py for the new texts); every text node is translated as it appears.
- N14 roll-back matrix: tests/test_launcher_rollback_matrix.py, 110 checks pass (EU 1.00 and US 1.02 layouts, on E:
  with spaces in the path, downloads on C:): new -> .68 and back with .68's own switcher; .68 -> new with .68's switcher
  and with the updater; new -> .55 and back with its Update; a switch killed halfway undone by --repair. New: the switch
  journal (versions/.switch-journal.json) and RepairInterrupted at every start.

## Status notes (2026-11-27, evening)
- Hand-over: the new package's Python Uncharted.exe opens UnchartedLauncher.exe when it is there (a .68 switch or
  update lands in the new launcher at once); `--python-launcher` or UNCHARTED_PYTHON_LAUNCHER=1 keeps the old one. In
  the roll-back matrix (126 checks now).
- Accepted leftovers (user 11-27): the old updater (copy over) keeps files only the older release had, and a version
  kept in versions/ stays; harmless, noted in docs/releases/v0.4.0_DRAFT_launcher.md.
- Fullscreen resolution (feature/fullscreen 7df14710, e085f818, 9318366d): the Python side taken over unchanged;
  the C# RenderSizes matches port_options.py on 562 answers; env test 170/170 against that Python launcher.

## Status notes (2026-11-27, evening)
- D3 the display Hz hint: "Your display runs at N Hz." after the Frame rate and Frame generation hints.
- D4 typed entry: the value beside every slider is a box (Enter / leaving it: clamped, rounded to the step; Escape
  or not a number: back), the Controls page's log sliders included.
- E6 Steam artwork: Logic/SteamArt.cs (no Pillow: PNG reading, resampling, blur), from the player's own
  sce_sys/icon0.png (+ pic1.png), written only into Steam's grid folder; mean difference to the Python pictures ~1/255.
- E8 picture editor for the three covers (art_u1..3 + art_crops; zoom 1-3, focus 0-1, Choose image / click the
  picture, Restore, Cancel, Save), the crop shown on the covers. The banner picture (art_banner) has no place in this
  launcher's home page, so it is not offered.
- Tests/page_checks.ps1: the page's own checks in a hidden launcher with temporary folders (18 checks: Hz hint, the Language list of the game copy,
  slider entry, picture editor). Found and fixed on the way: an option changed on a fresh installation was lost
  (the data folder was not made).
