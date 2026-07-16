# Plan: Broad modern USB mouse support for PicoGUS (incl. Logitech G903 wireless)

## Context

PicoGUS emulates a serial mouse for vintage PCs by reading a real USB mouse on the
Pico's USB host port and re-emitting movement over an emulated 8250 UART (COM port).
Today it works with "only a few wired mice." The reason is in the USB-HID glue, not in
the serial side:

- `sw/usb_hid/hid_app.c` casts **every** incoming mouse report straight to
  TinyUSB's `hid_mouse_report_t` — the fixed USB **boot-protocol** layout
  (`buttons:u8, x:s8, y:s8, wheel:s8`). This happens in both code paths:
  - boot path: `tuh_hid_report_received_cb()` -> `case HID_ITF_PROTOCOL_MOUSE`
  - report path: `process_generic_report()` -> `case HID_USAGE_DESKTOP_MOUSE`
    (literally commented `// Assume mouse follow boot report layout`)
- `tuh_hid_mount_cb()` **forces boot protocol** on any boot-capable interface.

Modern mice — especially the **Logitech G903 via its Lightspeed USB receiver**
(VID `0x046d`) — do **not** match that layout. The receiver is a composite HID device
whose mouse interface emits **report-ID-prefixed** reports with **12/16-bit** X/Y deltas
and buttons/wheel at non-boot bit offsets, plus a vendor **HID++** interface. Casting
those bytes to the boot struct yields garbage or no motion.

Important scoping facts that keep this tractable:
- We do **not** need HID++ / LightSpeed encryption / pairing. The G903 is paired to its
  receiver beforehand (via Logitech's own software); the receiver then emits **standard
  HID mouse reports** that we just need to parse correctly. We ignore the HID++ vendor
  interface (usage page `0xFF00`).
- The serial side (`sw/mouse/sermouse.cpp`) is fine and already accumulates deltas and
  rescales — it just needs to be fed correctly-decoded `{x, y, wheel, buttons}`.
- RP2040 native USB host is used (`CFG_TUH_RPI_PIO_USB 0`); **no PIO-USB needed**
  (contrary to some generic web guidance — PicoGUS already does HID host on the native port).

**Goal:** Replace the boot-layout assumption with a generic HID **report-descriptor
parser** that, per device, locates X / Y / wheel / horizontal-wheel / buttons at their
real bit offsets and widths, so the firmware supports arbitrary modern USB mice
(validated against the G903 wireless), while keeping a boot-protocol fallback for cheap
mice with unparseable descriptors.

Reference projects reviewed for approach (both aim at "any USB mouse -> retro machine"):
`emanuelelaface/USBtoC64` (boot/report selectable, manual mapping) and `willyvmm/mouSTer`
(claims universal support). Neither publishes a clean generic descriptor parser, so we
implement a focused one; this is the standard, robust approach.

---

## Part A — One-time WSL2 Ubuntu toolchain setup

Match the CI environment (`.github/workflows/build.yml`): Pico SDK **2.1.1**,
pico-extras **sdk-2.1.1**, **arm-none-eabi-gcc 14.2.Rel1**, CMake, Ninja, Python 3 with
`sympy scipy more-itertools` (used by the resampler codegen).

In an Ubuntu WSL2 shell:

1. Base tools:
   `sudo apt update && sudo apt install -y cmake ninja-build build-essential git python3 python3-pip libusb-1.0-0-dev pkg-config`
   `pip3 install sympy scipy more-itertools`
2. ARM toolchain matching CI (apt's `gcc-arm-none-eabi` on 22.04 is older; SDK 2.1.1
   expects GCC 14). Install the official Arm GNU Toolchain **14.2.Rel1** tarball into
   `~/toolchains/` and put its `bin/` on `PATH` (add to `~/.bashrc`). Verify with
   `arm-none-eabi-gcc --version` -> 14.2.
3. Pico SDK + extras (shallow clones, recursive submodules — the SDK pulls its own
   TinyUSB but PicoGUS overrides it, see below):
   - `git clone -b 2.1.1 --depth 1 https://github.com/raspberrypi/pico-sdk ~/pico/pico-sdk && (cd ~/pico/pico-sdk && git submodule update --init --depth 1)`
   - `git clone -b sdk-2.1.1 --depth 1 https://github.com/raspberrypi/pico-extras ~/pico/pico-extras && (cd ~/pico/pico-extras && git submodule update --init --depth 1)`
   - Export `PICO_SDK_PATH=~/pico/pico-sdk` and `PICO_EXTRAS_PATH=~/pico/pico-extras`
     (add to `~/.bashrc`). Let the SDK auto-fetch **picotool** (needed for `.uf2`
     generation in SDK 2.x) via `PICOTOOL_FETCH_FROM_GIT_PATH=~/pico/picotool`, or
     `sudo apt install picotool` if available.
4. Get the repo + its submodules (vendored TinyUSB fork is essential — see `.gitmodules`:
   `sw/tinyusb` = `wbcbz7/tinyusb` branch `rp2040-epx-only`, plus `tusb_xinput`,
   `rp2040-psram`). From the repo root run `git submodule update --init --recursive`.
   `sw/CMakeLists.txt:45` points `PICO_TINYUSB_PATH` at `sw/tinyusb`, so the fork is used
   automatically.

The existing Windows checkout at `/mnt/d/picogus` builds (slower I/O); output `.uf2`
under `/mnt/...` is directly visible to Windows for flashing.

Smoke-test the toolchain before relying on the changes:
```
cd <repo>/sw && cmake -B build-usb -G Ninja -DCMAKE_BUILD_TYPE=Release -DPROJECT_TYPE=USB
cmake --build build-usb --parallel
# expect build-usb/pg-usb.uf2
```

> Note: WSL2 must be driven from a normal interactive terminal. Non-interactive
> `wsl.exe ... bash -c` invocations hung in the Claude Code session and could not run
> the build there.

---

## Part B — Firmware changes (generic HID mouse parser)

### B1. New module: `sw/usb_hid/hid_mouse_parser.{h,c}`

A small, self-contained HID **report-descriptor** walker (TinyUSB's built-in
`tuh_hid_parse_report_descriptor()` only returns per-report `report_id/usage/usage_page`,
**not** field bit offsets — insufficient here, so we parse the raw descriptor ourselves).

- Input: the raw descriptor bytes handed to `tuh_hid_mount_cb()` (`desc_report`,`desc_len`).
- Walk the short-item stream tracking global state (Usage Page, Report Size, Report Count,
  Report ID, Logical Min/Max) and local state (Usage, Usage Min/Max). On each `Input`
  main-item, advance a running **bit cursor** per report ID and record fields of interest:
  - Generic Desktop (`0x01`): X (`0x30`), Y (`0x31`), Wheel (`0x38`).
  - Consumer (`0x0C`): AC Pan (`0x0238`) -> horizontal wheel (optional).
  - Button page (`0x09`): first-button bit offset + button count.
- Output: one `hid_mouse_layout_t` per mouse report ID, each with `hid_mouse_field_t`
  entries (bit offset, bit size, signedness, present flag) for x/y/wheel/pan/buttons.
- API:
  - `uint8_t hidmouse_parse(const uint8_t* desc, uint16_t len, hid_mouse_layout_t* out, uint8_t max);`
  - `int32_t hidmouse_extract(const uint8_t* payload, uint16_t len, const hid_mouse_field_t* f);`
    (arbitrary-width little-endian field, sign-extended).
- Classifies a device as a mouse only if **relative** X and Y are found, so joysticks /
  tablets (absolute axes) are not misclassified.
- Dependency-free C, no malloc, bounded loops, defensive against truncated/oversized
  descriptors.

### B2. Wire it into `sw/usb_hid/hid_app.c`

Extend the per-instance `hid_info[CFG_TUH_HID]` table with `is_mouse`, `use_boot_layout`,
`layout_count`, and `hid_mouse_layout_t layout[MAX_REPORT]`.

`tuh_hid_mount_cb()`:
- Run `hidmouse_parse()` on `desc_report`. If it finds a mouse layout: `is_mouse=true`,
  `use_boot_layout=false`, store layouts, and request **report** protocol
  (`tuh_hid_set_protocol(..., HID_PROTOCOL_REPORT)`).
- Else if the interface protocol is `HID_ITF_PROTOCOL_MOUSE` (boot mouse, descriptor
  missing/too big/unparseable): `is_mouse=true`, `use_boot_layout=true`, force boot
  protocol — the safety fallback.
- Else leave as today (joystick/keyboard/HID++ vendor).

**Critical routing fix:** `tuh_hid_interface_protocol()` returns the *static*
`bInterfaceProtocol` (still `MOUSE` even after switching to report protocol), so
`tuh_hid_report_received_cb()` routes on our stored `hid_info[instance]` state, **not**
on the interface protocol — otherwise a report-format payload gets misparsed as boot.
`decode_mouse_report()` matches the report ID to a layout, extracts
`{x, y, wheel, buttons}`, and calls the new sermouse entry point. Joystick / Sony-DS4 /
XInput paths untouched.

### B3. Sermouse entry point: `sw/mouse/sermouse.{h,cpp}`

Add `void sermouse_process_motion(int32_t dx, int32_t dy, int32_t dwheel, uint8_t buttons);`
holding the body of the old `sermouse_process_report()`, which becomes a thin wrapper.
Existing accumulators are `int16_t` and clamped on send — adequate for high-rate/high-res
deltas. Only the low 3 buttons are expressible in the serial protocols (unchanged).

### B4. Enumeration buffer

`usb_hid/tusb_config.h` already sets `CFG_TUH_ENUMERATION_BUFSIZE 1024` and is on the
include path first for every mouse build — enough for the Logitech receiver descriptor.
The stale `sw/mouse/tusb_config.h` value is bumped 256 -> 1024 for consistency.

### Files touched
- **New:** `sw/usb_hid/hid_mouse_parser.h`, `sw/usb_hid/hid_mouse_parser.c`
- **Edit:** `sw/usb_hid/hid_app.c` (mount + report routing + decode helper)
- **Edit:** `sw/mouse/sermouse.cpp`, `sw/mouse/sermouse.h` (new `sermouse_process_motion`)
- **Edit:** `sw/CMakeLists.txt` — add `usb_hid/hid_mouse_parser.c` to the `USB_MOUSE` block
- **Edit (minor):** `sw/mouse/tusb_config.h` bufsize bump

No change to `pgusinit`, the control protocol (`common/picogus.h`), or flash settings —
existing protocol/rate/sensitivity controls keep working.

---

## Part C — Build & flash loop (USB-only target)

Build:
```
cd <repo>/sw
cmake -B build-usb -G Ninja -DCMAKE_BUILD_TYPE=Release -DPROJECT_TYPE=USB
cmake --build build-usb --parallel        # -> build-usb/pg-usb.uf2
```
Flash from Windows (chosen workflow):
1. Hold **BOOTSEL** on the Pico while plugging its USB into this PC -> it mounts as the
   `RPI-RP2` drive.
2. Copy `build-usb/pg-usb.uf2` onto that drive (the build output under `\\wsl$\...` or
   `/mnt/d` is already on a Windows-visible path). The Pico reboots into the new firmware.
   Alternative: `picotool load -f build-usb/pg-usb.uf2`.

---

## Verification

1. **Build green** for `-DPROJECT_TYPE=USB`; later also `-DPROJECT_TYPE=MULTIFW` to
   confirm the mega image still links.
2. **Enumeration:** build with `-DPGDEBUG=ON` and confirm on mount the parser logs a
   valid mouse layout for (a) the Logitech Lightspeed receiver, (b) a plain wired boot
   mouse. Verify the HID++ vendor interface is ignored.
3. **Movement in DOS:** with `pg-usb.uf2` flashed and the G903+receiver in the Pico host
   port, load a DOS mouse driver (CTMOUSE/MOUSE.COM) and confirm smooth X/Y,
   left/right/middle buttons, and wheel (IntelliMouse protocol) — no drift, no
   inverted/garbled axes. Cross-check a wired mouse for regressions.
4. **Sensitivity/rate/protocol** via `pgusinit` still behave (unchanged sermouse logic).
5. Optional: a second modern wired mouse (16-bit deltas) to prove the parser is generic,
   not G903-special-cased.

---

## Risks / notes
- `hid_info` is indexed by `instance` only (pre-existing); two simultaneous devices could
  collide. Single-mouse use is fine; not made worse by this change.
- A handful of mice ship broken/oversized descriptors -> covered by the boot fallback.
- Horizontal wheel / >3 buttons can't be conveyed by the serial protocols — intentionally
  dropped.
- Parser is allocation-free and bounds-checked; it runs in USB callback (mount) context.
