# Status of this fork (December 2026, 0.3.6.70.1)

What is in the current release, what is being worked on, and what is known to be open. The previous version of
this page (October, 0.3.6.30) is in the git history. Everything here is GPL like the rest of the port.

## Where things are
| | |
|---|---|
| Releases | [Releases page](https://github.com/Mevlock/uncharted_pc-dev/releases). The launcher offers each new release itself and can go back or forward between releases (Change version). Test builds are marked pre-release and only show with *Show test builds*. |
| Release notes | `docs/releases/<version>.md`, one per release, newest first inside each file. |
| Branches | `dev` (the default branch) holds the front page and these documents. Each release is built by GitHub Actions from its own release branch (`release/0.3.6.70`, `hotfix/0.3.6.70.1`). The native renderer is developed separately and is not in any release yet. |
| Building | MSYS2 CLANG64: `bash build.sh`, then `bash packaging/windows/package.sh`. Release builds are profile-guided. |

## In the release (0.3.6.70.1)
Highlights since the last update of this page; every detail is in the release notes.

- **Upscaling and anti-aliasing reworked (0.3.6.57):** the game camera carries the jitter, FSR gets the real
  near/far planes, the games' own TAA keeps its history (no shimmer on still pictures), and in Uncharted 2 and 3 the
  anti-aliasing runs before depth of field, bloom and motion blur. FSR 3.1/4 at Quality to Performance really
  render the scene at the smaller size (0.3.6.68).
- **HDR10 (experimental, 0.3.6.57):** paper white, peak brightness and three tone mappings.
- **The in-game menu and the new launcher (0.3.6.69 test builds, released in 0.3.6.70):** every setting while you
  play; launcher pages for Saves, Checkpoints, Trophies and Help, Continue, a benchmark and crash report zips.
- **Shader cache in one file (0.3.6.68):** loads in about 0.1 s instead of opening ~30,000 files.
- **Small graphics cards (0.3.6.70):** far fewer texture rebuilds and hitches on 4 and 6 GB cards.
- **Faster checkpoint starts (0.3.6.70)** and faster game starts (0.3.6.57).
- **Low latency:** NVIDIA Reflex and AMD Anti-Lag 2 (0.3.6.48).
- **Frame pacing** (optional, 0.3.6.65): currently enabled on NVIDIA RTX 50 desktop cards only.
- **Input:** new mouse look (the same speed at every frame rate), the mouse in the menus, keyboard / Xbox / Nintendo
  prompts, controls in the in-game menu.
- **More game versions:** 1.00 and 1.02 of the EU, US, EU/Russian and Spanish collection, and the EU single-game
  releases (CUSA03280, CUSA03281, CUSA03282).
- **Crash fixes** in all three games, including many "graphics device lost" causes on NVIDIA (0.3.6.70, 0.3.6.70.1).

## In progress: the native renderer
**What:** today the game code runs natively, but its graphics go through a translation layer from shadPS4: every
frame, the game's PS4 graphics command stream is decoded and turned into Vulkan calls. The native renderer replaces
that layer. The port reads what the game wants to draw directly from the game's own data (the work items the game
builds for the GPU) and records it into its own Vulkan resources, without decoding the PS4 command stream.

**Why:** speed. In busy scenes the processor-side translation is what limits the frame rate, not the graphics card.
A renderer that does less work per draw, and later can spread that work across more threads, is the way past that
limit. Every design step is judged by how fast the finished port will run.

**How it is checked:** it is built in stages. Each stage has to pass before the next starts:
- picture comparisons against the current renderer at fixed frames;
- correctness checks that must stay at zero (for example, no object reading data from the wrong frame);
- scripted tours of checkpoints across the game;
- independent code reviews at each milestone.

**Where it is:** Uncharted 3 first. Ordinary draws and character skinning run natively. The next stage cuts the
remaining per-draw preparation work. Cloth and the last pieces still handled by the translation layer follow.
Uncharted 1 and 2 come after Uncharted 3.

**When:** it ships when it is complete and runs better than the current releases, 1% lows included. There is no
date. Until then the releases keep the current renderer, and fixes keep coming for it.

## Known open issues
- **"Graphics device lost":** many causes are fixed; if you still see it, please attach the report zip from the
  launcher's Help page.
- **HDR** is experimental: tested on few monitors and graphics cards.
- **Frame pacing** works only on NVIDIA RTX 50 desktop cards for now; other cards behave as Off until it has been
  tested there.
- **AMD Anti-Lag 2** has not been tried on Radeon cards by us yet; reports are welcome.
- Updating with an older version's Update button can leave unused files of the old release in the folder; Change
  version leaves none.
- Frame rates above 120 are experimental.
- Not port bugs: the cyan sheen on Uncharted 1's pistol slide is in the original game too
  (`docs/bug_reports/2026-10-26_u1_pistol_blue_rectangle.md`); Uncharted 3's stepped sun shadow edges are the game's own
  shadow resolution (optional *Sun shadows: High* and *soft edges* since 0.3.6.70).

## Testing
- Scripted runs load fixed saves, replay recorded routes and measure frame times; A/B comparisons alternate the builds.
- Checkpoint tours across all three games look for crashes, dark or flashing pictures and graphics validation errors.
- Before every release: a short run of each game on both the EU and US versions.
