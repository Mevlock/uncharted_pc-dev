#!/usr/bin/env bash
# Builds dist/uncharted-windows/ (and dist/uncharted-windows.zip): Uncharted.exe (the launcher,
# frozen with PyInstaller so players need no Python), Play Uncharted.exe, bb-probe.exe with the
# MSYS2 CLANG64 DLLs it needs, the preparation scripts and run.py. Run from an MSYS2 CLANG64
# shell after `bash build.sh`. Freezing uses a Windows Python 3.10+ (python.org; WINPYTHON
# overrides) and a private venv in out/pyenv with PyInstaller and Pillow.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source ./msys2-env.sh
[[ -f out/bb-probe.exe && -f out/bb-gpu-capabilities.exe && -f out/bb-play.exe ]] || { echo 'Build first: bash build.sh' >&2; exit 1; }

# A Windows Python (not MSYS2's) for PyInstaller.
python=${WINPYTHON:-}
if [[ -z $python ]]; then
    for candidate in /c/Python3*/python.exe "${LOCALAPPDATA:-/c/Users/$USER/AppData/Local}"/Programs/Python/Python3*/python.exe; do
        [[ -x $candidate ]] && python=$candidate
    done
fi
[[ -n $python ]] || { echo 'Need a Windows Python 3 (python.org) or WINPYTHON=path\to\python.exe' >&2; exit 1; }
# Windows Python needs USERPROFILE (some MSYS2 shells start without it).
export USERPROFILE=${USERPROFILE:-$(cygpath -w "/c/Users/$(id -un)")}
if [[ ! -x out/pyenv/Scripts/python.exe ]]; then
    "$python" -m venv out/pyenv
fi
out/pyenv/Scripts/python.exe -m pip install -q --disable-pip-version-check pyinstaller pillow iced-x86
# The scripts run inside Uncharted.exe (--script): the standard modules they import come along.
hidden=()
for module in argparse base64 collections hashlib json re shutil struct tempfile zlib ctypes.wintypes cheats port_options privacy \
              uncharted_art uncharted_fonts uncharted_i18n uncharted_widgets bbport_steam fsr4_opt PIL.ImageTk iced_x86; do
    hidden+=(--hidden-import "$module")
done
out/pyenv/Scripts/python.exe -m PyInstaller --noconfirm --clean --log-level WARN --windowed \
    --name Uncharted --icon "$(cygpath -w "$PWD/launcher/uncharted.ico")" --distpath out/pyi-dist \
    --workpath out/pyi-work --specpath out/pyi-work --paths "$(cygpath -w "$PWD/scripts")" \
    --paths "$(cygpath -w "$PWD/launcher")" \
    --add-data "$(cygpath -w "$PWD/launcher/fonts");fonts" \
    --add-data "$(cygpath -w "$PWD/launcher/covers");covers" \
    "${hidden[@]}" \
    "$(cygpath -w "$PWD/launcher/uncharted_launcher.py")"

# The package is assembled in a fresh staging folder and zipped from there; dist/uncharted-windows
# (a playable copy that may hold saves and settings) is only refreshed afterwards.
# The top-level entries placed here are listed in PROGRAM_FILES (launcher/uncharted_launcher.py): what the
# launcher's version switch moves out when it changes the installed release.
dest=out/stage/uncharted-windows
rm -rf -- out/stage
mkdir -p "$dest/bin" "$dest/launcher" "$dest/scripts"
cp -r out/pyi-dist/Uncharted/. "$dest/"
llvm-strip -o "$dest/Play Uncharted.exe" out/bb-play.exe
cp launcher/uncharted.ico launcher/uncharted.png "$dest/launcher/"
# The executables without debug information (out/ keeps the symbols for crash reports).
for exe in bb-probe.exe bb-gpu-capabilities.exe; do
    llvm-strip --strip-debug -o "$dest/bin/$exe" "out/$exe"
done
# Every DLL the executables load from the CLANG64 tree (SDL3, FFmpeg, Vulkan loader, ...).
ldd "$dest/bin/bb-probe.exe" "$dest/bin/bb-gpu-capabilities.exe" |
    awk '/\/clang64\/bin\// {print $3}' | sort -u | while read -r dll; do
        cp -u "$dll" "$dest/bin/"
    done
# The paper of the in-game menu's Journal style, read by bb-probe from its own folder (the overlay's
# TakeJournalPaper; its licence: packaging/windows/licenses/journal-paper-LICENSE.txt, shipped below).
cp gpu/shim/assets/journal_paper.png "$dest/bin/"
# Only what run.py runs to prepare a game (Bloodborne's patch and mod tools stay out).
cp scripts/prepare.py scripts/link_modules.py scripts/link_libc.py scripts/content_profile.py scripts/trophies.py scripts/isa_rewrite.py scripts/game_languages.py "$dest/scripts/"
# The FSR 4 download and build, for the new launcher (it runs this through Uncharted.exe --script).
cp launcher/fsr4_opt.py "$dest/scripts/"
cp run.py LICENSE "$dest/"
# Shader preparation: the variant lists, pipeline keys and shader location indexes per release.
cp -r shaders "$dest/"
# The commit this build is made from: the launcher writes it at the top of last_run.log.
git rev-parse --short HEAD > "$dest/commit.txt" 2>/dev/null || rm -f "$dest/commit.txt"
# The exact release of a build made for a tag (GitHub Actions, as v0.3.6.65.1-test): the launcher's version switch
# tells a test build's backup from the release with the same number by it (RELEASE_FILE).
if [ "${GITHUB_REF_TYPE:-}" = tag ] && [ -n "${GITHUB_REF_NAME:-}" ]; then
    printf '%s\n' "$GITHUB_REF_NAME" > "$dest/release.txt"
fi
cp packaging/windows/README-Uncharted.txt "$dest/README.txt"
# The new launcher (launcher-cs, C# + WebView2, GPL-3.0-or-later; its window code is the Triforce launcher's): one
# self-contained UnchartedLauncher.exe next to Uncharted.exe, which stays for run.py (--run), --install-update and the
# FSR 4 build. Its version is the port's tag (v0.4.0), else the Python launcher's VERSION. UNCHARTED_SKIP_CS=1 leaves
# it out (a build without the .NET SDK).
if [ "${UNCHARTED_SKIP_CS:-0}" != 1 ]; then
    # (the tag only for a tag build: a manual run of the workflow on a branch has the branch's name there)
    cs_version=v$(sed -n "s/^VERSION = '\([^']*\)'.*/\1/p" launcher/uncharted_launcher.py)
    if [ "${GITHUB_REF_TYPE:-}" = tag ] && [ -n "${GITHUB_REF_NAME:-}" ]; then cs_version=$GITHUB_REF_NAME; fi
    powershell -NoProfile -ExecutionPolicy Bypass -File launcher-cs/build.ps1 -Version "$cs_version" -Rid win-x64
    cp launcher-cs/out/UnchartedLauncher.exe "$dest/"
    mkdir -p "$dest/licenses"
    cp launcher-cs/LICENSE "$dest/licenses/UnchartedLauncher-GPL-3.0.txt"
    cp launcher-cs/README.md "$dest/licenses/UnchartedLauncher-README.md"
fi
# The newest release notes (the launcher's What's new window): the five newest docs/releases/v*.md.
mkdir -p "$dest/notes"
ls docs/releases/v*.md | grep -vi draft | sort -V | tail -5 | while read -r note; do cp "$note" "$dest/notes/"; done
mkdir -p "$dest/licenses"
cp packaging/windows/licenses/*.txt "$dest/licenses/" 2>/dev/null || true
# FSR 4 (the v07 INT8 model) is not packaged: the launcher downloads it on the player's request from the
# third party that published it and builds fsr4_shaders/opt/ there with the open-source spirv-cross and
# glslangValidator shipped here (launcher/fsr4_opt.py).
for exe in spirv-cross.exe glslangValidator.exe; do
    cp "/clang64/bin/$exe" "$dest/bin/"
done
ldd "$dest/bin/spirv-cross.exe" "$dest/bin/glslangValidator.exe" |
    awk '/\/clang64\/bin\// {print $3}' | sort -u | while read -r dll; do
        cp -u "$dll" "$dest/bin/"
    done
for licence in glslang/LICENSE.txt spirv-cross/LICENSE spirv-tools/LICENSE; do
    cp "/clang64/share/licenses/$licence" "$dest/licenses/${licence%%/*}-LICENSE.txt"
done
# DLSS and DLSS Frame Generation (NVIDIA RTX): the MSVC-built bridge and NVIDIA's runtimes, next
# to bb-probe.exe (packaging/windows/build_dlss.sh). Without them those options stay unavailable.
if [[ -f out/bbport_dlss.dll && -f out/nvngx_dlss.dll ]]; then
    cp out/bbport_dlss.dll out/nvngx_dlss.dll "$dest/bin/"
    if [[ -f out/nvngx_dlssg.dll ]]; then cp out/nvngx_dlssg.dll "$dest/bin/"; fi
    cp out/NVIDIA-DLSS-LICENSE.txt "$dest/licenses/"
    # The bridge's PCLStats part is built from the Reflex SDK's pclstats.h (NVIDIA's SDK licence).
    if [[ -f out/NVIDIA-REFLEX-LICENSE.txt ]]; then cp out/NVIDIA-REFLEX-LICENSE.txt "$dest/licenses/"; fi
    cp gpu/dlss_bridge/LICENSE.txt "$dest/licenses/bbport_dlss-LICENSE.txt"
else
    echo "DLSS bridge not built (packaging/windows/build_dlss.sh): no DLSS in this package" >&2
fi
# Intel XeSS (any GPU): Intel's libxess.dll next to bb-probe.exe (packaging/windows/fetch_xess.sh).
# Without it the XeSS option stays hidden.
if [[ -f out/libxess.dll && -f out/Intel-XeSS-LICENSE.txt ]]; then
    cp out/libxess.dll "$dest/bin/"
    cp out/Intel-XeSS-LICENSE.txt out/Intel-XeSS-third-party-programs.txt "$dest/licenses/"
else
    echo "XeSS not fetched (packaging/windows/fetch_xess.sh): no XeSS in this package" >&2
fi
for license in gpu/third_party/wepoll/LICENSE:wepoll gpu/third_party/httplib/LICENSE:cpp-httplib; do
    if [[ -f ${license%%:*} ]]; then cp "${license%%:*}" "$dest/licenses/${license##*:}-LICENSE.txt"; fi
done
for package in protobuf abseil-cpp openssl miniupnpc zlib; do
    license=/clang64/share/licenses/$package/LICENSE
    if [[ -f $license ]]; then cp "$license" "$dest/licenses/$package-LICENSE.txt"; fi
done
find "$dest" -name __pycache__ -prune -exec rm -r {} +
mkdir -p dist
rm -f dist/uncharted-windows.zip
# Python's zip writer: forward slashes in the entry names (Compress-Archive wrote backslashes,
# which unzip tools outside Windows warn about or unpack into one flat folder).
out/pyenv/Scripts/python.exe -c "import shutil, sys; shutil.make_archive(sys.argv[1], 'zip', sys.argv[2], 'uncharted-windows')" \
    "$(cygpath -w "$PWD/dist/uncharted-windows")" "$(cygpath -w "$PWD/out/stage")"

# Refresh dist/uncharted-windows, keeping what players create there (saves, settings), and only
# while nothing runs from it: deleting a running launcher's files breaks it.
play=dist/uncharted-windows
running=$(powershell -NoProfile -Command \
    "@(Get-Process | Where-Object { \$_.Path -like '$(cygpath -w "$PWD/$play")\\*' }).Count" | tr -d '\r')
if [[ ${running:-0} != 0 ]]; then
    echo "dist/uncharted-windows is in use ($running processes): not refreshed; the zip is ready." >&2
else
    mkdir -p "$play"
    find "$play" -mindepth 1 -maxdepth 1 ! -name user ! -name out ! -name art ! -name bbport.ini \
        ! -name input.ini ! -name last_run.log -exec rm -rf {} +
    cp -r "$dest/." "$play/"
fi
du -sh "$dest" dist/uncharted-windows.zip
