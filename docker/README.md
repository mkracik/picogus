# Containerised PicoGUS firmware build

Builds PicoGUS firmware without installing an ARM toolchain, Pico SDK, or picotool
on the host. The repo is bind-mounted and built **out-of-tree** inside the
container, so your working copy stays clean.

## Build the image (once)

```
docker build -t picogus-build docker/
```

The ARM toolchain, Pico SDK 2.1.1, pico-extras, and picotool are baked into
separate, pinned image layers, so they're fetched and compiled only once. Editing
`build-firmware.sh` doesn't invalidate them.

## Build firmware

Run from the **repo root** (`$PWD` must be the checkout):

```
mkdir -p out
docker run --rm -v "$PWD:/src" -v "$PWD/out:/out" picogus-build
```

`out/pg-usb.uf2` appears, owned by you rather than root. `USB` is the default —
it's the fastest mouse/USB iteration target and includes mouse + joystick.

Pass one or more variants explicitly:

```
docker run --rm -v "$PWD:/src" -v "$PWD/out:/out" picogus-build MULTIFW       # -> out/picogus.uf2 (release image)
docker run --rm -v "$PWD:/src" -v "$PWD/out:/out" picogus-build USB MULTIFW   # several in one run
```

Accepted: `GUS`, `SB_EMU8950`, `SB_YMF262`, `SB_YM3812`, `SB_DBOPL3`, `ADLIB`,
`ADLIB_YMF262`, `ADLIB_YM3812`, `ADLIB_DBOPL3`, `MPU`, `PSG`, `USB`, `NE2K`,
`ANALYZER`, `MULTIFW`.

`NE2K` selects `PICO_BOARD=picow_fast` automatically. `ANALYZER` needs an RP2350
board, so pass `-e PICO_BOARD=<board>` yourself.

### Options

| Variable | Effect |
| --- | --- |
| `-e PGDEBUG=ON` | Debug logging over UART0 (`DBG_PRINTF` / `DBG_PUTS`) |
| `-e PICO_BOARD=…` | Override the board (default `picogus2`) |
| `-e PROJECT_TYPE=…` | Default variant when no arguments are given |
| `-e CMAKE_GENERATOR=…` | Override the generator (see MULTIFW note below) |

### Faster rebuilds

Build dirs live at `/build` inside the container and vanish with `--rm`. Mount
volumes to keep incremental state and a compiler cache across runs:

```
docker volume create pg-build && docker volume create pg-ccache
docker run --rm -v "$PWD:/src" -v "$PWD/out:/out" \
  -v pg-build:/build -v pg-ccache:/ccache picogus-build USB
```

An unchanged rebuild then takes ~1s, and a wiped build dir with a warm ccache
recompiles from cache rather than from scratch.

## Flashing

Unchanged: hold **BOOTSEL** while plugging the Pico in, then drag the `.uf2` from
`out/` onto the `RPI-RP2` drive (`out/` under `/mnt/...` or `\\wsl$\...` is visible
from Windows). The container only builds — it never touches USB devices.

## Notes for maintainers

- **Alpine + musl is deliberate.** Alpine's community repo ships
  `gcc-arm-none-eabi` 14.2.0, matching the GCC version CI pins (14.2.Rel1), built
  against musl — so Arm's glibc-linked tarball and `gcompat` aren't needed. Three
  musl/Alpine specifics are worth knowing before editing the Dockerfile:
  `g++-arm-none-eabi` is a package separate from `gcc-arm-none-eabi` (the sound
  cores are C++); `linux-headers` is required because musl doesn't pull in
  `<linux/limits.h>` for picotool; and `ninja-is-really-ninja` is what actually
  puts `ninja` on `PATH`.
- **MULTIFW uses Unix Makefiles, everything else uses Ninja.** MULTIFW builds
  `uf2create` through `ExternalProject_Add`, which declares no `BYPRODUCTS`, so
  Ninja aborts with `'uf2create/uf2create', missing and no known rule to make it`.
  CI never hits this because it uses the default Makefiles generator. If
  `sw/multifw/FindUF2CREATE.cmake` ever gains `BYPRODUCTS`, drop the special case
  in `build-firmware.sh`.
- The vendored TinyUSB fork is mandatory; the entrypoint initialises submodules if
  they're missing. The SDK's own TinyUSB is deliberately not cloned, since
  `sw/CMakeLists.txt` repoints `PICO_TINYUSB_PATH` at `sw/tinyusb`.
- `pgusinit` is not built here — it's an OpenWatcom (`wmake`) build.
