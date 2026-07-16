# CLAUDE.md

Guidance for Claude Code when working in this repository.

## What PicoGUS is

PicoGUS is firmware for a **Raspberry Pi Pico (RP2040)** based **ISA card** that emulates
vintage-PC sound and peripheral hardware. One physical card runs one of several
"personalities" selected at build time (and switchable at runtime in the MULTIFW image):

- **GUS** — Gravis UltraSound (uses external PSRAM)
- **SB** — Sound Blaster (DSP + OPL: emu8950 / ymfm OPL2/OPL3 / DOSBox OPL3 variants) + CD-ROM
- **ADLIB** — AdLib / OPL only
- **MPU** — MPU-401 MIDI
- **PSG** — Tandy 3-voice / CMS / Game Blaster
- **USB** — USB joystick + serial mouse + CD-ROM (no sound card)
- **NE2K** — NE2000 Ethernet (Pico W only)
- **ANALYZER** — ISA bus analyzer (RP2350 / Pico 2 only)

The card talks to the host PC over the ISA bus; the Pico's own USB port runs as a **USB
host** so you can plug a joystick/mouse into the card. A DOS-side utility (`pgusinit`)
configures the card over the ISA control protocol.

## Repository layout

- `sw/` — firmware sources (C/C++). Entry points: `picogus.cpp` (ISA I/O + mode dispatch),
  `gusplay.cpp`, `sbplay.cpp`, `psgplay.cpp`, `mpuplay.cpp`, `usbplay.cpp`.
  - `sw/CMakeLists.txt` — main build; defines the firmware variants and `USB_MOUSE` /
    `USB_JOYSTICK` flags.
  - `sw/usb_hid/` — TinyUSB **HID host** glue: `hid_app.c` (mount/report callbacks),
    joystick, generic HID, and `hid_mouse_parser.{h,c}` (generic mouse descriptor parser).
    `tusb_config.h` here uses `CFG_TUH_ENUMERATION_BUFSIZE 1024` and is first on the
    include path for mouse builds.
  - `sw/mouse/` — serial-mouse emulation: `sermouse.cpp` (Microsoft / Logitech /
    IntelliMouse / Mouse Systems protocols) and `8250uart.cpp` (emulated 8250/16450 UART).
  - `sw/tusb_xinput/`, `sw/tinyusb/`, `sw/rp2040-psram/` — **git submodules** (see below).
  - `sw/gus/ opl/ sbdsp/ mpu401/ cdrom/ ne2000/ audio/ resampler/ square/` — emulation cores.
  - `sw/multifw/` — multi-firmware bootloader + `uf2create` (packs 6 firmwares into one UF2).
  - `sw/system/` — `flash_settings.*`, `pico_reflash.*`.
  - `sw/boards/` — board headers: `picogus2` (default, RP2040), `picow_fast` (Pico W).
  - `sw/include/pg_debug.h` — `DBG_PRINTF` / `DBG_PUTS` (gated on `-DPGDEBUG`), `ERR_PUTS`.
- `common/picogus.h` — ISA control protocol + `card_mode_t` enum (e.g. `CMD_MOUSEPORT`,
  `CMD_MOUSEPROTO`, `CMD_MOUSERATE`, `CMD_MOUSESEN`).
- `pgusinit/` — DOS-side config tool, built with **OpenWatcom** (`wmake`), not the firmware
  toolchain.
- `hw/`, `hw-common/` — KiCad hardware design.
- `MOUSE_SUPPORT_PLAN.md`, `MOUSE_SUPPORT_SUMMARY.md` — design/notes for the generic USB
  mouse work (see below).

## Toolchain & build

Matches CI (`.github/workflows/build.yml`). Recommended: build in **WSL2 Ubuntu**.

- **Pico SDK 2.1.1**, **pico-extras sdk-2.1.1**, **arm-none-eabi-gcc 14.2.Rel1**, CMake,
  Ninja, Python 3 with `sympy scipy more-itertools` (resampler filter codegen).
- TinyUSB is a **vendored submodule fork** (`wbcbz7/tinyusb`, branch `rp2040-epx-only`),
  pointed to by `PICO_TINYUSB_PATH` in `sw/CMakeLists.txt` — NOT the SDK's TinyUSB. Always
  run `git submodule update --init --recursive`.
- Set `PICO_SDK_PATH` and `PICO_EXTRAS_PATH`. SDK 2.x needs **picotool** for `.uf2` output
  (auto-fetched via `PICOTOOL_FETCH_FROM_GIT_PATH`, or install it).

Build one variant from `sw/`:
```
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPROJECT_TYPE=USB
cmake --build build --parallel        # -> build/pg-usb.uf2
```
- `PROJECT_TYPE` values: `GUS`, `SB_EMU8950`, `SB_YMF262`, `SB_YM3812`, `SB_DBOPL3`,
  `ADLIB`, `ADLIB_YMF262`, `ADLIB_YM3812`, `ADLIB_DBOPL3`, `MPU`, `PSG`, `USB`,
  `NE2K` (add `-DPICO_BOARD=picow_fast`), `ANALYZER` (RP2350), `MULTIFW` (mega 6-in-1 →
  `picogus.uf2`, what releases ship).
- Default board is `picogus2`. Output is `.uf2` (+ `.elf/.bin/.hex`).
- Add `-DPGDEBUG=ON` for debug logging over UART0 (`DBG_PRINTF`/`DBG_PUTS`).
- LTO requires a manual SDK patch (commented in `sw/CMakeLists.txt`); off by default.

**Fastest mouse/USB iteration target:** `-DPROJECT_TYPE=USB` → single `pg-usb.uf2`
(includes mouse + joystick). `USB_MOUSE` is also enabled in ADLIB*, PSG, SB-OPL2, and
MULTIFW.

## Flashing the card

The developer connects the real PicoGUS to the PC by USB and flashes **from Windows**:
hold **BOOTSEL** while plugging in → it mounts as the `RPI-RP2` drive → drag the `.uf2`
onto it (or `picotool load -f <file>.uf2`). WSL build output under `/mnt/...` is directly
visible to Windows. (Firmware can also be updated in-system via `pgusinit` over ISA, but
the dev loop here is BOOTSEL drag-and-drop.)

## USB host architecture (mouse/joystick)

- RP2040 **native** USB controller in host mode (`CFG_TUH_RPI_PIO_USB 0`,
  `BOARD_TUH_RHPORT 0`) — **no PIO-USB**. `tuh_init()`/`tuh_task()` are driven from the
  per-mode play loops.
- HID host callbacks live in `sw/usb_hid/hid_app.c`: `tuh_hid_mount_cb`,
  `tuh_hid_report_received_cb`, `tuh_hid_umount_cb`.
- Mice are decoded by a **generic HID report-descriptor parser**
  (`sw/usb_hid/hid_mouse_parser.{h,c}`): it builds a per-report-ID field map
  (bit offset/width/sign for X/Y/wheel/AC-pan/buttons), classifies a device as a mouse via
  **relative** X/Y, switches it to **report protocol**, and feeds normalized motion to
  `sermouse_process_motion()`. A boot-protocol fallback (`sermouse_process_report()`)
  handles mice with missing/oversized descriptors. This was added to support arbitrary
  modern/wireless mice — notably the **Logitech G903 via its Lightspeed receiver**
  (VID `0x046d`); the HID++ vendor interface is ignored (no pairing/encryption work
  needed). See `MOUSE_SUPPORT_SUMMARY.md`.
- Joysticks: Xbox/XInput via the `tusb_xinput` driver; Sony DS4 and generic HID gamepads
  via `process_generic_report`.

## Conventions & gotchas

- **Submodules are mandatory** and the TinyUSB fork is custom — don't assume upstream
  TinyUSB behavior; don't bump it casually.
- `tuh_hid_interface_protocol()` returns the **static** `bInterfaceProtocol` (e.g. still
  `MOUSE`) even after switching a device to report protocol. Route reports on stored
  per-instance state, not on this value, or report-format payloads get misparsed as boot.
- `hid_info[]` in `hid_app.c` is indexed by `instance` only — multiple simultaneous USB
  devices can collide; fine for single mouse/joystick use.
- Serial mouse protocols carry at most 3 buttons + a vertical wheel; extra buttons and
  horizontal wheel are intentionally dropped.
- Match comment density and the existing C/C++ style of the file you edit. Most USB/host
  code is C; sound cores are mixed C/C++.
- `pgusinit` is a separate OpenWatcom build (`wmake`), not part of the CMake firmware build.
- When using WSL2, drive it from an interactive terminal; non-interactive
  `wsl.exe bash -c ...` invocations have hung in this environment.

## Do not commit / push unless asked

Commit or push only when the user explicitly requests it. The firmware version lives in
`sw/CMakeLists.txt` (`project(... VERSION ...)`) and `sw/CHANGELOG.md`.
