# Implementation Summary — Modern USB mouse support (incl. Logitech G903 wireless)

Status: **code complete, not yet compiled** (no ARM toolchain in the authoring session;
first build happens in the user's WSL2 Ubuntu environment — see `MOUSE_SUPPORT_PLAN.md`,
Part A).

## Problem

PicoGUS only worked with a few wired mice because `sw/usb_hid/hid_app.c` cast **every**
mouse report directly to TinyUSB's fixed boot-protocol struct `hid_mouse_report_t`
(`buttons:u8, x:s8, y:s8, wheel:s8`). Mice that don't match that exact layout — anything
with a report-ID prefix or wide (12/16-bit) deltas, i.e. most gaming/wireless mice — were
misparsed into garbage or no motion. The **Logitech G903 via its Lightspeed receiver**
(VID `0x046d`) is exactly this case: a composite device whose mouse interface sends
report-ID'd, wide-delta reports plus a vendor HID++ interface.

## Approach

A generic HID **report-descriptor parser** replaces the boot-layout assumption. At mount
time the firmware parses the device's descriptor, builds a per-report-ID field map (bit
offset/width/sign for X/Y/wheel/AC-pan/buttons), switches mice to **report protocol**, and
decodes each report against that map. A boot-protocol fallback remains for mice whose
descriptor is missing/oversized/unparseable.

No HID++/encryption/pairing work is needed: the receiver emits standard HID mouse reports
once the mouse is already paired to it (done beforehand with Logitech's software). The
HID++ vendor interface (`0xFF00`) is simply ignored. RP2040 native USB host is used as
before — no PIO-USB.

## Changes

### New files
- **`sw/usb_hid/hid_mouse_parser.h`** — public types/API:
  `hid_mouse_field_t`, `hid_mouse_layout_t`, `hidmouse_parse()`, `hidmouse_extract()`.
- **`sw/usb_hid/hid_mouse_parser.c`** — dependency-free, allocation-free HID report
  descriptor walker. Tracks global/local item state and a per-report-ID bit cursor;
  records X (GD 0x30), Y (GD 0x31), Wheel (GD 0x38), AC Pan (Consumer 0x0238), and the
  Button block. Classifies a device as a mouse only when **relative** X and Y are present
  (so joysticks/tablets are excluded). `hidmouse_extract()` reads an arbitrary-width
  little-endian field and sign-extends it.

### Edited files
- **`sw/usb_hid/hid_app.c`**
  - `hid_info[]` extended with `is_mouse`, `use_boot_layout`, `layout_count`,
    `layout[MAX_REPORT]`.
  - `tuh_hid_mount_cb()`: parse descriptor; if a mouse layout is found -> request report
    protocol and store layouts; else if interface protocol is `MOUSE` -> boot fallback.
  - `tuh_hid_report_received_cb()`: routes mice by stored per-instance state, **not** by
    `tuh_hid_interface_protocol()` (which still returns `MOUSE` after the protocol switch
    and would re-introduce the misparse).
  - New `decode_mouse_report()`: matches report ID -> layout, extracts
    `{x, y, wheel, buttons}`, calls `sermouse_process_motion()`.
  - Joystick / Sony-DS4 / XInput paths untouched.
- **`sw/mouse/sermouse.h` / `sw/mouse/sermouse.cpp`**
  - Added `void sermouse_process_motion(int32_t dx, int32_t dy, int32_t dwheel, uint8_t buttons);`
    (width-agnostic). The old `sermouse_process_report(hid_mouse_report_t*)` is now a thin
    wrapper used by the boot fallback.
- **`sw/CMakeLists.txt`** — compiles `usb_hid/hid_mouse_parser.c` in the `USB_MOUSE` block
  (so it links into every mouse-capable variant: ADLIB, PSG, SB-OPL2, USB, and MULTIFW).
- **`sw/mouse/tusb_config.h`** — `CFG_TUH_ENUMERATION_BUFSIZE` 256 -> 1024 (consistency;
  `usb_hid/tusb_config.h` already used 1024 and shadows it for real builds).

Untouched: `pgusinit`, control protocol (`common/picogus.h`), flash settings. Existing
mouse protocol / report-rate / sensitivity controls keep working.

## How a report flows now

1. `tuh_hid_mount_cb` -> `hidmouse_parse(desc)` builds field map(s); device set to report
   protocol; `is_mouse=true`.
2. `tuh_hid_report_received_cb` -> (is_mouse) -> `decode_mouse_report` -> `hidmouse_extract`
   per field -> `sermouse_process_motion(dx,dy,dwheel,buttons)`.
3. sermouse accumulates deltas, rescales by sensitivity, and emits the configured serial
   mouse protocol (Microsoft / Logitech / IntelliMouse / Mouse Systems) over the emulated
   8250 UART — unchanged.

Worked example (Logitech receiver, report ID 2: 16 buttons, 16-bit X, 16-bit Y, 8-bit
wheel, 8-bit AC pan) was traced by hand: buttons@bit0 (capped 8), X@bit16/16, Y@bit32/16,
wheel@bit48/8, pan@bit56/8 — all extracted correctly after stripping the report-ID byte.

## Build & flash (quick reference)

```
cd sw
cmake -B build-usb -G Ninja -DCMAKE_BUILD_TYPE=Release -DPROJECT_TYPE=USB   # add -DPGDEBUG=ON for logs
cmake --build build-usb --parallel        # -> build-usb/pg-usb.uf2
```
Flash: hold **BOOTSEL**, plug Pico USB into the PC -> `RPI-RP2` drive appears -> drag
`pg-usb.uf2` on (or `picotool load -f build-usb/pg-usb.uf2`).

## Test checklist

- [ ] `-DPROJECT_TYPE=USB` builds clean; `-DPROJECT_TYPE=MULTIFW` links.
- [ ] `-DPGDEBUG=ON` UART logs `HID mouse: N report layout(s)` for the G903 receiver and a
      wired mouse.
- [ ] In DOS: smooth X/Y, L/R/middle buttons, wheel; no drift or inverted/garbled axes.
- [ ] Wired-mouse regression check.
- [ ] `pgusinit` sensitivity/rate/protocol still apply.

## Known limitations
- `hid_info` indexed by `instance` only (pre-existing) — multiple simultaneous devices
  could collide; fine for single-mouse use.
- Mice with broken/oversized descriptors fall back to boot protocol (no wheel, 8-bit).
- Horizontal wheel and >3 buttons are dropped (serial protocol limitation).
