![Paper Mario: The Thousand-Year Door — STV-2000 cover: an original paper-craft illustration of a paper doorway ajar with golden light, seven glowing paper stars above it, paper hills, clouds and sun, with the title "Thousand Year Door" on a paper banner — no characters, no logos](cover.webp)

# Paper Mario: The Thousand-Year Door — STV-2000 / EmuELEC

Native port of *Paper Mario: The Thousand-Year Door* (GameCube), adapted for
the **STV-2000** TV box: Amlogic S905W, EmuELEC 4.3, Mali-450, 1 GB of RAM.

> **Leia em português:** [README.pt-BR.md](README.pt-BR.md)
>
> **Cover art:** original paper-craft illustration made for this repo. No
> characters, no logos, no game assets — a paper doorway, seven
> paper stars, paper hills, clouds and sun, with the title
> "Thousand Year Door" on a paper banner.

## What this repo is — and what it is not

**It is:**

- the STV-2000 adaptation layer for a TTYD native port that already
  existed: `launch.sh`, the EmulationStation entry in
  `ports/paper-mario-ttyd/`, the GameSir Nova Lite controller config, and
  the shared bootstrap `ports/emuelec_port_env.sh` (GL4ES / Mali-450,
  .NET runtimes, ALSA / EmulationStation lifecycle);
- the step-by-step install guide for an identical box;
- the STV build source — [`patches/stv.patch`](patches/stv.patch)
  (69 files changed against upstream Paper Cut commit `689aaff`) and
  the new SDL2/GLES2 backend in
  [`port/src/headless/stv/`](port/src/headless/stv/) — so you can build
  the `ttyd-us` binary yourself; see
  [docs/BUILDING-STV.md](docs/BUILDING-STV.md) (also in Portuguese:
  [docs/BUILDING-STV.pt-BR.md](docs/BUILDING-STV.pt-BR.md)).
  ✅ The build guide's toolchain and configure values are now
  confirmed (Zig 0.14.1 / Clang 19.1.7 / LLD 19.1.7 — a sanitized
  copy of the toolchain file is in
  `toolchains/zig-arm64.cmake.example` — and the include paths
  `STV_SDL_INCLUDE` / `STV_KHR_INCLUDE`, recovered from Antigravity
  session history), and the ISO extraction script is in the repo
  (sanitized, `tools/stream_iso_data.py`). The only remaining gap
  is an end-to-end rebuild to verify the recipe;
- a manifest with the SHA-256 hashes of the box files, so you can verify
  your own copy.

**It is not, and will never contain:**

- the game, the ISO, or the disc data extracted from it (`data/files`,
  `data/sys`);
- the `ttyd-us` binary or the `rel/*.so` modules — build them from
  source with [docs/BUILDING-STV.md](docs/BUILDING-STV.md);
- saves, trace logs, or binary backups;
- the full upstream Paper Cut source — it is not in this repo, clone
  it yourself (see the build guide). What is here is the STV
  *adaptation* of that source (the patch and the new backend), not the
  whole port.

Without your own game files, nothing here runs on its own. That is
intentional.

## Tested hardware

| Item | Value |
| --- | --- |
| Box | STV-2000 (TV box) |
| SoC | Amlogic S905W rev e (Gxbb) |
| CPU | 4x Cortex-A53, AArch64 |
| GPU | Mali-450 MP, `/dev/mali`, no `/dev/dri` |
| RAM | 1 GB total, 833 MiB usable |
| System | EmuELEC 4.3 / CoreELEC 9.2, Linux kernel 3.14.29 |
| Video | SDL `mali`, OpenGL ES 2.0, 1280x720 output, EFB 640x480 |
| Audio | ALSA `plughw:0,0` |
| Controller | GameSir Nova Lite XInput |
| Storage | `/storage` 1.9 GB (537 MB free on the source box), `/storage/roms` 10.6 GB |

The binary used on the box is a 64-bit ARM aarch64 ELF, dynamically linked
against `libSDL2` and `libGLESv2`, with `debug_info`, not stripped. It is
not an x86_64 build and does not run under Box64 — it is native ARM.

## Layout

```
.
├── README.md
├── README.pt-BR.md
├── LICENSE
├── .gitignore
├── install.sh                     # installs only the adaptation, on the box
├── cover.webp                     # original paper-craft cover art
├── docs/
│   ├── BUILDING-STV.md            # how to build ttyd-us from source (EN)
│   ├── BUILDING-STV.pt-BR.md      # como compilar o ttyd-us (pt-BR)
│   └── MANIFEST.md                # box files NOT in this repo, with SHA-256
├── patches/
│   └── stv.patch                  # STV changes vs upstream Paper Cut 689aaff (69 files)
├── toolchains/
│   └── zig-arm64.cmake.example    # sanitized ARM64 cross toolchain (Zig 0.14.1 / Clang 19.1.7)
├── tools/
│   ├── stream_iso_data.py         # sanitized ISO extraction script (streams FST + boot.bin over SSH)
│   └── stv-packager/              # Rust CLI packager: ISO -> pendrive-ready folder (see below)
├── port/
│   └── src/headless/stv/          # new SDL2/GLES2 backend (stv_gx.c, stv_sdl2.c, ...)
└── ports/
    ├── emuelec_port_env.sh        # shared bootstrap (GL4ES, .NET, ALSA/ES)
    └── paper-mario-ttyd/
        ├── launch.sh              # launches ttyd-us with the STV-2000 environment
        ├── gamecontrollerdb.txt   # GameSir Nova Lite XInput
        └── ports-script.sh        # EmulationStation entry ("Paper Mario - The Thousand-Year Door.sh")
```

On the box, the paths are:

| File in this repo | Destination on the box |
| --- | --- |
| `ports/paper-mario-ttyd/launch.sh` | `/storage/.local/ports/paper-mario-ttyd/launch.sh` |
| `ports/paper-mario-ttyd/gamecontrollerdb.txt` | `/storage/.local/ports/paper-mario-ttyd/gamecontrollerdb.txt` |
| `ports/paper-mario-ttyd/ports-script.sh` | `/storage/roms/ports_scripts/Paper Mario - The Thousand-Year Door.sh` |
| `ports/emuelec_port_env.sh` | `/storage/.local/ports/emuelec_port_env.sh` |

Files you need on the box, **outside** this repo:

| File | Location on the box |
| --- | --- |
| `ttyd-us` | `/storage/.local/ports/paper-mario-ttyd/ttyd-us` |
| `rel/*.so` (29 modules, e.g. `gor.so`) | `/storage/.local/ports/paper-mario-ttyd/rel/` |
| Disc data extracted from your own copy (591.8 MB, 3,205 files) | `/storage/roms/ports/paper-mario-ttyd/data/` (`files/` + `sys/`) |
| Saves | `/storage/.local/ports/paper-mario-ttyd/saves/` (created by `launch.sh`) |

## Prerequisites

1. An STV-2000 / S905W box running EmuELEC 4.3, with SSH enabled
   (`root` user, on the local network).
2. Your own copy of *Paper Mario: The Thousand-Year Door* (GameCube, US
   version) and its extracted data in
   `/storage/roms/ports/paper-mario-ttyd/data/`, with the `files/` and
   `sys/` folders. No game data is distributed here.
3. Your own `ttyd-us` (ARM aarch64) and `rel/*.so` modules, built from
   the Paper Cut source plus the STV patch in this repo — see
   [docs/BUILDING-STV.md](docs/BUILDING-STV.md) — placed in
   `/storage/.local/ports/paper-mario-ttyd/`. `launch.sh` checks for
   `ttyd-us`, `gamecontrollerdb.txt` and `rel/gor.so` before running, and
   aborts if any is missing.
4. A compatible controller — the included mapping is for the GameSir Nova
   Lite. Another controller needs another line in `gamecontrollerdb.txt`.

## Installation

On the box, over SSH:

```sh
# 1. Copy this repo onto the box (or just the ports/ folder)
# 2. From the repo root, run the installer:
sh install.sh

# To see what would happen, without changing anything:
sh install.sh --dry-run
```

`install.sh` only copies the adaptation files. It **checks first** that
`ttyd-us`, `rel/gor.so` and `data/files` + `data/sys` already exist on the
box, and aborts if any is missing — it does not copy, download or generate
any game data. Existing files are backed up as `.bak-<timestamp>` before
being replaced.

Manual install, if you prefer:

```sh
cp ports/paper-mario-ttyd/launch.sh /storage/.local/ports/paper-mario-ttyd/launch.sh
cp ports/paper-mario-ttyd/gamecontrollerdb.txt /storage/.local/ports/paper-mario-ttyd/gamecontrollerdb.txt
cp ports/paper-mario-ttyd/ports-script.sh "/storage/roms/ports_scripts/Paper Mario - The Thousand-Year Door.sh"
cp ports/emuelec_port_env.sh /storage/.local/ports/emuelec_port_env.sh
chmod +x /storage/.local/ports/paper-mario-ttyd/launch.sh
```

Then open the game from the Ports menu in EmulationStation. The log is at
`/tmp/stv-paper-mario-ttyd-ports.log`.

## The packager — easiest way to prepare a game folder

`tools/stv-packager/` is a small Rust CLI (no GUI yet, no AI, no network,
no SSH) that prepares a game folder from your own ISO, ready to carry on
a pendrive to the box:

```sh
cd tools/stv-packager
cargo run -- "<ISO>" <OUTPUT> [--binary-dir DIR]
```

It validates that the ISO is the US version (G8ME01) and refuses any other
disc, extracts `data/files/` + `data/sys/`, and builds the output folder
with the port scripts and a `COMO-COPIAR.txt` / `HOW-TO-COPY.txt` telling
you where to copy each part on the box. Generic controllers work as-is —
EmuELEC already understands them. With `--binary-dir` (a folder holding
your own built `ttyd-us` and `rel/*.so`) it copies the binary in too;
without it, it still prepares data + scripts and warns that the binary
is still needed (see `docs/BUILDING-STV.md`). Full details in
`tools/stv-packager/README.md`.

## Environment variables

All of them can be set before running `launch.sh`:

| Variable | Default | Effect |
| --- | --- | --- |
| `TTYD_DATA_DIR` | `/storage/roms/ports/paper-mario-ttyd/data` | Folder with `files/` and `sys/` extracted from the disc |
| `TTYD_USER_DIR` | `<port>/saves` | Save folder |
| `TTYD_STV_30FPS` | `1` | 30 FPS cap |
| `TTYD_STV_WALL_AUDIO` | `1` | STV “wall” audio on; `0` turns it off |
| `SDL_AUDIODRIVER` | `alsa` | SDL audio driver |
| `AUDIODEV` | `plughw:0,0` | ALSA device |

`launch.sh` also sets, fixed: `SDL_VIDEODRIVER=mali`, clears
`SDL_VIDEO_GL_DRIVER` and `SDL_VIDEO_EGL_DRIVER`, and exports the
controller config from `gamecontrollerdb.txt`.

## Dialogue trace mode

To debug dialogues, create the empty `.capture-dialog` marker in the port
folder and run the game once:

```sh
touch /storage/.local/ports/paper-mario-ttyd/.capture-dialog
```

On the next run, `launch.sh` writes the log to
`dialog-<YYYYMMDD_HHMMSS>.log` inside the port folder, with
`TTYD_TRACE_DIALOG=1 TTYD_TRACE=2 TTYD_TRACE_EVERY=180 TTYD_STV_DEBUG=1`,
and removes the marker. Trace logs do **not** go into the repo.

## History — November 27–28, 2026

The adaptation was iterated on the box over two days, and that iteration
is part of what this repo documents:

- **Nov 27, 15:23–20:51:** 5 `ttyd-us` builds (~44.8 MB each, suffixes
  `.69fbd4b`, `.7e1d4a5`, `.4e3c024a`, `.5a99d70d`, `.64dd75de`) and 3
  versions of `launch.sh`, including `launch.sh.before-dialog`.
- **Nov 27, 17:00:** dialogue fix in the `gor.so` module — the file went
  from 2,325,192 bytes (`gor.so.before-dialog-fix`, 13:15) to 2,325,304
  bytes (`gor.so`, 17:00). Two dialogue trace logs were generated that day
  (`dialog-20261127_164840.log`, `dialog-20261127_170615.log`).
- **Nov 28, 10:46:** current `ttyd-us` build, 44,221,744 bytes, SHA-256
  `7c6685c4fdc1a506921f6ff514f66af9126d165162e094e58a33180a68a91e51`
  (see [docs/MANIFEST.md](docs/MANIFEST.md)).

The box trace logs record 60.0 fps in the opening frames, at 1280x720
output and 640x480 EFB, on OpenGL ES 2.0 / Mali-450 MP. That is a trace
measurement, not a performance promise — the default launch is the 30 FPS
cap (`TTYD_STV_30FPS=1`).

## License and legal notice

The scripts in this repo are under the MIT license — see [LICENSE](LICENSE).

*Paper Mario: The Thousand-Year Door* is property of Nintendo. This repo
is not affiliated with Nintendo or with the TTYD decompilation /
recompilation project, does not distribute the game or any of its files,
and only works with a copy legally obtained by you. Use at your own risk.
