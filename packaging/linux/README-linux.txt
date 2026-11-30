Uncharted: The Nathan Drake Collection for Linux (first test builds)
====================================================================

A native port: the original PS4 game code runs directly on Linux. No game files are included: you need
your own decrypted dump of the collection (CUSA02343, CUSA02320, ...; the folder with eboot.bin,
big2-ps4_Shipping.elf, big3-ps4_Shipping.elf, sce_sys, u1data, u2data, u3data).

This is an early build: FSR (no DLSS, no Reflex), tested so far only on software
Vulkan (lavapipe) in a virtual machine.

Packages (Arch, CachyOS, EndeavourOS)
    sudo pacman -S --needed python sdl3 ffmpeg vulkan-icd-loader fmt protobuf miniupnpc xxhash zydis zstd webkit2gtk-4.1
plus the Vulkan driver of your card (vulkan-radeon, nvidia-utils, vulkan-intel).

Starting
    tar -xf uncharted-linux.tar.zst && cd uncharted-linux
    ./uncharted-launcher       the launcher: choose the game folder on the Game page, then PLAY
or without it:
    BB_GAME_DIR="/path/to/CUSA02343" ./play.sh u3      (the first time; the folder is remembered)
    ./play.sh u1 | u2 | u3
The run's output goes to user/last_run.log; saves to user/savedata.

Settings: bbport.ini next to play.sh, one "name = value" per line, for example
    fullscreen = 1
    window_size = 3440x1440     (in fullscreen this build uses the window size: set it to your screen's)
    frame_rate = 120
    fps_limit = 0
    upscaler = fsr3
The names and values: scripts/port_options.py (the same options as the Windows launcher's).

Straight into play (a checkpoint, practice mode, saves not changed):
    BB_START_CHECKPOINT=14d77ec3 ./play.sh u3       (U3 #18, the market)
U3 needs a profile (a save of U3 already made) for that; on a new install start once normally first.
