# Uncharted launcher (C#)

The new launcher of the Uncharted PC port: a page (`ui/`, plain HTML/CSS/JS) in a window. On Windows the page runs in
Microsoft Edge WebView2 inside our own frameless window; on Linux in Photino (WebKitGTK). It replaces the Python/Tk
launcher (`launcher/uncharted_launcher.py`); `PARITY.md` lists every option and button of that one and what is done.

- `App/` the window, the page's messages (`Backend*.cs`), `--play` without a window.
- `Logic/` settings (`settings.json`, `bbport.ini`, `input.ini`), game folders, shader preparation status, the game's
  environment, starting the game. No window code.
- `ui/` the page. `ui/options.json` and `ui/launcher_tables.json` are generated from `scripts/port_options.py` and
  `launcher/uncharted_launcher.py` by `tools/export_options.py` (`--check` tells when they are out of date): the options
  are defined once, in the Python, for the launcher, run.py and the in-game menu.
- `build.ps1` publishes one self-contained file per system.

Tests: `python tests/test_launcher_cs_env.py` (the environment, input.ini, settings.json, bbport.ini and log header the
C# launcher makes are compared with the Python launcher's, for hundreds of settings files).

## Licence and credit

This launcher is a separate program under the GNU General Public License, version 3 or later (`LICENSE`). Its window
code is taken from the **Triforce launcher** (https://git.triforceproject.com/triforce/source, `launcher/`,
GPL-3.0-or-later): `App/Host/IHost.cs`, `App/Host/WinHost.cs`, `App/Host/LinuxHost.cs`, `App/Content.cs`, `App/Log.cs`,
`app.manifest`, and the start-up and message pattern of `App/Program.cs` and `App/Backend.cs`, adapted (our changes are
marked "(Uncharted)" in those files). The logic ports the Uncharted port's own Python launcher (GPL-2.0-or-later). No
game files or anything made from them are part of this program: the covers are our own drawings.
