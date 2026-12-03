# Building the STV-2000 port of Paper Mario: The Thousand-Year Door

> **Leia em português:** [BUILDING-STV.pt-BR.md](BUILDING-STV.pt-BR.md)

This guide explains how to build the `ttyd-us` binary and the `rel/*.so`
modules for the STV-2000 from source. It is the missing half of this repo:
the install guide in the [README](../README.md) covers the adaptation
scripts, this guide covers building the game binary itself.

## Read this first — honest warning

**This repo alone does not build the game.** It contains the STV-2000
adaptation (the patch and the new backend sources), but not the game
itself. To build you need three things that are not here:

1. the upstream **Paper Cut** source (see below);
2. **your own legally obtained copy** of *Paper Mario: The Thousand-Year
   Door* (GameCube, US version, `G8ME01`) — the game data and the disc
   image are never distributed here;
3. **an ARM64 Clang cross-compilation toolchain for the S905W.**
   The toolchain used for the November 28, 2026 build is now
   **identified and confirmed from the toolchain file itself: Zig
   0.14.1, Clang 19.1.7 and LLD 19.1.7**, via `work/zig-arm64.cmake`
   — a sanitized copy is in this repo at
   [`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example)
   (the original contained the author's literal Windows paths, so it
   is published as an example with a `<WORK>` placeholder — adjust it
   to your own `work/` folder). It uses the wrappers
   `aarch64-clang.exe` / `aarch64-clang++.exe` in `work/bin/`,
   targets `aarch64-linux-gnu.2.29` with `-mcpu=cortex_a53`, and
   sets **no `CMAKE_SYSROOT`** — Zig supplies the glibc 2.29
   headers/libs from its own distribution. The target SDL2/GLESv2
   libraries live in `work/link-libs`. The full `cmake` configure
   command is now **confirmed from Antigravity session history**:
   the configure command was run on November 27, 2026 at 17:09:51Z,
   and `work/build-stv/CMakeCache.txt` was read on November 28,
   2026 at 22:14:06Z — and the recovered values are the same as the
   earlier reconstruction (`STV_SDL_INCLUDE` =
   `$PROJECT/toolchains/sm64-include`,
   `STV_KHR_INCLUDE` =
   `$PROJECT/toolchains/sm64-zig/smoke/khr`). The command has still
   not been re-run end-to-end. See step 5 and
   [Toolchain — confirmed from the file](#toolchain--confirmed-from-the-file)
   below.

If you only want to *install* an already-built `ttyd-us` on an identical
box, you do not need this guide — follow the [README](../README.md)
instead.

## Upstream credit

The port is built on **Paper Cut** by LLCOOLT, a native port of *Paper
Mario: The Thousand-Year Door* (GameCube) to Windows, macOS, Linux, iOS
and Android:

- Upstream repo: <https://github.com/LLCOOLT/paper-cut>
- Decompilation it is based on: <https://github.com/LLCOOLT/ttyd>
- Upstream build docs: <https://github.com/LLCOOLT/paper-cut/blob/main/docs/BUILDING.md>

The STV-2000 work in this repo was developed against upstream commit
**`689aaff`** ("README and docs: a shorter README, the Paper Cut banner,
clearer names and wording", the `main` head on November 27, 2026).
**Pin that exact commit** — the patch below was verified to apply cleanly
on `689aaff` (December 3, 2026), and it does *not* apply cleanly on the
current upstream `main` (0.6.0), which has moved on since.

Paper Cut itself says: "No game data is included. You need your own copy
of the game: Paper Cut runs from your disc image." The STV build is the
same: it needs your own disc, and it reads the extracted data folders
(see step 4).

Upstream build requirements (from `docs/BUILDING.md`): Clang (the RELs
are linked in with clang-only section pragmas), CMake 3.25+, Ninja,
Python 3 and LLVM tools. The STV build used **Zig 0.14.1, Clang 19.1.7
and LLD 19.1.7** (confirmed from three preserved ARM64 binaries and
from the toolchain file itself), with the toolchain file
`work/zig-arm64.cmake` — a sanitized copy is in this repo at
[`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example);
see [Toolchain](#toolchain--confirmed-from-the-file).

## What the STV adaptation changes

Upstream Paper Cut renders through Aurora (WebGPU/Dawn + SDL3). That
does not run on the STV-2000 (Mali-450, OpenGL ES 2.0 only, 1 GB RAM).
The adaptation replaces the graphics/audio backend with SDL2 + GLES 2.0
and adapts the port to the box's fixed memory map. It consists of:

- [`../patches/stv.patch`](../patches/stv.patch) — a patch against
  upstream `689aaff`: **69 files modified** (3,000 insertions, 106
  deletions), generated from the working copy used for the November
  27–28, 2026 builds. The patch was converted from the original
  Windows line endings to LF, and one hunk in `rels/gor/src/gor_01.c`
  (the November 27 dialogue fix — the mafia event waits for the
  inline event to finish before the next movement) had its Japanese
  string literals restored byte-for-byte from upstream, because the
  file transfer had garbled them. The added lines are unchanged.
- [`../port/src/headless/stv/`](../port/src/headless/stv/) — the new
  backend, 5 files that did not exist upstream:
  `stv_gx.c`, `stv_gx_tex.c`, `stv_sdl2.c`, `stv_savestate.c`,
  `stv_internal.h`. This is the GX implementation on GLES 2.0, the
  SDL2 window/audio layer (ALSA), the EFB at 640×480, and save states.

The patch adds the CMake option `TTYD_STV_GLES2` ("STV-2000 SDL2 +
GLES2 backend (with headless)"). With it on, the headless backend is
used, the `stv/` sources are compiled in, save states are enabled, and
the binary is linked `SDL2` + `GLESv2`, non-PIE, with a fixed image
base. On Linux aarch64 the RELs are mmap'd at a fixed base
(`0x400000000`) and the snapheap at `0x300000000`.

## Build steps

### 1. Clone upstream Paper Cut, with submodules, at commit 689aaff

```sh
git clone --recurse-submodules https://github.com/LLCOOLT/paper-cut.git
cd paper-cut
git checkout 689aaff
```

### 2. Apply the STV patch

From inside the `paper-cut` checkout:

```sh
git apply /path/to/paper-mario-ttyd-stv2000/patches/stv.patch
```

It must apply with no errors and no output. If `git apply` reports
failures, you are not on `689aaff` — check with `git log --oneline -1`.

### 3. Copy in the STV backend sources

```sh
cp -r /path/to/paper-mario-ttyd-stv2000/port/src/headless/stv \
    port/src/headless/stv
```

After steps 2–3, `git status --short` should show the 69 modified
files from the patch plus the new `port/src/headless/stv/` folder.

### 4. Put your own game data in place

You need your own US disc image (`G8ME01`). The STV build reads the
extracted data, not the ISO directly:

- `data/files/` and `data/sys/` — 591.8 MB on the box.

The data was **not** extracted with Paper Cut's
`tools/port/extract_disc.py`. It was extracted with a custom Python
script, `stream_iso_data.py`, run on November 27, 2026 on
`Paper Mario - The Thousand-Year Door (USA).iso`: it reads the first
`0x440` bytes of the ISO for `sys/boot.bin`, reads the FST offsets
(`0x424` / `0x428`) to extract the `files/...` entries, and streams
everything as a tar over SSH straight into the box:

```sh
tar xmof - -C '/storage/roms/ports/paper-mario-ttyd/data'
```

The run streamed **3,557 entries, exit code 0** — which matches the
3,557-file count in the port's README (Paper Cut's `extract_disc.py`
would only enumerate 3,204 files in `files/` plus 5 in `sys/`).
The script is in this repo, sanitized, at
[`tools/stream_iso_data.py`](../tools/stream_iso_data.py): the
extraction logic is unchanged, but the box address and password are
no longer hardcoded — pass them with `--host` / `--password` or the
`STV_SSH_HOST` / `STV_SSH_PASSWORD` environment variables (no
password is ever defaulted; if none is given it is asked
interactively). It needs the `console/ssh_client` module from the
STV-2000-Port-Engine console folder, which is not in this repo
(see the header comment in the script). Usage, with your own ISO:

```sh
export STV_SSH_HOST=<box-ip-or-hostname>
export STV_SSH_PASSWORD=<box-ssh-password>
python3 tools/stream_iso_data.py "<ISO>" /storage/roms/ports/paper-mario-ttyd/data
```

Place the extracted `files/` and `sys/`
folders where the build expects the game data (see the upstream
`docs/BUILDING.md` for how Paper Cut locates disc data), and keep a
copy for the box: the finished install needs them at
`/storage/roms/ports/paper-mario-ttyd/data/` on the box.

### 5. Configure and build — ✅ configure values CONFIRMED from session history

> **CONFIRMED — from Antigravity session history.** The configure
> command below was recovered from the session transcripts, not
> reconstructed: the configure command was run on November 27, 2026
> at 17:09:51Z, and `work/build-stv/CMakeCache.txt` was read on
> November 28, 2026 at 22:14:06Z. What is **confirmed**: Ninja
> generator, `Release`, `TTYD_VERSION=G8ME01`,
> `TTYD_BACKEND=headless`, `TTYD_STV_GLES2=ON`, and the include
> paths `STV_SDL_INCLUDE=$PROJECT/toolchains/sm64-include` and
> `STV_KHR_INCLUDE=$PROJECT/toolchains/sm64-zig/smoke/khr` — the
> same paths as the earlier reconstruction, which is now confirmed.
> The **build command is confirmed** (it was the recorded command,
> run from the project root):
>
> ```powershell
> cmake --build inbox/paper-mario-ttyd/work/build-stv --target ttyd -j 8
> ```
>
> The configure command itself has **not** been re-run end-to-end,
> so treat it as confirmed-from-history, not as a recipe verified
> by a fresh rebuild. If you reproduce the build, please contribute
> the resulting `CMakeCache.txt` back to this repo.

> Paths below use placeholders: `$PROJECT` is your project root (the
> folder containing `inbox/`), `$WORK` is
> `$PROJECT/inbox/paper-mario-ttyd/work`. Replace them with your own
> paths, and `<path-to-ninja.exe>` with the path to your Ninja binary.

```powershell
$PROJECT = '<PROJECT>'
$WORK = "$PROJECT/inbox/paper-mario-ttyd/work"
```

(The toolchain file itself is in this repo as
[`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example):
copy it to `$WORK/zig-arm64.cmake` and replace `<WORK>` with your own
`work/` folder before configuring.)

```powershell
cmake -S "$WORK/paper-cut" -B "$WORK/build-stv" -G Ninja `
  "-DCMAKE_TOOLCHAIN_FILE=$WORK/zig-arm64.cmake" `
  "-DCMAKE_MAKE_PROGRAM=<path-to-ninja.exe>" `
  -DCMAKE_BUILD_TYPE=Release `
  -DTTYD_VERSION=G8ME01 `
  -DTTYD_BACKEND=headless `
  -DTTYD_STV_GLES2=ON `
  "-DSTV_SDL_INCLUDE=$PROJECT/toolchains/sm64-include" `
  "-DSTV_KHR_INCLUDE=$PROJECT/toolchains/sm64-zig/smoke/khr" `
  "-DSTV_TARGET_LIBS=$WORK/link-libs"
```

Replace `$PROJECT` and `$WORK` above with your own paths. Then build with the confirmed command:

```powershell
cmake --build "$WORK/build-stv" --target ttyd -j 8
```

Known CMake inputs (from the patch — these are verified; the
toolchain file is now also in the repo, see above):

| Variable | Meaning |
| --- | --- |
| `TTYD_BACKEND=headless` | Use the headless backend (the STV backend plugs into it) |
| `TTYD_STV_GLES2=ON` | Enable the STV-2000 SDL2 + GLES2 backend |
| `TTYD_VERSION=G8ME01` | US version of the game |
| `STV_SDL_INCLUDE` (optional) | Include dir for the target SDL2 headers |
| `STV_KHR_INCLUDE` (optional) | Include dir for the target Khronos (GLES2) headers |
| `STV_TARGET_LIBS` (optional) | Library dir for the target SDL2 / GLESv2 libs |

What the patch makes the build do: define `TTYD_STV_GLES2=1` on the
`ttyd`, `ttyd_dol` and `musyx_pc` targets, link `SDL2` + `GLESv2`,
set `POSITION_INDEPENDENT_CODE OFF`, and link with
`-no-pie -Wl,--image-base=0x100000000 -Wl,--allow-shlib-undefined`.

### 6. Collect the build outputs

A successful build produces:

| Output | Goes to (on the box) |
| --- | --- |
| `ttyd-us` (ARM aarch64 ELF, ~44 MB) | `/storage/.local/ports/paper-mario-ttyd/ttyd-us` |
| `rel/*.so` (29 modules, e.g. `gor.so`) | `/storage/.local/ports/paper-mario-ttyd/rel/` |

Verify yours against [`MANIFEST.md`](MANIFEST.md): the reference build
of November 28, 2026 is 44,221,744 bytes, SHA-256
`7c6685c4fdc1a506921f6ff514f66af9126d165162e094e58a33180a68a91e51`.
Your build will almost certainly differ in hash (different toolchain,
different date) — what matters is that it is an ARM aarch64 ELF,
dynamically linked against `libSDL2` and `libGLESv2`, not x86_64 and
not a Box64 build.

### 7. Install on the box

Copy the outputs and the extracted data to the box, then follow the
install guide in the [README](../README.md) (`sh install.sh`), which
installs `launch.sh`, the controller config and the EmulationStation
entry. The installer checks that `ttyd-us`, `rel/gor.so` and
`data/files` + `data/sys` already exist on the box, and aborts if any
is missing.

## Runtime environment variables

Set before running `launch.sh` (the README documents the defaults):

| Variable | Effect |
| --- | --- |
| `TTYD_STV_30FPS` | 30 FPS cap (default `1` in `launch.sh`) |
| `TTYD_STV_WALL_AUDIO` | STV "wall" audio on; `0` turns it off |
| `TTYD_STV_DEBUG` | Extra STV debug output |
| `TTYD_STV_NO_MAT_SORT` | Disable STV material sorting |

## Toolchain — confirmed from the file

The toolchain for the November 28, 2026 build is confirmed from the
toolchain file itself (`work/zig-arm64.cmake` — sanitized copy in this
repo at [`toolchains/zig-arm64.cmake.example`](../toolchains/zig-arm64.cmake.example)):

- **Zig 0.14.1, Clang 19.1.7, LLD 19.1.7** — Clang and LLD versions
  confirmed from three preserved ARM64 binaries.
- **Toolchain file contents** (sanitized — `<WORK>` replaces the
  author's literal Windows path; adjust it to your own `work/`
  folder):

  ```cmake
  set(CMAKE_SYSTEM_NAME Linux)
  set(CMAKE_SYSTEM_PROCESSOR aarch64)
  set(CMAKE_C_COMPILER "<WORK>/bin/aarch64-clang.exe")
  set(CMAKE_CXX_COMPILER "<WORK>/bin/aarch64-clang++.exe")
  set(CMAKE_AR "<WORK>/bin/aarch64-ar.exe" CACHE FILEPATH "")
  set(CMAKE_RANLIB "<WORK>/bin/aarch64-ranlib.exe" CACHE FILEPATH "")
  set(CMAKE_C_COMPILER_WORKS 1)
  set(CMAKE_CXX_COMPILER_WORKS 1)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  ```

  So: Linux/aarch64, compilers and binutils in `work/bin/`
  (`aarch64-clang.exe`, `aarch64-clang++.exe`, `aarch64-ar.exe`,
  `aarch64-ranlib.exe`), no compiler test is run
  (`CMAKE_*_COMPILER_WORKS 1`), and `CMAKE_POSITION_INDEPENDENT_CODE`
  is ON here (the patch sets it OFF again for the `ttyd` target
  itself). It targets `aarch64-linux-gnu.2.29` with
  `-mcpu=cortex_a53`.
- **Sysroot:** the toolchain sets **no `CMAKE_SYSROOT`**. Zig supplies
  the glibc 2.29 headers and support from its own distribution, at
  `toolchains/sm64-zig/zig-x86_64-windows-0.14.1/lib`.
- **Target libraries:** the SDL2 and GLESv2 libraries for the port are
  in `work/link-libs` (`-DSTV_TARGET_LIBS`).
- **Confirmed configure values** (from the Antigravity session
  transcripts: the configure command run on November 27, 2026 at
  17:09:51Z, and the `work/build-stv/CMakeCache.txt` read on
  November 28, 2026 at 22:14:06Z): Ninja generator, `Release`,
  `TTYD_VERSION=G8ME01`, `TTYD_BACKEND=headless`,
  `TTYD_STV_GLES2=ON`, `STV_SDL_INCLUDE` =
  `$PROJECT/toolchains/sm64-include` and `STV_KHR_INCLUDE` =
  `$PROJECT/toolchains/sm64-zig/smoke/khr`.
- **Confirmed build command:** `cmake --build
  inbox/paper-mario-ttyd/work/build-stv --target ttyd -j 8`, run from
  the project root.

Still missing for a fully tested recipe:

1. a **re-run of the configure + build end-to-end** with the
   confirmed command, and the resulting `CMakeCache.txt`.

That is now the only gap: the extraction script is in the repo
(sanitized, see step 4). Until the rebuild is done, a beginner has
a patched source tree, a confirmed toolchain file and a configure
command confirmed from session history, but not yet a build verified
by a fresh rebuild. If you reproduce the build, please contribute
the working command and the `CMakeCache.txt` back to this repo.

## Troubleshooting

- **`git apply` fails** — you are not on upstream `689aaff`. Run
  `git log --oneline -1` inside `paper-cut`; it must show `689aaff`.
  Do not try to force the patch onto current upstream `main`.
- **`launch.sh` aborts on the box** — it checks for `ttyd-us`,
  `gamecontrollerdb.txt` and `rel/gor.so`, and for `data/files` +
  `data/sys`. The message tells you which one is missing; put that
  file in place and try again.
- **Black screen / no audio** — check `TTYD_STV_30FPS`,
  `TTYD_STV_WALL_AUDIO` and the ALSA device (`plughw:0,0` on the
  source box), and read `/tmp/stv-paper-mario-ttyd-ports.log`.
- **Dialogue bug** — the `gor.so` fix from November 27, 2026 is in
  the patch (`rels/gor/src/gor_01.c`). To trace dialogues, create the
  empty `.capture-dialog` marker in the port folder and run once;
  `launch.sh` writes `dialog-<YYYYMMDD_HHMMSS>.log` with
  `TTYD_TRACE_DIALOG=1 TTYD_TRACE=2 TTYD_TRACE_EVERY=180
  TTYD_STV_DEBUG=1` and removes the marker (see the README).
- **Build fails on RELs** — the RELs need Clang-only section pragmas;
  build with Clang, not GCC (upstream requirement).

## License and legal notice

The STV patch and the `port/src/headless/stv/` sources in this repo
are the author's own adaptation work, shared under the MIT license
like the rest of this repo — see [LICENSE](../LICENSE).

*Paper Mario: The Thousand-Year Door* is property of Nintendo. This
repo is not affiliated with Nintendo, with LLCOOLT / Paper Cut, or
with the TTYD decompilation project, does not distribute the game or
any of its files, and only works with a copy legally obtained by you.
Use at your own risk.
